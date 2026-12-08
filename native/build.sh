#!/usr/bin/env bash
set -euo pipefail

NDK="${ANDROID_NDK_HOME:-${NDK_HOME:-/opt/homebrew/share/android-commandlinetools/ndk/27.2.12479018}}"
CXX="$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android35-clang++"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MOD="$ROOT/module"
OUT_ZIP="$ROOT/oplus_spatializer_bridge_magisk.zip"

copy_or_keep() {
    local src="$1"
    local dst="$2"
    if [[ -f "$src" ]]; then
        cp "$src" "$dst"
    elif [[ ! -f "$dst" ]]; then
        echo "[!] Missing required binary: $dst (and source $src not found)" >&2
        exit 1
    fi
}

# Clean previous artifacts
rm -rf "$MOD/system/odm/etc/oplusmetaaudio" \
       "$MOD/system/vendor/lib64/liboplusaudiopcmdump.so" \
       "$MOD/system/vendor/lib64/soundfx/libspatializerRender.so" \
       "$MOD/system/vendor/lib64/soundfx/libswspatializeraidl.so" \
       "$MOD/system/vendor/lib64/soundfx/libswspatializeraidl_dlb.so" \
       "$MOD/extra"

mkdir -p "$MOD/system/vendor/lib64/soundfx" \
         "$MOD/system/odm/etc/spatializer" \
         "$MOD/META-INF/com/google/android"

echo "[*] Compiling libswspatializeraidl_ext.so (Genuine ColorOS OplusEffectSpatializer bridge)..."
"$CXX" -std=c++20 -O2 -fPIC -shared \
    -Wl,-soname,libswspatializeraidl_ext.so \
    "$ROOT/native/swspatializer_bridge.cpp" \
    -llog -ldl \
    -o "$MOD/system/vendor/lib64/libswspatializeraidl_ext.so"

echo "[*] Bundling stock Xiaomi libswspatializeraidl_ext_dlb.so (fallback)..."
copy_or_keep "$ROOT/../captures/xiaomi_artifacts/libs/vendor__lib64__libswspatializeraidl_ext.so" \
             "$MOD/system/vendor/lib64/libswspatializeraidl_ext_dlb.so"

echo "[*] Bundling genuine ColorOS OplusEffectSpatializer + liboplus_spat_audiox + deps..."
copy_or_keep "$ROOT/../captures/coloros_artifacts/real_spatializer/liboplus_spat_audiox.so" \
             "$MOD/system/vendor/lib64/liboplus_spat_audiox.so"
copy_or_keep "$ROOT/../captures/coloros_artifacts/real_spatializer/liboplus_spatializer.so" \
             "$MOD/system/vendor/lib64/soundfx/liboplus_spatializer.so"
copy_or_keep "$ROOT/../captures/coloros_artifacts/real_spatializer/libc++_shared.so" \
             "$MOD/system/vendor/lib64/libc++_shared.so"

echo "[*] Compiling libstdc++.so stub directly into system/vendor/lib64..."
printf 'extern "C" void __oplus_libstdcpp_stub_marker(void) {}\n' > /tmp/oplus_stdcpp_stub.cpp
"$CXX" -O2 -fPIC -shared -Wl,-soname,libstdc++.so /tmp/oplus_stdcpp_stub.cpp \
    -o "$MOD/system/vendor/lib64/libstdc++.so"
rm -f /tmp/oplus_stdcpp_stub.cpp

echo "[*] Bundling genuine ColorOS /odm/etc/spatializer/*.bin..."
if compgen -G "$ROOT/../captures/coloros_artifacts/real_spatializer/spatializer/*.bin" >/dev/null; then
    cp "$ROOT/../captures/coloros_artifacts/real_spatializer/spatializer/"*.bin \
       "$MOD/system/odm/etc/spatializer/"
elif ! compgen -G "$MOD/system/odm/etc/spatializer/*.bin" >/dev/null; then
    echo "[!] Missing spatializer/*.bin models in $MOD/system/odm/etc/spatializer/" >&2
    exit 1
fi

echo "[*] Packaging Magisk/KernelSU module zip..."
rm -f "$OUT_ZIP"
(cd "$MOD" && zip -r9 "$OUT_ZIP" .) >/dev/null
ls -lh "$OUT_ZIP"
echo "[+] Build complete: $OUT_ZIP"
