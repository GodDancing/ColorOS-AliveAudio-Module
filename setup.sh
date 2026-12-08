#!/usr/bin/env bash
set -euo pipefail

echo "[*] Checking build environment for ColorOS-AliveAudio-Module..."

if command -v zip >/dev/null 2>&1; then
    echo "[+] zip found: $(command -v zip)"
else
    echo "[!] 'zip' not found. Please install zip to package the Magisk/KernelSU module."
    exit 1
fi

if [[ -n "${ANDROID_NDK_HOME:-}" ]] || [[ -n "${NDK_HOME:-}" ]]; then
    echo "[+] Android NDK configured: ${ANDROID_NDK_HOME:-${NDK_HOME:-}}"
else
    echo "[!] ANDROID_NDK_HOME / NDK_HOME not set. Set one if you plan to recompile native/*.cpp via ./native/build.sh"
fi

echo "[+] Setup check complete. Run ./native/build.sh to build and package the module."
