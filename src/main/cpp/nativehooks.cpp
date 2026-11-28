#include "nativehooks.h"
#include "environment.h"
#include "libretrodroid.h"

#include <cstring>
#include <mutex>

namespace libretrodroid {

namespace {
std::mutex g_hooksMutex;
LibretroDroidNativeHooks g_hooks{};
}

void notifyAfterFrameHook() {
    LibretroDroidNativeHooks copy{};
    {
        std::lock_guard<std::mutex> lock(g_hooksMutex);
        copy = g_hooks;
    }
    if (copy.on_after_frame) {
        copy.on_after_frame(copy.userdata);
    }
}

void notifyAfterResetHook() {
    LibretroDroidNativeHooks copy{};
    {
        std::lock_guard<std::mutex> lock(g_hooksMutex);
        copy = g_hooks;
    }
    if (copy.on_after_reset) {
        copy.on_after_reset(copy.userdata);
    }
}

void notifyMemoryMapChangedHook() {
    LibretroDroidNativeHooks copy{};
    {
        std::lock_guard<std::mutex> lock(g_hooksMutex);
        copy = g_hooks;
    }
    if (copy.on_memory_map_changed) {
        copy.on_memory_map_changed(copy.userdata);
    }
}

void notifyBeforeUnloadHook() {
    LibretroDroidNativeHooks copy{};
    {
        std::lock_guard<std::mutex> lock(g_hooksMutex);
        copy = g_hooks;
    }
    if (copy.on_before_unload) {
        copy.on_before_unload(copy.userdata);
    }
}

} // namespace libretrodroid

extern "C" {

void libretrodroid_set_native_hooks(const LibretroDroidNativeHooks* hooks) {
    std::lock_guard<std::mutex> lock(libretrodroid::g_hooksMutex);
    std::memset(&libretrodroid::g_hooks, 0, sizeof(libretrodroid::g_hooks));
    if (hooks && hooks->struct_size >= sizeof(uint32_t)) {
        const size_t copySize = hooks->struct_size < sizeof(libretrodroid::g_hooks)
            ? hooks->struct_size
            : sizeof(libretrodroid::g_hooks);
        std::memcpy(&libretrodroid::g_hooks, hooks, copySize);
        libretrodroid::g_hooks.struct_size = static_cast<uint32_t>(copySize);
    }
}

size_t libretrodroid_get_memory_descriptors(struct retro_memory_descriptor* out_descs, size_t max_count) {
    return Environment::getInstance().copyMemoryDescriptors(out_descs, max_count);
}

void* libretrodroid_get_memory_data(unsigned id) {
    return libretrodroid::LibretroDroid::getInstance().getCoreMemoryData(id);
}

size_t libretrodroid_get_memory_size(unsigned id) {
    return libretrodroid::LibretroDroid::getInstance().getCoreMemorySize(id);
}

const char* libretrodroid_get_library_name(void) {
    return libretrodroid::LibretroDroid::getInstance().getCoreLibraryName().c_str();
}

const char* libretrodroid_get_library_version(void) {
    return libretrodroid::LibretroDroid::getInstance().getCoreLibraryVersion().c_str();
}

}
