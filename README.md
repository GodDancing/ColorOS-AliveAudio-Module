# ColorOS空间音频挂载模块 (`ColorOS-AliveAudio-Module`)

100% 可逆的 **KernelSU / Magisk 模块**（当前版本 `v0.11-webui`），用于将小米 HyperOS（Android 17 / AIDL Audio HAL）的内置 `miSpatializer` 桥接到 **ColorOS 正版 `OplusEffectSpatializer` 算法库**（`liboplus_spatializer.so` + `liboplus_spat_audiox.so` + `/odm/etc/spatializer/*.bin`），并附带离线 **KernelSU WebUI** 诊断与热切换面板。

> **配套项目**：建议配合 **[OppoPods-HiRes空间音频同开 (`OppoPods-HiRes-AliveAudio`)](https://github.com/GodDancing/OppoPods-HiRes-AliveAudio)** 使用，实现 LHDC V5 Hi-Res + 手机端空间音频（Alive Audio）+ 100Hz 头部追踪同时开启。

停用或卸载本模块后，系统将 100% 无痕恢复为小米原生 Dolby Spatializer。

> [!NOTE]
> **专有二进制文件说明**：本仓库 `module/system/` 目录下包含从设备提取的 ColorOS / Dolby 专有二进制文件（`.so` 与 `.bin`），仅用于跨设备兼容性研究与模块化挂载测试，其版权归原厂商所有；本仓库其余自研 C++ 桥接代码、脚本与 WebUI 采用 GPL-3.0 协议开源。

---

## 工作原理与架构

```text
Android AudioFlinger (SPATIALIZER 线程, 12ch 7.1.4 / 2ch Stereo, PortVol -6 dB)
        │
        ▼
/vendor/lib64/soundfx/libspatializeraidl.so (小米原厂 AIDL 入口，不改动)
        │ DT_NEEDED
        ▼
/vendor/lib64/libswspatializeraidl_ext.so   ◀── 本模块替换的 C++ 桥接库 (swspatializer_bridge.cpp)
        │                                       ├─ 控制/fallback 转发给改名保留的原厂库 libswspatializeraidl_ext_dlb.so
        │                                       ├─ Vtable Hook 捕获头追开关 (paramId=1) 与 6-DoF headToStage (paramId=6)
        │                                       ├─ 输入端 +6.0 dB (1.995x) 补偿小米 SPATIALIZER 线程的 -6 dB PortVol 衰减
        │                                       ├─ 支持 2ch / 12ch 自动识别与 Planar ↔ Interleaved 格式转换
        │                                       └─ 实时读取 /dev/oplus_spatializer.conf 实现免重启热切换
        ▼
/vendor/lib64/liboplus_spatializer.so       ◀── ColorOS 正版 AOSP 音频效果库 (UUID: de4d6aaf-4e9d-473d-8168-4ce92d50a637)
        │
        ▼
/vendor/lib64/liboplus_spat_audiox.so       ◀── ColorOS 正版纯 C 空间音频渲染引擎
        │ 读取 HRTF / 房间声学模型
        ▼
/odm/etc/spatializer/*.bin                  ◀── 10 个模型文件 (HP_{MUSIC,MOVIE}_{ANALOG,BLUETOOTH,DIGITAL,GALILEO}.bin + ROOMMODEL)
```

---

## 核心特性

- **真 ColorOS 算法**：使用从 ColorOS 设备提取的正版 `liboplus_spatializer.so` + `liboplus_spat_audiox.so` 与 419 KB 完整房间模型，并传递正确厂商参数（`0x100100bb` 场景：`0`=MUSIC / `1`=MOVIE；`0x100100c1` 设备：`0`=Galileo/Enco X3 `dev_id=4` / `1`=通用蓝牙 `dev_id=1`；`0x100100ba` 声道数自动适配）。
- **原生响度与声场还原**：小米 `AudioFlinger` 的 `SPATIALIZER` 线程固定比普通 `MIXER` 线程低 `-6 dB`（`PortVol -10 dB` vs `-4 dB`）。桥接层在送入 `OplusSpatializer_process` 前精确补回 `+6.0 dB`（`1.9952623f`），让默认 `0 dB` 增益下即可还原 ColorOS 原生响度与 ALC 动态；同时提供 `+3 dB` / `+6 dB` 可选软限幅增益。
- **100Hz 头部追踪透传**：通过 Hook `SpatializerEffectContext::setParamImpl`（vtable slot 26）实时捕获 `headToStage` 六维姿态向量并送入 ColorOS 渲染器。
- **自包含依赖，无升级陷阱**：`libc++_shared.so` 与轻量 `libstdc++.so` 桩库直接静态打包在模块的 `system/vendor/lib64/` 中，避免 KernelSU 覆盖升级时漏装依赖导致 `dlopen` 失败。
- **离线 KernelSU WebUI**：内置单页控制与诊断面板（`module/webroot/index.html`），支持：
  1. 5 项实时状态诊断（模块文件完整性、库加载、算法运行心跳与单帧耗时、头追状态、当前参数）。
  2. 免重启热切换：引擎切换（OPPO 空间音频 / 退回小米原生杜比）、声学模式（音乐 / 电影）、设备模型（Galileo Enco X3 / 通用蓝牙）、输出增益（`0 dB` / `+3 dB` / `+6 dB`）。

---

## 目录结构

```text
magisk_oplus_spatializer/
├── README.md                              # 本说明文档
├── oplus_spatializer_bridge_magisk.zip    # 编译打包好的可刷入 KernelSU / Magisk 模块包
├── native/
│   ├── swspatializer_bridge.cpp           # C++ ARM64 AIDL 桥接层源码（核心）
│   ├── oplus_pcmdump_stub.cpp             # liboplus_spatializer.so 所需符号桩与 libstdc++.so 桩源码
│   └── build.sh                           # 使用 Android NDK 编译 .so 并自动打包 zip 的脚本
└── module/
    ├── module.prop                        # 模块元数据（v0.11-webui）
    ├── customize.sh                       # 刷入脚本：自动备份原厂 libswspatializeraidl_ext.so 为 *_dlb.so 并校验依赖
    ├── service.sh                         # 开机服务脚本：恢复持久化配置到 /dev/oplus_spatializer.conf
    ├── webroot/
    │   └── index.html                     # KernelSU WebUI 诊断与热切换控制面板
    └── system/
        ├── odm/etc/spatializer/           # 10 个 ColorOS HRTF 与房间声学模型 (.bin)
        └── vendor/lib64/                  # 桥接库、ColorOS 算法库及自包含 C++ 运行时依赖
```

---

## 安装、使用与卸载

### 安装
1. 将 `oplus_spatializer_bridge_magisk.zip` 复制到手机本地存储。
2. 在 **KernelSU / Magisk Manager** 中选择「从本地安装」并刷入该 zip。
3. 重启手机。
4. 配合本工作区的修改版 **OppoPods**（开启 Hi-Res + 手机端空间音频）使用。

### WebUI 诊断与热切换
- 在 KernelSU Manager 中点击本模块的 **WebUI** 按钮即可打开控制面板，实时查看 `OplusSpatialBridge` / `OplusEffectSpatializer` / `oplus_spat_audiox` 日志状态，并热切换模式或临时回退小米原生杜比做 A/B 对比。

### 卸载（100% 可逆）
- 在 KernelSU / Magisk Manager 中禁用或卸载本模块并重启，即可 100% 恢复系统原生 Dolby Spatializer，不留任何系统分区残留。

---

## 重新编译与打包（开发者）

本机已配置 Android NDK 时，直接运行：

```bash
cd magisk_oplus_spatializer/native
./build.sh
```

脚本会自动编译 `libswspatializeraidl_ext.so` 等二进制，组装 `module/system/` 下的依赖与模型文件，并重新生成 `magisk_oplus_spatializer/oplus_spatializer_bridge_magisk.zip`。
