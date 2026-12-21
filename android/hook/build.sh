#!/usr/bin/env bash
# Build the LurukaPS LSPosed module (Android arm64).
#
# Requirements: bash, clang/clang++, zip, patchelf, a JDK (javac/java/keytool),
# Android SDK platform android.jar (ANDROID_JAR or ANDROID_HOME) and SDK
# build-tools (aapt, d8.jar, zipalign, apksigner).
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$PWD"
BUILD="$ROOT/build"
STAGING="$BUILD/staging"
OUT="$ROOT/out/lib/arm64-v8a"
SH="${SHADOWHOOK_SRC:-$ROOT/third_party/shadowhook/src/main/cpp}"

find_sdk_tool() {
    local name="$1" candidate
    if [ -n "${ANDROID_HOME:-}" ]; then
        candidate="$(ls -1d "$ANDROID_HOME"/build-tools/*/"$name" 2>/dev/null | sort -V | tail -1 || true)"
        if [ -n "$candidate" ]; then printf '%s\n' "$candidate"; return 0; fi
    fi
    if [ -n "${ANDROID_SDK_ROOT:-}" ]; then
        candidate="$(ls -1d "$ANDROID_SDK_ROOT"/build-tools/*/"$name" 2>/dev/null | sort -V | tail -1 || true)"
        if [ -n "$candidate" ]; then printf '%s\n' "$candidate"; return 0; fi
    fi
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
XPOSED_API_JAR="${XPOSED_API_JAR:-$ROOT/libs/api-82.jar}"
[ -f "$XPOSED_API_JAR" ] || { echo "ERROR: Xposed API jar not found: $XPOSED_API_JAR" >&2; exit 1; }
[ -d "$SH" ] || { echo "ERROR: shadowhook source not found: $SH" >&2; exit 1; }
for tool in javac java keytool zip patchelf clang clang++; do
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

rm -rf "$BUILD" "$OUT"
mkdir -p "$BUILD/classes" "$BUILD/dex" "$BUILD/staging/assets" "$BUILD/staging/lib/arm64-v8a" "$OUT" "$BUILD/sh_obj"

# Build ShadowHook statically from the vendored source.
SHINC="-I$SH -I$SH/include -I$SH/arch/arm64 -I$SH/common -I$SH/third_party/xdl -I$SH/third_party/bsd -I$SH/third_party/lss"
for f in "$SH"/*.c "$SH"/arch/arm64/*.c "$SH"/arch/arm64/*.S "$SH"/common/*.c "$SH"/third_party/xdl/*.c; do
    [ -e "$f" ] || continue
    case "$f" in *sh_jni.c) continue;; esac
    clang -std=c11 -Os -fPIC $SHINC -c "$f" -o "$BUILD/sh_obj/$(basename "$f").o"
done
clang++ -shared -fPIC -O2 -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdlib++ \
    -I jni -o "$OUT/liblurukahook.so" jni/native.cpp "$BUILD"/sh_obj/*.o \
    -ldl -llog -lm -lz
patchelf --replace-needed libz.so.1 libz.so "$OUT/liblurukahook.so"

javac -source 8 -target 8 -nowarn -cp "$XPOSED_API_JAR:$ANDROID_JAR" -d "$BUILD/classes" src/com/lurukaps/*.java
java -cp "$D8_JAR" com.android.tools.r8.D8 --min-api 26 --lib "$ANDROID_JAR" \
    --output "$BUILD/dex" "$BUILD"/classes/com/lurukaps/*.class

"$AAPT" package -f -M AndroidManifest.xml -S res -I "$ANDROID_JAR" -F "$BUILD/base.apk"
cp "$BUILD/dex/classes.dex" "$STAGING/"
printf "com.lurukaps.Hook\n" > "$STAGING/assets/xposed_init"
cp "$OUT/liblurukahook.so" "$STAGING/lib/arm64-v8a/"
(cd "$STAGING" && zip -0 -q -r "$BUILD/base.apk" classes.dex assets lib)

"$ZIPALIGN" -f -P 16 4 "$BUILD/base.apk" "$BUILD/aligned.apk"
KEYSTORE="${KEYSTORE:-$BUILD/lurukaps-build.jks}"
KEY_ALIAS="${KEY_ALIAS:-lurukaps}"
KS_PASS="${KS_PASS:-lurukaps123}"
KEY_PASS="${KEY_PASS:-$KS_PASS}"
if [ ! -f "$KEYSTORE" ]; then
    mkdir -p "$(dirname "$KEYSTORE")"
    keytool -genkeypair -keystore "$KEYSTORE" -storepass "$KS_PASS" -keypass "$KEY_PASS" \
        -alias "$KEY_ALIAS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=LurukaPS" >/dev/null 2>&1
fi
SIGN_ARGS=(--ks "$KEYSTORE" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KEY_PASS" --out "$BUILD/lurukaps.apk")
if [ -n "${APKSIGNER_BIN:-}" ]; then
    "$APKSIGNER_BIN" sign "${SIGN_ARGS[@]}" "$BUILD/aligned.apk"
else
    java -jar "$APKSIGNER_JAR" sign "${SIGN_ARGS[@]}" "$BUILD/aligned.apk"
fi
if [ -n "${OUT_APK:-}" ]; then
    mkdir -p "$(dirname "$OUT_APK")"
    cp "$BUILD/lurukaps.apk" "$OUT_APK"
fi
echo "Built: $BUILD/lurukaps.apk"
