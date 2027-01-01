package com.flydroid.app

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.graphics.Bitmap
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.ui.input.pointer.changedToUp
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.ContentCopy
import androidx.compose.material.icons.outlined.ExpandLess
import androidx.compose.material.icons.outlined.ExpandMore
import androidx.compose.material.icons.outlined.Settings
import androidx.core.content.FileProvider
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import android.graphics.BitmapFactory
import java.io.File
import java.io.FileOutputStream
import java.util.zip.ZipFile
import kotlin.concurrent.thread

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        androidx.core.view.WindowCompat.setDecorFitsSystemWindows(window, false)
        setContent { FlydroidApp() }
    }

    override fun onDestroy() {
        try {
            Native.stop(File(filesDir, "guest/root").absolutePath)
        } catch (_: Exception) {
        }
        super.onDestroy()
    }
}

private enum class FwState { Missing, Working, Ready }

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun FlydroidApp() {
    val context = LocalContext.current
    val dark = isSystemInDarkTheme()
    val scheme = if (android.os.Build.VERSION.SDK_INT >= 31) {
        if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
    } else if (dark) darkColorScheme() else lightColorScheme()

    MaterialTheme(colorScheme = scheme) {
        val work = remember { File(context.filesDir, "guest") }
        val root = remember { File(work, "root") }
        val zip = remember { File(context.filesDir, "update.zip") }
        var state by remember { mutableStateOf(if (ready(root)) FwState.Ready else FwState.Missing) }
        var step by remember { mutableStateOf("") }
        var progress by remember { mutableFloatStateOf(0f) }
        var version by remember { mutableStateOf(readVersion(root)) }
        var sizeText by remember { mutableStateOf(formatSize(dirSize(work))) }
        var busy by remember { mutableStateOf(false) }
        var running by remember { mutableStateOf(false) }
        var diagOpen by remember { mutableStateOf(false) }
        var settings by remember { mutableStateOf(false) }
        var sigsys by remember { mutableStateOf(File(root, "fly/sigsys.on").exists()) }
        var guest by remember { mutableStateOf<Bitmap?>(null) }
        var services by remember { mutableStateOf("") }
        var chip by remember { mutableStateOf("未启动") }
        val log = remember { mutableStateListOf("flydroid 已启动") }
        val main = remember { Handler(Looper.getMainLooper()) }

        fun refresh() {
            val nextVersion = readVersion(root)
            val nextSize = formatSize(dirSize(work) + if (zip.exists()) zip.length() else 0L)
            val nextState = if (ready(root)) FwState.Ready else if (busy) FwState.Working else FwState.Missing
            main.post {
                version = nextVersion
                sizeText = nextSize
                state = nextState
            }
        }

        fun note(line: String) {
            main.post {
                log.add(line)
                if (log.size > 400) log.removeAt(0)
            }
        }

        fun unpack(source: File) {
            busy = true
            state = FwState.Working
            thread(name = "fw-unpack") {
                try {
                    note("开始展开 ${source.name}")
                    Native.unpack(source.absolutePath, work.absolutePath) { stage, percent, detail ->
                        main.post {
                            progress = percent / 100f
                            step = detail.ifBlank { stage }
                        }
                        note("$stage $percent% $detail")
                    }
                    Native.prepare(root.absolutePath)
                    main.post {
                        progress = 1f
                        step = "分区已展开"
                        state = FwState.Ready
                    }
                    note("固件已就绪")
                } catch (e: Exception) {
                    note("展开失败：${e.message}")
                    main.post {
                        step = e.message ?: "展开失败"
                        state = if (ready(root)) FwState.Ready else FwState.Missing
                    }
                } finally {
                    main.post { busy = false }
                    refresh()
                }
            }
        }

        val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
            if (uri == null) return@rememberLauncherForActivityResult
            busy = true
            state = FwState.Working
            step = "正在复制 update.zip"
            thread(name = "fw-import") {
                try {
                    context.contentResolver.openInputStream(uri).use { input ->
                        if (input == null) throw IllegalStateException("无法读取所选文件")
                        FileOutputStream(zip).use { output ->
                            val buf = ByteArray(256 * 1024)
                            var got = 0L
                            while (true) {
                                val n = input.read(buf)
                                if (n <= 0) break
                                output.write(buf, 0, n)
                                got += n
                                val copied = got
                                main.post { step = "正在复制 ${copied / (1024 * 1024)} MB" }
                            }
                        }
                    }
                    note("已导入 ${zip.length() / (1024 * 1024)} MB")
                    unpack(zip)
                } catch (e: Exception) {
                    note("导入失败：${e.message}")
                    main.post {
                        step = e.message ?: "导入失败"
                        busy = false
                        state = FwState.Missing
                    }
                }
            }
        }

        fun exportLog() {
            val logFile = File(context.filesDir, "flydroid-export.log")
            logFile.writeText(snapshotLogs(root, log.joinToString("\n")))
            val uri = FileProvider.getUriForFile(context, context.packageName + ".files", logFile)
            val send = Intent(Intent.ACTION_SEND).apply {
                type = "text/plain"
                putExtra(Intent.EXTRA_STREAM, uri)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            context.startActivity(Intent.createChooser(send, "导出日志"))
        }

        fun startGuest() {
            busy = true
            chip = "启动中"
            thread(name = "guest-boot") {
                try {
                    Native.prepare(root.absolutePath)
                    val info = context.applicationInfo
                    val runtime = File(info.nativeLibraryDir, "libfd_rt.so")
                    val allow = buildList {
                        add(info.nativeLibraryDir)
                        add(info.dataDir)
                        add(info.sourceDir)
                        File(info.sourceDir).parent?.let { add(it) }
                        info.splitSourceDirs?.forEach { add(it) }
                    }.joinToString(":")
                    val dm = context.resources.displayMetrics
                    Native.setDisplay(root.absolutePath, dm.widthPixels, dm.heightPixels, dm.densityDpi)
                    thread(name = "bootanim") {
                        playBootAnimation(File(root, "system/media/bootanimation.zip"), dm.widthPixels, dm.heightPixels) { frame ->
                            Native.blit(root.absolutePath, frame.width, frame.height, bitmapRgba(frame))
                            main.post { guest = frame }
                        }
                    }
                    Native.boot(root.absolutePath, runtime.absolutePath, allow)
                    main.post {
                        running = true
                        if (guest == null) guest = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888)
                    }
                } catch (e: Exception) {
                    note("启动失败：${e.message}")
                    main.post { chip = "启动失败" }
                } finally {
                    main.post { busy = false }
                }
            }
        }

        LaunchedEffect(state) {
            if (state != FwState.Ready) return@LaunchedEffect
            thread(name = "apex-upgrade") {
                try { Native.prepare(root.absolutePath) } catch (_: Exception) {}
            }
        }

        LaunchedEffect(guest != null, running, busy) {
            while (true) {
                try {
                    val info = Native.fbInfo(root.absolutePath)
                    val px = Native.fbCopy(root.absolutePath)
                    if (info != null && px != null) guest = rgbaBitmap(info[0], info[1], px)
                    val lines = File(root, "fly/services.txt").takeIf { it.isFile }?.readLines().orEmpty()
                        .filter { !it.contains("SIGSYS") }
                    services = lines.joinToString("\n")
                    val counted = lines.filter {
                        !it.startsWith("probe ") && !it.startsWith("linkerconfig ") && !it.startsWith("linker-list ")
                    }
                    val total = counted.size
                    val up = counted.count { it.contains("still running") }
                    chip = when {
                        busy -> "启动中 · $up/$total 服务"
                        running && total > 0 && up == total -> "运行中"
                        running -> "运行中 · $up/$total 服务"
                        else -> "未启动"
                    }
                } catch (_: Exception) {
                }
                kotlinx.coroutines.delay(400)
            }
        }

        if (state != FwState.Ready) {
            Column(
                Modifier.fillMaxSize().padding(24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                FirmwareCard(state, step, progress, version, sizeText)
                Button(
                    onClick = {
                        context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://www.flyme.com/firmwarelist-199.html")))
                    },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy,
                ) { Text("下载官方固件") }
                FilledTonalButton(
                    onClick = { picker.launch(arrayOf("application/zip", "application/octet-stream")) },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy,
                ) { Text("导入 update.zip") }
            }
        } else {
            Box(Modifier.fillMaxSize().background(androidx.compose.ui.graphics.Color.Black)) {
                guest?.let { bmp ->
                    Image(
                        bitmap = bmp.asImageBitmap(),
                        contentDescription = "访客画面",
                        contentScale = androidx.compose.ui.layout.ContentScale.Fit,
                        modifier = Modifier
                            .fillMaxSize()
                            .pointerInput(Unit) {
                                awaitEachGesture {
                                    val down = awaitFirstDown()
                                    Native.touch(root.absolutePath, 0, down.position.x.toInt(), down.position.y.toInt(), 0)
                                    while (true) {
                                        val event = awaitPointerEvent()
                                        val change = event.changes.first()
                                        if (change.changedToUp()) {
                                            Native.touch(root.absolutePath, 1, change.position.x.toInt(), change.position.y.toInt(), 0)
                                            break
                                        }
                                        Native.touch(root.absolutePath, 2, change.position.x.toInt(), change.position.y.toInt(), 0)
                                    }
                                }
                            },
                    )
                }
                Row(
                    Modifier
                        .align(Alignment.TopCenter)
                        .padding(top = 36.dp, start = 12.dp, end = 12.dp)
                        .fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(
                        chip,
                        color = androidx.compose.ui.graphics.Color.White,
                        modifier = Modifier
                            .background(androidx.compose.ui.graphics.Color(0x99000000), RoundedCornerShape(16.dp))
                            .padding(horizontal = 12.dp, vertical = 6.dp),
                    )
                    Row {
                        TextButton(onClick = { diagOpen = true }) { Text("诊断", color = androidx.compose.ui.graphics.Color.White) }
                        IconButton(onClick = { settings = true }) {
                            Icon(Icons.Outlined.Settings, contentDescription = "设置", tint = androidx.compose.ui.graphics.Color.White)
                        }
                    }
                }
                Button(
                    onClick = {
                        if (running) {
                            thread {
                                try { Native.stop(root.absolutePath) } catch (_: Exception) {}
                                main.post {
                                    running = false
                                    guest = null
                                    chip = "未启动"
                                }
                            }
                        } else startGuest()
                    },
                    enabled = !busy,
                    modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 28.dp),
                ) { Text(if (running) "停止" else "启动") }
            }
        }

        if (diagOpen) {
            ModalBottomSheet(onDismissRequest = { diagOpen = false }) {
                Column(Modifier.padding(16.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("诊断", style = MaterialTheme.typography.titleMedium)
                    Text(services.ifBlank { "还没有服务状态" }, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall)
                    Text(
                        log.filter { !it.contains("SIGSYS") }.takeLast(40).joinToString("\n"),
                        fontFamily = FontFamily.Monospace,
                        style = MaterialTheme.typography.bodySmall,
                    )
                    OutlinedButton(onClick = { exportLog() }, modifier = Modifier.fillMaxWidth()) { Text("导出日志") }
                    Spacer(Modifier.height(24.dp))
                }
            }
        }

        if (settings) {
            AlertDialog(
                onDismissRequest = { settings = false },
                title = { Text("设置") },
                text = {
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        Text("固件和展开结果只保存在应用私有目录。删除后需要重新导入 update.zip。")
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text("记录 SIGSYS", modifier = Modifier.weight(1f))
                            Switch(checked = sigsys, onCheckedChange = { on ->
                                sigsys = on
                                val flag = File(root, "fly/sigsys.on")
                                if (on) {
                                    flag.parentFile?.mkdirs()
                                    flag.writeText("1\n")
                                } else flag.delete()
                            })
                        }
                        TextButton(onClick = { exportLog() }) { Text("导出日志") }
                    }
                },
                confirmButton = {
                    TextButton(onClick = {
                        thread {
                            try { Native.stop(root.absolutePath) } catch (_: Exception) {}
                            work.deleteRecursively()
                            zip.delete()
                            main.post {
                                guest = null
                                running = false
                            }
                            refresh()
                        }
                        settings = false
                    }) { Text("删除展开数据") }
                },
                dismissButton = {
                    TextButton(onClick = { settings = false }) { Text("关闭") }
                },
            )
        }
    }
}

@Composable
private fun FirmwareCard(state: FwState, step: String, progress: Float, version: String, sizeText: String) {
    val label = when (state) {
        FwState.Missing -> "尚未导入"
        FwState.Working -> "正在展开"
        FwState.Ready -> "已就绪"
    }
    Card(
        modifier = Modifier.fillMaxWidth(),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerHigh),
        shape = RoundedCornerShape(24.dp),
    ) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("固件", style = MaterialTheme.typography.titleMedium)
            Text(label, style = MaterialTheme.typography.headlineSmall)
            Text("版本  $version", style = MaterialTheme.typography.bodyMedium)
            Text("大小  $sizeText", style = MaterialTheme.typography.bodyMedium)
            if (state == FwState.Working) {
                LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth())
                Text(step.ifBlank { "准备中" }, style = MaterialTheme.typography.bodySmall)
            }
        }
    }
}

@Composable
private fun LogCard(open: Boolean, lines: List<String>, onToggle: () -> Unit, onCopy: () -> Unit) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(24.dp),
    ) {
        Column(Modifier.padding(12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("日志", style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
                IconButton(onClick = onCopy) {
                    Icon(Icons.Outlined.ContentCopy, contentDescription = "复制日志")
                }
                IconButton(onClick = onToggle) {
                    Icon(
                        if (open) Icons.Outlined.ExpandLess else Icons.Outlined.ExpandMore,
                        contentDescription = if (open) "收起日志" else "展开日志",
                    )
                }
            }
            if (open) {
                Spacer(Modifier.height(4.dp))
                Text(
                    lines.takeLast(80).joinToString("\n"),
                    fontFamily = FontFamily.Monospace,
                    style = MaterialTheme.typography.bodySmall,
                )
            }
        }
    }
}

private fun ready(root: File): Boolean {
    return File(root, "build.prop").isFile || File(root, "system/build.prop").isFile || File(root, "etc/build.prop").isFile
}

private fun readVersion(root: File): String {
    val files = listOf(File(root, "build.prop"), File(root, "system/build.prop"))
    for (file in files) {
        if (!file.isFile) continue
        file.useLines { lines ->
            for (line in lines) {
                if (line.startsWith("ro.build.display.id=")) return line.substringAfter("=")
                if (line.startsWith("ro.build.version.incremental=")) return line.substringAfter("=")
            }
        }
    }
    return if (ready(root)) "Flyme" else "—"
}

private fun dirSize(dir: File): Long {
    if (!dir.exists()) return 0
    return dir.walkTopDown().filter { it.isFile }.sumOf { it.length() }
}

private fun playBootAnimation(zipFile: File, screenW: Int, screenH: Int, onFrame: (Bitmap) -> Unit) {
    if (!zipFile.exists()) return
    ZipFile(zipFile).use { zip ->
        val desc = zip.getEntry("desc.txt") ?: return
        val lines = zip.getInputStream(desc).bufferedReader().readLines()
        val fps = lines.firstOrNull()?.trim()?.split(Regex("\\s+"))?.getOrNull(2)?.toIntOrNull() ?: 30
        val delay = (1000L / fps.coerceAtLeast(1))
        val parts = lines.drop(1).mapNotNull { line ->
            val tok = line.trim().split(Regex("\\s+"))
            if (tok.size >= 4 && tok[0] == "p") tok[3] else null
        }
        for (part in parts) {
            val frames = zip.entries().toList()
                .filter { it.name.startsWith("$part/") && it.name.endsWith(".png") }
                .sortedBy { it.name }
            val loops = if (part == parts.first()) 2 else 1
            repeat(loops) {
                for (entry in frames) {
                    val bmp = zip.getInputStream(entry).use { BitmapFactory.decodeStream(it) } ?: continue
                    val canvasBmp = Bitmap.createBitmap(screenW.coerceAtLeast(1), screenH.coerceAtLeast(1), Bitmap.Config.ARGB_8888)
                    val canvas = android.graphics.Canvas(canvasBmp)
                    canvas.drawColor(android.graphics.Color.BLACK)
                    val left = ((canvasBmp.width - bmp.width) / 2f)
                    val top = ((canvasBmp.height - bmp.height) / 2f)
                    canvas.drawBitmap(bmp, left, top, null)
                    onFrame(canvasBmp)
                    Thread.sleep(delay)
                }
            }
        }
    }
}

private fun formatSize(bytes: Long): String {
    if (bytes <= 0) return "—"
    val mb = bytes / (1024.0 * 1024.0)
    return if (mb >= 1024) String.format("%.2f GB", mb / 1024.0) else String.format("%.1f MB", mb)
}

private fun completeLines(text: String): String {
    return if (text.endsWith("\n")) text else text.substringBeforeLast('\n', "")
}

private fun clipLog(text: String, limit: Int): String {
    if (text.length <= limit) return text
    val half = (limit / 2).coerceAtLeast(1)
    return text.take(half) + "\n... truncated ...\n" + text.takeLast(half)
}

private fun snapshotLogs(root: File, uiLog: String): String {
    val budget = 1_000_000
    val out = StringBuilder()
    out.append(clipLog(uiLog, 80_000)).append('\n')
    val services = File(root, "fly/services.txt")
    if (services.isFile) {
        out.append("\n--- fly/services.txt ---\n")
        out.append(completeLines(services.readText())).append('\n')
    }
    val names = listOf(
        "fly/diag.log", "fly/boot.log",
        "fly/linker-list.log", "fly/linkerconfig.log", "fly/linkerconfig-open.log",
        "fly/props.log", "fly/servicemanager.log", "fly/hwservicemanager.log",
        "fly/vndservicemanager.log", "fly/power.log", "fly/surfaceflinger.log", "fly/zygote.log",
        "fly/bootanimation.log", "fly/composer-virt.log", "fly/inputd.log",
    )
    val sigsysOn = File(root, "fly/sigsys.on").exists()
    for (name in names) {
        val file = File(root, name)
        if (!file.isFile) continue
        val remain = budget - out.length
        if (remain < 2000) break
        out.append("\n--- ").append(name).append(" ---\n")
        val raw = if (file.length() > 400_000) {
            file.inputStream().use { ins ->
                val head = ByteArray(120_000)
                val hn = ins.read(head)
                val tail = ByteArray(120_000)
                val skip = (file.length() - 120_000).coerceAtLeast(0)
                java.io.RandomAccessFile(file, "r").use { raf ->
                    raf.seek(skip)
                    val tn = raf.read(tail)
                    String(head, 0, hn.coerceAtLeast(0)) + "\n... truncated ...\n" +
                        String(tail, 0, tn.coerceAtLeast(0))
                }
            }
        } else completeLines(file.readText())
        val filtered = if (sigsysOn) raw
        else raw.lineSequence().filter { !it.contains("SIGSYS") }.joinToString("\n")
        out.append(clipLog(filtered, remain.coerceAtMost(180_000))).append('\n')
    }
    if (sigsysOn) {
        val file = File(root, "fly/sigsys.log")
        if (file.isFile) {
            out.append("\n--- fly/sigsys.log ---\n")
            val lines = completeLines(if (file.length() > 200_000) file.readText().takeLast(200_000) else file.readText())
                .lineSequence().toList()
            out.append(lines.takeLast(200).joinToString("\n")).append('\n')
        }
    }
    File(root, "fly/sigsys.snap").writeText("")
    val text = out.toString()
    return if (text.length <= budget) text
    else text.take(budget / 2) + "\n... truncated ...\n" + text.takeLast(budget / 2)
}

private fun bitmapRgba(bmp: Bitmap): ByteArray {
    val w = bmp.width
    val h = bmp.height
    val argb = IntArray(w * h)
    bmp.getPixels(argb, 0, w, 0, 0, w, h)
    val out = ByteArray(w * h * 4)
    var p = 0
    for (c in argb) {
        out[p++] = ((c shr 16) and 0xff).toByte()
        out[p++] = ((c shr 8) and 0xff).toByte()
        out[p++] = (c and 0xff).toByte()
        out[p++] = ((c shr 24) and 0xff).toByte()
    }
    return out
}

private fun rgbaBitmap(w: Int, h: Int, px: ByteArray): Bitmap {
    val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
    val argb = IntArray(w * h)
    var p = 0
    for (i in argb.indices) {
        val r = px[p].toInt() and 0xff
        val g = px[p + 1].toInt() and 0xff
        val b = px[p + 2].toInt() and 0xff
        val a = px[p + 3].toInt() and 0xff
        argb[i] = (a shl 24) or (r shl 16) or (g shl 8) or b
        p += 4
    }
    bmp.setPixels(argb, 0, w, 0, 0, w, h)
    return bmp
}
