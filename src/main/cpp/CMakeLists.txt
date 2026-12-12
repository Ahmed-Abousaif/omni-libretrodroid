cmake_minimum_required(VERSION 3.13.2)

# now build app's shared lib
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17 -Wall")
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)


add_definitions("-DVFS_FRONTEND -DHAVE_STRL")

# Let's include oboe
set (OBOE_DIR oboe)
add_subdirectory (${OBOE_DIR} oboe)
include_directories (${OBOE_DIR}/include)
include_directories (${OBOE_DIR}/src)

# SoundTouch 2.3.3 (LGPL-2.1). Float samples, no command-line utility.
set(SOUNDSTRETCH OFF CACHE BOOL "" FORCE)
set(SOUNDTOUCH_DLL OFF CACHE BOOL "" FORCE)
set(INTEGER_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(soundtouch)
set_target_properties(SoundTouch PROPERTIES POSITION_INDEPENDENT_CODE ON)

include_directories("libretro/libretro-common/include")

set (LIBRETRO_COMMON
        libretro/libretro-common/vfs/vfs_implementation.c
        libretro/libretro-common/string/stdstring.c
        libretro/libretro-common/encodings/encoding_utf.c
        libretro/libretro-common/file/file_path.c
        libretro/libretro-common/time/rtime.c
)

add_library(libretrodroid SHARED
        libretrodroidjni.h
        libretrodroidjni.cpp
        libretrodroid.h
        libretrodroid.cpp
        log.h
        core.h
        core.cpp
        video.h
        video.cpp
        immersivemode.h
        immersivemode.cpp
        videolayout.h
        videolayout.cpp
        renderers/renderer.h
        renderers/renderer.cpp
        renderers/es3/es3utils.h
        renderers/es3/es3utils.cpp
        renderers/es3/framebufferrenderer.h
        renderers/es3/framebufferrenderer.cpp
        renderers/es2/imagerendereres2.h
        renderers/es2/imagerendereres2.cpp
        renderers/es3/imagerendereres3.h
        renderers/es3/imagerendereres3.cpp
        audio.h
        audio.cpp
        handheldaudio.cpp
        stats.h
        stats.cpp
        resamplers/linearresampler.h
        resamplers/linearresampler.cpp
        resamplers/gameboyfilter.cpp
        resamplers/streamresampler.cpp
        fpssync.h
        fpssync.cpp
        environment.h
        environment.cpp
        motionsensors.cpp
        input.h
        input.cpp
        shadermanager.h
        shadermanager.cpp
        rumble.h
        rumble.cpp
        rumblestate.h
        rumblestate.cpp
        utils/javautils.h
        utils/javautils.cpp
        utils/utils.cpp
        utils/utils.h
        utils/jnistring.h
        utils/jnistring.cpp
        utils/libretrodroidexception.h
        utils/libretrodroidexception.cpp
        utils/rect.h
        utils/rect.cpp
        utils/adpf.h
        utils/adpf.cpp
        errorcodes.h
        errorcodes.cpp
        vfs/vfs.h
        vfs/vfs.cpp
        vfs/vfsfile.h
        vfs/vfsfile.cpp
        vfs/fdwrapper.h
        vfs/fdwrapper.cpp
        microphone/microphone.h
        microphone/microphone.cpp
        microphone/microphoneinterface.h
        microphone/microphoneinterface.cpp
        vulkan/vulkanshaders.h
        vulkan/vulkancontext.h
        vulkan/vulkancontext.cpp
        renderers/vulkan/vulkaneffects.h
        renderers/vulkan/vulkaneffects.cpp
        renderers/vulkan/vulkanrenderer.h
        renderers/vulkan/vulkanrenderer.cpp
        nativehooks.h
        nativehooks.cpp
        ${LIBRETRO_COMMON}
)

# Optimize for speed, not size: the resamplers, audio filters and pixel conversion run every frame.
# This applies to every build type (Gradle builds release as RelWithDebInfo), so debug builds stay fast too.
# Support 16k pages for Android 15, LTO, and dead section stripping.
target_compile_options(libretrodroid PRIVATE -O2 -flto)
target_link_options(libretrodroid PRIVATE "-Wl,-z,max-page-size=16384" -flto -Wl,--gc-sections -Wl,--exclude-libs,ALL)

# add lib dependencies
target_link_libraries(libretrodroid
                      android
                      log 
                      EGL
                      oboe
                      GLESv3
                      vulkan
                      SoundTouch
)
