#include "motionsensors.h"

#include <jni.h>
#include <atomic>
#include <cmath>
#include <mutex>

#include "libretro.h"
#include "libretrodroid.h"

namespace {
std::mutex providerMutex;
JavaVM* javaVm = nullptr;
jobject provider = nullptr;
jmethodID setStateMethod = nullptr;
jmethodID getInputMethod = nullptr;

// When set, the accelerometer reads the right stick of port 0 instead of the device sensor:
// for devices without one, or players who prefer a controller. Java decides when it applies.
std::atomic<bool> stickFallback { false };

// Full stick deflection tilts by about 35 degrees, plenty for MBC7 and GBA tilt games.
constexpr float STICK_MAX_G = 0.57f;

float stickAccelerometer(unsigned axis) {
    if (axis == 2) {
        const float x = stickAccelerometer(0);
        const float y = stickAccelerometer(1);
        const float rest = 1.0f - x * x - y * y;
        return rest > 0.0f ? std::sqrt(rest) : 0.0f;
    }
    auto& droid = libretrodroid::LibretroDroid::getInstance();
    const int16_t raw = droid.readInputState(
        0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT,
        axis == 0 ? RETRO_DEVICE_ID_ANALOG_X : RETRO_DEVICE_ID_ANALOG_Y);
    const float value = static_cast<float>(raw) / 32767.0f;
    // Accelerometer axes are screen right and screen up; stick Y grows downward.
    // Pushing the stick toward a side tilts that side down, so gravity points that way.
    return (axis == 0 ? -value : value) * STICK_MAX_G;
}

// The Android renderers enter Libretro from Java-managed threads.
JNIEnv* getEnv() {
    JNIEnv* env = nullptr;
    if (provider && javaVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    return nullptr;
}

bool setSensorState(unsigned port, retro_sensor_action action, unsigned rate) {
    if (port != 0) return false;

    bool gyro;
    bool enabled;
    switch (action) {
        case RETRO_SENSOR_ACCELEROMETER_ENABLE:
        case RETRO_SENSOR_ACCELEROMETER_DISABLE:
            gyro = false;
            enabled = action == RETRO_SENSOR_ACCELEROMETER_ENABLE;
            break;
        case RETRO_SENSOR_GYROSCOPE_ENABLE:
        case RETRO_SENSOR_GYROSCOPE_DISABLE:
            gyro = true;
            enabled = action == RETRO_SENSOR_GYROSCOPE_ENABLE;
            break;
        default:
            return false;
    }

    if (!gyro && stickFallback.load(std::memory_order_relaxed)) return true;

    std::lock_guard<std::mutex> lock(providerMutex);
    JNIEnv* env = getEnv();
    return env && env->CallBooleanMethod(provider, setStateMethod, jboolean(gyro), jboolean(enabled),
                                         jint(rate)) == JNI_TRUE;
}

float getSensorInput(unsigned port, unsigned id) {
    if (port != 0 || id > RETRO_SENSOR_GYROSCOPE_Z) return 0.0f;

    const bool gyro = id >= RETRO_SENSOR_GYROSCOPE_X;
    const unsigned axis = gyro ? id - RETRO_SENSOR_GYROSCOPE_X : id;
    if (!gyro && stickFallback.load(std::memory_order_relaxed)) return stickAccelerometer(axis);
    std::lock_guard<std::mutex> lock(providerMutex);
    JNIEnv* env = getEnv();
    return env ? env->CallFloatMethod(provider, getInputMethod, jboolean(gyro), jint(axis)) : 0.0f;
}
} // namespace

bool getMotionSensorInterface(retro_sensor_interface* sensorInterface) {
    std::lock_guard<std::mutex> lock(providerMutex);
    if (!provider || !sensorInterface) return false;

    *sensorInterface = {setSensorState, getSensorInput};
    return true;
}

extern "C" JNIEXPORT void JNICALL
Java_com_omnidroid_libretrodroid_LibretroDroid_setMotionSensorProvider(
    JNIEnv* env, jclass, jobject sensorProvider
) {
    std::lock_guard<std::mutex> lock(providerMutex);
    env->DeleteGlobalRef(provider);
    provider = nullptr;
    if (!sensorProvider || env->GetJavaVM(&javaVm) != JNI_OK) return;

    jclass providerClass = env->GetObjectClass(sensorProvider);
    setStateMethod = env->GetMethodID(providerClass, "setSensorState", "(ZZI)Z");
    if (!setStateMethod) return;
    getInputMethod = env->GetMethodID(providerClass, "getSensorInput", "(ZI)F");
    if (!getInputMethod) return;
    provider = env->NewGlobalRef(sensorProvider);
}

extern "C" JNIEXPORT void JNICALL
Java_com_omnidroid_libretrodroid_LibretroDroid_setMotionStickFallback(JNIEnv*, jclass, jboolean enabled) {
    stickFallback.store(enabled == JNI_TRUE, std::memory_order_relaxed);
}
