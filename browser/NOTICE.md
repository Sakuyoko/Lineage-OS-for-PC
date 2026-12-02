# Chromium notices

The default browser is Chromium (package `org.chromium.chrome`), the "Android Desktop" snapshot builds
published by the Chromium project at
https://commondatastorage.googleapis.com/chromium-browser-snapshots/index.html?prefix=AndroidDesktop_x64/

- Copyright 2015 The Chromium Authors. Chromium is licensed under the BSD 3-Clause License
  (https://chromium.googlesource.com/chromium/src/+/main/LICENSE).
- Chromium bundles third party code (V8, ANGLE, Skia, WebRTC, ICU, FFmpeg and many others), each under
  its own license. The complete list is inside the browser: open `chrome://credits`.
- The APK is not changed. Only its signature is replaced by ours when the system is built.
- Chromium is not Google Chrome: no Google sign-in, sync, Widevine or automatic updates from Google.
  "Chromium" and "Google Chrome" are trademarks of Google LLC; this project is not affiliated with Google.
- The APK is not part of this repository. `browser/fetch_chromium.sh` downloads it onto the builder's
  machine.
