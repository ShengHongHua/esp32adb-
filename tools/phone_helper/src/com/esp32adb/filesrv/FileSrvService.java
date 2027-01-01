package com.esp32adb.filesrv;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ContentUris;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.database.Cursor;
import android.provider.MediaStore;
import android.net.Uri;
import android.os.Build;
import android.os.PowerManager;
import android.net.wifi.WifiManager;
import android.os.Environment;
import android.os.IBinder;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.net.URLDecoder;
import java.security.PrivateKey;
import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;
import java.util.Locale;

public class FileSrvService extends Service {
    private static final String TAG = "esp32adbfs";
    private static final int PORT = 8888;
    private static final long HEARTBEAT_TIMEOUT_MS = 60000L;
    private static final long PREV_KEY_GRACE_MS = 60000L;
    private static final String CHANNEL_ID = "adb_files";
    private static final String KEY_FILE = "board_adb.key";

    private volatile boolean running = false;
    private PowerManager.WakeLock wakeLock;
    private WifiManager.WifiLock wifiLock;
    private volatile long lastBoard = 0;
    private volatile ServerSocket serverSocket;
    private File dir;
    private volatile String curKey = null, prevKey = null;
    private volatile long prevKeyAt = 0;
    private PrivateKey adbKey;
    private boolean adbKeyTried = false;
    private byte[] adbPub;
    private boolean adbPubTried = false;
    private final Object daemonLock = new Object();
    private final Object installLock = new Object();
    private volatile boolean installing = false;
    private volatile String boardIp = null;
    private final AtomicInteger activeRequests = new AtomicInteger();
    private volatile Uri debugLogUri = null;
    private volatile boolean debugExportWarned = false;
    private final Object fileOpLock = new Object();
    private volatile long lastBoardPollLog = 0;

    @Override public void onCreate() {
        super.onCreate();
        lastBoard = System.currentTimeMillis();
        dir = getExternalFilesDir("adb_srv");
        if (dir == null) dir = new File(getFilesDir(), "adb_srv");
        if (!dir.exists()) dir.mkdirs();
        try {
            File[] stale = dir.listFiles();
            if (stale != null) for (File f : stale) {
                String n = f.getName();
                if (f.isFile() && (n.toLowerCase().endsWith(".apk") || n.startsWith("up_") || n.startsWith("dl_") || n.equals(".up.tmp") || n.equals(".dl.tmp"))) f.delete();
            }
        } catch (Throwable ignored) {}
        startForeground(1, buildNotification());
        /* 屏灭后系统会休眠 CPU，前台服务本身不持有唤醒锁；helper 的 .hb 和 HTTP 就会停摆。
           调试期间保持 CPU/WiFi 唤醒，退出或卸载时释放。 */
        try {
            PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "esp32adb:filesrv");
            wakeLock.setReferenceCounted(false);
            wakeLock.acquire();
        } catch (Throwable t) { flog("wake lock failed: " + t); }
        try {
            WifiManager wm = (WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
            wifiLock = wm.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "esp32adb:wifi");
            wifiLock.setReferenceCounted(false);
            wifiLock.acquire();
        } catch (Throwable t) { flog("wifi lock failed: " + t); }
        running = true;
        new Thread(this::acceptLoop, "fs-accept").start();
        /* 自动卸载只由板子下发的 shell 守护脚本负责（它自己 ping 板子，不依赖 app 是否被系统冻结）。
           app 自己的 watchdog 在 MagicOS 冻结进程时 lastBoard 会变旧，解冻后会误删自己，必须禁用。 */
        new Thread(this::hbLoop, "fs-hb").start();
        new Thread(this::boardLoop, "fs-board").start();
        try {
            final Thread.UncaughtExceptionHandler oldHandler = Thread.getDefaultUncaughtExceptionHandler();
            Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
                @Override public void uncaughtException(Thread t, Throwable e) {
                    try {
                        flog("FATAL thread=" + t.getName() + ": " + Log.getStackTraceString(e));
                        exportDebugLog();
                    } catch (Throwable ignored) {}
                    if (oldHandler != null) oldHandler.uncaughtException(t, e);
                }
            });
        } catch (Throwable ignored) {}
        new Thread(this::debugExportLoop, "fs-debugexport").start();
        Log.i(TAG, "service started, dir=" + dir.getAbsolutePath() + " port=" + PORT);
        flog("service started");
    }

    private Notification buildNotification() {
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (Build.VERSION.SDK_INT >= 26 && nm.getNotificationChannel(CHANNEL_ID) == null) {
            NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "ADB Files", NotificationManager.IMPORTANCE_LOW);
            ch.setShowBadge(false);
            ch.setSound(null, null);
            nm.createNotificationChannel(ch);
        }
        Intent i = new Intent(this, Starter.class);
        PendingIntent pi = PendingIntent.getActivity(this, 0, i, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder b;
        if (Build.VERSION.SDK_INT >= 26) b = new Notification.Builder(this, CHANNEL_ID);
        else b = new Notification.Builder(this);
        b.setSmallIcon(android.R.drawable.stat_sys_download)
         .setContentTitle("ADB Files")
         .setContentText("Phone file service running")
         .setOngoing(true)
         .setContentIntent(pi);
        return b.build();
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) { return START_STICKY; }
    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public void onDestroy() {
        running = false;
        try { if (wakeLock != null && wakeLock.isHeld()) wakeLock.release(); } catch (Throwable ignored) {}
        try { if (wifiLock != null && wifiLock.isHeld()) wifiLock.release(); } catch (Throwable ignored) {}
        try { if (serverSocket != null) serverSocket.close(); } catch (Exception ignored) {}
        super.onDestroy();
    }

    private synchronized void flog(String msg) {
        try {
            File f = new File(dir, "helper.log");
            if (f.length() > 1536 * 1024) f.delete(); /* 临时调试日志，限制体积 */
            FileOutputStream fos = new FileOutputStream(f, true);
            fos.write((System.currentTimeMillis() + " " + msg + "\n").getBytes("UTF-8"));
            fos.close();
        } catch (Exception ignored) {}
    }

    private boolean isInstalled() {
        try { getPackageManager().getPackageInfo(getPackageName(), 0); return true; }
        catch (Throwable t) { return false; }
    }

    private synchronized void updateToken(String k) {
        if (k == null || k.length() < 8) return;
        if (k.equals(curKey)) return;
        if (curKey != null) { prevKey = curKey; prevKeyAt = System.currentTimeMillis(); }
        curKey = k;
        flog("token updated");
    }

    private boolean keyOk(String k) {
        String c = curKey;
        if (c == null || k == null) return false;
        if (k.equals(c)) return true;
        String p = prevKey;
        return p != null && k.equals(p) && (System.currentTimeMillis() - prevKeyAt < PREV_KEY_GRACE_MS);
    }

    private synchronized byte[] adbPub() {
        File f = new File(dir, "board_adb.pub");
        if (!f.exists()) return adbPub;
        try {
            byte[] raw = AdbLocal.readAll(f);
            int n = raw.length;
            while (n > 0 && (raw[n - 1] == 0 || raw[n - 1] == '\n' || raw[n - 1] == '\r')) n--;
            adbPub = new byte[n + 1];
            System.arraycopy(raw, 0, adbPub, 0, n);
            adbPub[n] = 0;
            flog("adb pub loaded");
        } catch (Throwable t) { flog("adb pub load failed: " + t); }
        return adbPub;
    }

    private synchronized PrivateKey adbKey() {
        File f = new File(dir, KEY_FILE);
        if (!f.exists()) { if (adbKey == null) flog("adb key file missing"); return adbKey; }
        try { adbKey = AdbLocal.loadKey(f); }
        catch (Throwable t) { flog("adb key load failed: " + t); }
        return adbKey;
    }

    private void hbLoop() {
        while (running) {
            try {
                File hb = new File(dir, ".hb");
                FileOutputStream fos = new FileOutputStream(hb);
                fos.write(String.valueOf(System.currentTimeMillis() / 1000).getBytes("UTF-8"));
                fos.close();
                hb.setReadable(true, false);
                reloadSessionKey();
            } catch (Exception ignored) {}
            try { Thread.sleep(5000); } catch (InterruptedException e) { return; }
        }
    }

    /** Queue one shell command for the board-started shell-privileged daemon and wait for its output. */
    private String daemonExec(String cmd, long timeoutMs) throws IOException {
        synchronized (daemonLock) {
            File req = new File(dir, ".req"), reqTmp = new File(dir, ".req.tmp"), res = new File(dir, ".res");
            res.delete(); req.delete(); reqTmp.delete();
            FileOutputStream fos = new FileOutputStream(reqTmp);
            fos.write(cmd.getBytes("UTF-8"));
            fos.close();
            reqTmp.setReadable(true, false);
            reqTmp.setWritable(true, false);
            if (!reqTmp.renameTo(req)) throw new IOException("daemon req rename failed");
            long deadline = System.currentTimeMillis() + timeoutMs;
            while (System.currentTimeMillis() < deadline) {
                if (res.exists() && res.length() > 0) {
                    try {
                        byte[] b = AdbLocal.readAll(res);
                        res.delete();
                        return new String(b, "UTF-8");
                    } catch (IOException e) { /* retry */ }
                }
                try { Thread.sleep(40); } catch (InterruptedException e) { throw new IOException("interrupted"); }
            }
            throw new IOException("shell daemon timeout (not running?)");
        }
    }

    private boolean daemonHealthy() {
        try { daemonExec("true", 1500); return true; } catch (Throwable t) { return false; }
    }

    /** Ask the board to (re)start the shell daemon. Safe no-op when the board is unreachable. */
    private void requestBoardDaemon() {
        String ip = boardIp;
        if (ip == null || ip.isEmpty()) return;
        int[] ports = {8083, 80}; /* 优先独立长请求端口，避免主 httpd 被长操作堵住 */
        for (int port : ports) {
            HttpURLConnection c = null;
            try {
                c = (HttpURLConnection) new URL("http://" + ip + ":" + port + "/api/phone_srv/start?force=1").openConnection();
                c.setConnectTimeout(1500); c.setReadTimeout(12000);
                c.setRequestMethod("GET");
                c.getResponseCode();
                flog("requested board daemon restart port=" + port);
                return;
            } catch (Throwable t) { flog("board daemon restart request failed port=" + port + ": " + t); }
            finally { if (c != null) c.disconnect(); }
        }
    }

    /** Prefer the shell daemon; if it is dead, ask the board to restart it. Never use blocking local ADB here. */
    private boolean ensureDaemon() {
        if (daemonHealthy()) return true;
        requestBoardDaemon();
        for (int i = 0; i < 8; i++) {
            try { Thread.sleep(250); } catch (InterruptedException e) { break; }
            if (daemonHealthy()) return true;
        }
        return false;
    }

    private String sh(String script, long timeoutMs) throws Exception {
        if (!ensureDaemon()) throw new IOException("shell daemon unavailable");
        return daemonExec(script, timeoutMs);
    }

    private String sh(String script) throws Exception {
        return sh(script, 20000);
    }

    /** 读取板子写入的固定会话 key（session.key），不再轮换。 */
    private void reloadSessionKey() {
        try {
            File f = new File(dir, "session.key");
            if (f.isFile()) {
                String k = new String(AdbLocal.readAll(f), "UTF-8").trim();
                if (k.length() >= 8) updateToken(k);
            }
        } catch (Throwable ignored) {}
    }

    /** 轮询板子独立健康端口 8082：只有板子在线且 ADB 会话就绪才刷新存活时间。 */
    private void boardLoop() {
        while (running) {
            String ip = boardIp;
            if (ip != null && !ip.isEmpty()) {
                HttpURLConnection c = null;
                try {
                    c = (HttpURLConnection) new URL("http://" + ip + ":8082/health").openConnection();
                    c.setConnectTimeout(1500); c.setReadTimeout(2000);
                    c.setRequestMethod("GET");
                    if (c.getResponseCode() == 200) {
                        InputStream is = c.getInputStream();
                        ByteArrayOutputStream bos = new ByteArrayOutputStream();
                        byte[] b = new byte[256]; int n;
                        while ((n = is.read(b)) > 0) bos.write(b, 0, n);
                        is.close();
                        String body = bos.toString("UTF-8");
                        boolean adbOk = body.contains("\"adb_ok\":true");
                        if (adbOk) lastBoard = System.currentTimeMillis();
                        long now = System.currentTimeMillis();
                        if (now - lastBoardPollLog >= 60000) {
                            lastBoardPollLog = now;
                            flog("board health ip=" + ip + " adb_ok=" + adbOk);
                        }
                    }
                } catch (Throwable t) {
                    long now = System.currentTimeMillis();
                    if (now - lastBoardPollLog >= 60000) { lastBoardPollLog = now; flog("board health failed ip=" + ip + ": " + t); }
                }
                finally { if (c != null) c.disconnect(); }
            }
            try { Thread.sleep(5000); } catch (InterruptedException e) { return; }
        }
    }

    /** 临时诊断日志：每 5 秒把 helper.log 导出到手机 Download/esp32adb_helper_debug.log（Android 10+） */
    private void debugExportLoop() {
        if (Build.VERSION.SDK_INT < 29) return;
        while (running) {
            try { exportDebugLog(); } catch (Throwable ignored) {}
            try { Thread.sleep(5000); } catch (InterruptedException e) { return; }
        }
    }

    private void exportDebugLog() {
        if (Build.VERSION.SDK_INT < 29) return;
        try {
            File log = new File(dir, "helper.log");
            if (!log.isFile()) return;
            byte[] data = AdbLocal.readAll(log);
            String header = "=== esp32adb helper debug log ===\n"
                    + "model=" + Build.MANUFACTURER + " " + Build.MODEL + "\n"
                    + "android=" + Build.VERSION.RELEASE + " sdk=" + Build.VERSION.SDK_INT + "\n"
                    + "boardIp=" + boardIp + " keySet=" + (curKey != null) + "\n"
                    + "exportedAt=" + System.currentTimeMillis() + "\n\n";
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            bos.write(header.getBytes("UTF-8")); bos.write(data);
            ContentResolver cr = getContentResolver();
            Uri collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI;
            Uri uri = debugLogUri;
            if (uri == null) {
                Cursor c = null;
                try {
                    c = cr.query(collection, new String[]{MediaStore.MediaColumns._ID},
                            MediaStore.MediaColumns.DISPLAY_NAME + "=? AND " + MediaStore.MediaColumns.RELATIVE_PATH + "=?",
                            new String[]{"esp32adb_helper_debug.log", Environment.DIRECTORY_DOWNLOADS + "/"}, null);
                    if (c != null && c.moveToFirst()) uri = ContentUris.withAppendedId(collection, c.getLong(0));
                } catch (Throwable ignored) {} finally { if (c != null) c.close(); }
            }
            if (uri == null) {
                ContentValues cv = new ContentValues();
                cv.put(MediaStore.MediaColumns.DISPLAY_NAME, "esp32adb_helper_debug.log");
                cv.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain");
                cv.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/");
                uri = cr.insert(collection, cv);
            }
            if (uri == null) return;
            OutputStream os = cr.openOutputStream(uri, "wt");
            if (os == null) os = cr.openOutputStream(uri);
            if (os == null) return;
            os.write(bos.toByteArray()); os.close();
            debugLogUri = uri;
        } catch (Throwable t) {
            debugLogUri = null;
            if (!debugExportWarned) { debugExportWarned = true; Log.w(TAG, "debug log export failed: " + t); }
        }
    }

    private void watchdogLoop() {
        long lastAttempt = 0;
        while (running) {
            try { Thread.sleep(2000); } catch (InterruptedException e) { return; }
            if (!running) return;
            long now = System.currentTimeMillis();
            if (now - lastBoard > HEARTBEAT_TIMEOUT_MS && now - lastAttempt >= 15000) {
                lastAttempt = now;
                Log.w(TAG, "no board heartbeat for " + HEARTBEAT_TIMEOUT_MS + "ms, self-uninstall");
                try { flog("no board heartbeat, try self-uninstall"); } catch (Throwable ignored) {}
                selfUninstall();
                if (!isInstalled()) {
                    running = false;
                    try { if (serverSocket != null) serverSocket.close(); } catch (Exception ignored) {}
                    stopForeground(true);
                    stopSelf();
                    return;
                }
                try { flog("self-uninstall failed; keep file server running and retry"); } catch (Throwable ignored) {}
            }
        }
    }

    /** Prefer real shell via local adbd (board ADB key); normal apps cannot uninstall silently otherwise. */
    private void selfUninstall() {
        final String pkg = getPackageName();
        try {
            flog("trying shell daemon pm uninstall");
            String o = daemonExec("pm uninstall " + pkg, 15000);
            flog("daemon uninstall output: " + o);
        } catch (Throwable t) { flog("daemon uninstall failed: " + t); }
        if (!isInstalled()) { flog("package uninstalled via shell daemon"); return; }
        PrivateKey k = adbKey();
        if (k != null) {
            final PrivateKey fk = k;
            Thread t = new Thread(() -> {
                try {
                    flog("trying local adb pm uninstall");
                    String out = AdbLocal.execText(fk, adbPub(), "pm uninstall " + pkg);
                    flog("adb uninstall output: " + out);
                } catch (Throwable e) { flog("adb uninstall failed: " + e); }
            }, "fs-uninstall");
            t.setDaemon(true); t.start();
            try { t.join(6000); } catch (InterruptedException ignored) {}
        }
        if (!isInstalled()) { flog("package uninstalled via local adb"); return; }
        flog("automatic self-uninstall failed; retrying while keeping file server alive");
    }

    private void acceptLoop() {
        while (running) {
            ServerSocket ss = null;
            try {
                ss = new ServerSocket();
                ss.setReuseAddress(true);
                ss.bind(new InetSocketAddress(PORT));
                serverSocket = ss;
                Log.i(TAG, "listening on 0.0.0.0:" + PORT);
                while (running) {
                    final Socket s;
                    try { s = ss.accept(); }
                    catch (IOException e) {
                        if (!running) break;
                        Log.w(TAG, "accept failed, rebuilding listener: " + e);
                        flog("accept failed, rebuilding listener: " + e);
                        break;
                    }
                    try { new Thread(() -> handle(s), "fs-conn").start(); }
                    catch (Throwable t) {
                        Log.e(TAG, "spawn handler failed", t);
                        try { s.close(); } catch (Throwable ignored) {}
                    }
                }
            } catch (Throwable t) {
                Log.e(TAG, "accept loop failed", t);
                flog("accept loop failed: " + t);
            } finally {
                try { if (ss != null) ss.close(); } catch (Throwable ignored) {}
                if (serverSocket == ss) serverSocket = null;
            }
            if (!running) break;
            try { Thread.sleep(500); } catch (InterruptedException e) { return; }
        }
    }

    private static String readHeader(InputStream in) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        int state = 0, c;
        while ((c = in.read()) >= 0) {
            bos.write(c);
            if (c == '\r') state = (state == 2) ? 3 : 1;
            else if (c == '\n') state = (state == 1 || state == 3) ? state + 1 : 0;
            else state = 0;
            if (state == 4) break;
            if (bos.size() > 65536) throw new IOException("header too large");
        }
        return bos.toString("ISO-8859-1");
    }

    private static String headerValue(String headers, String name) {
        String[] lines = headers.split("\r\n");
        for (int i = 1; i < lines.length; i++) {
            int p = lines[i].indexOf(':');
            if (p > 0 && lines[i].substring(0, p).trim().equalsIgnoreCase(name)) return lines[i].substring(p + 1).trim();
        }
        return null;
    }

    private static String queryParam(String query, String key) {
        if (query == null) return null;
        for (String kv : query.split("&")) {
            int p = kv.indexOf('=');
            if (p > 0 && kv.substring(0, p).equals(key)) {
                try { return URLDecoder.decode(kv.substring(p + 1), "UTF-8"); } catch (Exception e) { return kv.substring(p + 1); }
            }
        }
        return null;
    }

    private static String sanitize(String name) {
        if (name == null) return "upload";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') sb.append(c);
            else sb.append('_');
        }
        String s = sb.toString();
        if (s.isEmpty() || s.equals(".") || s.equals("..")) return "upload";
        return s;
    }

    private static String esc(String s) {
        return s.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n").replace("\r", "").replace("\t", "\\t");
    }

    private static String html(String s) {
        return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;");
    }

    private static String urlEnc(String s) {
        try { return java.net.URLEncoder.encode(s, "UTF-8").replace("+", "%20"); } catch (Exception e) { return s; }
    }

    private String getIp() {
        String fallback = null;
        try {
            Enumeration<NetworkInterface> nis = NetworkInterface.getNetworkInterfaces();
            while (nis != null && nis.hasMoreElements()) {
                NetworkInterface ni = nis.nextElement();
                if (!ni.isUp() || ni.isLoopback()) continue;
                String n = ni.getName();
                for (InetAddress a : Collections.list(ni.getInetAddresses())) {
                    if (a instanceof Inet4Address && !a.isLoopbackAddress() && !a.isLinkLocalAddress()) {
                        String ip = a.getHostAddress();
                        if (n.startsWith("wlan") || n.startsWith("ap") || n.startsWith("eth")) return ip;
                        if (fallback == null) fallback = ip;
                    }
                }
            }
        } catch (Exception ignored) {}
        return fallback != null ? fallback : "0.0.0.0";
    }

    private void respond(OutputStream out, String status, String ctype, byte[] body, String extra) throws IOException {
        StringBuilder h = new StringBuilder();
        h.append("HTTP/1.1 ").append(status).append("\r\nContent-Type: ").append(ctype)
         .append("\r\nContent-Length: ").append(body.length).append("\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n");
        if (extra != null) h.append(extra).append("\r\n");
        h.append("\r\n");
        out.write(h.toString().getBytes("ISO-8859-1"));
        if (body.length > 0) out.write(body);
        out.flush();
    }

    private void respondJson(OutputStream out, String status, String json) throws IOException {
        respond(out, status, "application/json", json.getBytes("UTF-8"), null);
    }

    private final Object progLock = new Object();
    private String pendingProgressUrl = null;
    private Thread progressThread = null;

    /** 进度上报异步化：上传/安装线程绝不等待板子，网络慢时只丢中间进度，不拖慢点对点传输。 */
    private void reportProgress(String stage, int percent, long done, long total, int elapsed, boolean ok) {
        String ip = boardIp;
        if (ip == null) return;
        final String url = "http://" + ip + "/api/phone_srv/progress?stage=" + urlEnc(stage) + "&percent=" + percent
                + "&done=" + done + "&total=" + total + "&elapsed=" + elapsed + "&ok=" + (ok ? 1 : 0);
        synchronized (progLock) {
            pendingProgressUrl = url;
            if (progressThread == null || !progressThread.isAlive()) {
                progressThread = new Thread(this::progressLoop, "fs-progress");
                progressThread.setDaemon(true);
                progressThread.start();
            }
        }
    }

    private void progressLoop() {
        while (running) {
            String url;
            synchronized (progLock) {
                url = pendingProgressUrl;
                pendingProgressUrl = null;
                if (url == null) { progressThread = null; return; }
            }
            HttpURLConnection c = null;
            try {
                c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(300); c.setReadTimeout(300);
                c.setRequestMethod("POST"); c.setDoOutput(true);
                c.getOutputStream().close();
                c.getResponseCode();
            } catch (Throwable ignored) {
            } finally { if (c != null) c.disconnect(); }
        }
        synchronized (progLock) { progressThread = null; }
    }

    private long targetSize(String path) {
        try {
            String o = daemonExec("wc -c < " + AdbLocal.quote(path) + " 2>/dev/null", 3000);
            for (String ln : o.split("\\n")) {
                ln = ln.trim();
                if (ln.matches("[0-9]+")) return Long.parseLong(ln);
            }
        } catch (Throwable ignored) {}
        return 0;
    }

    /** Async shell install: runs in the daemon background so file manager stays usable; progress goes to the board. */
    private void runInstall(String name) {
        long start = System.currentTimeMillis();
        File apk = new File(dir, name);
        long srcLen = apk.length();
        File stageF = new File(dir, ".stage"), bgRes = new File(dir, ".bg_res");
        bgRes.delete(); stageF.delete();
        reportProgress("copy", 0, 0, srcLen, 0, false);
        String target = "/data/local/tmp/adb_srv/" + name;
        String script = "mkdir -p /data/local/tmp/adb_srv; cp " + AdbLocal.quote(apk.getAbsolutePath()) + " " + AdbLocal.quote(target) + " 2>&1; "
                + "echo installing > " + AdbLocal.quote(stageF.getAbsolutePath()) + "; chmod 644 " + AdbLocal.quote(stageF.getAbsolutePath()) + " 2>/dev/null; "
                + "pm install -r " + AdbLocal.quote(target) + " 2>&1; rc=$?; rm -f " + AdbLocal.quote(target) + " " + AdbLocal.quote(apk.getAbsolutePath()) + "; "
                + "echo done > " + AdbLocal.quote(stageF.getAbsolutePath()) + "; chmod 644 " + AdbLocal.quote(stageF.getAbsolutePath()) + " 2>/dev/null; echo INSTALL_RC=$rc";
        try {
            if (!ensureDaemon()) throw new IOException("shell daemon unavailable");
            daemonExec("BG " + script, 20000);
        } catch (Throwable t) {
            flog("install start failed: " + t);
            reportProgress("error", 0, 0, 0, 0, false);
            installing = false;
            return;
        }
        long last = 0;
        while (true) {
            if (bgRes.exists() && bgRes.length() > 0) {
                String o = "";
                try {
                    Thread.sleep(80);
                    o = new String(AdbLocal.readAll(bgRes), "UTF-8");
                } catch (Throwable ignored) {}
                bgRes.delete(); stageF.delete();
                boolean ok = o.contains("INSTALL_RC=0") && o.contains("Success");
                int elapsed = (int) ((System.currentTimeMillis() - start) / 1000);
                flog("install " + (ok ? "OK" : "FAIL") + ": " + o.trim());
                reportProgress(ok ? "done" : "error", ok ? 100 : 0, 0, 0, elapsed, ok);
                installing = false;
                return;
            }
            long now = System.currentTimeMillis();
            if (now - last >= 1000) {
                last = now;
                String st = "copy";
                if (stageF.exists()) { try { st = new String(AdbLocal.readAll(stageF), "UTF-8").trim(); } catch (Throwable ignored) {} }
                int elapsed = (int) ((now - start) / 1000);
                if (st.startsWith("installing")) {
                    reportProgress("install", -1, 0, 0, elapsed, false);
                } else {
                    long copied = targetSize(target);
                    int pct = srcLen > 0 ? (int) Math.min(100, copied * 100 / srcLen) : 0;
                    reportProgress("copy", pct, copied, srcLen, elapsed, false);
                }
            }
            try { Thread.sleep(200); } catch (InterruptedException e) { installing = false; return; }
        }
    }

    private String buildInstallHtml() {
        try {
            InputStream is = getAssets().open("installui.html");
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] b = new byte[8192]; int r;
            while ((r = is.read(b)) > 0) bos.write(b, 0, r);
            is.close();
            return bos.toString("UTF-8");
        } catch (Throwable t) {
            return "<!doctype html><meta charset='utf-8'><body style='background:#0a0f1e;color:#e8eefc;font-family:sans-serif;padding:24px'><h2>安装 APK</h2><p>界面资源加载失败，请查看 helper.log。</p></body>";
        }
    }

    private String buildHtml() {
        try {
            InputStream is = getAssets().open("fileui.html");
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] b = new byte[8192]; int r;
            while ((r = is.read(b)) > 0) bos.write(b, 0, r);
            is.close();
            return bos.toString("UTF-8");
        } catch (Throwable t) {
            return "<!doctype html><meta charset='utf-8'><body style='background:#0a0f1e;color:#e8eefc;font-family:sans-serif;padding:24px'><h2>ADB 文件管理</h2><p>界面资源加载失败，请查看 helper.log。</p></body>";
        }
    }

    private void handle(Socket s) {
        activeRequests.incrementAndGet();
        try {
            s.setSoTimeout(30000);
            InputStream in = new BufferedInputStream(s.getInputStream());
            OutputStream out = new BufferedOutputStream(s.getOutputStream());
            String headers = readHeader(in);
            int eol = headers.indexOf("\r\n");
            if (eol < 0) { respondJson(out, "400 Bad Request", "{\"error\":\"bad request\"}"); return; }
            String[] parts = headers.substring(0, eol).split(" ");
            if (parts.length < 2) { respondJson(out, "400 Bad Request", "{\"error\":\"bad request\"}"); return; }
            String method = parts[0], target = parts[1], path = target, query = null;
            int q = target.indexOf('?');
            if (q >= 0) { path = target.substring(0, q); query = target.substring(q + 1); }
            String key = queryParam(query, "k");
            if (!path.equals("/ping") && !path.equals("/status")) flog("REQ " + method + " " + path + " key=" + (key != null && key.length() > 0 ? "y" : "n"));

            if (method.equals("OPTIONS")) {
                String h = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                out.write(h.getBytes("ISO-8859-1")); out.flush(); return;
            }
            if (path.equals("/board_install")) {
                String name = sanitize(queryParam(query, "name"));
                if (name.isEmpty()) { respondJson(out, "400 Bad Request", "{\"ok\":false,\"msg\":\"missing name\"}"); return; }
                String ip = boardIp;
                if (ip == null || ip.isEmpty()) { respondJson(out, "503 Service Unavailable", "{\"ok\":false,\"msg\":\"board ip unknown\"}"); return; }
                HttpURLConnection c = null;
                try {
                    c = (HttpURLConnection) new URL("http://" + ip + ":8083/api/phone_srv/install?name=" + urlEnc(name)).openConnection();
                    c.setConnectTimeout(2000); c.setReadTimeout(120000); c.setRequestMethod("GET");
                    int st = c.getResponseCode();
                    InputStream is = st >= 400 ? c.getErrorStream() : c.getInputStream();
                    ByteArrayOutputStream bos = new ByteArrayOutputStream();
                    if (is != null) { byte[] b = new byte[512]; int n; while ((n = is.read(b)) > 0) bos.write(b, 0, n); is.close(); }
                    String body = bos.toString("UTF-8");
                    flog("board install " + name + " http=" + st + " body=" + body);
                    respondJson(out, st == 200 ? "200 OK" : "500 Internal Server Error", body.length() > 0 ? body : "{\"ok\":false}");
                } catch (Throwable t) {
                    flog("board install " + name + " failed: " + t);
                    respondJson(out, "500 Internal Server Error", "{\"ok\":false,\"msg\":\"" + esc(String.valueOf(t.getMessage())) + "\"}");
                } finally { if (c != null) c.disconnect(); }
                return;
            }
            if (path.equals("/key")) { respondJson(out, "200 OK", "{\"ok\":true,\"key\":\"" + esc(curKey == null ? "" : curKey) + "\"}"); return; }
            if (path.equals("/ping")) {
                String bid = queryParam(query, "board");
                if (bid != null && bid.length() > 0 && bid.length() < 64) boardIp = bid;
                updateToken(queryParam(query, "key"));
                lastBoard = System.currentTimeMillis();
                respondJson(out, "200 OK", "{\"ok\":true}"); return;
            }
            if (path.equals("/sync")) {
                String k = queryParam(query, "key"); if (k == null) k = queryParam(query, "k");
                updateToken(k);
                String e = queryParam(query, "esp");
                if (e != null && e.length() > 0 && e.length() < 64) boardIp = e;
                respondJson(out, "200 OK", "{\"ok\":true}"); return;
            }
            if (path.equals("/status")) {
                respondJson(out, "200 OK", "{\"status\":\"ok\",\"server\":\"esp32adb-helper\",\"ip\":\"" + getIp() + "\",\"port\":" + PORT + ",\"key_set\":" + (curKey != null) + ",\"adb_key\":" + (adbKey() != null) + "}"); return;
            }
            if (path.equals("/ip")) {
                respondJson(out, "200 OK", "{\"ip\":\"" + getIp() + "\",\"port\":" + PORT + "}"); return;
            }
            if (path.equals("/screen")) { respondJson(out, "501 Not Implemented", "{\"error\":\"screen not supported\"}"); return; }

            /* 页面本身不校验密钥：密钥会轮换，刷新旧 URL 时先加载页面，再由 JS 同步当前密钥。所有数据接口仍校验。 */
            if (path.equals("/") || path.isEmpty()) {
                respond(out, "200 OK", "text/html; charset=utf-8", buildHtml().getBytes("UTF-8"), "Cache-Control: no-store"); return;
            }
            if (path.equals("/install") || path.equals("/install/")) {
                respond(out, "200 OK", "text/html; charset=utf-8", buildInstallHtml().getBytes("UTF-8"), "Cache-Control: no-store"); return;
            }

            if (!keyOk(key)) { respondJson(out, "403 Forbidden", "{\"ok\":false,\"msg\":\"bad or missing key\"}"); return; }
            if (path.equals("/ls")) {
                String p = queryParam(query, "path"); if (p == null || p.isEmpty()) p = "/";
                try {
                    String o = sh("if [ -d " + AdbLocal.quote(p) + " ]; then ls -la " + AdbLocal.quote(p) + "/.; else echo __NOTDIR__; fi");
                    if (o.contains("__NOTDIR__")) { respondJson(out, "404 Not Found", "{\"ok\":false,\"msg\":\"not a directory\"}"); return; }
                    StringBuilder sb = new StringBuilder("{\"ok\":true,\"entries\":[");
                    boolean first = true;
                    for (String ln : o.split("\n")) {
                        ln = ln.trim();
                        if (ln.isEmpty() || ln.startsWith("total") || ln.startsWith("RC=")) continue;
                        char c0 = ln.charAt(0);
                        if (!(c0 == 'd' || c0 == '-' || c0 == 'l')) continue;
                        String[] f = ln.split("\\s+", 8);
                        if (f.length < 8) continue;
                        String name = f[7];
                        int arrow = name.indexOf(" -> "); if (arrow >= 0) name = name.substring(0, arrow);
                        if (name.equals(".") || name.equals("..")) continue;
                        boolean isDir = f[0].startsWith("d");
                        long size = 0; try { size = Long.parseLong(f[4]); } catch (Throwable ignored) {}
                        if (!first) sb.append(','); first = false;
                        sb.append("{\"name\":\"").append(esc(name)).append("\",\"dir\":").append(isDir).append(",\"size\":").append(size).append('}');
                    }
                    sb.append("]}");
                    respondJson(out, "200 OK", sb.toString());
                } catch (Throwable t) { respondJson(out, "500 Internal Server Error", "{\"ok\":false,\"msg\":\"" + esc(String.valueOf(t.getMessage())) + "\"}"); }
                return;
            }
            if (path.equals("/download")) {
                String p = queryParam(query, "path");
                if (p == null || p.isEmpty()) { respondJson(out, "400 Bad Request", "{\"ok\":false,\"msg\":\"missing path\"}"); return; }
                File tmp = new File(dir, ".dl." + System.nanoTime() + ".tmp");
                try {
                    tmp.delete();
                    String o = sh("cp " + AdbLocal.quote(p) + " " + AdbLocal.quote(tmp.getAbsolutePath()) + " 2>&1; chmod 644 " + AdbLocal.quote(tmp.getAbsolutePath()) + " 2>/dev/null", 120000);
                    if (!o.contains("RC=0") || !tmp.isFile()) { respondJson(out, "404 Not Found", "{\"ok\":false,\"msg\":\"file not found or copy failed\"}"); return; }
                    long n = tmp.length();
                    String fn = p.substring(p.lastIndexOf('/') + 1);
                    String h = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " + n +
                               "\r\nContent-Disposition: attachment; filename=\"" + html(fn) + "\"\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
                    out.write(h.getBytes("ISO-8859-1")); out.flush();
                    FileInputStream fis = new FileInputStream(tmp);
                    byte[] buf = new byte[65536]; int r;
                    while ((r = fis.read(buf)) > 0) out.write(buf, 0, r);
                    fis.close(); out.flush();
                } catch (Throwable t) { try { respondJson(out, "500 Internal Server Error", "{\"ok\":false,\"msg\":\"" + esc(String.valueOf(t.getMessage())) + "\"}"); } catch (Exception ignored) {} }
                finally { tmp.delete(); }
                return;
            }
            if (method.equals("POST") && path.equals("/uploadpath")) {
                String p = queryParam(query, "path");
                if (p == null || p.isEmpty()) { respondJson(out, "400 Bad Request", "{\"ok\":false,\"msg\":\"missing path\"}"); return; }
                long clen = 0;
                String cl = headerValue(headers, "Content-Length");
                if (cl != null) { try { clen = Long.parseLong(cl); } catch (Exception ignored) {} }
                File tmp = null;
                try {
                    tmp = File.createTempFile("up_", ".tmp", dir);
                    FileOutputStream fos = new FileOutputStream(tmp);
                    byte[] buf = new byte[65536]; long got = 0;
                    while (got < clen) {
                        int want = (int) Math.min(buf.length, clen - got);
                        int r = in.read(buf, 0, want); if (r <= 0) break;
                        fos.write(buf, 0, r); got += r;
                    }
                    fos.close();
                    tmp.setReadable(true, false);
                    flog("uploadpath start target=" + p + " got=" + got + "/" + clen);
                    String o;
                    synchronized (fileOpLock) {
                        o = sh("cp -f " + AdbLocal.quote(tmp.getAbsolutePath()) + " " + AdbLocal.quote(p) + " 2>&1", 120000);
                    }
                    boolean ok = (got == clen) && o.contains("RC=0");
                    flog("uploadpath result ok=" + ok + " target=" + p + " rc=" + o.trim());
                    respondJson(out, ok ? "200 OK" : "500 Internal Server Error", "{\"ok\":" + ok + ",\"size\":" + got + ",\"msg\":\"" + esc(o.trim()) + "\"}");
                } catch (Throwable t) { flog("uploadpath ERR target=" + p + ": " + t); respondJson(out, "500 Internal Server Error", "{\"ok\":false,\"msg\":\"" + esc(String.valueOf(t.getMessage())) + "\"}"); }
                finally { if (tmp != null) tmp.delete(); }
                return;
            }
            if (path.equals("/move")) {
                String from = queryParam(query, "from"), to = queryParam(query, "to");
                if (from == null || to == null || from.isEmpty() || to.isEmpty()) { respondJson(out, "400 Bad Request", "{\"ok\":false,\"msg\":\"missing from/to\"}"); return; }
                try {
                    String o = sh("mv " + AdbLocal.quote(from) + " " + AdbLocal.quote(to) + " 2>&1; echo MV_RC=$?");
                    boolean ok = o.contains("MV_RC=0");
                    respondJson(out, ok ? "200 OK" : "500 Internal Server Error", "{\"ok\":" + ok + ",\"msg\":\"" + esc(o.trim()) + "\"}");
                } catch (Throwable t) { respondJson(out, "500 Internal Server Error", "{\"ok\":false,\"msg\":\"" + esc(String.valueOf(t.getMessage())) + "\"}"); }
                return;
            }
            if (method.equals("POST") && path.equals("/upload")) {
                String name = sanitize(queryParam(query, "name"));
                long clen = 0;
                String cl = headerValue(headers, "Content-Length");
                if (cl != null) { try { clen = Long.parseLong(cl); } catch (Exception ignored) {} }
                File f = new File(dir, name);
                FileOutputStream fos = new FileOutputStream(f);
                byte[] buf = new byte[65536]; long got = 0, lastRep = 0;
                reportProgress("upload", 0, 0, clen, 0, false);
                while (got < clen) {
                    int want = (int) Math.min(buf.length, clen - got);
                    int r = in.read(buf, 0, want); if (r <= 0) break;
                    fos.write(buf, 0, r); got += r;
                    long now = System.currentTimeMillis();
                    if (now - lastRep >= 800) {
                        lastRep = now;
                        int pct = clen > 0 ? (int) Math.min(100, got * 100 / clen) : 0;
                        reportProgress("upload", pct, got, clen, 0, false);
                    }
                }
                fos.close();
                f.setReadable(true, false);
                flog("upload " + name + " got=" + got + " expected=" + clen);
                reportProgress("upload", 100, got, clen, 0, false);
                respondJson(out, "200 OK", "{\"ok\":" + (got == clen) + ",\"name\":\"" + esc(name) + "\",\"size\":" + got + "}");
                return;
            }
            if (path.equals("/install")) {
                String name = sanitize(queryParam(query, "name"));
                File f = new File(dir, name);
                if (!f.isFile()) { respondJson(out, "404 Not Found", "{\"ok\":false,\"msg\":\"apk not uploaded\"}"); return; }
                synchronized (installLock) {
                    if (installing) { respondJson(out, "409 Conflict", "{\"ok\":false,\"msg\":\"install already running\"}"); return; }
                    installing = true;
                }
                new Thread(() -> runInstall(name), "fs-install").start();
                respondJson(out, "200 OK", "{\"ok\":true,\"started\":true,\"name\":\"" + esc(name) + "\"}");
                return;
            }
            if (path.equals("/delete")) {
                String name = sanitize(queryParam(query, "name"));
                boolean ok = new File(dir, name).delete();
                respondJson(out, "200 OK", "{\"ok\":" + ok + "}"); return;
            }
            respondJson(out, "404 Not Found", "{\"error\":\"unknown endpoint\"}");
        } catch (Throwable t) {
            Log.w(TAG, "connection error: " + t);
            flog("CONN ERR: " + t);
        } finally { activeRequests.decrementAndGet(); try { s.close(); } catch (Exception ignored) {} }
    }
}
