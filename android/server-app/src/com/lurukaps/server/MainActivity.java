package com.lurukaps.server;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public final class MainActivity extends Activity {
    private static final String GM_KEY = "luruka-admin-key-2026-local-panel-0001";
    private static final int REQ_IMPORT = 4201;
    private static final String ASSET_BUNDLE = "server_bundle.zip";

    private File filesDir;
    private TextView statusView;
    private TextView infoView;
    private TextView logView;
    private Button toggleButton;
    private Button importButton;
    private Button gmButton;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean busy = false;
    private volatile String dataVersion = "未导入";
    private volatile int knownPid = -2;
    private volatile boolean knownRunning = false;
    private volatile boolean destroyed = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        filesDir = getFilesDir();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = (int) (16 * getResources().getDisplayMetrics().density);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("蓝原服务器");
        title.setTextSize(24);
        title.setGravity(Gravity.CENTER_HORIZONTAL);

        statusView = new TextView(this);
        statusView.setText("服务器：检查中...");
        statusView.setTextSize(18);
        statusView.setPadding(0, pad, 0, 0);

        infoView = new TextView(this);
        infoView.setTextSize(13);
        infoView.setPadding(0, pad / 2, 0, pad);

        toggleButton = new Button(this);
        toggleButton.setText("启动服务器");
        toggleButton.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { onToggle(); }
        });

        importButton = new Button(this);
        importButton.setText("导入最新表单 (zip)");
        importButton.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { pickZip(); }
        });

        gmButton = new Button(this);
        gmButton.setText("打开 GM 面板");
        gmButton.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                try {
                    startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse("http://127.0.0.1:20003/gm/")));
                } catch (Throwable ignored) { }
            }
        });

        logView = new TextView(this);
        logView.setTextSize(11);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setPadding(0, pad / 2, 0, 0);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(logView, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        root.addView(title);
        root.addView(statusView);
        root.addView(infoView);
        root.addView(toggleButton);
        root.addView(importButton);
        root.addView(gmButton);
        root.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        setContentView(root);

        refreshUi();
        runInBackground(new Runnable() {
            @Override public void run() {
                ensureRuntime();
                boolean up = probeServer();
                int pid = runningPid();
                knownRunning = up;
                knownPid = up ? (pid > 0 ? pid : 0) : -1;
                uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
            }
        });
    }

    @Override
    protected void onDestroy() {
        destroyed = true;
        super.onDestroy();
    }

    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------
    private void runInBackground(final Runnable r) {
        Thread t = new Thread(new Runnable() {
            @Override public void run() {
                try { r.run(); } catch (Throwable e) { log("异常: " + e); }
            }
        }, "luruka-ui-worker");
        t.setDaemon(true);
        t.start();
    }

    private void uiPost(final Runnable r) {
        ui.post(new Runnable() {
            @Override public void run() {
                try { r.run(); } catch (Throwable ignored) { }
            }
        });
    }

    private void log(final String s) {
        uiPost(new Runnable() {
            @Override public void run() {
                logView.append("[" + android.text.format.DateFormat.format("HH:mm:ss", System.currentTimeMillis()) + "] " + s + "\n");
            }
        });
    }

    private static String q(String s) {
        return "'" + s.replace("'", "'\\''") + "'";
    }

    private static final class SuResult {
        final int code;
        final String out;
        SuResult(int c, String o) { code = c; out = o; }
    }

    private SuResult su(String cmd) {
        String[] candidates = {"/system/bin/su", "/debug_ramdisk/su", "/system/xbin/su", "su"};
        Throwable last = null;
        for (String bin : candidates) {
            try {
                Process p = new ProcessBuilder(bin, "-c", cmd).redirectErrorStream(true).start();
                BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8));
                StringBuilder sb = new StringBuilder();
                String line;
                while ((line = br.readLine()) != null) sb.append(line).append('\n');
                int rc = p.waitFor();
                return new SuResult(rc, sb.toString().trim());
            } catch (Throwable e) {
                last = e;
            }
        }
        return new SuResult(-1, String.valueOf(last));
    }

    private static String readText(File f) {
        try {
            FileInputStream in = new FileInputStream(f);
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            in.close();
            return out.toString("UTF-8");
        } catch (Throwable e) {
            return "";
        }
    }

    private static void silentDelete(File f) {
        if (f == null || !f.exists()) return;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) silentDelete(k);
        f.delete();
    }

    private static void copyTree(File src, File dst) throws Exception {
        if (src.isDirectory()) {
            if (!dst.exists() && !dst.mkdirs()) throw new Exception("mkdir failed " + dst);
            File[] kids = src.listFiles();
            if (kids != null) for (File k : kids) copyTree(k, new File(dst, k.getName()));
        } else {
            File parent = dst.getParentFile();
            if (parent != null && !parent.exists()) parent.mkdirs();
            InputStream in = new BufferedInputStream(new FileInputStream(src));
            OutputStream out = new FileOutputStream(dst);
            byte[] buf = new byte[81920];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            out.close();
            in.close();
        }
    }

    private File exportDir() { return new File(filesDir, "data/export"); }
    private File tablesDir() { return new File(exportDir(), "Tables"); }
    private File pidFile() { return new File(filesDir, "server.pid"); }
    private File logFile() { return new File(filesDir, "server.log"); }

    private boolean dataReady() {
        return new File(exportDir(), "tables_index.json").isFile()
                && tablesDir().isDirectory()
                && new File(exportDir(), "Config").isDirectory();
    }

    private int runningPid() {
        try {
            File pf = pidFile();
            if (!pf.isFile()) return -1;
            String t = readText(pf).trim();
            int pid = Integer.parseInt(t);
            if (pid > 0) return pid;
        } catch (Throwable e) { }
        return -1;
    }

    // Background-thread only: root-launched server is invisible to the app's /proc access,
    // so detect it over loopback TCP (GM port 20003).
    private boolean probeServer() {
        Socket s = new Socket();
        try {
            s.connect(new InetSocketAddress("127.0.0.1", 20003), 400);
            return true;
        } catch (Throwable e) {
            return false;
        } finally {
            try { s.close(); } catch (Throwable ignored) { }
        }
    }

    private void refreshDataVersion() {
        try {
            File idx = new File(exportDir(), "tables_index.json");
            if (!idx.isFile()) { dataVersion = "未导入"; return; }
            JSONObject o = new JSONObject(readText(idx));
            String hot = o.optString("hotRevision", "");
            dataVersion = hot.isEmpty() ? "已导入(未知版本)" : hot;
        } catch (Throwable e) {
            dataVersion = "读取失败";
        }
    }

    private void refreshUi() {
        int pid = knownPid;
        boolean running = knownRunning || pid > 0;
        statusView.setText(running ? (pid > 0 ? "服务器：运行中 (PID " + pid + ")" : "服务器：运行中") : (pid == -2 ? "服务器：检查中..." : "服务器：已停止"));
        toggleButton.setText(running ? "停止服务器" : "启动服务器");
        toggleButton.setEnabled(!busy);
        importButton.setEnabled(!busy);
        infoView.setText("TCP 127.0.0.1:20002 | HTTP 20001 | GM 20003\n"
                + "GM 密钥: " + GM_KEY + "\n"
                + "数据版本: " + dataVersion + (dataReady() ? "" : "（请先导入 zip 表单包）"));
        if (logView.length() == 0) {
            String tail = readText(logFile());
            if (tail.length() > 3000) tail = tail.substring(tail.length() - 3000);
            if (!tail.isEmpty()) logView.setText(tail);
        }
    }

    // ------------------------------------------------------------------
    // runtime bundle extraction + initial data
    // ------------------------------------------------------------------
    private void ensureRuntime() {
        File node = new File(filesDir, "node");
        File serverMain = new File(filesDir, "server/src/main.js");
        File libDir = new File(filesDir, "libs");
        File marker = new File(filesDir, ".bundle_ok");
        if (!node.isFile() || !serverMain.isFile() || !libDir.isDirectory() || !marker.isFile()) {
            log("首次启动：释放服务端运行时...");
            try {
                ZipInputStream zis = new ZipInputStream(new BufferedInputStream(getAssets().open(ASSET_BUNDLE)));
                ZipEntry en;
                byte[] buf = new byte[81920];
                while ((en = zis.getNextEntry()) != null) {
                    String name = en.getName();
                    if (name.contains("..")) continue;
                    File out = new File(filesDir, name);
                    if (en.isDirectory()) {
                        out.mkdirs();
                    } else {
                        File p = out.getParentFile();
                        if (p != null) p.mkdirs();
                        OutputStream os = new FileOutputStream(out);
                        int n;
                        while ((n = zis.read(buf)) > 0) os.write(buf, 0, n);
                        os.close();
                    }
                    zis.closeEntry();
                }
                zis.close();
                node.setExecutable(true);
                new File(filesDir, "server/node_modules/better-sqlite3/build/Release/better_sqlite3.node").setExecutable(true);
                marker.createNewFile();
                log("运行时释放完成");
            } catch (Throwable e) {
                log("释放运行时失败: " + e);
                return;
            }
        }
        SuResult chmod = su("chmod -R 755 " + q(filesDir.getAbsolutePath()));
        if (chmod.code != 0) log("chmod 返回: " + chmod.out);

        if (!dataReady()) log("未发现表单数据，请点击「导入最新表单 (zip)」导入游戏表格导出包");
        refreshDataVersion();
        uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
        log(dataReady() ? "表单数据就绪，版本：" + dataVersion : "仍无表单数据，请点击「导入最新表单 (zip)」");
    }

    // ------------------------------------------------------------------
    // start / stop
    // ------------------------------------------------------------------
    private File writeRunScript() throws Exception {
        File f = new File(filesDir, "run_server.sh");
        StringBuilder sb = new StringBuilder();
        sb.append("#!/system/bin/sh\n");
        sb.append("export LD_LIBRARY_PATH=").append(q(new File(filesDir, "libs").getAbsolutePath())).append("\n");
        sb.append("export LURUKAPS_TABLES=").append(q(tablesDir().getAbsolutePath())).append("\n");
        sb.append("export LURUKAPS_HOST=127.0.0.1\n");
        sb.append("export LURUKAPS_PUBLIC_HOST=127.0.0.1\n");
        sb.append("export LURUKAPS_GAME_PORT=20002\n");
        sb.append("export LURUKAPS_HTTP_PORT=20001\n");
        sb.append("export LURUKAPS_ADMIN_PORT=20003\n");
        sb.append("export LURUKAPS_ADMIN_HOST=127.0.0.1\n");
        sb.append("export LURUKAPS_ADMIN_KEY=").append(q(GM_KEY)).append("\n");
        sb.append("export LURUKAPS_ENABLE_GM=1\n");
        sb.append("export LURUKAPS_OFFLINE_PAYMENTS=1\n");
        sb.append("export LURUKAPS_ADMIN_ENABLED=1\n");
        sb.append("export LURUKAPS_VERSION=1.0.1.66\n");
        sb.append("export LURUKAPS_WALL_CLOCK=1\n");
        File noForm = new File(filesDir, ".form_import_disabled");
        noForm.mkdirs();
        sb.append("export LURUKAPS_FORM_DIR=").append(q(noForm.getAbsolutePath())).append("\n");
        sb.append("cd ").append(q(new File(filesDir, "server").getAbsolutePath())).append("\n");
        sb.append("echo $$ > ").append(q(pidFile().getAbsolutePath())).append("\n");
        sb.append("exec ").append(q(new File(filesDir, "node").getAbsolutePath())).append(" src/main.js >> ")
          .append(q(logFile().getAbsolutePath())).append(" 2>&1\n");
        FileOutputStream os = new FileOutputStream(f);
        os.write(sb.toString().getBytes(StandardCharsets.UTF_8));
        os.close();
        return f;
    }

    private void onToggle() {
        if (busy) return;
        if (knownRunning || knownPid > 0) {
            runInBackground(new Runnable() { @Override public void run() { doStop(); } });
        } else {
            if (!dataReady()) { log("请先导入表单 zip"); return; }
            runInBackground(new Runnable() { @Override public void run() { doStart(); } });
        }
    }

    private void doStart() {
        busy = true;
        try {
            File script = writeRunScript();
            log("启动服务端...");
            su("rm -f " + q(pidFile().getAbsolutePath()));
            SuResult r = su("nohup sh " + q(script.getAbsolutePath()) + " >/dev/null 2>&1 < /dev/null &");
            log("su 返回: exit=" + r.code + " " + r.out);
            boolean up = false;
            for (int i = 0; i < 20; i++) {
                Thread.sleep(500);
                if (probeServer()) { up = true; break; }
            }
            knownRunning = up;
            int pid = runningPid();
            knownPid = up ? (pid > 0 ? pid : 0) : -1;
            log(up ? ("服务器已启动" + (pid > 0 ? "，PID=" + pid : "")) : "启动失败，请看日志片段");
        } catch (Throwable e) {
            log("启动异常: " + e);
        } finally {
            busy = false;
            uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
        }
    }

    private File writeStopScript() throws Exception {
        File f = new File(filesDir, "stop_server.sh");
        StringBuilder sb = new StringBuilder();
        sb.append("#!/system/bin/sh\n");
        sb.append("P=").append(q(pidFile().getAbsolutePath())).append("\n");
        sb.append("ND='/com.lurukaps.server/files/node'\n");
        sb.append("targets=''\n");
        sb.append("add_pid() {\n");
        sb.append("  p=\"$1\"\n");
        sb.append("  case \"$p\" in ''|*[!0-9]*) return;; esac\n");
        sb.append("  case \" $targets \" in *\" $p \"*) return;; esac\n");
        sb.append("  exe=$(readlink \"/proc/$p/exe\" 2>/dev/null)\n");
        sb.append("  case \"$exe\" in *\"$ND\") targets=\"$targets $p\";; esac\n");
        sb.append("}\n");
        sb.append("if [ -f \"$P\" ]; then add_pid \"$(cat \"$P\" 2>/dev/null)\"; fi\n");
        sb.append("if [ -z \"$targets\" ]; then\n");
        sb.append("  for x in $(ls -l /proc/[0-9]*/exe 2>/dev/null | grep -F \"$ND\" | sed -n 's#.* /proc/\\([0-9][0-9]*\\)/exe .*#\\1#p'); do add_pid \"$x\"; done\n");
        sb.append("fi\n");
        sb.append("if [ -n \"$targets\" ]; then\n");
        sb.append("  for p in $targets; do kill -TERM \"$p\" 2>/dev/null; done\n");
        sb.append("  i=0\n");
        sb.append("  while [ $i -lt 15 ]; do\n");
        sb.append("    alive=0\n");
        sb.append("    for p in $targets; do kill -0 \"$p\" 2>/dev/null && alive=1; done\n");
        sb.append("    [ $alive -eq 0 ] && break\n");
        sb.append("    sleep 0.1\n");
        sb.append("    i=$((i+1))\n");
        sb.append("  done\n");
        sb.append("  for p in $targets; do kill -0 \"$p\" 2>/dev/null && kill -KILL \"$p\" 2>/dev/null; done\n");
        sb.append("fi\n");
        sb.append("echo \"stopped${targets:+ pids:$targets}\"\n");
        FileOutputStream os = new FileOutputStream(f);
        os.write(sb.toString().getBytes(StandardCharsets.UTF_8));
        os.close();
        return f;
    }

    private void doStop() {
        busy = true;
        try {
            File script = writeStopScript();
            log("停止服务端...");
            SuResult r = su("nsenter -t 1 -m -- sh " + q(script.getAbsolutePath()));
            if (r.code != 0) r = su("sh " + q(script.getAbsolutePath()));
            log("停止命令: exit=" + r.code + (r.out.isEmpty() ? "" : " " + r.out));
            boolean down = false;
            for (int i = 0; i < 30; i++) {
                if (!probeServer()) { down = true; break; }
                Thread.sleep(100);
            }
            if (down) {
                pidFile().delete();
                knownRunning = false;
                knownPid = -1;
                log("服务器已停止");
            } else {
                knownRunning = true;
                int pid = runningPid();
                knownPid = pid > 0 ? pid : 0;
                log("停止失败：服务端端口仍在响应");
            }
        } catch (Throwable e) {
            log("停止异常: " + e);
        } finally {
            busy = false;
            uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
        }
    }

    // ------------------------------------------------------------------
    // import zip
    // ------------------------------------------------------------------
    private void pickZip() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try {
            startActivityForResult(i, REQ_IMPORT);
        } catch (Throwable e) {
            log("打开文件选择器失败: " + e);
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_IMPORT || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        final Uri uri = data.getData();
        runInBackground(new Runnable() { @Override public void run() { importZip(uri); } });
    }

    private File findExportRoot(File dir, int depth) {
        if (dir == null || !dir.isDirectory() || depth > 5) return null;
        File idx = new File(dir, "tables_index.json");
        File tables = new File(dir, "Tables");
        if (idx.isFile() && tables.isDirectory()) {
            String[] kids = tables.list();
            if (kids != null) {
                for (String k : kids) if (k.endsWith(".json")) return dir;
            }
        }
        File[] sub = dir.listFiles();
        if (sub != null) {
            for (File s : sub) {
                if (!s.isDirectory()) continue;
                File r = findExportRoot(s, depth + 1);
                if (r != null) return r;
            }
        }
        return null;
    }

    private void importZip(Uri uri) {
        busy = true;
        uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
        File tmp = new File(filesDir, "import_tmp");
        try {
            log("开始导入 zip...");
            silentDelete(tmp);
            tmp.mkdirs();
            InputStream raw = getContentResolver().openInputStream(uri);
            ZipInputStream zis = new ZipInputStream(new BufferedInputStream(raw));
            ZipEntry en;
            long total = 0;
            while ((en = zis.getNextEntry()) != null) {
                String name = en.getName().replace('\\', '/');
                if (name.contains("..") || name.startsWith("/")) { zis.closeEntry(); continue; }
                File out = new File(tmp, name);
                if (en.isDirectory()) {
                    out.mkdirs();
                } else {
                    File p = out.getParentFile();
                    if (p != null) p.mkdirs();
                    OutputStream os = new FileOutputStream(out);
                    byte[] buf = new byte[81920];
                    int n;
                    while ((n = zis.read(buf)) > 0) { os.write(buf, 0, n); total += n; }
                    os.close();
                }
                zis.closeEntry();
            }
            zis.close();
            log("解压完成 " + (total / (1024 * 1024)) + " MB，查找导出根目录...");
            File root = findExportRoot(tmp, 0);
            if (root == null) {
                log("导入失败：zip 内未找到 tables_index.json + Tables/ 结构");
                return;
            }
            log("找到导出根: " + root.getName());
            // stop server before swapping data
            if (knownRunning || probeServer()) { doStop(); }
            File old = new File(filesDir, "data/export_old");
            silentDelete(old);
            File cur = exportDir();
            if (cur.exists() && !cur.renameTo(old)) {
                log("警告：旧数据移动失败，继续覆盖");
            }
            if (!root.renameTo(cur)) {
                copyTree(root, cur);
            }
            silentDelete(old);
            silentDelete(tmp);
            refreshDataVersion();
            log("导入完成，数据版本: " + dataVersion);
        } catch (Throwable e) {
            log("导入异常: " + e);
        } finally {
            busy = false;
            uiPost(new Runnable() { @Override public void run() { refreshUi(); } });
        }
    }
}
