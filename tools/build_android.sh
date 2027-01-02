#!/bin/bash
# Builds the Android app: tools/build_android.sh OUT.apk [ABI ...] (arm64-v8a if none given). DEBUGGABLE=1: one the emulator test can look inside.
# The C++ with the NDK, then SDL's few Java files and two of ours, packed and signed. No Gradle: every step is here.
# Signed with the key in ANDROID_KEY_B64 (password ANDROID_KEY_PASS), or with one made on the spot (good for a try, but the next version can't be installed over it)
set -euo pipefail
OUT=$(realpath -m "$1"); shift; ABIS=("$@"); [ ${#ABIS[@]} -gt 0 ] || ABIS=(arm64-v8a)
ROOT=$(cd "$(dirname "$0")/.." && pwd); SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:?the Android SDK is needed}}
NDK=${ANDROID_NDK_LATEST_HOME:-${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* | sort -V | tail -1)}}
BT=$(ls -d "$SDK"/build-tools/*.*.* | grep -v rc | sort -V | tail -1); JAR=$(ls -d "$SDK"/platforms/android-3[5-9]/android.jar | sort -V | tail -1)
W=$ROOT/build-android; mkdir -p "$W"; rm -rf "$W/apk" "$W/gen" "$W/classes"; mkdir -p "$W/apk/lib" "$W/gen" "$W/classes"
V=$(grep -o 'VERSION = "[^"]*"' "$ROOT/src/app/main.cpp" | cut -d'"' -f2); IFS=. read -r A B C <<< "$V"; CODE=$(((A * 10000 + B * 100 + C) * 10000)); SHOWN=$V
if [ -n "${TRIAL:-}" ]; then CODE=$((CODE + TRIAL)); SHOWN="$A.$((B + 1)).0 trial $TRIAL"; fi   # (TRIAL=n: newer than this version, older than the next)
for ABI in "${ABIS[@]}"; do
  cmake -S "$ROOT" -B "$W/$ABI" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release -DTIMBIENT_TRIAL="${TRIAL:+$SHOWN}"
  cmake --build "$W/$ABI" --target timbient
  mkdir -p "$W/apk/lib/$ABI"; cp "$W/$ABI/libmain.so" "$(find "$W/$ABI" -name libSDL3.so | head -1)" "$W/apk/lib/$ABI/"
  cp "$W/$ABI/libmain.so" "$W/names-$ABI.so"   # (with its names: to look up a place it reports being stuck at)
  "$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/llvm-strip)" --strip-unneeded "$W/apk/lib/$ABI/"*.so
done
SDL=$W/${ABIS[0]}/_deps/sdl3-src/android-project/app/src/main/java
"$BT/aapt2" compile --dir "$ROOT/android/res" -o "$W/res.zip"
"$BT/aapt2" link -I "$JAR" --manifest "$ROOT/android/AndroidManifest.xml" --java "$W/gen" --min-sdk-version 29 --target-sdk-version 34 --version-code $CODE --version-name "$SHOWN" ${DEBUGGABLE:+--debug-mode} -o "$W/base.apk" "$W/res.zip"
javac -nowarn -source 11 -target 11 -classpath "$JAR" -d "$W/classes" $(find "$SDL" "$ROOT/android/java" "$W/gen" -name "*.java")
"$BT/d8" --release --min-api 29 --lib "$JAR" --output "$W/apk" $(find "$W/classes" -name "*.class")
cp "$W/base.apk" "$W/plain.apk"; (cd "$W/apk" && zip -qr "$W/plain.apk" classes.dex lib)
"$BT/zipalign" -f -P 16 4 "$W/plain.apk" "$W/aligned.apk" || "$BT/zipalign" -f -p 4 "$W/plain.apk" "$W/aligned.apk"
if [ -n "${ANDROID_KEY_B64:-}" ]; then KEY=$(mktemp); trap 'rm -f "$KEY"' EXIT; echo "$ANDROID_KEY_B64" | base64 -d > "$KEY"; export KP=$ANDROID_KEY_PASS
else KEY=$W/try.keystore; export KP=android; [ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass android -keypass android -alias timbient -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Timbient Modules (trial)"; fi
"$BT/apksigner" sign --ks "$KEY" --ks-key-alias timbient --ks-pass env:KP --key-pass env:KP --out "$OUT" "$W/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT" | grep -i "SHA-256"; ls -la "$OUT"
