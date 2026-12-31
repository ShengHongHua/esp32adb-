package com.esp32adb.filesrv;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.security.KeyFactory;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.zip.CRC32;
import javax.crypto.Cipher;

/** Minimal ADB client that talks to adbd on 127.0.0.1:5555 and runs shell/exec services. */
public class AdbLocal {
    static final int A_CNXN = 0x4e584e43, A_AUTH = 0x48545541, A_OPEN = 0x4e45504f,
            A_OKAY = 0x59414b4f, A_CLSE = 0x45534c43, A_WRTE = 0x45545257;
    static final int A_VERSION = 0x01000001;
    static final int MAXDATA = 1024 * 1024;
    private static final byte[] SHA1_PREFIX = hex("3021300906052b0e03021a05000414");
    private static final byte[] EMPTY = new byte[0];

    private final Socket sock;
    private final DataInputStream in;
    private final DataOutputStream out;
    private final PrivateKey key;
    private int nextId = 1;
    private int localId, remoteId;

    static final class Msg { int cmd, a0, a1; byte[] data; }

    private AdbLocal(Socket s, PrivateKey k) throws IOException {
        sock = s; key = k;
        in = new DataInputStream(s.getInputStream());
        out = new DataOutputStream(s.getOutputStream());
    }

    static PrivateKey loadKey(File f) throws Exception {
        byte[] der = readAll(f);
        if (!isPkcs8(der)) der = wrapPkcs1(der);
        return KeyFactory.getInstance("RSA").generatePrivate(new PKCS8EncodedKeySpec(der));
    }

    private static boolean isPkcs8(byte[] d) {
        byte[] oid = hex("2a864886f70d010101");
        for (int i = 0; i + oid.length <= Math.min(d.length, 40); i++) {
            boolean m = true;
            for (int j = 0; j < oid.length; j++) if (d[i + j] != oid[j]) { m = false; break; }
            if (m) return true;
        }
        return false;
    }

    private static byte[] wrapPkcs1(byte[] der) throws IOException {
        byte[] alg = hex("300d06092a864886f70d0101010500");
        byte[] ver = hex("020100");
        ByteArrayOutputStream oct = new ByteArrayOutputStream();
        oct.write(0x04); writeDerLen(oct, der.length); oct.write(der);
        ByteArrayOutputStream content = new ByteArrayOutputStream();
        content.write(ver); content.write(alg); content.write(oct.toByteArray());
        ByteArrayOutputStream outer = new ByteArrayOutputStream();
        outer.write(0x30); writeDerLen(outer, content.size()); outer.write(content.toByteArray());
        return outer.toByteArray();
    }

    private static void writeDerLen(OutputStream o, int n) throws IOException {
        if (n < 128) o.write(n);
        else if (n < 256) { o.write(0x81); o.write(n); }
        else { o.write(0x82); o.write((n >> 8) & 0xff); o.write(n & 0xff); }
    }

    static byte[] readAll(File f) throws IOException {
        FileInputStream fis = new FileInputStream(f);
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        byte[] b = new byte[8192]; int r;
        while ((r = fis.read(b)) > 0) bos.write(b, 0, r);
        fis.close();
        return bos.toByteArray();
    }

    static byte[] hex(String s) {
        byte[] r = new byte[s.length() / 2];
        for (int i = 0; i < r.length; i++) r[i] = (byte) Integer.parseInt(s.substring(i * 2, i * 2 + 2), 16);
        return r;
    }

    static AdbLocal connect(PrivateKey key) throws Exception { return connect(key, null); }

    static AdbLocal connect(PrivateKey key, byte[] pub) throws Exception {
        Socket s = new Socket();
        s.connect(new InetSocketAddress("127.0.0.1", 5555), 3000);
        s.setSoTimeout(8000);
        AdbLocal a = new AdbLocal(s, key);
        a.send(A_CNXN, A_VERSION, MAXDATA, "host::\0".getBytes("US-ASCII"));
        int sigTries = 0;
        boolean pubSent = false;
        while (true) {
            Msg m = a.read();
            if (m.cmd == A_AUTH && m.a0 == 1) {
                if (sigTries < 2) {
                    byte[] sig = sign(key, m.data, sigTries == 1);
                    a.send(A_AUTH, 2, 0, sig);
                    sigTries++;
                    continue;
                }
                if (!pubSent && pub != null && pub.length > 0) {
                    a.send(A_AUTH, 3, 0, pub);
                    pubSent = true;
                    s.setSoTimeout(60000); /* 等待手机上点“允许 USB 调试” */
                    continue;
                }
                a.close();
                throw new IOException("adb auth rejected (key not authorized?)");
            }
            if (m.cmd == A_CNXN) return a;
            a.close();
            throw new IOException("adb handshake cmd=0x" + Integer.toHexString(m.cmd));
        }
    }

    static byte[] sign(PrivateKey key, byte[] token, boolean legacy) throws Exception {
        byte[] digest = legacy ? MessageDigest.getInstance("SHA-1").digest(token) : token;
        byte[] data = new byte[SHA1_PREFIX.length + digest.length];
        System.arraycopy(SHA1_PREFIX, 0, data, 0, SHA1_PREFIX.length);
        System.arraycopy(digest, 0, data, SHA1_PREFIX.length, digest.length);
        Cipher c = Cipher.getInstance("RSA/ECB/PKCS1Padding");
        c.init(Cipher.ENCRYPT_MODE, key);
        return c.doFinal(data);
    }

    private void send(int cmd, int a0, int a1, byte[] data) throws IOException {
        CRC32 crc = new CRC32();
        if (data != null && data.length > 0) crc.update(data);
        int len = data == null ? 0 : data.length;
        ByteBuffer h = ByteBuffer.allocate(24 + len).order(ByteOrder.LITTLE_ENDIAN);
        h.putInt(cmd); h.putInt(a0); h.putInt(a1); h.putInt(len); h.putInt((int) crc.getValue()); h.putInt(cmd ^ 0xffffffff);
        if (len > 0) h.put(data);
        out.write(h.array());
        out.flush();
    }

    private Msg read() throws IOException {
        byte[] h = new byte[24];
        in.readFully(h);
        ByteBuffer b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN);
        Msg m = new Msg();
        m.cmd = b.getInt(); m.a0 = b.getInt(); m.a1 = b.getInt();
        int len = b.getInt(); b.getInt(); int magic = b.getInt();
        if (magic != (m.cmd ^ 0xffffffff)) throw new IOException("bad adb magic");
        if (len < 0 || len > 4 * 1024 * 1024) throw new IOException("bad adb length " + len);
        m.data = new byte[len];
        if (len > 0) in.readFully(m.data);
        return m;
    }

    private void openStream(String service) throws IOException {
        localId = nextId++;
        send(A_OPEN, localId, 0, (service + "\0").getBytes("UTF-8"));
        while (true) {
            Msg m = read();
            if (m.cmd == A_OKAY && m.a1 == localId) { remoteId = m.a0; return; }
            if (m.cmd == A_CLSE && m.a1 == localId) throw new IOException("adb stream closed");
            if (m.cmd == A_WRTE) send(A_OKAY, m.a1, m.a0, EMPTY);
        }
    }

    /** Read stream output until CLSE; ACKs WRTE messages. */
    private void readStream(OutputStream out) throws IOException {
        while (true) {
            Msg m = read();
            if (m.cmd == A_WRTE && m.a1 == localId) {
                send(A_OKAY, localId, m.a0, EMPTY);
                if (out != null) out.write(m.data);
            } else if (m.cmd == A_WRTE) {
                send(A_OKAY, m.a1, m.a0, EMPTY);
            } else if (m.cmd == A_CLSE && m.a1 == localId) {
                try { send(A_CLSE, localId, m.a0, EMPTY); } catch (IOException ignored) {}
                return;
            } else if (m.cmd == A_CLSE) {
                // ignore other stream close
            }
        }
    }

    /** Send data chunks on the current stream, waiting for OKAY after each. */
    private void writeStream(byte[] data, int off, int len) throws IOException {
        while (len > 0) {
            int chunk = Math.min(len, 32768);
            byte[] part = new byte[chunk];
            System.arraycopy(data, off, part, 0, chunk);
            send(A_WRTE, localId, remoteId, part);
            while (true) {
                Msg m = read();
                if (m.cmd == A_OKAY && m.a1 == localId) break;
                if (m.cmd == A_WRTE && m.a1 == localId) send(A_OKAY, localId, m.a0, EMPTY);
                else if (m.cmd == A_CLSE && m.a1 == localId) throw new IOException("adb stream closed during write");
            }
            off += chunk; len -= chunk;
        }
    }

    void close() {
        try { sock.close(); } catch (IOException ignored) {}
    }

    public static String execText(PrivateKey key, String command) throws Exception {
        return execText(key, null, command);
    }

    public static String execText(PrivateKey key, byte[] pub, String command) throws Exception {
        AdbLocal a = connect(key, pub);
        try {
            a.openStream("exec:" + command);
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            a.readStream(bos);
            return bos.toString("UTF-8");
        } finally { a.close(); }
    }

    public static void execToStream(PrivateKey key, String command, OutputStream out) throws Exception {
        AdbLocal a = connect(key, null);
        try { a.openStream("exec:" + command); a.readStream(out); } finally { a.close(); }
    }

    public static void execToStream(PrivateKey key, byte[] pub, String command, OutputStream out) throws Exception {
        AdbLocal a = connect(key, pub);
        try {
            a.openStream("exec:" + command);
            a.readStream(out);
        } finally { a.close(); }
    }

    public static void writeFile(PrivateKey key, String remotePath, byte[] data) throws Exception {
        AdbLocal a = connect(key, null);
        try {
            a.openStream("exec:cat > " + quote(remotePath));
            a.writeStream(data, 0, data.length);
            a.send(A_CLSE, a.localId, a.remoteId, EMPTY);
            a.readStream(null);
        } finally { a.close(); }
    }

    public static void writeFileStream(PrivateKey key, String remotePath, java.io.InputStream data, long length) throws Exception {
        writeFileStream(key, null, remotePath, data, length);
    }

    public static void writeFileStream(PrivateKey key, byte[] pub, String remotePath, java.io.InputStream data, long length) throws Exception {
        AdbLocal a = connect(key, pub);
        try {
            a.openStream("exec:cat > " + quote(remotePath));
            byte[] buf = new byte[32768];
            long left = length;
            while (left > 0) {
                int want = (int) Math.min(buf.length, left);
                int r = data.read(buf, 0, want);
                if (r <= 0) break;
                a.writeStream(buf, 0, r);
                left -= r;
            }
            a.send(A_CLSE, a.localId, a.remoteId, EMPTY);
            a.readStream(null);
        } finally { a.close(); }
    }

    static String quote(String s) {
        return "'" + s.replace("'", "'\\''") + "'";
    }
}
