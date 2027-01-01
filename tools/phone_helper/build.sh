#!/bin/bash
# 重新编译极简手机端文件服务器 APK。
# 依赖另一个工作区里保存的 JDK17 + Android SDK（Build-Tools 34.0.0 / platform 35）。
set -e
# 选择 Android SDK：
#   - 如果设置了 ANDROID_SDK_ROOT / ANDROID_HOME，直接用
#   - 否则使用 ANDROID_BUILD_BASE/android-sdk（兼容本仓库开发机布局）
# 选择 JDK：
#   - 如果设置了 JAVA_HOME，直接用（需要 JDK 17）
#   - 否则使用 ANDROID_BUILD_BASE/jdk17 或 Base/jdk17
BASE="${ANDROID_BUILD_BASE:-/mnt/whaledisk/抢红包/.build}"
if [ -n "${ANDROID_SDK_ROOT:-}" ]; then SDK="$ANDROID_SDK_ROOT"; elif [ -n "${ANDROID_HOME:-}" ]; then SDK="$ANDROID_HOME"; else SDK="$BASE/android-sdk"; fi
if [ -n "${JAVA_HOME:-}" ]; then JDK="$JAVA_HOME"; elif [ -x "$BASE/jdk17/bin/javac" ]; then JDK="$BASE/jdk17"; else JDK="${JAVA_HOME:-$BASE/jdk17}"; fi
BT="$SDK/build-tools/34.0.0"; AJ="$SDK/platforms/android-35/android.jar"
command -v "$JDK/bin/javac" >/dev/null 2>&1 || { echo "javac not found: $JDK/bin/javac"; exit 1; }
[ -f "$AJ" ] || { echo "android.jar not found: $AJ"; exit 1; }
[ -x "$BT/aapt2" ] || { echo "aapt2 not found: $BT/aapt2"; exit 1; }
cd "$(dirname "$0")"
rm -rf build/classes build/dex build/*.apk
mkdir -p build/classes build/dex
"$JDK/bin/javac" -source 8 -target 8 -Xlint:-options -encoding UTF-8 -classpath "$AJ" -d build/classes $(find src -name '*.java')
"$BT/aapt2" link -o build/unsigned.apk --manifest AndroidManifest.xml -I "$AJ" -A assets --min-sdk-version 26 --target-sdk-version 31
"$BT/d8" --lib "$AJ" --min-api 26 --output build/dex build/classes/com/esp32adb/filesrv/*.class
(cd build/dex && zip -q -u ../unsigned.apk classes.dex)
"$BT/zipalign" -f 4 build/unsigned.apk build/aligned.apk
"$BT/apksigner" sign --ks helper.keystore --ks-pass pass:android --key-pass pass:android --out build/helper.apk build/aligned.apk
echo "built: $(pwd)/build/helper.apk"
