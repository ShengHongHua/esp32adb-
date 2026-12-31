package com.esp32adb.filesrv;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.net.Uri;
import android.os.Build;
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
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URLDecoder;
import java.net.URLEncoder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;

public class FileSrvService extends Service {
    private static final String TAG = "esp32adbfs";
    private static final int PORT = 8888;
    private static final long HEARTBEAT_TIMEOUT_MS = 30000L;
    private static final String CHANNEL_ID = "adb_files";

    private volatile boolean running = false;
    private volatile long lastBoard = 0;
    private ServerSocket serverSocket;
    private Thread acceptThread;
    private File dir;

    @Override public void onCreate() {
        super.onCreate();
        lastBoard = System.currentTimeMillis();
        dir = getExternalFilesDir("adb_srv");
        if (dir == null) dir = new File(getFilesDir(), "adb_srv");
        if (!dir.exists()) dir.mkdirs();
        startForeground(1, buildNotification());
        running = true;
        acceptThread = new Thread(this::acceptLoop, "fs-accept");
        acceptThread.start();
        Thread wd = new Thread(this::watchdogLoop, "fs-watchdog");
        wd.start();
        Log.i(TAG, "service started, dir=" + dir.getAbsolutePath() + " port=" + PORT);
        flog("service started");
    }

    private synchronized void flog(String msg) {
        try {
            File f = new File(dir, "helper.log");
            FileOutputStream fos = new FileOutputStream(f, true);
            fos.write((System.currentTimeMillis() + " " + msg + "\n").getBytes("UTF-8"));
            fos.close();
        } catch (Exception ignored) {}
    }

    private boolean isInstalled() {
        try { getPackageManager().getPackageInfo(getPackageName(), 0); return true; }
        catch (Throwable t) { return false; }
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

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        return START_NOT_STICKY;
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public void onDestroy() {
        running = false;
        try { if (serverSocket != null) serverSocket.close(); } catch (Exception ignored) {}
        super.onDestroy();
    }

    private void watchdogLoop() {
        while (running) {
            try { Thread.sleep(2000); } catch (InterruptedException e) { return; }
            if (!running) return;
            if (System.currentTimeMillis() - lastBoard > HEARTBEAT_TIMEOUT_MS) {
                Log.w(TAG, "no board heartbeat for " + HEARTBEAT_TIMEOUT_MS + "ms, stopping and requesting self-uninstall");
                running = false;
                try { if (serverSocket != null) serverSocket.close(); } catch (Exception ignored) {}
                flog("heartbeat timeout, requesting self-uninstall");
                selfUninstall();
                try { Thread.sleep(3000); } catch (InterruptedException ignored) {}
                if (isInstalled()) {
                    flog("still installed after 3s, fallback to system uninstall dialog");
                    fallbackDelete();
                    try { Thread.sleep(2000); } catch (InterruptedException ignored) {}
                } else {
                    flog("package uninstalled silently");
                }
                stopForeground(true);
                stopSelf();
                return;
            }
        }
    }

    /** Self-uninstall via PackageInstaller (allowed because the app is its own installer of record). */
    private void selfUninstall() {
        final String pkg = getPackageName();
        try {
            PackageInstaller installer = getPackageManager().getPackageInstaller();
            Intent intent = new Intent(this, UninstallReceiver.class);
            PendingIntent pi = PendingIntent.getBroadcast(this, 1, intent,
                    PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
            installer.uninstall(pkg, pi.getIntentSender());
            flog("PackageInstaller.uninstall requested");
        } catch (Throwable t) {
            flog("PackageInstaller.uninstall failed: " + t);
        }
    }

    private void fallbackDelete() {
        try {
            Intent del = new Intent(Intent.ACTION_DELETE, Uri.parse("package:" + getPackageName()));
            del.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(del);
            flog("ACTION_DELETE requested");
        } catch (Throwable t2) {
            flog("ACTION_DELETE failed: " + t2);
        }
    }

    private void acceptLoop() {
        try {
            serverSocket = new ServerSocket();
            serverSocket.setReuseAddress(true);
            serverSocket.bind(new InetSocketAddress(PORT));
            Log.i(TAG, "listening on 0.0.0.0:" + PORT);
            while (running) {
                final Socket s;
                try { s = serverSocket.accept(); } catch (IOException e) { if (!running) break; continue; }
                new Thread(() -> handle(s), "fs-conn").start();
            }
        } catch (Throwable t) {
            Log.e(TAG, "accept loop failed", t);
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
            if (p > 0 && lines[i].substring(0, p).trim().equalsIgnoreCase(name)) {
                return lines[i].substring(p + 1).trim();
            }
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
        return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;");
    }

    private static String urlEnc(String s) {
        try { return URLEncoder.encode(s, "UTF-8").replace("+", "%20"); } catch (Exception e) { return s; }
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
        h.append("HTTP/1.1 ").append(status).append("\r\n");
        h.append("Content-Type: ").append(ctype).append("\r\n");
        h.append("Content-Length: ").append(body.length).append("\r\n");
        h.append("Access-Control-Allow-Origin: *\r\n");
        h.append("Connection: close\r\n");
        if (extra != null) h.append(extra).append("\r\n");
        h.append("\r\n");
        out.write(h.toString().getBytes("ISO-8859-1"));
        if (body.length > 0) out.write(body);
        out.flush();
    }

    private void respondJson(OutputStream out, String status, String json) throws IOException {
        respond(out, status, "application/json", json.getBytes("UTF-8"), null);
    }

    private List<File> listFiles() {
        List<File> res = new ArrayList<>();
        File[] fs = dir.listFiles();
        if (fs != null) for (File f : fs) if (f.isFile() && !f.getName().startsWith(".")) res.add(f);
        res.sort((a, b) -> a.getName().compareToIgnoreCase(b.getName()));
        return res;
    }

    private String buildHtml() {
        StringBuilder sb = new StringBuilder();
        sb.append("<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>")
          .append("<title>Phone Files</title><style>body{font-family:sans-serif;padding:14px}a{word-break:break-all}li{margin:6px 0}</style></head><body>")
          .append("<h2>手机文件</h2><ul>");
        for (File f : listFiles()) {
            String n = esc(f.getName());
            sb.append("<li><a href='/file/").append(urlEnc(f.getName())).append("'>").append(n).append("</a> <small>").append(f.length()).append(" B</small></li>");
        }
        sb.append("</ul><h3>上传文件</h3><input type='file' id='up'><button onclick=\"var f=document.getElementById('up').files[0];if(!f)return;fetch('/upload?name='+encodeURIComponent(f.name),{method:'POST',headers:{'Content-Type':'text/plain'},body:f}).then(r=>r.text()).then(t=>{alert(t);location.reload();});\">上传</button>")
          .append("</body></html>");
        return sb.toString();
    }

    private void handle(Socket s) {
        try {
            s.setSoTimeout(30000);
            InputStream in = new BufferedInputStream(s.getInputStream());
            OutputStream out = new BufferedOutputStream(s.getOutputStream());
            String headers = readHeader(in);
            int eol = headers.indexOf("\r\n");
            if (eol < 0) { respondJson(out, "400 Bad Request", "{\"error\":\"bad request\"}"); return; }
            String reqLine = headers.substring(0, eol);
            String[] parts = reqLine.split(" ");
            if (parts.length < 2) { respondJson(out, "400 Bad Request", "{\"error\":\"bad request\"}"); return; }
            String method = parts[0], target = parts[1];
            String path = target, query = null;
            int q = target.indexOf('?');
            if (q >= 0) { path = target.substring(0, q); query = target.substring(q + 1); }

            if (method.equals("OPTIONS")) {
                StringBuilder h = new StringBuilder();
                h.append("HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                out.write(h.toString().getBytes("ISO-8859-1")); out.flush(); return;
            }
            if (path.equals("/ping")) {
                lastBoard = System.currentTimeMillis();
                respondJson(out, "200 OK", "{\"ok\":true}"); return;
            }
            if (path.equals("/status")) {
                lastBoard = System.currentTimeMillis();
                respondJson(out, "200 OK", "{\"status\":\"ok\",\"server\":\"esp32adb-helper\",\"ip\":\"" + getIp() + "\",\"port\":" + PORT + ",\"dir\":\"" + esc(dir.getAbsolutePath()) + "\"}"); return;
            }
            if (path.equals("/ip")) {
                respondJson(out, "200 OK", "{\"ip\":\"" + getIp() + "\",\"port\":" + PORT + ",\"dir\":\"" + esc(dir.getAbsolutePath()) + "\"}"); return;
            }
            if (path.equals("/list")) {
                StringBuilder sb = new StringBuilder("[");
                List<File> fs = listFiles();
                for (int i = 0; i < fs.size(); i++) {
                    if (i > 0) sb.append(',');
                    sb.append("{\"name\":\"").append(esc(fs.get(i).getName())).append("\",\"size\":").append(fs.get(i).length()).append("}");
                }
                sb.append("]");
                respondJson(out, "200 OK", sb.toString()); return;
            }
            if (path.equals("/") || path.isEmpty()) {
                respond(out, "200 OK", "text/html; charset=utf-8", buildHtml().getBytes("UTF-8"), "Cache-Control: no-store"); return;
            }
            if (path.equals("/screen")) {
                respondJson(out, "501 Not Implemented", "{\"error\":\"screen not supported, use ESP32 /api/screenshot\"}"); return;
            }
            if (path.startsWith("/file/")) {
                String name = path.substring(6);
                try { name = URLDecoder.decode(name, "UTF-8"); } catch (Exception ignored) {}
                name = sanitize(name);
                File f = new File(dir, name);
                if (!f.exists() || !f.isFile()) { respondJson(out, "404 Not Found", "{\"error\":\"not found\"}"); return; }
                long len = f.length();
                String h = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " + len +
                           "\r\nContent-Disposition: attachment; filename=\"" + name + "\"\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
                out.write(h.getBytes("ISO-8859-1"));
                FileInputStream fis = new FileInputStream(f);
                byte[] buf = new byte[65536]; int r;
                while ((r = fis.read(buf)) > 0) out.write(buf, 0, r);
                fis.close(); out.flush(); return;
            }
            if (method.equals("POST") && path.equals("/upload")) {
                String name = sanitize(queryParam(query, "name"));
                long clen = 0;
                String cl = headerValue(headers, "Content-Length");
                if (cl != null) { try { clen = Long.parseLong(cl); } catch (Exception ignored) {} }
                File f = new File(dir, name);
                FileOutputStream fos = new FileOutputStream(f);
                byte[] buf = new byte[65536];
                long got = 0;
                while (got < clen) {
                    int want = (int) Math.min(buf.length, clen - got);
                    int r = in.read(buf, 0, want);
                    if (r <= 0) break;
                    fos.write(buf, 0, r); got += r;
                }
                fos.close();
                Log.i(TAG, "upload " + name + " got=" + got + " expected=" + clen);
                respondJson(out, "200 OK", "{\"ok\":" + (got == clen) + ",\"name\":\"" + esc(name) + "\",\"size\":" + got + "}");
                return;
            }
            if (path.equals("/delete")) {
                String name = sanitize(queryParam(query, "name"));
                File f = new File(dir, name);
                boolean ok = f.delete();
                respondJson(out, "200 OK", "{\"ok\":" + ok + "}"); return;
            }
            respondJson(out, "404 Not Found", "{\"error\":\"unknown endpoint\"}");
        } catch (Throwable t) {
            Log.w(TAG, "connection error: " + t);
        } finally {
            try { s.close(); } catch (Exception ignored) {}
        }
    }
}
