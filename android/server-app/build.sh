#!/usr/bin/env bash
# Build the standalone LurukaPS Android server control app.
#
# Before building, place the server runtime zip at assets/server_bundle.zip
# (layout: node, libs/, server/). See android/README.md.
# Requirements: bash, zip, a JDK (javac/java/keytool), Android SDK platform
# android.jar (ANDROID_JAR or ANDROID_HOME) and build-tools (aapt, d8.jar,
# zipalign, apksigner).
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$PWD"
BUILD="$ROOT/build"

find_sdk_tool() {
    local name="$1" candidate
    for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}"; do
        [ -n "$sdk" ] || continue
        candidate="$(ls -1d "$sdk"/build-tools/*/"$name" 2>/dev/null | sort -V | tail -1 || true)"
        if [ -n "$candidate" ]; then printf '%s\n' "$candidate"; return 0; fi
    done
    command -v "$name" 2>/dev/null || true
}

if [ -z "${ANDROID_JAR:-}" ]; then
    for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}"; do
        [ -n "$sdk" ] || continue
        ANDROID_JAR="$(ls -1d "$sdk"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1 || true)"
        [ -n "$ANDROID_JAR" ] && break
    done
fi
[ -n "${ANDROID_JAR:-}" ] && [ -f "$ANDROID_JAR" ] || {
    echo "ERROR: android.jar not found. Set ANDROID_JAR or ANDROID_HOME." >&2
    exit 1
}
[ -f "$ROOT/assets/server_bundle.zip" ] || {
    echo "ERROR: assets/server_bundle.zip not found. See android/README.md for the runtime bundle layout." >&2
    exit 1
}
for tool in javac java keytool zip; do
    command -v "$tool" >/dev/null 2>&1 || { echo "ERROR: missing tool: $tool" >&2; exit 1; }
done
AAPT="${AAPT:-$(find_sdk_tool aapt)}"
ZIPALIGN="${ZIPALIGN:-$(find_sdk_tool zipalign)}"
[ -n "$AAPT" ] || { echo "ERROR: aapt not found (set AAPT or ANDROID_HOME)." >&2; exit 1; }
[ -n "$ZIPALIGN" ] || { echo "ERROR: zipalign not found (set ZIPALIGN or ANDROID_HOME)." >&2; exit 1; }
if [ -z "${D8_JAR:-}" ]; then
    for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}"; do
        [ -n "$sdk" ] || continue
        D8_JAR="$(ls -1d "$sdk"/build-tools/*/lib/d8.jar 2>/dev/null | sort -V | tail -1 || true)"
        [ -n "$D8_JAR" ] && break
    done
fi
[ -n "${D8_JAR:-}" ] && [ -f "$D8_JAR" ] || { echo "ERROR: d8.jar not found (set D8_JAR or ANDROID_HOME)." >&2; exit 1; }
if [ -z "${APKSIGNER_JAR:-}" ]; then
    APKSIGNER_BIN="${APKSIGNER_BIN:-$(find_sdk_tool apksigner)}"
    if [ -z "$APKSIGNER_BIN" ]; then
        for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}"; do
            [ -n "$sdk" ] || continue
            APKSIGNER_JAR="$(ls -1d "$sdk"/build-tools/*/lib/apksigner.jar 2>/dev/null | sort -V | tail -1 || true)"
            [ -n "$APKSIGNER_JAR" ] && break
        done
    fi
fi
[ -n "${APKSIGNER_BIN:-}" ] || { [ -n "${APKSIGNER_JAR:-}" ] && { [ -f "$APKSIGNER_JAR" ] || command -v "$APKSIGNER_JAR" >/dev/null 2>&1; }; } || {
    echo "ERROR: apksigner not found (install build-tools or set APKSIGNER_JAR)." >&2
    exit 1
}

rm -rf "$BUILD"
mkdir -p "$BUILD/classes" "$BUILD/dex"
javac -source 8 -target 8 -nowarn -bootclasspath "$ANDROID_JAR" -d "$BUILD/classes" \
    src/com/lurukaps/server/MainActivity.java
java -cp "$D8_JAR" com.android.tools.r8.D8 --min-api 26 --lib "$ANDROID_JAR" \
    --output "$BUILD/dex" "$BUILD"/classes/com/lurukaps/server/*.class
"$AAPT" package -f -0 zip -M AndroidManifest.xml -S res -I "$ANDROID_JAR" -A assets -F "$BUILD/base.apk"
cp "$BUILD/dex/classes.dex" "$BUILD/classes.dex"
(cd "$BUILD" && zip -q base.apk classes.dex)
"$ZIPALIGN" -f 4 "$BUILD/base.apk" "$BUILD/aligned.apk"

KEYSTORE="${KEYSTORE:-$BUILD/lurukaps-server-build.jks}"
KEY_ALIAS="${KEY_ALIAS:-lurukaps}"
KS_PASS="${KS_PASS:-lurukaps123}"
KEY_PASS="${KEY_PASS:-$KS_PASS}"
if [ ! -f "$KEYSTORE" ]; then
    mkdir -p "$(dirname "$KEYSTORE")"
    keytool -genkeypair -keystore "$KEYSTORE" -storepass "$KS_PASS" -keypass "$KEY_PASS" \
        -alias "$KEY_ALIAS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=LurukaPS Server" >/dev/null 2>&1
fi
SIGN_ARGS=(--ks "$KEYSTORE" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KEY_PASS" --out "$BUILD/app.apk")
if [ -n "${APKSIGNER_BIN:-}" ]; then
    "$APKSIGNER_BIN" sign "${SIGN_ARGS[@]}" "$BUILD/aligned.apk"
else
    java -jar "$APKSIGNER_JAR" sign "${SIGN_ARGS[@]}" "$BUILD/aligned.apk"
fi
if [ -n "${OUT_APK:-}" ]; then
    mkdir -p "$(dirname "$OUT_APK")"
    cp "$BUILD/app.apk" "$OUT_APK"
fi
echo "Built: $BUILD/app.apk"
