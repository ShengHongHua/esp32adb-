#!/system/bin/sh
# Shell-privileged helper daemon, started once by the ESP32 via adb shell (setsid).
# Three jobs, all without relying on optional Android netcat:
#   1) run the APK's queued shell commands through .req/.res (file manager, etc.)
#   2) keep the helper APK server alive: the app writes .hb every 5s; if that
#      heartbeat goes stale (vendor ROM froze the app after screen-off), shell
#      `am start-foreground-service` wakes it again without starting an
#      activity (an activity launch steals focus and closes the IME)
#   3) act as the session heartbeat: ping the board; if it has been unreachable
#      for 60s (phone WiFi lost / board off / ADB gone), uninstall the helper APK
#      as shell uid. Normal apps cannot silently uninstall themselves.
D="/storage/emulated/0/Android/data/com.esp32adb.filesrv/files/adb_srv"
PKG="com.esp32adb.filesrv"
BOARD="$1"
[ -n "$BOARD" ] || exit 0
LOGF="/data/local/tmp/adb_srv/daemon.log"
log() { echo "$(date +%s) $*" >> "$LOGF" 2>/dev/null; }
mkdir -p /data/local/tmp/adb_srv 2>/dev/null
if [ -f "$LOGF" ]; then
  SZ=$(wc -c < "$LOGF" 2>/dev/null)
  case "$SZ" in ''|*[!0-9]*) SZ=0 ;; esac
  [ "$SZ" -gt 65536 ] && : > "$LOGF"
fi
log "daemon start board=$BOARD"

NOW=$(date +%s)
LAST_BOARD=$NOW
LAST_CHECK=0
LAST_UNINSTALL=0
LAST_PKG=$NOW
LAST_SELF=0
LAST_REVIVE=0

while [ -d "$D" ]; do
  NOW=$(date +%s)

  # 1) commands queued by the APK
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

  # 2) helper HTTP server alive? .hb is rewritten by the app every 5s.
  # HONOR/MagicOS freezes the app after a few seconds even with a foreground service
  # and a wake lock, so revive aggressively (stale >4s, at most once per 2s).
  if [ $((NOW - LAST_SELF)) -ge 2 ]; then
    LAST_SELF=$NOW
    HB=$(stat -c %Y "$D/.hb" 2>/dev/null)
    case "$HB" in ''|*[!0-9]*) HB=0 ;; esac
    if [ "$HB" -eq 0 ] || [ $((NOW - HB)) -ge 4 ]; then
      if [ $((NOW - LAST_REVIVE)) -ge 2 ]; then
        LAST_REVIVE=$NOW
        log "helper heartbeat stale; revive"
        am start-foreground-service -n com.esp32adb.filesrv/.FileSrvService >/dev/null 2>&1
      fi
    fi
  fi

  # 3) board heartbeat: one ICMP probe to the board every 3s.
  if [ $((NOW - LAST_CHECK)) -ge 3 ]; then
    LAST_CHECK=$NOW
    if timeout 3 ping -c 1 "$BOARD" >/dev/null 2>&1; then
      LAST_BOARD=$NOW
    elif [ $((NOW - LAST_BOARD)) -ge 60 ] && [ $((NOW - LAST_UNINSTALL)) -ge 10 ]; then
      LAST_UNINSTALL=$NOW
      log "board unreachable $((NOW - LAST_BOARD))s; uninstall $PKG"
      pm uninstall "$PKG" >/dev/null 2>&1
      log "uninstall rc=$?"
    fi
  fi

  # 4) normal exit: board uninstalled the helper behind our back
  if [ $((NOW - LAST_PKG)) -ge 15 ]; then
    LAST_PKG=$NOW
    P=$(pm path "$PKG" 2>/dev/null)
    case "$P" in
      package:*) ;;
      *) log "package gone; daemon exit" ; break ;;
    esac
  fi

  sleep 0.2
done
log "daemon exit"
