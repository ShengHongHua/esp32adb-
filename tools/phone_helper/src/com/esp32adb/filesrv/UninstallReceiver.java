package com.esp32adb.filesrv;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

/** Receives the result of a self-uninstall request (best effort). */
public class UninstallReceiver extends BroadcastReceiver {
    @Override public void onReceive(Context c, Intent i) {
        Log.i("esp32adbfs", "uninstall result: " + (i == null ? "null" : i.getExtras()));
        try {
            java.io.File f = new java.io.File(c.getExternalFilesDir("adb_srv"), "helper.log");
            java.io.FileOutputStream fos = new java.io.FileOutputStream(f, true);
            fos.write((System.currentTimeMillis() + " uninstall result: " + (i == null ? "null" : i.getExtras()) + "\n").getBytes("UTF-8"));
            fos.close();
        } catch (Exception ignored) {}
    }
}
