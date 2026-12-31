#!/system/bin/sh
# ESP32 ADB Remote v2 - Phone-side file server (FIFO duplex)
# Pushed and executed by ESP32 via adb shell; runs as shell user, no root.
# Uses mkfifo so a single toybox nc connection can both read the request
# stream and write the response back on the same socket.

PORT=${1:-8888}
DIR="/data/local/tmp/adb_srv"
mkdir -p "$DIR"
FIFO="$DIR/.fifo"
rm -f "$FIFO"
mkfifo "$FIFO" || { echo "PHONE_SRV_ERR mkfifo"; exit 1; }

reply_json() {
  printf 'HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %d\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n%s' "$1" "${#2}" "$2"
}
reply_html() {
  printf 'HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %d\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n%s' "$1" "${#2}" "$2"
}
reply_file() {
  if [ -f "$1" ]; then
    SZ=$(wc -c < "$1" | tr -d ' ')
    printf 'HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %d\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n' "$2" "$SZ"
    cat "$1"
  else
    reply_json "404 Not Found" '{"error":"not found"}'
  fi
}

echo "PHONE_SRV_READY PORT=$PORT DIR=$DIR"
echo "PHONE_SRV_LOOP starting"

handle() {
  IFS= read -r REQ_LINE || return 1
  REQ_LINE=$(printf '%s' "$REQ_LINE" | tr -d '\r')
  METHOD=${REQ_LINE%% *}
  REST=${REQ_LINE#* }
  PATH_REQ=${REST%% *}

  CL=0
  while IFS= read -r H; do
    H=$(printf '%s' "$H" | tr -d '\r')
    [ -z "$H" ] && break
    case "$H" in Content-Length:*|content-length:*) CL=$(printf '%s' "${H#*:}" | tr -cd '0-9');; esac
  done
  [ -z "$CL" ] && CL=0
  echo "REQ $METHOD $PATH_REQ CL=$CL" >&2

  case "$METHOD" in
    OPTIONS)
      printf 'HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
      ;;
    GET)
      case "$PATH_REQ" in
        ''|/)
          LIST=""
          for f in "$DIR"/*; do
            [ -f "$f" ] || continue
            B=$(basename "$f")
            case "$B" in .*) continue;; esac
            LIST="$LIST<li><a href=\"/file/$B\">$B</a></li>"
          done
          BODY="<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'><title>Phone Files</title></head><body><h2>手机文件</h2><ul>$LIST</ul><h3>上传文件</h3><input type='file' id='up'><button onclick=\"var f=document.getElementById('up').files[0];if(!f)return;fetch('/upload?name='+encodeURIComponent(f.name),{method:'POST',headers:{'Content-Type':'text/plain'},body:f}).then(function(r){return r.text();}).then(function(t){alert(t);location.reload();});\">上传</button></body></html>"
          reply_html "200 OK" "$BODY"
          ;;
        /ip*)
          IP=$(ip route get 1.1.1.1 2>/dev/null | awk '{for(i=1;i<=NF;i++)if($i=="src")print $(i+1)}'|head -1)
          [ -z "$IP" ] && IP=$(ifconfig wlan0 2>/dev/null|grep 'inet '|awk '{print $2}'|head -1)
          reply_json "200 OK" "{\"ip\":\"$IP\",\"port\":$PORT}"
          ;;
        /status*) reply_json "200 OK" '{"status":"ok","server":"esp32-adb-phone-srv"}' ;;
        /list*)
          F=$(ls -1 "$DIR" 2>/dev/null|grep -v '^\.'|tr '\n' ','|sed 's/,$//')
          reply_json "200 OK" "{\"files\":[\"${F//,/\",\"}\"]}"
          ;;
        /screen*)
          SS="$DIR/_ss.png"
          screencap -p "$SS" 2>/dev/null
          reply_file "$SS" "image/png"
          rm -f "$SS"
          ;;
        /file/*)
          FN=${PATH_REQ#/file/}
          case "$FN" in */*|..*) reply_json "400 Bad Request" '{"error":"bad path"}' ;; *) reply_file "$DIR/$FN" "application/octet-stream" ;; esac
          ;;
        *) reply_json "400 Bad Request" '{"error":"unknown endpoint"}' ;;
      esac
      ;;
    POST)
      case "$PATH_REQ" in
        /upload*)
          FN=$(printf '%s' "$PATH_REQ"|sed 's|.*name=||;s|&.*||;s|%20|_|g')
          case "$FN" in ''|*/*|..*) FN="upload_$(date +%s)";; esac
          FP="$DIR/$FN"
          # 【二进制安全】head -c 从 stdin（即 nc socket）精确读取 CL 字节，
          # 不受 NUL 影响、不用 shell 变量、不多读不少读（toybox head 支持 -c）
          if [ "$CL" -gt 0 ] 2>/dev/null; then
            head -c "$CL" > "$FP"
          else
            : > "$FP"
          fi
          GOT=$(wc -c < "$FP" | tr -d ' ')
          echo "UPLOAD $FN expected=$CL got=$GOT" >&2
          reply_json "200 OK" "{\"status\":\"uploaded\",\"file\":\"$FN\",\"size\":$GOT}"
          ;;
        *) reply_json "400 Bad Request" '{"error":"unknown POST endpoint"}' ;;
      esac
      ;;
    *) reply_json "405 Method Not Allowed" '{"error":"method not allowed"}' ;;
  esac
}

while true; do
  handle < "$FIFO" | toybox nc -l -p "$PORT" > "$FIFO" 2>/dev/null
  echo "NC_EXIT rc=$?" >&2
done
