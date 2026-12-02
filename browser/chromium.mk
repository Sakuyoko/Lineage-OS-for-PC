# Chromium "Android Desktop" as the default browser, replacing LineageOS's Jelly.
# Inherited by device.mk. The APK is Google's and never goes to git: browser/fetch_chromium.sh puts it,
# with its Android.bp, in the local vendor/pc-chromium-local. The module PcChromium overrides Jelly
# (android_app_import "overrides"), so Jelly leaves PRODUCT_PACKAGES only when Chromium is really built.
# The APK is re-signed with our own key, PC_CHROMIUM_CERT (path without extension). Without the key
# or without the fetched files the build keeps Jelly and says so: it never signs with test-keys.

PC_CHROMIUM_DIR := vendor/pc-chromium-local

ifneq ($(wildcard $(PC_CHROMIUM_DIR)/Android.bp),)
ifneq ($(and $(wildcard $(PC_CHROMIUM_CERT).x509.pem),$(wildcard $(PC_CHROMIUM_CERT).pk8)),)
PRODUCT_PACKAGES += PcChromium
else
$(warning Chromium left out, Jelly stays: PC_CHROMIUM_CERT has no .x509.pem and .pk8 pair)
endif
endif
