#include "motionsensors.h"

#include <jni.h>
#include <mutex>

#include "libretro.h"

namespace {
std::mutex providerMutex;
JavaVM* javaVm = nullptr;
jobject provider = nullptr;
jmethodID setStateMethod = nullptr;
jmethodID getInputMethod = nullptr;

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

    std::lock_guard<std::mutex> lock(providerMutex);
    JNIEnv* env = getEnv();
    return env && env->CallBooleanMethod(provider, setStateMethod, jboolean(gyro), jboolean(enabled),
                                         jint(rate)) == JNI_TRUE;
}

float getSensorInput(unsigned port, unsigned id) {
    if (port != 0 || id > RETRO_SENSOR_GYROSCOPE_Z) return 0.0f;

    const bool gyro = id >= RETRO_SENSOR_GYROSCOPE_X;
    const unsigned axis = gyro ? id - RETRO_SENSOR_GYROSCOPE_X : id;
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
