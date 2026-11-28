#ifndef LIBRETRODROID_NATIVE_HOOKS_H
#define LIBRETRODROID_NATIVE_HOOKS_H

#include <stddef.h>
#include <stdint.h>

#include "libretro/libretro-common/include/libretro.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LibretroDroidNativeHooks {
    uint32_t struct_size;
    uint32_t reserved;
    void* userdata;
    void (*on_after_frame)(void* userdata);
    void (*on_after_reset)(void* userdata);
    void (*on_memory_map_changed)(void* userdata);
    void (*on_before_unload)(void* userdata);
} LibretroDroidNativeHooks;

__attribute__((visibility("default")))
void libretrodroid_set_native_hooks(const LibretroDroidNativeHooks* hooks);

__attribute__((visibility("default")))
size_t libretrodroid_get_memory_descriptors(struct retro_memory_descriptor* out_descs, size_t max_count);

__attribute__((visibility("default")))
void* libretrodroid_get_memory_data(unsigned id);

__attribute__((visibility("default")))
size_t libretrodroid_get_memory_size(unsigned id);

__attribute__((visibility("default")))
const char* libretrodroid_get_library_name(void);

__attribute__((visibility("default")))
const char* libretrodroid_get_library_version(void);

#ifdef __cplusplus
}
#endif

#endif // LIBRETRODROID_NATIVE_HOOKS_H
