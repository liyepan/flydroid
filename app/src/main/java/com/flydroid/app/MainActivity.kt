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
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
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
        var logOpen by remember { mutableStateOf(true) }
        var settings by remember { mutableStateOf(false) }
        var guest by remember { mutableStateOf<Bitmap?>(null) }
        var services by remember { mutableStateOf("") }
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

        LaunchedEffect(guest != null) {
            if (guest == null) return@LaunchedEffect
            while (true) {
                try {
                    val info = Native.fbInfo(root.absolutePath)
                    val px = Native.fbCopy(root.absolutePath)
                    if (info != null && px != null) guest = rgbaBitmap(info[0], info[1], px)
                    val diag = Native.status(root.absolutePath)
                    services = diag.lineSequence().filter { line ->
                        line.contains("still running") || line.contains(" exit ") || line.contains(" signal ") || line.contains(" missing")
                    }.take(20).joinToString("\n")
                } catch (_: Exception) {
                }
                kotlinx.coroutines.delay(250)
            }
        }

        Scaffold(
            topBar = {
                TopAppBar(
                    title = { Text("flydroid") },
                    actions = {
                        IconButton(onClick = { settings = true }) {
                            Icon(Icons.Outlined.Settings, contentDescription = "设置")
                        }
                    },
                )
            },
        ) { pad ->
            Column(
                Modifier
                    .fillMaxSize()
                    .padding(pad)
                    .padding(16.dp)
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                FirmwareCard(state, step, progress, version, sizeText)
                Button(
                    onClick = {
                        context.startActivity(
                            Intent(Intent.ACTION_VIEW, Uri.parse("https://www.flyme.com/firmwarelist-199.html")),
                        )
                    },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy,
                ) { Text("下载官方固件") }
                FilledTonalButton(
                    onClick = { picker.launch(arrayOf("application/zip", "application/octet-stream")) },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy,
                ) { Text("导入 update.zip") }
                OutlinedButton(
                    onClick = {
                        busy = true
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
                                val diag = Native.status(root.absolutePath)
                                main.post { services = diag.lineSequence().take(20).joinToString("\n") }
                                note(diag)
                                val logFile = File(context.filesDir, "flydroid.log")
                                logFile.appendText(diag + "\n")
                                try {
                                    val proc = Runtime.getRuntime().exec(arrayOf("logcat", "-d", "-t", "80"))
                                    val text = proc.inputStream.bufferedReader().readText()
                                    val avc = text.lineSequence().filter { it.contains("avc:") || it.contains("denied") }.take(40).joinToString("\n")
                                    note(if (avc.isBlank()) "SELinux denials: none visible to the app" else "SELinux denials:\n$avc")
                                    logFile.appendText(avc + "\n")
                                } catch (e: Exception) {
                                    note("SELinux log unavailable: ${e.message}")
                                }
                                if (guest == null) main.post { guest = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888) }
                            } catch (e: Exception) {
                                note("启动失败：${e.message}")
                            } finally {
                                main.post { busy = false }
                            }
                        }
                    },
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy && state == FwState.Ready,
                ) { Text("启动访客系统") }
                OutlinedButton(
                    onClick = {
                        val logFile = File(context.filesDir, "flydroid-export.log")
                        logFile.writeText(snapshotLogs(root, log.joinToString("\n")))
                        val uri = FileProvider.getUriForFile(context, context.packageName + ".files", logFile)
                        val send = Intent(Intent.ACTION_SEND).apply {
                            type = "text/plain"
                            putExtra(Intent.EXTRA_STREAM, uri)
                            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                        }
                        context.startActivity(Intent.createChooser(send, "导出日志"))
                    },
                    modifier = Modifier.fillMaxWidth(),
                ) { Text("导出日志") }

                if (services.isNotBlank()) {
                    Text(services, fontFamily = FontFamily.Monospace)
                }

                guest?.let { bmp ->
                    Image(
                        bitmap = bmp.asImageBitmap(),
                        contentDescription = "访客画面",
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(420.dp)
                            .background(MaterialTheme.colorScheme.surfaceVariant, RoundedCornerShape(16.dp))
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

                LogCard(
                    open = logOpen,
                    lines = log,
                    onToggle = { logOpen = !logOpen },
                    onCopy = {
                        val clip = context.getSystemService(ClipboardManager::class.java)
                        clip.setPrimaryClip(ClipData.newPlainText("flydroid", log.joinToString("\n")))
                    },
                )
            }
        }

        if (settings) {
            AlertDialog(
                onDismissRequest = { settings = false },
                title = { Text("设置") },
                text = {
                    Text("固件和展开结果只保存在应用私有目录。删除后需要重新导入 update.zip。")
                },
                confirmButton = {
                    TextButton(onClick = {
                        thread {
                            try { Native.stop(root.absolutePath) } catch (_: Exception) {}
                            work.deleteRecursively()
                            zip.delete()
                            main.post { guest = null }
                            note("已删除展开数据")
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

private fun snapshotLogs(root: File, uiLog: String): String {
    val out = StringBuilder()
    out.append(uiLog).append('\n')
    val names = listOf(
        "fly/services.txt", "fly/diag.log", "fly/boot.log", "fly/sigsys.log",
        "fly/props.log", "fly/servicemanager.log", "fly/hwservicemanager.log",
        "fly/vndservicemanager.log", "fly/surfaceflinger.log", "fly/zygote.log",
        "fly/bootanimation.log", "fly/composer-virt.log", "fly/inputd.log",
    )
    for (name in names) {
        val file = File(root, name)
        if (!file.isFile) continue
        out.append("\n--- ").append(name).append(" ---\n")
        out.append(completeLines(file.readText())).append('\n')
    }
    File(root, "fly/sigsys.snap").writeText(completeLines(File(root, "fly/sigsys.log").takeIf { it.isFile }?.readText() ?: "") + "\n")
    return out.toString()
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
