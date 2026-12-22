/*
 *     Copyright (C) 2021  Filippo Scognamiglio
 *
 *     This program is free software: you can redistribute it and/or modify
 *     it under the terms of the GNU General Public License as published by
 *     the Free Software Foundation, either version 3 of the License, or
 *     (at your option) any later version.
 *
 *     This program is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU General Public License for more details.
 *
 *     You should have received a copy of the GNU General Public License
 *     along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <EGL/egl.h>

#include <memory>
#include <string>
#include <vector>
#include <unordered_set>
#include <mutex>
#include <optional>

#include "libretrodroid.h"
#include "log.h"
#include "core.h"
#include "audio.h"
#include "video.h"
#include "renderers/renderer.h"
#include "fpssync.h"
#include "input.h"
#include "rumble.h"
#include "shadermanager.h"
#include "stats.h"
#include "utils/javautils.h"
#include "errorcodes.h"
#include "environment.h"
#include "textinput/textinput.h"

extern "C" JNIEXPORT jobject JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_getTextInputRequest(
    JNIEnv* env, jclass) {
    auto request = TextInput::instance().getRequest();
    if (!request) return nullptr;
    jclass type = env->FindClass("com/omnidroid/libretrodroid/TextInputRequest");
    if (!type) return nullptr;
    jmethodID constructor = env->GetMethodID(type, "<init>", "(JLjava/lang/String;I)V");
    if (!constructor) return nullptr;
    jstring text = env->NewString(reinterpret_cast<const jchar*>(request->text.data()), request->text.size());
    jobject result = env->NewObject(type, constructor, jlong(request->session), text, jint(request->maxLength));
    env->DeleteLocalRef(text);
    env->DeleteLocalRef(type);
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_updateTextInput(
    JNIEnv* env, jclass, jlong session, jstring text, jboolean confirmed) {
    if (!text) return false;
    const jchar* chars = env->GetStringChars(text, nullptr);
    if (!chars) return false;
    std::u16string value;
    const jsize length = env->GetStringLength(text);
    for (jsize i = 0; i < length; ++i) value.push_back(chars[i]);
    env->ReleaseStringChars(text, chars);
    return TextInput::instance().update(uint64_t(session), std::move(value), confirmed);
}
#include "renderers/es3/framebufferrenderer.h"
#include "renderers/es2/imagerendereres2.h"
#include "renderers/es3/imagerendereres3.h"
#include "utils/jnistring.h"
#include "utils/adpf.h"

#include "utils/utils.h"
#include "../../libretro-common/include/libretro.h"
#include "utils/libretrodroidexception.h"

namespace libretrodroid {

extern "C" {

JNIEXPORT jint JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_availableDisks(
    JNIEnv* env,
    jclass obj
) {
    return LibretroDroid::getInstance().availableDisks();
}

JNIEXPORT jint JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_currentDisk(
    JNIEnv* env,
    jclass obj
) {
    return LibretroDroid::getInstance().currentDisk();
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_changeDisk(
    JNIEnv* env,
    jclass obj,
    jint index
) {
    return LibretroDroid::getInstance().changeDisk(index);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_updateVariable(
    JNIEnv* env,
    jclass obj,
    jobject variable
) {
    Variable v = JavaUtils::variableFromJava(env, variable);
    Environment::getInstance().updateVariable(v.key, v.value);
}

JNIEXPORT jobjectArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_getVariables(
    JNIEnv* env,
    jclass obj
) {
    jclass variableClass = env->FindClass("com/omnidroid/libretrodroid/Variable");
    jmethodID variableMethodID = env->GetMethodID(variableClass, "<init>", "()V");

    auto variables = Environment::getInstance().getVariables();
    jobjectArray result = env->NewObjectArray(variables.size(), variableClass, nullptr);

    for (int i = 0; i < variables.size(); i++) {
        jobject jVariable = env->NewObject(variableClass, variableMethodID);

        jfieldID jKeyField = env->GetFieldID(variableClass, "key", "Ljava/lang/String;");
        jfieldID jValueField = env->GetFieldID(variableClass, "value", "Ljava/lang/String;");
        jfieldID jDescriptionField = env->GetFieldID(
            variableClass,
            "description",
            "Ljava/lang/String;"
        );

        env->SetObjectField(jVariable, jKeyField, env->NewStringUTF(variables[i].key.data()));
        env->SetObjectField(jVariable, jValueField, env->NewStringUTF(variables[i].value.data()));
        env->SetObjectField(
            jVariable,
            jDescriptionField,
            env->NewStringUTF(variables[i].description.data()));

        env->SetObjectArrayElement(result, i, jVariable);
    }
    return result;
}

JNIEXPORT jobjectArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_getControllers(
    JNIEnv* env,
    jclass obj
) {
    jclass variableClass = env->FindClass("[Lcom/omnidroid/libretrodroid/Controller;");

    auto controllers = Environment::getInstance().getControllers();
    jobjectArray result = env->NewObjectArray(controllers.size(), variableClass, nullptr);

    for (int i = 0; i < controllers.size(); i++) {
        jclass variableClass2 = env->FindClass("com/omnidroid/libretrodroid/Controller");
        jobjectArray controllerArray = env->NewObjectArray(
            controllers[i].size(),
            variableClass2,
            nullptr
        );
        jmethodID variableMethodID = env->GetMethodID(variableClass2, "<init>", "()V");

        for (int j = 0; j < controllers[i].size(); j++) {
            jobject jController = env->NewObject(variableClass2, variableMethodID);

            jfieldID jIdField = env->GetFieldID(variableClass2, "id", "I");
            jfieldID jDescriptionField = env->GetFieldID(
                variableClass2,
                "description",
                "Ljava/lang/String;"
            );

            env->SetIntField(jController, jIdField, (int) controllers[i][j].id);
            env->SetObjectField(
                jController,
                jDescriptionField,
                env->NewStringUTF(controllers[i][j].description.data()));

            env->SetObjectArrayElement(controllerArray, j, jController);
        }

        env->SetObjectArrayElement(result, i, controllerArray);
    }
    return result;
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setControllerType(
    JNIEnv* env,
    jclass obj,
    jint port,
    jint type
) {
    LibretroDroid::getInstance().setControllerType(port, type);
}

JNIEXPORT jboolean JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_unserializeState(
    JNIEnv* env,
    jclass obj,
    jbyteArray state
) {
    try {
        jboolean isCopy = JNI_FALSE;
        jbyte* data = env->GetByteArrayElements(state, &isCopy);
        jsize size = env->GetArrayLength(state);

        bool result = LibretroDroid::getInstance().unserializeState(data, size);
        env->ReleaseByteArrayElements(state, data, JNI_ABORT);

        return result ? JNI_TRUE : JNI_FALSE;

    } catch (std::exception &exception) {
        LOGE("Error in unserializeState: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_SERIALIZATION);
        return JNI_FALSE;
    }
}

JNIEXPORT jbyteArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_serializeState(
    JNIEnv* env,
    jclass obj
) {
    try {
        auto [data, size] = LibretroDroid::getInstance().serializeState();
        if (data == nullptr || size == 0) {
            return nullptr;
        }

        jbyteArray result = env->NewByteArray(size);
        if (result != nullptr) {
            env->SetByteArrayRegion(result, 0, size, data);
        }
        delete[] data;

        return result;

    } catch (std::exception &exception) {
        LOGE("Error in serializeState: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_SERIALIZATION);
    }

    return nullptr;
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setCheat(
    JNIEnv* env,
    jclass obj,
    jint index,
    jboolean enabled,
    jstring code
) {
    try {
        auto codeString = JniString(env, code);
        LibretroDroid::getInstance().setCheat(index, enabled, codeString.stdString());
    } catch (std::exception &exception) {
        LOGE("Error in setCheat: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_CHEAT);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_resetCheat(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().resetCheat();
    } catch (std::exception &exception) {
        LOGE("Error in resetCheat: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_CHEAT);
    }
}

JNIEXPORT jboolean JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_unserializeSRAM(
    JNIEnv* env,
    jclass obj,
    jbyteArray sram
) {
    if (sram == nullptr) {
        return JNI_TRUE;
    }
    try {
        jboolean isCopy = JNI_FALSE;
        jbyte* data = env->GetByteArrayElements(sram, &isCopy);
        jsize size = env->GetArrayLength(sram);

        jboolean result = LibretroDroid::getInstance().unserializeSRAM(data, size);

        env->ReleaseByteArrayElements(sram, data, JNI_ABORT);
        return result;

    } catch (std::exception &exception) {
        LOGE("Error in unserializeSRAM: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_SERIALIZATION);
        return JNI_FALSE;
    }
}

JNIEXPORT jbyteArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_serializeSRAM(
    JNIEnv* env,
    jclass obj
) {
    try {
        auto [data, size] = LibretroDroid::getInstance().serializeSRAM();
        if (data == nullptr || size == 0) {
            if (data != nullptr) delete[] data;
            return nullptr;
        }

        jbyteArray result = env->NewByteArray(size);
        if (result != nullptr) {
            env->SetByteArrayRegion(result, 0, size, (jbyte *) data);
        }
        delete[] data;

        return result;

    } catch (std::exception &exception) {
        LOGE("Error in serializeSRAM: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_SERIALIZATION);
    }

    return nullptr;
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_reset(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().reset();
    } catch (std::exception &exception) {
        LOGE("Error in clear: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_GENERIC);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setSurface(
    JNIEnv* env,
    jclass obj,
    jobject surface
) {
    if (surface != nullptr) {
        ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
        LibretroDroid::getInstance().setSurface(window);
    } else {
        LibretroDroid::getInstance().setSurface(nullptr);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onSurfaceDestroyed(
    JNIEnv* env,
    jclass obj
) {
    LibretroDroid::getInstance().onSurfaceDestroyed();
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onSurfaceChanged(
    JNIEnv* env,
    jclass obj,
    jint width,
    jint height
) {
    LibretroDroid::getInstance().onSurfaceChanged(width, height);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onSurfaceCreated(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().onSurfaceCreated();
    } catch (libretrodroid::LibretroDroidError& exception) {
        LOGE("Error in onSurfaceCreated: %s", exception.what());
        JavaUtils::throwRetroException(env, exception.getErrorCode());
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onMotionEvent(
    JNIEnv* env,
    jclass obj,
    jint port,
    jint source,
    jfloat xAxis,
    jfloat yAxis
) {
    LibretroDroid::getInstance().onMotionEvent(port, source, xAxis, yAxis);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onTouchEvent(
    JNIEnv* env,
    jclass obj,
    jfloat xAxis,
    jfloat yAxis
) {
    LibretroDroid::getInstance().onTouchEvent(xAxis, yAxis);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onKeyboardEvent(
    JNIEnv* env, jclass obj, jboolean down, jint key, jint character, jint modifiers
) {
    LibretroDroid::getInstance().onKeyboardEvent(down, key, character, modifiers);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onKeyEvent(
    JNIEnv* env,
    jclass obj,
    jint port,
    jint action,
    jint keyCode
) {
    LibretroDroid::getInstance().onKeyEvent(port, action, keyCode);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_create(
    JNIEnv* env,
    jclass obj,
    jint GLESVersion,
    jstring soFilePath,
    jstring systemDir,
    jstring savesDir,
    jobjectArray jVariables,
    jobject shaderConfig,
    jfloat refreshRate,
    jboolean preferLowLatencyAudio,
    jboolean enableVirtualFileSystem,
    jboolean enableMicrophone,
    jboolean skipDuplicateFrames,
    jboolean allowFrameCatchUp,
    jobject immersiveMode,
    jstring language
) {
    try {
        auto corePath = JniString(env, soFilePath);
        auto deviceLanguage = JniString(env, language);
        auto systemDirectory = JniString(env, systemDir);
        auto savesDirectory = JniString(env, savesDir);

        std::vector<Variable> variables;
        int size = env->GetArrayLength(jVariables);
        for (int i = 0; i < size; i++) {
            auto jVariable = (jobject) env->GetObjectArrayElement(jVariables, i);
            auto variable = JavaUtils::variableFromJava(env, jVariable);
            variables.push_back(variable);
        }

        std::optional<ImmersiveMode::Config> parsedConfig = std::nullopt;
        if (immersiveMode != nullptr) {
            jclass configClass = env->GetObjectClass(immersiveMode);
            jfieldID downscaledWidthField = env->GetFieldID(configClass, "downscaledWidth", "I");
            jfieldID downscaledHeightField = env->GetFieldID(configClass, "downscaledHeight", "I");
            jfieldID blurMaskSizeField = env->GetFieldID(configClass, "blurMaskSize", "I");
            jfieldID blurBrightnessField = env->GetFieldID(configClass, "blurBrightness", "F");
            jfieldID blurSkipUpdateField = env->GetFieldID(configClass, "blurSkipUpdate", "I");
            jfieldID blendFactorField = env->GetFieldID(configClass, "blendFactor", "F");

            ImmersiveMode::Config config {};
            config.downscaledWidth = env->GetIntField(immersiveMode, downscaledWidthField);
            config.downscaledHeight = env->GetIntField(immersiveMode, downscaledHeightField);
            config.blurMaskSize = env->GetIntField(immersiveMode, blurMaskSizeField);
            config.blurBrightness = env->GetFloatField(immersiveMode, blurBrightnessField);
            config.blurSkipUpdate = env->GetIntField(immersiveMode, blurSkipUpdateField);
            config.blendFactor = env->GetFloatField(immersiveMode, blendFactorField);
            parsedConfig = config;
        }

        LibretroDroid::getInstance().create(
            GLESVersion,
            corePath.stdString(),
            systemDirectory.stdString(),
            savesDirectory.stdString(),
            variables,
            JavaUtils::shaderFromJava(env, shaderConfig),
            refreshRate,
            preferLowLatencyAudio,
            enableVirtualFileSystem,
            enableMicrophone,
            skipDuplicateFrames,
            allowFrameCatchUp,
            parsedConfig,
            deviceLanguage.stdString()
        );

    } catch (libretrodroid::LibretroDroidError& exception) {
        LOGE("Error in create: %s", exception.what());
        JavaUtils::throwRetroException(env, exception.getErrorCode());
    } catch (std::exception &exception) {
        LOGE("Error in create: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_LOAD_LIBRARY);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_loadGameFromPath(
    JNIEnv* env,
    jclass obj,
    jstring gameFilePath
) {
    auto gamePath = JniString(env, gameFilePath);

    try {
        LibretroDroid::getInstance().loadGameFromPath(gamePath.stdString());
    } catch (std::exception &exception) {
        LOGE("Error in loadGameFromPath: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_LOAD_GAME);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_loadGameFromBytes(
    JNIEnv* env,
    jclass obj,
    jbyteArray gameFileBytes
) {
    try {
        size_t size = env->GetArrayLength(gameFileBytes);
        auto* data = new int8_t[size];
        env->GetByteArrayRegion(
            gameFileBytes,
            0,
            size,
            reinterpret_cast<int8_t*>(data)
        );
        LibretroDroid::getInstance().loadGameFromBytes(data, size);
    } catch (std::exception &exception) {
        LOGE("Error in loadGameFromBytes: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_LOAD_GAME);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_loadGameFromVirtualFiles(
        JNIEnv* env,
        jclass obj,
        jobject virtualFileList
) {

    try {
        jmethodID getVirtualFileMethodID = env->GetMethodID(
                env->FindClass("com/omnidroid/libretrodroid/DetachedVirtualFile"),
                "getVirtualPath",
                "()Ljava/lang/String;"
        );
        jmethodID getFileDescriptorMethodID = env->GetMethodID(
                env->FindClass("com/omnidroid/libretrodroid/DetachedVirtualFile"),
                "getFileDescriptor",
                "()I"
        );

        std::vector<VFSFile> virtualFiles;

        JavaUtils::forEachOnJavaIterable(env, virtualFileList, [&](jobject item) {
            JniString virtualFileName(env,(jstring) env->CallObjectMethod(
                item,
                getVirtualFileMethodID
            ));

            int fileDescriptor = env->CallIntMethod(item, getFileDescriptorMethodID);
            virtualFiles.emplace_back(VFSFile(virtualFileName.stdString(), fileDescriptor));
        });

        LibretroDroid::getInstance().loadGameFromVirtualFiles(std::move(virtualFiles));
    } catch (std::exception &exception) {
        LOGE("Error in loadGameFromDescriptors: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_LOAD_GAME);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_destroy(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().destroy();
    } catch (std::exception &exception) {
        LOGE("Error in destroy: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_GENERIC);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_resume(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().resume();
    } catch (std::exception &exception) {
        LOGE("Error in resume: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_GENERIC);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_pause(
    JNIEnv* env,
    jclass obj
) {
    try {
        LibretroDroid::getInstance().pause();
    } catch (std::exception &exception) {
        LOGE("Error in pause: %s", exception.what());
        JavaUtils::throwRetroException(env, ERROR_GENERIC);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_step(
    JNIEnv* env,
    jclass obj,
    jobject listener
) {
    auto& droid = LibretroDroid::getInstance();
    droid.step();
    if (listener == nullptr) return;

    // Resolved once: the interface is kept by the consumer rules and its class is never unloaded.
    static const jclass type =
        static_cast<jclass>(env->NewGlobalRef(env->FindClass("com/omnidroid/libretrodroid/RetroViewListener")));
    static const jmethodID refreshAspectRatio = env->GetMethodID(type, "refreshAspectRatio", "()V");
    static const jmethodID sendRumbleEvent = env->GetMethodID(type, "sendRumbleEvent", "(IFF)V");
    static const jmethodID showCoreMessage = env->GetMethodID(type, "showCoreMessage", "([BI)V");
    static const jmethodID onContentFrameRate = env->GetMethodID(type, "onContentFrameRate", "(F)V");

    if (droid.requiresVideoRefresh()) {
        droid.clearRequiresVideoRefresh();
        env->CallVoidMethod(listener, refreshAspectRatio);
    }

    droid.handleRumbleUpdates([&](int port, float weak, float strong) {
        env->CallVoidMethod(listener, sendRumbleEvent, port, weak, strong);
    });

    const float frameRate = droid.takeContentFrameRateChange();
    if (frameRate > 0.0f) env->CallVoidMethod(listener, onContentFrameRate, frameRate);

    for (const auto& message : Environment::getInstance().takeMessages()) {
        // Bytes rather than a string, because the text can hold characters NewStringUTF rejects.
        const auto length = static_cast<jsize>(message.text.size());
        jbyteArray text = env->NewByteArray(length);
        if (text == nullptr) return;
        env->SetByteArrayRegion(text, 0, length, reinterpret_cast<const jbyte*>(message.text.data()));
        env->CallVoidMethod(listener, showCoreMessage, text, static_cast<jint>(message.durationMillis));
        env->DeleteLocalRef(text);
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setScreenRefreshRate(
    JNIEnv* env,
    jclass obj,
    jfloat refreshRate
) {
    LibretroDroid::getInstance().setScreenRefreshRate(refreshRate);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setRumbleEnabled(
    JNIEnv* env,
    jclass obj,
    jboolean enabled
) {
    LibretroDroid::getInstance().setRumbleEnabled(enabled);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setNonBlockingVulkanPresent(
    JNIEnv* env,
    jclass obj,
    jboolean enabled
) {
    LibretroDroid::getInstance().setNonBlockingVulkanPresent(enabled);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setAsyncVulkanPresentation(
    JNIEnv* env,
    jclass obj,
    jboolean enabled
) {
    LibretroDroid::getInstance().setAsyncVulkanPresentation(enabled);
}

JNIEXPORT jboolean JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_isAsyncVulkanPresentation(
    JNIEnv* env,
    jclass obj
) {
    return LibretroDroid::getInstance().isAsyncVulkanPresentation();
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setFrameSpeed(
    JNIEnv* env,
    jclass obj,
    jfloat speed
) {
    LibretroDroid::getInstance().setFrameSpeed(speed);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setAudioEnabled(
    JNIEnv* env,
    jclass obj,
    jboolean enabled
) {
    LibretroDroid::getInstance().setAudioEnabled(enabled);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setShaderConfig(
    JNIEnv* env,
    jclass obj,
    jobject shaderConfig
) {
    LibretroDroid::getInstance().setShaderConfig(JavaUtils::shaderFromJava(env, shaderConfig));
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setCacheDirectory(
    JNIEnv* env,
    jclass obj,
    jstring cacheDir
) {
    if (cacheDir != nullptr) {
        auto cd = JniString(env, cacheDir);
        LibretroDroid::getInstance().setCacheDirectory(cd.stdString());
    }
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setViewport(
    JNIEnv* env,
    jclass obj,
    jfloat x,
    jfloat y,
    jfloat width,
    jfloat height
) {
    LibretroDroid::getInstance().setViewport(Rect(x, y, width, height));
}

JNIEXPORT jfloatArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setPresentationViewport(
    JNIEnv* env, jclass obj, jfloat x, jfloat y, jfloat width, jfloat height, jboolean stretch
) {
    Rect bounds = LibretroDroid::getInstance().setViewport(Rect(x, y, width, height), stretch);
    const jfloat edges[] = {
        bounds.getX(), bounds.getY(), bounds.getX() + bounds.getWidth(), bounds.getY() + bounds.getHeight()
    };
    jfloatArray result = env->NewFloatArray(4);
    if (result != nullptr) env->SetFloatArrayRegion(result, 0, 4, edges);
    return result;
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setDualScreenOutputs(
    JNIEnv* env,
    jclass obj,
    jfloat primaryX,
    jfloat primaryY,
    jfloat primaryWidth,
    jfloat primaryHeight,
    jobject secondarySurface,
    jfloat secondaryX,
    jfloat secondaryY,
    jfloat secondaryWidth,
    jfloat secondaryHeight
) {
    ANativeWindow* window = secondarySurface != nullptr ? ANativeWindow_fromSurface(env, secondarySurface) : nullptr;
    LibretroDroid::getInstance().setDualScreenOutputs(
        Rect(primaryX, primaryY, primaryWidth, primaryHeight),
        window,
        Rect(secondaryX, secondaryY, secondaryWidth, secondaryHeight)
    );
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setScreenParts(
    JNIEnv* env,
    jclass obj,
    jfloatArray values
) {
    constexpr jsize FLOATS_PER_PART = 8;
    ScreenParts parts;
    const jsize size = values != nullptr ? env->GetArrayLength(values) : 0;
    if (size > 0 && size % FLOATS_PER_PART == 0) {
        std::vector<jfloat> v(size);
        env->GetFloatArrayRegion(values, 0, size, v.data());
        for (jsize i = 0; i < size; i += FLOATS_PER_PART) {
            // Also false for NaN.
            const bool valid = v[i + 2] > 0.0f && v[i + 3] > 0.0f && v[i + 6] > 0.0f && v[i + 7] > 0.0f;
            if (!valid) {
                parts.clear();
                break;
            }
            parts.push_back({ Rect(v[i], v[i + 1], v[i + 2], v[i + 3]), Rect(v[i + 4], v[i + 5], v[i + 6], v[i + 7]) });
        }
    }
    LibretroDroid::getInstance().setScreenParts(std::move(parts));
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onSecondaryTouchEvent(
    JNIEnv* env,
    jclass obj,
    jfloat x,
    jfloat y
) {
    LibretroDroid::getInstance().onSecondaryTouchEvent(x, y);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setViewportAlignment(
        JNIEnv* env,
        jclass obj,
        jint viewportAlignment
) {
    LibretroDroid::getInstance().setViewportAlignment(viewportAlignment);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_refreshAspectRatio(
    JNIEnv* env,
    jclass obj
) {
    LibretroDroid::getInstance().refreshAspectRatio();
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_setProfilingEnabled(
    JNIEnv* env,
    jclass obj,
    jboolean enabled
) {
    LRDStats::setProfilingEnabled(enabled);
}

JNIEXPORT jboolean JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_isProfilingEnabled(
    JNIEnv* env,
    jclass obj
) {
    return LRDStats::isProfilingEnabled();
}

JNIEXPORT jdoubleArray JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_getProfilingStats(
    JNIEnv* env,
    jclass obj
) {
    auto snapshot = LRDStats::getSnapshot();
    jdoubleArray result = env->NewDoubleArray(10);
    jdouble values[10] = {
        snapshot.avgCpuRunMs,
        snapshot.avgCpuRenderMs,
        snapshot.avgGpuRenderMs,
        snapshot.avgPresentIntervalMs,
        snapshot.fps,
        static_cast<double>(snapshot.droppedFrames),
        static_cast<double>(snapshot.pipelineCompiles),
        snapshot.pipelineCompileMs,
        static_cast<double>(snapshot.memoryRssBytes) / (1024.0 * 1024.0),
        static_cast<double>(snapshot.allocBytesPerFrame)
    };
    env->SetDoubleArrayRegion(result, 0, 10, values);
    return result;
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_onTrimMemory(
    JNIEnv* env,
    jclass obj,
    jint level
) {
    LibretroDroid::getInstance().onTrimMemory(level);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_registerWorkerThread(
    JNIEnv* env,
    jclass obj,
    jint threadId
) {
    ADPFManager::getInstance().registerThread(threadId);
}

JNIEXPORT void JNICALL Java_com_omnidroid_libretrodroid_LibretroDroid_unregisterWorkerThread(
    JNIEnv* env,
    jclass obj,
    jint threadId
) {
    ADPFManager::getInstance().unregisterThread(threadId);
}

}

}

