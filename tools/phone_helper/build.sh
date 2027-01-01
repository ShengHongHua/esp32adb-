#!/bin/bash
# 重新编译极简手机端文件服务器 APK。
# 依赖另一个工作区里保存的 JDK17 + Android SDK（Build-Tools 34.0.0 / platform 35）。
set -e
BASE="${ANDROID_BUILD_BASE:-/mnt/whaledisk/抢红包/.build}"
SDK="$BASE/android-sdk"; BT="$SDK/build-tools/34.0.0"; AJ="$SDK/platforms/android-35/android.jar"; JDK="$BASE/jdk17"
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
