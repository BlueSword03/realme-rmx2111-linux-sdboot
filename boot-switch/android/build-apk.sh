#!/usr/bin/env bash
# ============================================================================
# Build BootSwitch-rmx2111.apk (Material Design 3, Gradle + AndroidX)
#
# 输出：
#   build/BootSwitch-rmx2111.apk          签名后的正式包（发布用）
#   build/BootSwitch-rmx2111-unsigned.apk 未签名包（自签调试用）
#
# 依赖：
#   - JDK >= 11（默认沿用 $JAVA_HOME / PATH 中的 java）
#   - Android SDK（默认 /home/bluesword/Android/Sdk，可用 ANDROID_SDK 覆盖）
#   - 网络（首次构建需要拉取 Material / AndroidX 依赖；之后走 Gradle 本地缓存）
#
# 可选环境变量：
#   ANDROID_SDK     SDK 根目录
#   GRADLE_BIN      指定 gradle 可执行文件（默认用 PATH 中的 gradle，需 >= 9.3）
#   BS_KEYSTORE     签名 keystore（默认 build/bootswitch-debug.keystore，不存在则自动生成）
#   BS_STORE_PASS   keystore 口令（默认 android）
#   BS_KEY_ALIAS    别名（默认 bootswitch）
#   BS_KEY_PASS     私钥口令（默认 android）
#   BS_REUSE_GRADLE_HOME  复用已有的 Gradle 依赖缓存目录（默认 build/.gradle-home）
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ANDROID_DIR="$SCRIPT_DIR"
GRADLE_DIR="$ANDROID_DIR/gradle"
OUT_ROOT="$(cd "$ANDROID_DIR/.." && pwd)/build"
APK_OUT="$OUT_ROOT/BootSwitch-rmx2111.apk"
APK_UNSIGNED="$OUT_ROOT/BootSwitch-rmx2111-unsigned.apk"
KEYSTORE="${BS_KEYSTORE:-$OUT_ROOT/bootswitch-debug.keystore}"
STORE_PASS="${BS_STORE_PASS:-android}"
KEY_ALIAS="${BS_KEY_ALIAS:-bootswitch}"
KEY_PASS="${BS_KEY_PASS:-android}"

ANDROID_SDK="${ANDROID_SDK:-/home/bluesword/Android/Sdk}"
export ANDROID_HOME="$ANDROID_SDK"
export ANDROID_SDK_ROOT="$ANDROID_SDK"

# Gradle 需要可写的 GRADLE_USER_HOME；受限沙箱里 $HOME / ~/.gradle 可能不可写。
# 兜底顺序：显式 GRADLE_USER_HOME > 可写的 ~/.gradle > 工程内 build/.gradle-home。
if [[ -z "${GRADLE_USER_HOME:-}" ]]; then
    if [[ ! -w "$HOME" && -d "$HOME/.gradle" ]] && ( mkdir -p "$HOME/.gradle/probe" ) 2>/dev/null; then
        rmdir "$HOME/.gradle/probe" 2>/dev/null || true
        export GRADLE_USER_HOME="$HOME/.gradle"
    elif [[ -z "${GRADLE_BIN:-}" && ! -w "$HOME" ]]; then
        # 本地已有可复用的 Gradle 发行版时优先复用，避免重复下载
        existing="$(ls -d "$HOME/.gradle/wrapper/dists"/gradle-9.*-bin/*/gradle-9*/bin/gradle 2>/dev/null | sort -r | head -n 1)"
        reuse_home=""
        if [[ -n "${BS_REUSE_GRADLE_HOME:-}" && -d "$BS_REUSE_GRADLE_HOME" ]]; then
            # 已有一份可复用的依赖缓存（例如从受限环境迁移出来），避免重复下载
            reuse_home="$BS_REUSE_GRADLE_HOME"
        fi
        if [[ -n "$existing" ]]; then
            GRADLE_BIN="$existing"
            export GRADLE_USER_HOME="${reuse_home:-$OUT_ROOT/.gradle-home}"
            mkdir -p "$GRADLE_USER_HOME"
            printf '  \033[32m✓\033[0m HOME 不可写：复用已有 Gradle，GRADLE_USER_HOME=%s\n' "$GRADLE_USER_HOME"
        else
            export GRADLE_USER_HOME="${reuse_home:-$OUT_ROOT/.gradle-home}"
            mkdir -p "$GRADLE_USER_HOME"
            printf '  \033[32m✓\033[0m HOME 不可写，改用 GRADLE_USER_HOME=%s\n' "$GRADLE_USER_HOME"
        fi
    fi
fi

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '  \033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

[[ -d "$ANDROID_SDK" ]] || die "Android SDK not found: $ANDROID_SDK"
[[ -f "$GRADLE_DIR/settings.gradle" ]] || die "Gradle project missing: $GRADLE_DIR"

# ---- 1. 选择 Gradle ----
# Gradle 选择顺序：GRADLE_BIN > 项目自带 ./gradlew > PATH 中的 gradle
if [[ -n "${GRADLE_BIN:-}" ]]; then
    GRADLE="$GRADLE_BIN"
elif [[ -x "$GRADLE_DIR/gradlew" ]]; then
    GRADLE="$GRADLE_DIR/gradlew"
else
    GRADLE="$(command -v gradle || true)"
    if [[ -z "$GRADLE" ]]; then
        for cand in "${GRADLE_USER_HOME:-$HOME/.gradle}"/wrapper/dists/gradle-9*-bin/*/gradle-9*/bin/gradle \
                    "$HOME"/.gradle/wrapper/dists/gradle-9*-bin/*/gradle-9*/bin/gradle; do
            [[ -x "$cand" ]] && { GRADLE="$cand"; break; }
        done
    fi
fi
[[ -n "$GRADLE" && -x "$GRADLE" ]] || die "gradle not found (set GRADLE_BIN or install gradle >= 9.3)"
GRADLE_VERSION="$("$GRADLE" --version 2>&1 | tr -d '\r' | sed -n 's/^Gradle \([0-9][0-9.]*\).*/\1/p' | head -n 1)"
[[ -n "$GRADLE_VERSION" ]] || die "gradle failed to start: $GRADLE (check GRADLE_USER_HOME / HOME writability)"
ok "Gradle: $GRADLE ($GRADLE_VERSION)"

# ---- 2. 签名密钥（与历史版本保持同一证书，便于 adb install -r 覆盖）----
mkdir -p "$OUT_ROOT"
# Android Studio / AGP 会写 ~/.android；只读 HOME 时指向可写目录
if [[ ! -w "$HOME" ]]; then
    export ANDROID_USER_HOME="$OUT_ROOT/.android-home"
    mkdir -p "$ANDROID_USER_HOME"
fi

if [[ ! -f "$KEYSTORE" ]]; then
    say "Generating signing keystore: $KEYSTORE"
    keytool -genkeypair -v \
        -keystore "$KEYSTORE" \
        -storepass "$STORE_PASS" \
        -keypass "$KEY_PASS" \
        -alias "$KEY_ALIAS" \
        -keyalg RSA \
        -keysize 2048 \
        -validity 10000 \
        -dname "CN=RMX2111 BootSwitch,OU=Local,O=RMX2111,L=Local,S=Local,C=CN" >/dev/null 2>&1
    ok "Keystore generated"
fi

# ---- 3. Gradle 构建 ----
say "Building MD3 APK with Gradle"
printf 'sdk.dir=%s\n' "$ANDROID_SDK" > "$GRADLE_DIR/local.properties"
"$GRADLE" \
    -p "$GRADLE_DIR" \
    --console=plain \
    --no-daemon \
    -PbsKeyStore="$KEYSTORE" \
    -PbsStorePassword="$STORE_PASS" \
    -PbsKeyAlias="$KEY_ALIAS" \
    -PbsKeyPassword="$KEY_PASS" \
    :app:assembleRelease \
    -q
ok "Gradle assembleRelease done"

# ---- 4. 复制产物到 build/ ----
REL_APK="$(find "$GRADLE_DIR/app/build/outputs/apk/release" -maxdepth 1 -name '*.apk' | head -n 1)"
[[ -n "$REL_APK" ]] || die "Release APK not found"
cp -f "$REL_APK" "$APK_OUT"
cp -f "$REL_APK" "$APK_UNSIGNED"
ok "APK copied to $APK_OUT ($(stat -c%s "$APK_OUT") bytes)"

# ---- 5. 校验签名与清单 ----
say "Verifying signature & manifest"
"$ANDROID_SDK"/build-tools/*/apksigner verify --verbose "$APK_OUT" >/dev/null \
    || die "apksigner verify failed"
"$ANDROID_SDK"/build-tools/*/apksigner verify --print-certs "$APK_OUT" | head -n 2 | sed 's/^/    /'
AAPT2="$(ls -1d "$ANDROID_SDK"/build-tools/*/aapt2 | sort -V | tail -n 1)"
"$AAPT2" dump badging "$APK_OUT" | grep -E "^(package|application-label:|application-label-zh|sdkVersion|targetSdkVersion|launchable-activity)" | sed 's/^/    /'
ok "Built & verified APK: $APK_OUT"