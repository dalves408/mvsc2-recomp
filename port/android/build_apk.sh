#!/bin/bash
# The Android app without Gradle, on Linux or WSL: libmain.so (port/CMakeLists.txt with the NDK), SDL3's Java and ours.
#   SDL_SRC  SDL3's source (its Java)          SDL_LIB  libSDL3.so for arm64-v8a, of the same version
#   BUILD    the CMake build folder            OUT      where the APK goes      VER  the version, as 1.1.2
#   KEYSTORE / KEYSTORE_PASS / KEY_ALIAS   the signing key (else a debug key made in OUT)
#   SYNC_ID  the Windows release's sync ID (build_installer.py prints it): an app with another one is refused
#   DEBUGGABLE=1   a test build: `am start --esa env ...` works, and adb run-as
set -e
APP=$(cd "$(dirname "$0")" && pwd)
SDK=${ANDROID_SDK:-/opt/android-sdk}; NDK=${ANDROID_NDK:-/opt/android-ndk-r27c}
BT=$SDK/build-tools/34.0.0; JAR=$SDK/platforms/android-34/android.jar
STRIP=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip
VER=${VER:-0.0.1}; IFS=. read -r a b c <<< "${VER%%-*}"; CODE=$((a * 10000 + b * 100 + c))
rm -rf "$OUT/stage" "$OUT/classes" "$OUT/gen"; mkdir -p "$OUT/stage/lib/arm64-v8a" "$OUT/classes" "$OUT/gen"
$BT/aapt2 compile --dir "$APP/res" -o "$OUT/res.zip"
$BT/aapt2 link -I "$JAR" --manifest "$APP/AndroidManifest.xml" --version-code $CODE --version-name "$VER" \
    ${DEBUGGABLE:+--debug-mode} -o "$OUT/unsigned.apk" --java "$OUT/gen" "$OUT/res.zip" --auto-add-overlay
javac -nowarn --release 11 -cp "$JAR" -d "$OUT/classes" $(find "$SDL_SRC/android-project/app/src/main/java" "$APP/java" "$OUT/gen" -name '*.java') \
    2> "$OUT/javac.log" || { cat "$OUT/javac.log"; exit 1; }
$BT/d8 --release --min-api 29 --lib "$JAR" --output "$OUT/stage" $(find "$OUT/classes" -name '*.class')
for l in "$BUILD/libmain.so" "$SDL_LIB"; do $STRIP --strip-debug -o "$OUT/stage/lib/arm64-v8a/$(basename "$l")" "$l"; done
# the public server's address must not be readable in what goes out
if [ -f "$APP/../../private/public_server.txt" ] && grep -a -q -F "$(tr -d '\r\n ' < "$APP/../../private/public_server.txt")" "$OUT/stage/lib/arm64-v8a/libmain.so"; then echo "the public server's address is readable in the program"; exit 1; fi
SYNC=$(python3 "$APP/../../scripts/build_id.py" --shared "$OUT/stage/lib/arm64-v8a/libmain.so")
[ "${SYNC_ID:-$SYNC}" = "$SYNC" ] || { echo "this game's sync ID is $SYNC, not $SYNC_ID: it could not play the other systems' games"; exit 1; }
mkdir -p "$OUT/stage/assets"; cp -r "$APP/../../installer/borders" "$APP/../../installer/music" "$APP/../../installer/mods" "$OUT/stage/assets/"
(cd "$OUT" && python3 - <<'PY'
import os, zipfile
with zipfile.ZipFile('unsigned.apk', 'a', zipfile.ZIP_DEFLATED) as z:
    for d, _, f in os.walk('stage'):
        for n in f: p = os.path.join(d, n); z.write(p, os.path.relpath(p, 'stage'))
PY
)
$BT/zipalign -p -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"
if [ -z "$KEYSTORE" ]; then
    KEYSTORE=$OUT/debug.keystore; KEYSTORE_PASS=android; KEY_ALIAS=mvc2debug
    [ -f "$KEYSTORE" ] || keytool -genkeypair -keystore "$KEYSTORE" -storepass android -keypass android -alias mvc2debug \
        -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=MvC2 Recomp debug" > /dev/null 2>&1
fi
export KEYSTORE_PASS      # read by name, so it is in no command line
$BT/apksigner sign --ks "$KEYSTORE" --ks-pass env:KEYSTORE_PASS --ks-key-alias "$KEY_ALIAS" --out "$OUT/mvc2-recomp-$VER.apk" "$OUT/aligned.apk"
ls -la "$OUT/mvc2-recomp-$VER.apk"; echo "Sync ID $SYNC"
