#!/system/bin/sh
# Shell-privileged helper daemon, started once by the ESP32 via adb shell (setsid).
# The APK talks to it through .req/.res files in its own Android/data dir; no extra ADB auth needed.
D="/storage/emulated/0/Android/data/com.esp32adb.filesrv/files/adb_srv"
while [ -d "$D" ]; do
  if [ -f "$D/.hb" ]; then
    HB=$(cat "$D/.hb" 2>/dev/null)
    NOW=$(date +%s)
    case "$HB" in ''|*[!0-9]*) HB=$NOW ;; esac
    if [ $((NOW - HB)) -gt 120 ]; then exit 0; fi
  fi
  if [ -f "$D/.req" ]; then
    CMD=$(cat "$D/.req" 2>/dev/null)
    rm -f "$D/.req"
    if [ -n "$CMD" ]; then
      case "$CMD" in
        BG\ *)
          BGCMD=${CMD#BG }
          rm -f "$D/.bg_res"
          ( sh -c "$BGCMD" > "$D/.bg_res.tmp" 2>&1; echo "RC=$?" >> "$D/.bg_res.tmp"; chmod 644 "$D/.bg_res.tmp" 2>/dev/null; mv "$D/.bg_res.tmp" "$D/.bg_res"; chmod 644 "$D/.bg_res" 2>/dev/null ) &
          echo "BG_STARTED" > "$D/.res.tmp"
          ;;
        *)
          sh -c "$CMD" > "$D/.res.tmp" 2>&1
          echo "RC=$?" >> "$D/.res.tmp"
          ;;
      esac
      chmod 644 "$D/.res.tmp" 2>/dev/null
      mv "$D/.res.tmp" "$D/.res"
      chmod 644 "$D/.res" 2>/dev/null
    fi
  fi
  sleep 0.2
done
