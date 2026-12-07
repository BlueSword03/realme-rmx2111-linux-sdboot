#!/usr/bin/env bash
# ============================================================================
# Build BootSwitch-rmx2111.apk using local Android SDK (no Gradle needed!)
# Uses: aapt2 -> javac -> d8 -> zipalign -> apksigner
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_DIR="$SCRIPT_DIR/app"
OUT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)/build"
WORK_DIR="$OUT_ROOT/apk-work"
APK_OUT="$OUT_ROOT/BootSwitch-rmx2111.apk"
KEYSTORE="$OUT_ROOT/bootswitch-debug.keystore"

ANDROID_SDK="${ANDROID_SDK:-/home/bluesword/Android/Sdk}"
BUILD_TOOLS="${BUILD_TOOLS:-$(ls -1d "$ANDROID_SDK"/build-tools/* | sort -V | tail -n 1)}"
ANDROID_JAR="${ANDROID_JAR:-$(ls -1 "$ANDROID_SDK"/platforms/*/android.jar | sort -V | tail -n 1)}"

AAPT2="$BUILD_TOOLS/aapt2"
D8="$BUILD_TOOLS/d8"
ZIPALIGN="$BUILD_TOOLS/zipalign"
APKSIGNER="$BUILD_TOOLS/apksigner"

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '  \033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

[[ -x "$AAPT2" ]]     || die "aapt2 not found: $AAPT2"
[[ -x "$D8" ]]        || die "d8 not found: $D8"
[[ -x "$ZIPALIGN" ]]  || die "zipalign not found: $ZIPALIGN"
[[ -x "$APKSIGNER" ]] || die "apksigner not found: $APKSIGNER"
[[ -f "$ANDROID_JAR" ]] || die "android.jar not found: $ANDROID_JAR"

rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/res_compiled" "$WORK_DIR/gen" "$WORK_DIR/classes" "$WORK_DIR/dex" "$OUT_ROOT"

say "1. Compiling resources with aapt2 ($(basename "$BUILD_TOOLS"))"
"$AAPT2" compile --dir "$APP_DIR/res" -o "$WORK_DIR/res.zip"

say "2. Linking resources & generating R.java"
"$AAPT2" link \
    -I "$ANDROID_JAR" \
    --manifest "$APP_DIR/AndroidManifest.xml" \
    --java "$WORK_DIR/gen" \
    --min-sdk-version 29 \
    --target-sdk-version 33 \
    -o "$WORK_DIR/unaligned.apk" \
    "$WORK_DIR/res.zip"

say "3. Compiling Java sources"
mapfile -t JAVA_FILES < <(find "$APP_DIR/src" "$WORK_DIR/gen" -name '*.java' | sort)
javac --release 11 \
    -classpath "$ANDROID_JAR" \
    -d "$WORK_DIR/classes" \
    "${JAVA_FILES[@]}"

say "4. Converting bytecode to DEX with d8"
mapfile -t CLASS_FILES < <(find "$WORK_DIR/classes" -name '*.class' | sort)
"$D8" --min-api 29 --lib "$ANDROID_JAR" --output "$WORK_DIR/dex" "${CLASS_FILES[@]}"

say "5. Adding classes.dex to APK & zipaligning"
(cd "$WORK_DIR/dex" && zip -q -j "$WORK_DIR/unaligned.apk" classes.dex)
"$ZIPALIGN" -f -p 4 "$WORK_DIR/unaligned.apk" "$WORK_DIR/aligned.apk"

say "6. Signing APK"
if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v \
        -keystore "$KEYSTORE" \
        -storepass android \
        -keypass android \
        -alias bootswitch \
        -keyalg RSA \
        -keysize 2048 \
        -validity 10000 \
        -dname "CN=RMX2111 BootSwitch,OU=Local,O=RMX2111,L=Local,S=Local,C=CN" >/dev/null 2>&1
    ok "Generated signing keystore: $KEYSTORE"
fi

"$APKSIGNER" sign \
    --ks "$KEYSTORE" \
    --ks-pass pass:android \
    --key-pass pass:android \
    --ks-key-alias bootswitch \
    --out "$APK_OUT" \
    "$WORK_DIR/aligned.apk"

"$APKSIGNER" verify --verbose "$APK_OUT" >/dev/null
ok "Built & verified APK: $APK_OUT ($(stat -c%s "$APK_OUT") bytes)"
