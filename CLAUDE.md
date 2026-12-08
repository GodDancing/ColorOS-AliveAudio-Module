# CLAUDE.md — ColorOS-AliveAudio-Module (ColorOS空间音频挂载模块)

## Overview
100% reversible KernelSU / Magisk module that bridges Xiaomi HyperOS (Android 17 / AIDL Audio HAL) `miSpatializer` to ColorOS `OplusEffectSpatializer` (`liboplus_spatializer.so` + `liboplus_spat_audiox.so` + `/odm/etc/spatializer/*.bin`), with an offline KernelSU WebUI.

## Key Commands
- Build native bridge & package zip: `./native/build.sh` (requires Android NDK)
- Bootstrap / check environment: `./setup.sh`
- Read-only device capture helper: `./scripts/capture.sh snapshot <label> [serial]`
- Parse HCI btsnoop logs: `python3 ./scripts/parse_btsnoop.py <btsnoop_hci.log>`

## Architecture & Key Files
- `native/swspatializer_bridge.cpp`: ARM64 AIDL bridge replacing `/vendor/lib64/libswspatializeraidl_ext.so`, forwarding control/fallback to `libswspatializeraidl_ext_dlb.so`, hooking head-tracking (`paramId=1`, `paramId=6`), applying +6 dB input gain compensation, and watching `/dev/oplus_spatializer.conf` for hot-switching.
- `native/oplus_pcmdump_stub.cpp`: Compatibility stubs (`libstdc++.so` / pcmdump symbols).
- `module/customize.sh` & `module/service.sh`: Installation backup & boot-time config restore.
- `module/webroot/index.html`: Offline KernelSU WebUI (5 diagnostics + hot-switch).
- `module/system/`: Overlay binaries (`.so` and `.bin`).
- `scripts/`: Read-only ADB capture and HCI btsnoop analysis utilities.
