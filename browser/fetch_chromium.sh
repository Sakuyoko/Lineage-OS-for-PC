#!/bin/bash
# Fetch Google's Chromium "Android Desktop" snapshot (the default browser) into vendor/pc-chromium-local.
#   PC_CHROMIUM_CERT=/path/to/keys/chromium device/pc/pc_x86_64/browser/fetch_chromium.sh
# Nothing here is committed: the APK lives in vendor/pc-chromium-local, outside every git repository.
# Needs curl, unzip and sha256sum. Run it before the build, with the same PC_CHROMIUM_CERT the build gets.
#
# PC_CHROMIUM_CERT is the path of our dedicated signing key without extension: it names the pair
# PC_CHROMIUM_CERT.x509.pem and PC_CHROMIUM_CERT.pk8 (README, "Default browser"). Without the pair the
# script removes the module and the build keeps Jelly. It never falls back to test-keys.
# PC_CHROMIUM_DIR changes the output folder, PC_CHROMIUM_CACHE the folder of the downloaded zip (default ~/.cache/pc-chromium).
# The checks pin the zip and the APK inside it: a mirror or a proxy cannot change what the build signs.
# Offline: with the verified Chromium.apk already in place nothing is downloaded.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../../../.." && pwd)
OUT=${PC_CHROMIUM_DIR:-$TOP/vendor/pc-chromium-local}
CACHE=${PC_CHROMIUM_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/pc-chromium}
CERT=${PC_CHROMIUM_CERT:-}

# Snapshot 1759351 (2026-12-01), Chromium 161.0.8196.0, org.chromium.chrome versionCode 819600079.
SNAPSHOT=1759351
BUCKET=https://commondatastorage.googleapis.com/chromium-browser-snapshots/AndroidDesktop_x64
ZIP_SIZE=512525915
ZIP_SHA256=d6efe7a6b0b29ca7eb15b91ca7545f121dd0b515c47c2376e472fc4b562b5fc9
APK_MEMBER=chrome-android-desktop/apks/ChromePublic.apk
APK_SIZE=427231306
APK_SHA256=1113a1c9018c4f1194708279f74042d0a4698fb99133e9725191940a81e46837

say() { echo "chromium: $*"; }

hasCertPair() { [ -n "$CERT" ] && [ -s "$CERT.x509.pem" ] && [ -s "$CERT.pk8" ]; }

removeModule() {
    rm -f "$OUT/Android.bp"
    rm -rf "$OUT/cert"
}

isApkVerified() {
    [ -f "$OUT/Chromium.apk" ] || return 1
    [ "$(stat -c %s "$OUT/Chromium.apk")" = "$APK_SIZE" ] || return 1
    echo "$APK_SHA256  $OUT/Chromium.apk" | sha256sum -c --quiet 2>/dev/null
}

downloadApk() {
    mkdir -p "$CACHE"
    local zip="$CACHE/chrome-android-desktop-$SNAPSHOT.zip"
    local check="$ZIP_SHA256  $zip"
    echo "$check" | sha256sum -c --quiet 2>/dev/null || {
        say "downloading snapshot $SNAPSHOT ($ZIP_SIZE bytes)"
        curl -sSfL --proto '=https' -C - -o "$zip" "$BUCKET/$SNAPSHOT/chrome-android-desktop.zip"
        echo "$check" | sha256sum -c --quiet
    }
    WORK=$(mktemp -d "$OUT/.extract.XXXXXX")
    trap 'rm -rf "$WORK"' EXIT
    unzip -q -o "$zip" "$APK_MEMBER" -d "$WORK"
    echo "$APK_SHA256  $WORK/$APK_MEMBER" | sha256sum -c --quiet
    mv -f "$WORK/$APK_MEMBER" "$OUT/Chromium.apk"
}

writeModule() {
    ln -sfn "$(cd "$(dirname "$CERT")" && pwd)" "$OUT/cert"
    cat > "$OUT/Android.bp" <<BP
// Written by device/pc/pc_x86_64/browser/fetch_chromium.sh; local only, never committed.
// Chromium Android Desktop snapshot $SNAPSHOT, signed with our own key (PC_CHROMIUM_CERT).
android_app_certificate {
    name: "PcChromiumCertificate",
    certificate: "cert/$(basename "$CERT")",
}

android_app_import {
    name: "PcChromium",
    apk: "Chromium.apk",
    certificate: ":PcChromiumCertificate",
    // The <uses-library android:required="false"> of the APK's manifest: the build checks they match.
    optional_uses_libs: [
        "androidx.window.extensions",
        "com.android.extensions.xr",
        "android.ext.adservices",
        "androidx.window.sidecar",
    ],
    overrides: ["Jelly"],
    product_specific: true,
}
BP
    cp "$HERE/NOTICE.md" "$OUT/NOTICE.md"
}

mkdir -p "$OUT"
if ! hasCertPair; then
    removeModule
    say "WARNING: no signing key (PC_CHROMIUM_CERT='$CERT': needs .x509.pem and .pk8)."
    say "The build keeps Jelly. Make the key as described in the README, section Default browser."
    exit 0
fi
isApkVerified || downloadApk
writeModule
say "ready: $OUT (snapshot $SNAPSHOT, Chromium 161.0.8196.0)"
