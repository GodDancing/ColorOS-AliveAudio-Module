#!/usr/bin/env bash
set -euo pipefail

# STRICTLY READ-ONLY dual-device evidence capture script.
# Zero files are written to the phone (no /data/local/tmp copies, no setprop/settings writes).
# All root-protected files are streamed directly to the host via `adb exec-out`.
#
# Usage:
#   ./scripts/capture.sh devices
#   ./scripts/capture.sh check-snoop [serial]
#   ./scripts/capture.sh snapshot <label: coloros|xiaomi|...> [serial]
#   ./scripts/capture.sh pull-artifacts <label: coloros|xiaomi|...> [serial]

CMD="${1:-help}"
LABEL="${2:-}"
SERIAL="${3:-}"

adb_cmd() {
    if [[ -n "$SERIAL" ]]; then
        adb -s "$SERIAL" "$@"
    else
        adb "$@"
    fi
}

su_exec() {
    adb_cmd shell "su -c '$1'"
}

# Stream a file directly from phone to local path without writing anything on the phone
pull_readonly() {
    local remote_path="$1"
    local local_path="$2"
    adb_cmd exec-out "su -c 'cat \"$remote_path\"'" > "$local_path"
}

case "$CMD" in
    devices)
        adb devices -l
        ;;

    check-snoop)
        SERIAL="${2:-}"
        echo "[*] Checking current Bluetooth HCI snoop status (read-only)..."
        echo -n "persist.bluetooth.btsnooplogmode = "
        adb_cmd shell getprop persist.bluetooth.btsnooplogmode
        echo -n "settings secure bluetooth_hci_log = "
        adb_cmd shell settings get secure bluetooth_hci_log
        echo "[*] Existing btsnoop files:"
        su_exec "find /data/misc/bluetooth /data/log /data/vendor/bluetooth /sdcard -maxdepth 4 -name '*btsnoop*' -ls 2>/dev/null" || true
        ;;

    snapshot)
        if [[ -z "$LABEL" ]]; then
            echo "Usage: $0 snapshot <label> [serial]"
            exit 1
        fi
        TS="$(date +%Y%m%d_%H%M%S)"
        OUT="captures/${LABEL}_${TS}"
        mkdir -p "$OUT/hci"
        echo "[*] Capturing READ-ONLY live state snapshot into $OUT ..."

        # 1. Device properties
        {
            echo "=== BASIC PROPS ==="
            adb_cmd shell "getprop ro.product.brand; getprop ro.product.model; getprop ro.product.device; getprop ro.build.version.release; getprop ro.build.version.sdk; getprop ro.build.display.id; getprop ro.miui.ui.version.name; getprop ro.build.version.oplusrom"
            echo ""
            echo "=== BLUETOOTH & AUDIO PROPS ==="
            adb_cmd shell "getprop | grep -iE 'bluetooth|lhdc|spatial|audio|oplus|melody|headtrack'" || true
        } > "$OUT/device_props.txt"

        # 2. Dumpsys bluetooth_manager, audio, media.audio_flinger
        echo "[*] Dumping bluetooth_manager..."
        adb_cmd shell dumpsys bluetooth_manager > "$OUT/dumpsys_bluetooth_manager.txt"
        echo "[*] Dumping audio..."
        adb_cmd shell dumpsys audio > "$OUT/dumpsys_audio.txt"
        echo "[*] Dumping media.audio_flinger..."
        adb_cmd shell dumpsys media.audio_flinger > "$OUT/dumpsys_audio_flinger.txt"

        # 3. Logcat dump (recent buffer)
        echo "[*] Dumping logcat..."
        adb_cmd logcat -d -v threadtime > "$OUT/logcat_full.txt" || true

        # 4. Find and stream btsnoop_hci.log (strictly read-only)
        echo "[*] Searching for btsnoop_hci.log (read-only)..."
        SNOOP_FILES="$(su_exec "find /data/misc/bluetooth /data/log /data/vendor/bluetooth /sdcard -maxdepth 4 -name '*btsnoop*' -type f 2>/dev/null" | tr -d '\r' || true)"
        echo "$SNOOP_FILES" > "$OUT/hci/snoop_paths.txt"
        if [[ -n "$SNOOP_FILES" ]]; then
            while IFS= read -r f; do
                [[ -z "$f" ]] && continue
                base="$(basename "$f")"
                echo "    Streaming $f -> $OUT/hci/$base"
                pull_readonly "$f" "$OUT/hci/$base" || true
            done <<< "$SNOOP_FILES"
        else
            echo "[!] No btsnoop files found. Enable 'Bluetooth HCI snoop log' in Developer Options and toggle Bluetooth OFF/ON."
        fi

        echo "[+] Read-only snapshot complete: $OUT"
        ;;

    pull-artifacts)
        if [[ -z "$LABEL" ]]; then
            echo "Usage: $0 pull-artifacts <label> [serial]"
            exit 1
        fi
        OUT="captures/${LABEL}_artifacts"
        mkdir -p "$OUT/apks" "$OUT/libs" "$OUT/configs"
        echo "[*] Pulling APKs, LHDC libs, and BT audio configs (READ-ONLY) into $OUT ..."

        PKGS=(
            "com.oplus.melody"
            "com.heytap.headset"
            "com.heytap.accessory"
            "com.oplus.wirelesssettings"
            "com.android.bluetooth"
            "com.google.android.bluetooth"
            "com.xiaomi.bluetooth"
        )
        for pkg in "${PKGS[@]}"; do
            APK_PATHS="$(adb_cmd shell pm path "$pkg" 2>/dev/null | tr -d '\r' | sed 's/^package://' || true)"
            if [[ -n "$APK_PATHS" ]]; then
                echo "[*] Found package: $pkg"
                mkdir -p "$OUT/apks/$pkg"
                while IFS= read -r p; do
                    [[ -z "$p" ]] && continue
                    base="$(basename "$p")"
                    echo "    Streaming $p"
                    pull_readonly "$p" "$OUT/apks/$pkg/$base" || true
                done <<< "$APK_PATHS"
            fi
        done

        echo "[*] Searching for LHDC / spatial audio libraries (read-only)..."
        LIB_FILES="$(su_exec "find /system /system_ext /vendor /product /apex -maxdepth 5 \( -iname '*lhdc*' -o -iname '*spatial*' \) -name '*.so' -type f 2>/dev/null" | tr -d '\r' || true)"
        echo "$LIB_FILES" > "$OUT/libs/lib_paths.txt"
        while IFS= read -r f; do
            [[ -z "$f" ]] && continue
            safe_name="$(echo "$f" | sed 's|^/||; s|/|__|g')"
            echo "    Streaming $f"
            pull_readonly "$f" "$OUT/libs/$safe_name" || true
        done <<< "$LIB_FILES"

        echo "[*] Searching for bluetooth audio configs (read-only)..."
        CFG_FILES="$(su_exec "find /vendor/etc /system/etc /odm/etc -maxdepth 3 \( -iname '*bluetooth*audio*.xml' -o -iname '*audio_policy*.xml' -o -iname '*lhdc*' -o -iname 'bt_stack.conf' \) -type f 2>/dev/null" | tr -d '\r' || true)"
        echo "$CFG_FILES" > "$OUT/configs/config_paths.txt"
        while IFS= read -r f; do
            [[ -z "$f" ]] && continue
            safe_name="$(echo "$f" | sed 's|^/||; s|/|__|g')"
            echo "    Streaming $f"
            pull_readonly "$f" "$OUT/configs/$safe_name" || true
        done <<< "$CFG_FILES"

        echo "[+] Read-only artifacts pulled to: $OUT"
        ;;

    *)
        echo "Usage:"
        echo "  $0 devices"
        echo "  $0 check-snoop [serial]"
        echo "  $0 snapshot <label: coloros|xiaomi> [serial]"
        echo "  $0 pull-artifacts <label: coloros|xiaomi> [serial]"
        ;;
esac
