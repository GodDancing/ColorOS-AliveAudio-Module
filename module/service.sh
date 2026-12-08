#!/system/bin/sh
MODDIR="${0%/*}"
CFG="$MODDIR/config.env"

# Wait for boot completion before restoring in-memory debug.* properties
while [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 1
done

if [ -f "$CFG" ]; then
    # shellcheck disable=SC1090
    . "$CFG"
    [ -n "${SPATIAL_MODE:-}" ] && setprop debug.oplus.spatial.mode "$SPATIAL_MODE"
    [ -n "${SPATIAL_DEVID:-}" ] && setprop debug.oplus.spatial.devid "$SPATIAL_DEVID"
    [ -n "${SPATIAL_GAIN:-}" ] && setprop debug.oplus.spatial.gain "$SPATIAL_GAIN"
fi
