#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <sys/system_properties.h>
#include <vector>

#define LOG_TAG "OplusSpatialBridge"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// AOSP AIDL IEffect::Status layout on aarch64 (12 bytes trivial POD -> x0, x1)
struct EffectStatus {
    int32_t status;
    int32_t fmqConsumed;
    int32_t fmqProduced;
};

// Non-trivial ABI wrappers matching ARM64 AAPCS indirect return via x8
struct ScopedAStatusABI {
    void* ptr;
    ~ScopedAStatusABI() {}
};

struct SharedPtrABI {
    void* ptr;
    void* ctrl;
    ~SharedPtrABI() {}
};

// Standard AOSP hardware/audio_effect.h ABI (aarch64)
struct effect_uuid_s {
    uint32_t timeLow;
    uint16_t timeMid;
    uint16_t timeHiAndVersion;
    uint16_t clockSeq;
    uint8_t node[6];
};

// Oplus Spatializer Effect UUID: de4d6aaf-4e9d-473d-8168-4ce92d50a637
constexpr effect_uuid_s kOplusSpatUuid = {
    0xde4d6aaf, 0x4e9d, 0x473d, 0x8168, {0x4c, 0xe9, 0x2d, 0x50, 0xa6, 0x37}
};

struct audio_buffer_s {
    size_t frameCount;
    union {
        void* raw;
        float* f32;
        int32_t* s32;
        int16_t* s16;
        uint8_t* u8;
    };
};

struct buffer_provider_s {
    int32_t (*getBuffer)(void* cookie, audio_buffer_s* buffer);
    int32_t (*releaseBuffer)(void* cookie, audio_buffer_s* buffer);
    void* cookie;
};

struct buffer_config_s {
    audio_buffer_s buffer;
    uint32_t samplingRate;
    uint32_t channels;
    buffer_provider_s bufferProvider;
    uint8_t format;
    uint8_t accessMode;
    uint16_t mask;
};

struct effect_config_s {
    buffer_config_s inputCfg;
    buffer_config_s outputCfg;
};
static_assert(sizeof(effect_config_s) == 112, "effect_config_s must be 112 bytes on aarch64");

struct effect_param_s {
    int32_t status;
    uint32_t psize;
    uint32_t vsize;
    uint8_t data[64];
};

constexpr uint32_t kCmdInit = 0;
constexpr uint32_t kCmdSetConfig = 1;
constexpr uint32_t kCmdReset = 2;
constexpr uint32_t kCmdEnable = 3;
constexpr uint32_t kCmdDisable = 4;
constexpr uint32_t kCmdSetParam = 5;
constexpr uint32_t kCmdSetDevice = 8;

constexpr uint8_t kAudioFormatPcmFloat = 5;
constexpr uint8_t kAccessWrite = 1;
constexpr uint8_t kAccessRead = 2;
constexpr uint16_t kEffectConfigAll = 0x1F;
constexpr uint32_t kAudioDeviceOutBtA2dp = 0x80;
constexpr uint32_t kChannelMaskStereo = 0x00000003;
constexpr uint32_t kChannelMask714 = 0x0002d63f;

// Decoded from ColorOS /odm/lib64/soundfx/liboplus_spatializer.so
constexpr int32_t kParamHtMode = 1;
constexpr int32_t kParamHeadToStage = 6;
constexpr int32_t kParamOplusChannelCount = 0x100100ba;
constexpr int32_t kParamOplusProfile = 0x100100bb; // 0 = MUSIC, 1 = MOVIE
constexpr int32_t kParamOplusBtType = 0x100100c1;  // 0 = Galileo (Enco X3), 1 = Generic BT

constexpr size_t kCtxOffsetInEffectImpl = 0x158;
constexpr size_t kSetParamImplVtableSlot = 26;

struct RuntimePrefs {
    bool bypass = false;
    int profile = 0;       // 0 = music, 1 = movie
    int btType = 0;        // 0 = Galileo (Enco X3, dev_id=4), 1 = generic BT (dev_id=1)
    int gainDb = 0;        // 0, 3, 6 dB optional loudness compensation
    float gainLinear = 1.0f;
};

RuntimePrefs readRuntimePrefs() {
    RuntimePrefs p;
    char buf[PROP_VALUE_MAX] = {0};
    if (__system_property_get("debug.oplus.spatial.mode", buf) > 0) {
        if (std::strcmp(buf, "bypass") == 0 || std::strcmp(buf, "dolby") == 0) {
            p.bypass = true;
        } else if (std::strcmp(buf, "movie") == 0) {
            p.profile = 1;
        } else {
            p.profile = 0;
        }
    }
    buf[0] = '\0';
    if (__system_property_get("debug.oplus.spatial.devid", buf) > 0) {
        if (std::strcmp(buf, "1") == 0 || std::strcmp(buf, "bluetooth") == 0) {
            p.btType = 1;
        } else {
            p.btType = 0; // Galileo (4 or legacy 5)
        }
    }
    buf[0] = '\0';
    if (__system_property_get("debug.oplus.spatial.gain", buf) > 0) {
        if (std::strcmp(buf, "6") == 0) {
            p.gainDb = 6;
            p.gainLinear = 1.9952623f;
        } else if (std::strcmp(buf, "3") == 0) {
            p.gainDb = 3;
            p.gainLinear = 1.4125375f;
        } else {
            p.gainDb = 0;
            p.gainLinear = 1.0f;
        }
    }
    return p;
}

const char* modeName(const RuntimePrefs& p) {
    if (p.bypass) return "bypass";
    return (p.profile == 1) ? "movie" : "music";
}

// ---- Stock Xiaomi Dolby Spatializer (libswspatializeraidl_ext_dlb.so) ----
void* gDlbHandle = nullptr;
std::once_flag gDlbInitOnce;

using FnGetFrameSize = size_t (*)(const void*);
FnGetFrameSize gFnGetInputFrameSize = nullptr;
FnGetFrameSize gFnGetOutputFrameSize = nullptr;

void* dlbSym(const char* name) {
    std::call_once(gDlbInitOnce, []() {
        gDlbHandle = dlopen("/vendor/lib64/libswspatializeraidl_ext_dlb.so", RTLD_NOW | RTLD_LOCAL);
        if (!gDlbHandle) {
            gDlbHandle = dlopen("libswspatializeraidl_ext_dlb.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!gDlbHandle) {
            LOGE("Failed to dlopen libswspatializeraidl_ext_dlb.so: %s", dlerror());
        } else {
            LOGI("Loaded stock Dolby Spatializer libswspatializeraidl_ext_dlb.so");
            gFnGetInputFrameSize = reinterpret_cast<FnGetFrameSize>(
                dlsym(gDlbHandle, "_ZNK4aidl3qti7effects13EffectContext17getInputFrameSizeEv"));
            gFnGetOutputFrameSize = reinterpret_cast<FnGetFrameSize>(
                dlsym(gDlbHandle, "_ZNK4aidl3qti7effects13EffectContext18getOutputFrameSizeEv"));
        }
    });
    if (!gDlbHandle) return nullptr;
    return dlsym(gDlbHandle, name);
}

// ---- Head Tracking state captured via SpatializerEffectContext::setParamImpl ----
std::atomic<bool> gHtEnabled{false};
std::mutex gPoseMutex;
float gHeadPose[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
std::atomic<bool> gPoseDirty{false};

using FnSetParamImpl = int (*)(void*, int32_t, uint32_t, void*);
FnSetParamImpl gOrigSetParamImpl = nullptr;
void* gHookedVtable[36] = {nullptr};
std::mutex gVtableMutex;
bool gVtablePrepared = false;

int hookedSetParamImpl(void* self, int32_t paramId, uint32_t vsize, void* val) {
    if (val) {
        if (paramId == 1 && vsize >= 1) {
            int32_t mode = (vsize >= 4) ? *reinterpret_cast<const int32_t*>(val)
                                        : static_cast<int32_t>(*reinterpret_cast<const uint8_t*>(val));
            bool en = (mode != 0);
            if (gHtEnabled.exchange(en) != en) {
                LOGI("HeadTracking mode changed: mode=%d -> enabled=%d", mode, en ? 1 : 0);
            }
        } else if (paramId == 6 && vsize >= 24) {
            std::lock_guard<std::mutex> lk(gPoseMutex);
            std::memcpy(gHeadPose, val, 24);
            gPoseDirty.store(true, std::memory_order_release);
        }
    }
    return gOrigSetParamImpl ? gOrigSetParamImpl(self, paramId, vsize, val) : 0;
}

void installContextVtableHook(void* effectImplSelf) {
    if (!effectImplSelf) return;
    void* ctx = *reinterpret_cast<void**>(static_cast<char*>(effectImplSelf) + kCtxOffsetInEffectImpl);
    if (!ctx) return;

    void* origSym = dlbSym("_ZN4aidl3qti7effects24SpatializerEffectContext12setParamImplEijPv");
    if (!origSym) return;

    void** vptr = *reinterpret_cast<void***>(ctx);
    if (!vptr || vptr == &gHookedVtable[2]) return;
    if (vptr[kSetParamImplVtableSlot] != origSym) {
        LOGW("Unexpected vptr[%zu]=%p (expected %p)", kSetParamImplVtableSlot, vptr[kSetParamImplVtableSlot], origSym);
        return;
    }

    std::lock_guard<std::mutex> lk(gVtableMutex);
    if (!gVtablePrepared) {
        std::memcpy(gHookedVtable, vptr - 2, sizeof(gHookedVtable));
        gOrigSetParamImpl = reinterpret_cast<FnSetParamImpl>(origSym);
        gHookedVtable[2 + kSetParamImplVtableSlot] = reinterpret_cast<void*>(&hookedSetParamImpl);
        gVtablePrepared = true;
    }
    *reinterpret_cast<void***>(ctx) = &gHookedVtable[2];
    LOGI("Installed SpatializerEffectContext::setParamImpl vtable hook on ctx=%p", ctx);
}

// ---- Genuine ColorOS OplusEffectSpatializer (liboplus_spatializer.so + liboplus_spat_audiox.so) ----
struct OplusEffectEngine {
    void* libAudiox = nullptr;
    void* libSpat = nullptr;
    void* effectHandle = nullptr;
    bool initialized = false;
    bool failed = false;

    using FnLibCreate = int32_t (*)(const effect_uuid_s*, int32_t, int32_t, void**);
    using FnLibRelease = int32_t (*)(void*);
    using FnCmd = int32_t (*)(void*, uint32_t, uint32_t, void*, uint32_t*, void*);
    using FnProc = int32_t (*)(void*, audio_buffer_s*, audio_buffer_s*);

    FnLibCreate fnCreate = nullptr;
    FnLibRelease fnRelease = nullptr;
    FnCmd fnCommand = nullptr;
    FnProc fnProcess = nullptr;

    RuntimePrefs activePrefs;
    int configuredInCh = 0;
    int activeEffCh = 0;
    bool activeHtEnabled = false;
    int multiChHoldBlocks = 0;
    uint64_t prefCheckCounter = 0;
    uint64_t processCalls = 0;
    uint64_t failLogCounter = 0;
    std::string lastError;
    std::vector<float> scaledIn;

    bool loadLibrariesOnce() {
        if (libSpat) return true;
        if (failed) return false;

        // Preload dependencies in vendor namespace before liboplus_spatializer.so
        dlopen("/vendor/lib64/libc++_shared.so", RTLD_NOW | RTLD_GLOBAL);
        dlopen("/vendor/lib64/libstdc++.so", RTLD_NOW | RTLD_GLOBAL);
        libAudiox = dlopen("/vendor/lib64/liboplus_spat_audiox.so", RTLD_NOW | RTLD_GLOBAL);
        if (!libAudiox) {
            libAudiox = dlopen("liboplus_spat_audiox.so", RTLD_NOW | RTLD_GLOBAL);
        }
        if (!libAudiox) {
            const char* err = dlerror();
            lastError = std::string("dlopen liboplus_spat_audiox.so failed: ") + (err ? err : "unknown");
            LOGE("Failed: %s", lastError.c_str());
            failed = true;
            return false;
        }

        libSpat = dlopen("/vendor/lib64/soundfx/liboplus_spatializer.so", RTLD_NOW | RTLD_LOCAL);
        if (!libSpat) {
            libSpat = dlopen("liboplus_spatializer.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!libSpat) {
            const char* err = dlerror();
            lastError = std::string("dlopen liboplus_spatializer.so failed: ") + (err ? err : "unknown");
            LOGE("Failed: %s", lastError.c_str());
            failed = true;
            return false;
        }

        fnCreate = reinterpret_cast<FnLibCreate>(dlsym(libSpat, "OplusSpatializerLib_Create"));
        fnRelease = reinterpret_cast<FnLibRelease>(dlsym(libSpat, "OplusSpatializerLib_Release"));
        fnCommand = reinterpret_cast<FnCmd>(dlsym(libSpat, "OplusSpatializer_command"));
        fnProcess = reinterpret_cast<FnProc>(dlsym(libSpat, "OplusSpatializer_process"));

        if (!fnCreate || !fnCommand || !fnProcess) {
            LOGE("Missing OplusSpatializer symbols (create=%p cmd=%p proc=%p)", fnCreate, fnCommand, fnProcess);
            failed = true;
            return false;
        }
        LOGI("Loaded genuine ColorOS OplusEffectSpatializer (liboplus_spatializer.so + liboplus_spat_audiox.so)");
        return true;
    }

    int32_t sendParamInt(int32_t paramId, int32_t value) {
        if (!effectHandle || !fnCommand) return -1;
        effect_param_s p{};
        p.psize = sizeof(int32_t);
        p.vsize = sizeof(int32_t);
        std::memcpy(p.data, &paramId, sizeof(int32_t));
        std::memcpy(p.data + 4, &value, sizeof(int32_t));
        int32_t reply = 0;
        uint32_t replySize = sizeof(reply);
        return fnCommand(effectHandle, kCmdSetParam, 12 + 8, &p, &replySize, &reply);
    }

    int32_t sendParamFloats(int32_t paramId, const float* vals, size_t count) {
        if (!effectHandle || !fnCommand) return -1;
        effect_param_s p{};
        p.psize = sizeof(int32_t);
        p.vsize = static_cast<uint32_t>(count * sizeof(float));
        std::memcpy(p.data, &paramId, sizeof(int32_t));
        std::memcpy(p.data + 4, vals, count * sizeof(float));
        int32_t reply = 0;
        uint32_t replySize = sizeof(reply);
        return fnCommand(effectHandle, kCmdSetParam, 12 + 4 + p.vsize, &p, &replySize, &reply);
    }

    bool ensureInit(const RuntimePrefs& prefs, int hostInCh) {
        if (initialized && configuredInCh == hostInCh) {
            // Hot-switch profile / btType without tearing down effect!
            if (activePrefs.profile != prefs.profile) {
                sendParamInt(kParamOplusProfile, prefs.profile);
                LOGI("Hot-switched OplusEffectSpatializer profile -> %s (%d)", modeName(prefs), prefs.profile);
                activePrefs.profile = prefs.profile;
            }
            if (activePrefs.btType != prefs.btType) {
                sendParamInt(kParamOplusBtType, prefs.btType);
                LOGI("Hot-switched OplusEffectSpatializer btType -> %d (devid=%d)",
                     prefs.btType, prefs.btType == 0 ? 4 : 1);
                activePrefs.btType = prefs.btType;
            }
            activePrefs.gainDb = prefs.gainDb;
            activePrefs.gainLinear = prefs.gainLinear;
            return true;
        }
        if (failed) return false;
        if (!loadLibrariesOnce()) return false;

        if (effectHandle && fnRelease) {
            fnRelease(effectHandle);
            effectHandle = nullptr;
            initialized = false;
        }

        int32_t ret = fnCreate(&kOplusSpatUuid, 0, 0, &effectHandle);
        if (ret != 0 || !effectHandle) {
            LOGE("OplusSpatializerLib_Create failed: ret=%d", ret);
            failed = true;
            return false;
        }

        int32_t reply = 0;
        uint32_t replySize = sizeof(reply);

        ret = fnCommand(effectHandle, kCmdInit, 0, nullptr, &replySize, &reply);
        if (ret != 0) {
            LOGE("OplusSpatializer EFFECT_CMD_INIT failed: ret=%d reply=%d", ret, reply);
            failed = true;
            return false;
        }

        effect_config_s cfg{};
        cfg.inputCfg.samplingRate = 48000;
        cfg.inputCfg.channels = (hostInCh == 12) ? kChannelMask714 : kChannelMaskStereo;
        cfg.inputCfg.format = kAudioFormatPcmFloat;
        cfg.inputCfg.accessMode = kAccessRead;
        cfg.inputCfg.mask = kEffectConfigAll;

        cfg.outputCfg.samplingRate = 48000;
        cfg.outputCfg.channels = kChannelMaskStereo;
        cfg.outputCfg.format = kAudioFormatPcmFloat;
        cfg.outputCfg.accessMode = kAccessWrite;
        cfg.outputCfg.mask = kEffectConfigAll;

        replySize = sizeof(reply);
        ret = fnCommand(effectHandle, kCmdSetConfig, sizeof(cfg), &cfg, &replySize, &reply);
        if (ret != 0 || reply != 0) {
            LOGE("OplusSpatializer EFFECT_CMD_SET_CONFIG failed: ret=%d reply=%d", ret, reply);
            failed = true;
            return false;
        }

        uint32_t dev = kAudioDeviceOutBtA2dp;
        replySize = sizeof(reply);
        fnCommand(effectHandle, kCmdSetDevice, sizeof(dev), &dev, &replySize, &reply);

        sendParamInt(kParamOplusBtType, prefs.btType);
        sendParamInt(kParamOplusProfile, prefs.profile);
        sendParamInt(kParamOplusChannelCount, 2);
        activeEffCh = 2;

        bool ht = gHtEnabled.load();
        sendParamInt(kParamHtMode, ht ? 1 : 0);
        activeHtEnabled = ht;

        replySize = sizeof(reply);
        ret = fnCommand(effectHandle, kCmdEnable, 0, nullptr, &replySize, &reply);
        if (ret != 0 || reply != 0) {
            LOGE("OplusSpatializer EFFECT_CMD_ENABLE failed: ret=%d reply=%d", ret, reply);
            failed = true;
            return false;
        }

        activePrefs = prefs;
        configuredInCh = hostInCh;
        initialized = true;
        LOGI("Genuine ColorOS OplusEffectSpatializer initialized! mode=%s btType=%d (devid=%d) hostInCh=%d",
             modeName(prefs), prefs.btType, prefs.btType == 0 ? 4 : 1, hostInCh);
        return true;
    }

    void reset() {
        if (effectHandle && fnCommand) {
            int32_t reply = 0;
            uint32_t replySize = sizeof(reply);
            fnCommand(effectHandle, kCmdReset, 0, nullptr, &replySize, &reply);
        }
        multiChHoldBlocks = 0;
    }

    bool processAudio(float* in, float* out, int frames, int hostInCh, int hostOutCh) {
        if (frames <= 0 || hostInCh <= 0 || hostOutCh != 2) return false;

        if ((prefCheckCounter++ % 40) == 0 || !initialized) {
            RuntimePrefs latest = readRuntimePrefs();
            if (latest.bypass) {
                if (!activePrefs.bypass) {
                    LOGI("Runtime mode switched -> BYPASS (Stock Xiaomi Dolby)");
                    activePrefs.bypass = true;
                }
                return false;
            }
            activePrefs.bypass = false;
            if (!ensureInit(latest, hostInCh)) {
                if (failed && (failLogCounter++ % 50) == 0 && !lastError.empty()) {
                    LOGE("Init failed (fallback to Dolby): %s", lastError.c_str());
                }
                return false;
            }
        } else if (activePrefs.bypass) {
            return false;
        }

        // Auto-detect 2.0 stereo vs 5.1/7.1.4 surround
        int effCh = hostInCh;
        if (hostInCh > 2) {
            bool hasSurround = false;
            for (int f = 0; f < frames && !hasSurround; f += 4) {
                const float* fp = in + static_cast<size_t>(f) * hostInCh;
                for (int c = 2; c < hostInCh; ++c) {
                    if (fp[c] > 1e-5f || fp[c] < -1e-5f) {
                        hasSurround = true;
                        break;
                    }
                }
            }
            if (hasSurround) {
                multiChHoldBlocks = 60;
            } else if (multiChHoldBlocks > 0) {
                multiChHoldBlocks--;
            }
            effCh = (multiChHoldBlocks > 0) ? hostInCh : 2;
        }
        if (effCh != activeEffCh) {
            sendParamInt(kParamOplusChannelCount, effCh);
            activeEffCh = effCh;
        }

        bool ht = gHtEnabled.load();
        if (ht != activeHtEnabled) {
            sendParamInt(kParamHtMode, ht ? 1 : 0);
            activeHtEnabled = ht;
        }

        float pose[6] = {0};
        if (ht) {
            if (gPoseDirty.exchange(false, std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> lk(gPoseMutex);
                    std::memcpy(pose, gHeadPose, sizeof(pose));
                }
                sendParamFloats(kParamHeadToStage, pose, 6);
            } else {
                std::lock_guard<std::mutex> lk(gPoseMutex);
                std::memcpy(pose, gHeadPose, sizeof(pose));
            }
        }

        // Xiaomi HyperOS AudioFlinger SPATIALIZER thread applies a hardcoded -6 dB PortVol cut
        // (PortVol=-10 dB vs normal MIXER PortVol=-4 dB) expecting Dolby's +6 dB makeup gain.
        // Restore that exact +6.02 dB (2.0x) at the INPUT so ColorOS OplusEffectSpatializer
        // receives the true 1:1 signal level before its ALC/DRC/BRIR room model.
        constexpr float kXiaomiSpatializerHeadroomRestore = 1.9952623f; // +6.0 dB
        const size_t inSamples = static_cast<size_t>(frames) * hostInCh;
        if (scaledIn.size() < inSamples) {
            scaledIn.resize(inSamples);
        }
        for (size_t i = 0; i < inSamples; ++i) {
            float v = in[i] * kXiaomiSpatializerHeadroomRestore;
            if (v > 1.0f) v = 1.0f;
            else if (v < -1.0f) v = -1.0f;
            scaledIn[i] = v;
        }

        audio_buffer_s inBuf{};
        inBuf.frameCount = static_cast<size_t>(frames);
        inBuf.f32 = scaledIn.data();

        audio_buffer_s outBuf{};
        outBuf.frameCount = static_cast<size_t>(frames);
        outBuf.f32 = out;

        int32_t ret = fnProcess(effectHandle, &inBuf, &outBuf);
        if (ret != 0) {
            if ((processCalls % 500) == 0) {
                LOGW("OplusSpatializer_process returned %d", ret);
            }
            return false;
        }

        const float gain = activePrefs.gainLinear;
        if (gain > 1.001f) {
            const size_t outSamples = static_cast<size_t>(frames) * 2;
            for (size_t i = 0; i < outSamples; ++i) {
                float v = out[i] * gain;
                if (v > 0.90f) {
                    v = 0.90f + 0.10f * std::tanh((v - 0.90f) * 10.0f);
                } else if (v < -0.90f) {
                    v = -0.90f + 0.10f * std::tanh((v + 0.90f) * 10.0f);
                }
                out[i] = v;
            }
        }

        processCalls++;
        if (processCalls == 1 || (processCalls % 200) == 0) {
            LOGI("STATUS blocks=%llu mode=%s devid=%d gain=+%ddB ch=%d->%d ht=%d rv=%.3f,%.3f,%.3f",
                 static_cast<unsigned long long>(processCalls),
                 modeName(activePrefs), activePrefs.btType == 0 ? 4 : 1, activePrefs.gainDb,
                 hostInCh, activeEffCh, ht ? 1 : 0, pose[3], pose[4], pose[5]);
        }
        return true;
    }
};

std::mutex gEngineMutex;
OplusEffectEngine gOplus;

__attribute__((constructor))
void onBridgeLoaded() {
    LOGI("ColorOS Spatializer Bridge v0.11 loaded (OplusEffectSpatializer + -6dB PortVol restore)");
}

} // namespace

// ============================================================================
// Standard Android AIDL Effect C entry points (forwarded to stock Dolby lib)
// ============================================================================
extern "C" {

int createEffect(const void* implUuid, void* instanceSpp) {
    using Fn = int (*)(const void*, void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("createEffect"));
    return fn ? fn(implUuid, instanceSpp) : -1;
}

int destroyEffect(const void* instanceSp) {
    using Fn = int (*)(const void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("destroyEffect"));
    return fn ? fn(instanceSp) : -1;
}

int queryEffect(const void* implUuid, void* descriptor) {
    using Fn = int (*)(const void*, void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("queryEffect"));
    return fn ? fn(implUuid, descriptor) : -1;
}

} // extern "C"

// ============================================================================
// C++ ABI forwarders for libspatializeraidl.so -> libswspatializeraidl_ext.so
// ============================================================================
extern "C" {

void _ZN4aidl3qti7effects21SpatializerEffectImplC1Ev(void* self) {
    using Fn = void (*)(void*);
    if (auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImplC1Ev"))) {
        fn(self);
    }
}

void _ZN4aidl3qti7effects21SpatializerEffectImplC2Ev(void* self) {
    using Fn = void (*)(void*);
    if (auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImplC2Ev"))) {
        fn(self);
    }
}

ScopedAStatusABI _ZN4aidl3qti7effects21SpatializerEffectImpl13getDescriptorEPNS_7android8hardware5audio6effect10DescriptorE(void* self, void* desc) {
    using Fn = ScopedAStatusABI (*)(void*, void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl13getDescriptorEPNS_7android8hardware5audio6effect10DescriptorE"));
    return fn ? fn(self, desc) : ScopedAStatusABI{nullptr};
}

ScopedAStatusABI _ZN4aidl3qti7effects21SpatializerEffectImpl11commandImplENS_7android8hardware5audio6effect9CommandIdE(void* self, int cmd) {
    using Fn = ScopedAStatusABI (*)(void*, int);
    if (cmd == 0 || cmd == 2) { // START or RESET
        std::lock_guard<std::mutex> lk(gEngineMutex);
        if (gOplus.initialized) gOplus.reset();
    }
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl11commandImplENS_7android8hardware5audio6effect9CommandIdE"));
    return fn ? fn(self, cmd) : ScopedAStatusABI{nullptr};
}

SharedPtrABI _ZN4aidl3qti7effects21SpatializerEffectImpl13createContextERKNS_7android8hardware5audio6effect9Parameter6CommonEb(void* self, const void* common, bool processData) {
    using Fn = SharedPtrABI (*)(void*, const void*, bool);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl13createContextERKNS_7android8hardware5audio6effect9Parameter6CommonEb"));
    if (!fn) return SharedPtrABI{nullptr, nullptr};
    SharedPtrABI res = fn(self, common, processData);
    installContextVtableHook(self);
    return res;
}

int _ZN4aidl3qti7effects21SpatializerEffectImpl14releaseContextEv(void* self) {
    using Fn = int (*)(void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl14releaseContextEv"));
    return fn ? fn(self) : 0;
}

ScopedAStatusABI _ZN4aidl3qti7effects21SpatializerEffectImpl20setParameterSpecificERKNS_7android8hardware5audio6effect9Parameter8SpecificE(void* self, const void* specific) {
    using Fn = ScopedAStatusABI (*)(void*, const void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl20setParameterSpecificERKNS_7android8hardware5audio6effect9Parameter8SpecificE"));
    return fn ? fn(self, specific) : ScopedAStatusABI{nullptr};
}

ScopedAStatusABI _ZN4aidl3qti7effects21SpatializerEffectImpl20getParameterSpecificERKNS_7android8hardware5audio6effect9Parameter2IdEPNS7_8SpecificE(void* self, const void* id, void* specific) {
    using Fn = ScopedAStatusABI (*)(void*, const void*, void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl20getParameterSpecificERKNS_7android8hardware5audio6effect9Parameter2IdEPNS7_8SpecificE"));
    return fn ? fn(self, id, specific) : ScopedAStatusABI{nullptr};
}

int _ZN4aidl3qti7effects24SpatializerEffectContext15setOutputDeviceERKNSt3__16vectorINS_7android5media5audio6common22AudioDeviceDescriptionENS3_9allocatorIS9_EEEE(void* self, const void* devices) {
    using Fn = int (*)(void*, const void*);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects24SpatializerEffectContext15setOutputDeviceERKNSt3__16vectorINS_7android5media5audio6common22AudioDeviceDescriptionENS3_9allocatorIS9_EEEE"));
    return fn ? fn(self, devices) : 0;
}

EffectStatus _ZN4aidl3qti7effects21SpatializerEffectImpl17effectProcessImplEPfS3_i(void* self, float* in, float* out, int samples) {
    if (self && in && out && samples > 0) {
        void* ctx = *reinterpret_cast<void**>(static_cast<char*>(self) + kCtxOffsetInEffectImpl);
        if (!gFnGetInputFrameSize) {
            dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl17effectProcessImplEPfS3_i");
        }
        int inCh = 2;
        int outCh = 2;
        if (ctx && gFnGetInputFrameSize && gFnGetOutputFrameSize) {
            size_t inFs = gFnGetInputFrameSize(ctx);
            size_t outFs = gFnGetOutputFrameSize(ctx);
            if (inFs >= 4 && (inFs % 4) == 0) inCh = static_cast<int>(inFs / 4);
            if (outFs >= 4 && (outFs % 4) == 0) outCh = static_cast<int>(outFs / 4);
        }
        if (inCh > 0 && outCh == 2 && (samples % inCh) == 0) {
            int frames = samples / inCh;
            int outSamples = frames * outCh;
            std::lock_guard<std::mutex> lk(gEngineMutex);
            if (gOplus.processAudio(in, out, frames, inCh, outCh)) {
                return EffectStatus{0, samples, outSamples};
            }
        }
    }
    using Fn = EffectStatus (*)(void*, float*, float*, int);
    auto fn = reinterpret_cast<Fn>(dlbSym("_ZN4aidl3qti7effects21SpatializerEffectImpl17effectProcessImplEPfS3_i"));
    if (fn) return fn(self, in, out, samples);
    return EffectStatus{-4, 0, 0};
}

} // extern "C"
