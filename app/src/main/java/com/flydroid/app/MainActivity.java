package com.flydroid.app;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;

public class MainActivity extends Activity {
    private static final int REQ_IMPORT = 41;
    private static final String FIRMWARE_PAGE =
            "https://www.flyme.com/zh/download?key=RcLggkTz";

    private final Handler ui = new Handler(Looper.getMainLooper());
    private TextView status;
    private ProgressBar bar;
    private ImageView screen;
    private File workDir;
    private File rootDir;
    private volatile boolean drawing;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        workDir = new File(getFilesDir(), "guest");
        rootDir = new File(workDir, "root");

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(24, 24, 24, 24);

        status = new TextView(this);
        status.setText("flydroid\n尚未准备固件。可下载魅族 21 PRO 的 Flyme 12，或导入 update.zip。");
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);

        Button download = new Button(this);
        download.setText("下载官方固件");
        download.setOnClickListener(v -> startDownload());

        Button importBtn = new Button(this);
        importBtn.setText("导入 update.zip");
        importBtn.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("application/zip");
            startActivityForResult(i, REQ_IMPORT);
        });

        Button boot = new Button(this);
        boot.setText("启动访客系统");
        boot.setOnClickListener(v -> startGuest());

        screen = new ImageView(this);
        screen.setAdjustViewBounds(true);
        screen.setOnTouchListener(this::onGuestTouch);

        col.addView(status);
        col.addView(bar);
        col.addView(download);
        col.addView(importBtn);
        col.addView(boot);
        col.addView(screen, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        setContentView(col);
    }

    private void setStatus(String text) {
        ui.post(() -> status.setText(text));
    }

    private void startDownload() {
        setStatus("正在解析魅族固件地址…");
        new Thread(() -> {
            try {
                File zip = new File(getExternalFilesDir(null), "update.zip");
                downloadFirmware(zip);
                unpack(zip);
            } catch (Exception e) {
                setStatus("下载失败：" + e.getMessage());
            }
        }, "fw-download").start();
    }

    private void downloadFirmware(File dest) throws Exception {
        HttpURLConnection page = (HttpURLConnection) new URL(FIRMWARE_PAGE).openConnection();
        page.setInstanceFollowRedirects(false);
        page.setRequestProperty("Referer", "https://www.flyme.com/firmwarelist-199.html");
        page.setRequestProperty("User-Agent", "Mozilla/5.0");
        page.connect();
        String loc = page.getHeaderField("Location");
        page.disconnect();
        if (loc == null || loc.isEmpty()) throw new Exception("官方页面没有返回下载地址");
        HttpURLConnection cdn = (HttpURLConnection) new URL(loc).openConnection();
        cdn.setRequestProperty("Referer", "https://www.flyme.com/firmwarelist-199.html");
        cdn.setRequestProperty("User-Agent", "Mozilla/5.0");
        cdn.connect();
        long total = cdn.getContentLengthLong();
        try (InputStream in = cdn.getInputStream(); OutputStream out = new FileOutputStream(dest)) {
            byte[] buf = new byte[1024 * 256];
            long got = 0;
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                got += n;
                if (total > 0) {
                    int pct = (int) (got * 100 / total);
                    ui.post(() -> bar.setProgress(pct));
                    setStatus("下载固件 " + pct + "%");
                }
            }
        } finally {
            cdn.disconnect();
        }
    }

    private void unpack(File zip) {
        setStatus("正在展开固件…");
        try {
            Native.unpack(zip.getAbsolutePath(), workDir.getAbsolutePath(),
                    (stage, percent, detail) -> {
                        ui.post(() -> bar.setProgress(percent));
                        setStatus(stage + " " + percent + "%\n" + detail);
                    });
            Native.prepare(rootDir.getAbsolutePath());
            setStatus("固件已展开，可以启动。");
        } catch (Exception e) {
            setStatus("展开失败：" + e.getMessage());
        }
    }

    private void startGuest() {
        new Thread(() -> {
            try {
                Native.prepare(rootDir.getAbsolutePath());
                File runtime = new File(getApplicationInfo().nativeLibraryDir, "libfd_rt.so");
                Native.boot(rootDir.getAbsolutePath(), runtime.getAbsolutePath());
                setStatus(Native.status(rootDir.getAbsolutePath()));
                startDrawLoop();
            } catch (Exception e) {
                setStatus("启动失败：" + e.getMessage() + "\n" + safeStatus());
                startDrawLoop();
            }
        }, "guest-boot").start();
    }

    private String safeStatus() {
        try {
            return Native.status(rootDir.getAbsolutePath());
        } catch (Exception e) {
            return "";
        }
    }

    private void startDrawLoop() {
        if (drawing) return;
        drawing = true;
        new Thread(() -> {
            while (drawing) {
                try {
                    int[] info = Native.fbInfo(rootDir.getAbsolutePath());
                    byte[] px = Native.fbCopy(rootDir.getAbsolutePath());
                    if (info != null && px != null) {
                        Bitmap bmp = Bitmap.createBitmap(info[0], info[1], Bitmap.Config.ARGB_8888);
                        // native buffer is RGBA; Android ARGB_8888 copyPixels wants RGBA on little-endian? 
                        // Bitmap.copyPixelsFromBuffer expects the bitmap's native format.
                        // Convert RGBA -> ARGB ints.
                        int[] argb = new int[info[0] * info[1]];
                        for (int i = 0, p = 0; i < argb.length; i++, p += 4) {
                            int r = px[p] & 0xff;
                            int g = px[p + 1] & 0xff;
                            int b = px[p + 2] & 0xff;
                            int a = px[p + 3] & 0xff;
                            argb[i] = (a << 24) | (r << 16) | (g << 8) | b;
                        }
                        bmp.setPixels(argb, 0, info[0], 0, 0, info[0], info[1]);
                        ui.post(() -> screen.setImageBitmap(bmp));
                    }
                    ui.post(() -> status.setText(safeStatus()));
                } catch (Exception ignored) {
                }
                try { Thread.sleep(250); } catch (InterruptedException e) { break; }
            }
        }, "guest-draw").start();
    }

    private boolean onGuestTouch(View v, MotionEvent ev) {
        int action = ev.getActionMasked();
        Native.touch(rootDir.getAbsolutePath(), action, (int) ev.getX(), (int) ev.getY(), ev.getPointerId(0));
        return true;
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_IMPORT || resultCode != RESULT_OK || data == null) return;
        Uri uri = data.getData();
        if (uri == null) return;
        new Thread(() -> {
            try {
                File zip = new File(getExternalFilesDir(null), "update.zip");
                try (InputStream in = getContentResolver().openInputStream(uri);
                     OutputStream out = new FileOutputStream(zip)) {
                    if (in == null) throw new Exception("无法读取所选文件");
                    byte[] buf = new byte[1024 * 256];
                    int n;
                    long got = 0;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                        got += n;
                        setStatus("正在复制固件 " + (got / (1024 * 1024)) + " MB");
                    }
                }
                unpack(zip);
            } catch (Exception e) {
                setStatus("导入失败：" + e.getMessage());
            }
        }, "fw-import").start();
    }

    @Override
    protected void onDestroy() {
        drawing = false;
        try { Native.stop(rootDir.getAbsolutePath()); } catch (Exception ignored) {}
        super.onDestroy();
    }
}
