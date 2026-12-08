#include <cstddef>
#include <cstdint>

enum audio_format_t : uint32_t {};

namespace android {
class OplusAudioPcmDump {
public:
    static void dumpPcm(const char* name, const void* buf, int size,
                        audio_format_t format, uint32_t sampleRate, uint32_t channels);
};

// Exact symbol match: _ZN7android17OplusAudioPcmDump7dumpPcmEPKcPKvi14audio_format_tjj
void OplusAudioPcmDump::dumpPcm(const char*, const void*, int,
                                audio_format_t, uint32_t, uint32_t) {
    // No-op stub: disables ColorOS debug PCM dumping cleanly.
}
} // namespace android

// Polyfill for LLVM libc++ >=19 std::__1::__hash_memory(const void*, size_t),
// required by ColorOS libspatializerRender.so but absent in Xiaomi's /vendor/lib64/libc++.so.
extern "C" size_t _ZNSt3__113__hash_memoryEPKvm(const void* ptr, size_t len) {
    const auto* bytes = static_cast<const uint8_t*>(ptr);
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ULL;
    }
    return static_cast<size_t>(hash);
}
