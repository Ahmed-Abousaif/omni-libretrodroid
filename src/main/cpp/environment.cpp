/*
 *     Copyright (C) 2020  Filippo Scognamiglio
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

#define MODULE_NAME_CORE "Libretro Core"

#include <utility>
#include <vector>
#include <string>
#include <cstring>
#include <cmath>
#include <EGL/egl.h>
#include <unordered_map>

#include "../../libretro-common/include/libretro.h"
#include "log.h"
#include "environment.h"
#include "vfs/vfs.h"
#include "microphone/microphoneinterface.h"
#include "motionsensors.h"
#include "vulkan/vulkancontext.h"
#include "utils/adpf.h"
#include "textinput/textinput.h"

#ifndef RETRO_ENVIRONMENT_REGISTER_WORKER_THREAD
#define RETRO_ENVIRONMENT_REGISTER_WORKER_THREAD (RETRO_ENVIRONMENT_EXPERIMENTAL | 0x80)
#endif
#ifndef RETRO_ENVIRONMENT_UNREGISTER_WORKER_THREAD
#define RETRO_ENVIRONMENT_UNREGISTER_WORKER_THREAD (RETRO_ENVIRONMENT_EXPERIMENTAL | 0x81)
#endif

void Environment::initialize(
    const std::string &requiredSystemDirectory,
    const std::string &requiredSavesDirectory,
    retro_hw_get_current_framebuffer_t required_callback_get_current_framebuffer
) {
    callback_get_current_framebuffer = required_callback_get_current_framebuffer;
    systemDirectory = requiredSystemDirectory;
    savesDirectory = requiredSavesDirectory;
}

void Environment::dispatchKeyboardEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers) {
    if (keyboardCallback) keyboardCallback(down, key, character, modifiers);
}

void Environment::deinitialize() {
    keyboardCallback = nullptr;
    TextInput::instance().reset();
    callback_get_current_framebuffer = nullptr;
    hw_context_reset = nullptr;
    hw_context_destroy = nullptr;

    retro_disk_control_callback = nullptr;

    savesDirectory = std::string();
    systemDirectory = std::string();
    language = RETRO_LANGUAGE_ENGLISH;

    pixelFormat = RETRO_PIXEL_FORMAT_RGB565;
    useHWAcceleration = false;
    useDepth = false;
    useStencil = false;
    bottomLeftOrigin = false;
    screenRotation = 0;

    gameGeometryUpdated = false;
    gameGeometryWidth = 0;
    gameGeometryHeight = 0;
    gameGeometryAspectRatio = -1.0f;

    systemTimingUpdated = false;
    systemTimingFps = 0.0;
    systemTimingSampleRate = 0.0;

    rumbleStates.fill(libretrodroid::RumbleState {});
    takeMessages();

    {
        std::lock_guard<std::mutex> lock(memoryMapMutex);
        memoryDescriptors.clear();
        memoryAddrspaces.clear();
    }
}

void Environment::updateVariable(const std::string& key, const std::string& value) {
    auto current = variables[key];
    current.key = key;

    if (value != current.value) {
        current.value = value;
        variables[key] = current;
        dirtyVariables = true;
    }
}

bool Environment::environment_handle_set_variables(const struct retro_variable* received) {
    unsigned count = 0;
    while (received[count].key != nullptr) {
        LOGD("Received variable %s: %s", received[count].key, received[count].value);

        std::string key(received[count].key);
        std::string description(received[count].value);
        std::string value(received[count].value);

        auto firstValueStart = value.find(';') + 2;
        auto firstValueEnd = value.find('|', firstValueStart);
        value = value.substr(firstValueStart, firstValueEnd - firstValueStart);

        auto currentVariable = variables[key];
        currentVariable.key = key;
        currentVariable.description = description;

        if (currentVariable.value.empty()) {
            currentVariable.value = value;
        }

        variables[key] = currentVariable;
        LOGD("Assigning variable %s: %s", currentVariable.key.c_str(), currentVariable.value.c_str());

        count++;
    }

    return true;
}

bool Environment::environment_handle_get_variable(struct retro_variable* requested) {
    if (!requested || !requested->key) return false;
    LOGI("Variable requested: %s", requested->key);

    if (strcmp(requested->key, "dolphin_renderer") == 0) {
        requested->value = "Hardware";
        LOGI("Variable dolphin_renderer: 'Hardware' (forced)");
        return true;
    }

    auto foundVariable = variables.find(std::string(requested->key));

    if (foundVariable == variables.end()) {
        LOGI("Variable %s: [NOT FOUND]", requested->key);
        return false;
    }

    requested->value = foundVariable->second.value.c_str();
    LOGI("Variable %s: '%s'", requested->key, requested->value);
    return true;
}

bool Environment::environment_handle_set_controller_info(const struct retro_controller_info* received) {
    controllers.clear();

    unsigned player = 0;
    while (received[player].types != nullptr) {

        auto currentPlayer = received[player];

        controllers.emplace_back();

        unsigned controller = 0;
        while (controller < currentPlayer.num_types && currentPlayer.types[controller].desc != nullptr) {
            auto currentController = currentPlayer.types[controller];
            LOGD("Received controller for player %d: %d %s", player, currentController.id, currentController.desc);

            controllers[player].push_back(Controller { currentController.id, currentController.desc });
            controller++;
        }

        player++;
    }

    return true;
}

bool Environment::environment_handle_set_hw_render(struct retro_hw_render_callback* hw_render_callback) {
    useHWAcceleration = true;
    useDepth = hw_render_callback->depth;
    useStencil = hw_render_callback->stencil;
    bottomLeftOrigin = hw_render_callback->bottom_left_origin;

    hw_context_destroy = hw_render_callback->context_destroy;
    hw_context_reset = hw_render_callback->context_reset;

    if (hw_render_callback->context_type == RETRO_HW_CONTEXT_VULKAN) {
        LOGI("Handling Vulkan HW Render setup in Environment");
        return libretrodroid::VulkanContext::getInstance().initHwRender(hw_render_callback);
    }

    hw_render_callback->get_current_framebuffer = callback_get_current_framebuffer;
    hw_render_callback->get_proc_address = &eglGetProcAddress;

    return true;
}

bool Environment::environment_handle_get_vfs_interface(struct retro_vfs_interface_info* vfsInterfaceInfo) {
    if (!useVirtualFileSystem) {
        return false;
    }

    vfsInterfaceInfo->required_interface_version = libretrodroid::VFS::SUPPORTED_VERSION;
    vfsInterfaceInfo->iface = libretrodroid::VFS::getInterface();
    return true;
}

bool Environment::environment_handle_get_microphone_interface(struct retro_microphone_interface* microphone_interface) {
    if (!enableMicrophone) {
        return false;
    }

    *microphone_interface = *libretrodroid::MicrophoneInterface::getInterface();
    return true;
}

void Environment::callback_retro_log(enum retro_log_level level, const char *fmt, ...) {
    va_list argptr;
    va_start(argptr, fmt);

    switch (level) {
        case RETRO_LOG_DEBUG:
            __android_log_vprint(ANDROID_LOG_INFO, MODULE_NAME_CORE, fmt, argptr);
            break;
        case RETRO_LOG_INFO:
            __android_log_vprint(ANDROID_LOG_INFO, MODULE_NAME_CORE, fmt, argptr);
            break;
        case RETRO_LOG_WARN:
            __android_log_vprint(ANDROID_LOG_WARN, MODULE_NAME_CORE, fmt, argptr);
            break;
        case RETRO_LOG_ERROR:
            __android_log_vprint(ANDROID_LOG_ERROR, MODULE_NAME_CORE, fmt, argptr);
            break;
        default:
            __android_log_vprint(ANDROID_LOG_INFO, MODULE_NAME_CORE, fmt, argptr);
            break;
    }
    va_end(argptr);
}

bool Environment::callback_set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength) {
    return Environment::getInstance().handle_callback_set_rumble_state(port, effect, strength);
}

bool Environment::handle_callback_set_rumble_state(unsigned port, enum retro_rumble_effect effect, uint16_t strength) {
    LOGV("Setting rumble strength for port %i to %i", port, strength);
    if (port < 0 || port > 3) return false;

    if (effect == RETRO_RUMBLE_STRONG) {
        rumbleStates[port].strengthStrong = strength;
    } else if (effect == RETRO_RUMBLE_WEAK) {
        rumbleStates[port].strengthWeak = strength;
    }

    return true;
}

bool Environment::callback_environment(unsigned cmd, void *data) {
    return Environment::getInstance().handle_callback_environment(cmd, data);
}

bool Environment::handle_callback_environment(unsigned cmd, void *data) {
    switch (cmd) {
        case OMNI_ENVIRONMENT_GET_TEXT_INPUT_INTERFACE: {
            auto* iface = static_cast<omni_text_input_interface*>(data);
            if (!iface || iface->version != OMNI_TEXT_INPUT_VERSION) return false;
            iface->show = &TextInput::show;
            iface->hide = &TextInput::hide;
            iface->poll = &TextInput::poll;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            LOGI("Called RETRO_ENVIRONMENT_GET_CAN_DUPE");
            if (data) *((bool*) data) = true;
            return true;

        case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS: {
            LOGI("Called RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS");
            return true;
        }

        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: {
            LOGI("Called RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION");
            if (data) {
                *((unsigned*) data) = 1;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
            LOGI("Called SET_PIXEL_FORMAT");
            pixelFormat = *static_cast<enum retro_pixel_format *>(data);
            return true;
        }

        case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:
            *static_cast<unsigned*>(data) = 1;
            return true;

        case RETRO_ENVIRONMENT_SET_MESSAGE: {
            const auto* msg = static_cast<const struct retro_message*>(data);
            if (msg && msg->msg) {
                LOGI("Core SET_MESSAGE: %s (frames: %u)", msg->msg, msg->frames);
                addMessage(msg->msg, msg->frames * 1000 / 60);
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_MESSAGE_EXT: {
            const auto* msg = static_cast<const struct retro_message_ext*>(data);
            if (msg && msg->msg) {
                LOGI("Core SET_MESSAGE_EXT: %s (duration: %u ms)", msg->msg, msg->duration);
                // Status and progress messages repeat many times a second, for an on-screen display we don't have.
                const bool notification = msg->type == RETRO_MESSAGE_TYPE_NOTIFICATION ||
                                          msg->type == RETRO_MESSAGE_TYPE_NOTIFICATION_ALT;
                if (notification && msg->target != RETRO_MESSAGE_TARGET_LOG && msg->level != RETRO_LOG_DEBUG) {
                    addMessage(msg->msg, msg->duration);
                }
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
            keyboardCallback = data ? static_cast<const retro_keyboard_callback*>(data)->callback : nullptr;
            return true;

        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
            LOGI("Called SET_INPUT_DESCRIPTORS");
            return false;

        case RETRO_ENVIRONMENT_GET_VARIABLE:
            LOGI("Called RETRO_ENVIRONMENT_GET_VARIABLE");
            return environment_handle_get_variable(static_cast<struct retro_variable*>(data));

        case RETRO_ENVIRONMENT_SET_VARIABLES:
            LOGI("Called RETRO_ENVIRONMENT_SET_VARIABLES");
            return environment_handle_set_variables(static_cast<const struct retro_variable*>(data));

        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: {
            LOGI("Called RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE. Is dirty?: %d", dirtyVariables);
            if (data) *((bool*) data) = dirtyVariables;
            dirtyVariables = false;
            return true;
        }

        case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT: {
            LOGI("Called RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT");
            auto* iface = static_cast<struct retro_hw_render_context_negotiation_interface*>(data);
            if (iface) {
                if (iface->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) {
                    iface->interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION;
                    LOGI("Vulkan negotiation interface supported, returning version %u", iface->interface_version);
                    return true;
                }
                iface->interface_version = 0;
                return true;
            }
            return false;
        }

        case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
            LOGI("Called RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE");
            const auto* iface = static_cast<const struct retro_hw_render_context_negotiation_interface*>(data);
            if (iface && iface->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) {
                const auto* vulkanIface = static_cast<const struct retro_hw_render_context_negotiation_interface_vulkan*>(data);
                libretrodroid::VulkanContext::getInstance().setNegotiationInterface(*vulkanIface);
                return true;
            }
            return false;
        }

        case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: {
            LOGI("Called RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER");
            if (libretrodroid::VulkanContext::getInstance().isVulkanRequested()) {
                *((unsigned*) data) = retro_hw_context_type::RETRO_HW_CONTEXT_VULKAN;
                LOGI("Preferred HW render: RETRO_HW_CONTEXT_VULKAN");
            } else {
                *((unsigned*) data) = retro_hw_context_type::RETRO_HW_CONTEXT_OPENGLES3;
                LOGI("Preferred HW render: RETRO_HW_CONTEXT_OPENGLES3");
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_HW_RENDER:
            LOGI("Called RETRO_ENVIRONMENT_SET_HW_RENDER");
            return environment_handle_set_hw_render(static_cast<struct retro_hw_render_callback*>(data));

        case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE: {
            LOGI("Called RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE");
            const struct retro_hw_render_interface_vulkan* iface = libretrodroid::VulkanContext::getInstance().getInterface();
            if (iface != nullptr) {
                *(const struct retro_hw_render_interface**) data = (const struct retro_hw_render_interface*) iface;
                return true;
            }
            return false;
        }

        case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
            LOGI("Called RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE");
            ((struct retro_rumble_interface*) data)->set_rumble_state = &callback_set_rumble_state;
            return true;

        case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
            return getMotionSensorInterface(static_cast<retro_sensor_interface*>(data));

        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            LOGI("Called RETRO_ENVIRONMENT_GET_LOG_INTERFACE");
            ((struct retro_log_callback*) data)->log = &callback_retro_log;
            return true;

        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            LOGI("Called RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY");
            *(const char**) data = savesDirectory.c_str();
            return !savesDirectory.empty();

        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            LOGI("Called RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY");
            *(const char**) data = systemDirectory.c_str();
            return !systemDirectory.empty();

        case RETRO_ENVIRONMENT_SET_ROTATION: {
            LOGI("Called RETRO_ENVIRONMENT_SET_ROTATION");
            unsigned screenRotationIndex = (*static_cast<unsigned*>(data));
            screenRotation = screenRotationIndex * (float) (-M_PI / 2.0);
            screenRotationUpdated = true;
            return true;
        }

        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE: {
            LOGI("Called RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE");
            retro_disk_control_callback = static_cast<struct retro_disk_control_callback*>(data);
            return true;
        }

        case RETRO_ENVIRONMENT_GET_PERF_INTERFACE:
            LOGI("Called RETRO_ENVIRONMENT_GET_PERF_INTERFACE");
            return false;

        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
            // Cores call this when the content changes video mode or frame rate (e.g. Flycast on a 60 -> 30 fps
            // switch). Ignoring the timing keeps the frontend pacing the old rate, so content plays too fast or slow.
            const auto *avInfo = static_cast<const struct retro_system_av_info *>(data);
            if (avInfo == nullptr) return false;
            LOGI("Called RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: %ux%u, %.4f fps, %.0f Hz",
                 avInfo->geometry.base_width, avInfo->geometry.base_height,
                 avInfo->timing.fps, avInfo->timing.sample_rate);
            gameGeometryHeight = avInfo->geometry.base_height;
            gameGeometryWidth = avInfo->geometry.base_width;
            gameGeometryAspectRatio = avInfo->geometry.aspect_ratio;
            gameGeometryUpdated = true;
            if (avInfo->timing.fps > 0.0 && avInfo->timing.sample_rate > 0.0) {
                systemTimingFps = avInfo->timing.fps;
                systemTimingSampleRate = avInfo->timing.sample_rate;
                systemTimingUpdated = true;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_GEOMETRY: {
            LOGI("Called RETRO_ENVIRONMENT_SET_GEOMETRY");
            struct retro_game_geometry *geometry = static_cast<struct retro_game_geometry *>(data);
            gameGeometryHeight = geometry->base_height;
            gameGeometryWidth = geometry->base_width;
            gameGeometryAspectRatio = geometry->aspect_ratio;
            gameGeometryUpdated = true;
            return true;
        }

        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
            LOGI("Called RETRO_ENVIRONMENT_SET_CONTROLLER_INFO");
            return environment_handle_set_controller_info(static_cast<const struct retro_controller_info*>(data));

        case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
            LOGI("Called RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE");
            if (data) {
                *(int*) data = 1 | 2; // 1 = Video enabled, 2 = Audio enabled
                return true;
            }
            return false;

        case RETRO_ENVIRONMENT_GET_JIT_CAPABLE:
            LOGI("Called RETRO_ENVIRONMENT_GET_JIT_CAPABLE");
            if (data) {
                *((bool*) data) = true;
                return true;
            }
            return false;

        case RETRO_ENVIRONMENT_GET_LANGUAGE:
            LOGI("Called RETRO_ENVIRONMENT_GET_LANGUAGE");
            *((unsigned*) data) = language;
            return true;

        case RETRO_ENVIRONMENT_GET_VFS_INTERFACE:
            LOGI("Called RETRO_ENVIRONMENT_GET_VFS_INTERFACE");
            return environment_handle_get_vfs_interface(static_cast<struct retro_vfs_interface_info*>(data));

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS: {
            LOGI("Called RETRO_ENVIRONMENT_SET_CORE_OPTIONS");
            const auto* options = static_cast<const struct retro_core_option_definition*>(data);
            if (!options) return false;
            unsigned i = 0;
            while (options[i].key != nullptr) {
                std::string key = options[i].key;
                std::string desc = options[i].desc ? options[i].desc : "";
                std::string defVal = options[i].default_value ? options[i].default_value : (options[i].values[0].value ? options[i].values[0].value : "");

                if (options[i].values[0].value != nullptr) {
                    desc += "; ";
                    unsigned v = 0;
                    while (options[i].values[v].value != nullptr) {
                        if (v > 0) desc += "|";
                        desc += options[i].values[v].value;
                        v++;
                    }
                }

                auto currentVariable = variables[key];
                currentVariable.key = key;
                currentVariable.description = desc;
                if (currentVariable.value.empty()) {
                    currentVariable.value = defVal;
                }
                variables[key] = currentVariable;
                i++;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
            LOGI("Called RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL");
            const auto* intl = static_cast<const struct retro_core_options_intl*>(data);
            if (!intl || !intl->us) return false;
            const auto* options = intl->us;
            unsigned i = 0;
            while (options[i].key != nullptr) {
                std::string key = options[i].key;
                std::string desc = options[i].desc ? options[i].desc : "";
                std::string defVal = options[i].default_value ? options[i].default_value : (options[i].values[0].value ? options[i].values[0].value : "");

                if (options[i].values[0].value != nullptr) {
                    desc += "; ";
                    unsigned v = 0;
                    while (options[i].values[v].value != nullptr) {
                        if (v > 0) desc += "|";
                        desc += options[i].values[v].value;
                        v++;
                    }
                }

                auto currentVariable = variables[key];
                currentVariable.key = key;
                currentVariable.description = desc;
                if (currentVariable.value.empty()) {
                    currentVariable.value = defVal;
                }
                variables[key] = currentVariable;
                i++;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
            return true;

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: {
            LOGI("Called RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2");
            const auto* options_v2 = static_cast<const struct retro_core_options_v2*>(data);
            if (!options_v2 || !options_v2->definitions) return false;
            const auto* defs = options_v2->definitions;
            unsigned i = 0;
            while (defs[i].key != nullptr) {
                std::string key = defs[i].key;
                std::string desc = defs[i].desc ? defs[i].desc : "";
                std::string defVal = defs[i].default_value ? defs[i].default_value : (defs[i].values[0].value ? defs[i].values[0].value : "");

                if (defs[i].values[0].value != nullptr) {
                    desc += "; ";
                    unsigned v = 0;
                    while (defs[i].values[v].value != nullptr) {
                        if (v > 0) desc += "|";
                        desc += defs[i].values[v].value;
                        v++;
                    }
                }

                auto currentVariable = variables[key];
                currentVariable.key = key;
                currentVariable.description = desc;
                if (currentVariable.value.empty()) {
                    currentVariable.value = defVal;
                }
                variables[key] = currentVariable;
                i++;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
            LOGI("Called RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL");
            const auto* intl_v2 = static_cast<const struct retro_core_options_v2_intl*>(data);
            if (!intl_v2 || !intl_v2->us || !intl_v2->us->definitions) return false;
            const auto* defs = intl_v2->us->definitions;
            unsigned i = 0;
            while (defs[i].key != nullptr) {
                std::string key = defs[i].key;
                std::string desc = defs[i].desc ? defs[i].desc : "";
                std::string defVal = defs[i].default_value ? defs[i].default_value : (defs[i].values[0].value ? defs[i].values[0].value : "");

                if (defs[i].values[0].value != nullptr) {
                    desc += "; ";
                    unsigned v = 0;
                    while (defs[i].values[v].value != nullptr) {
                        if (v > 0) desc += "|";
                        desc += defs[i].values[v].value;
                        v++;
                    }
                }

                auto currentVariable = variables[key];
                currentVariable.key = key;
                currentVariable.description = desc;
                if (currentVariable.value.empty()) {
                    currentVariable.value = defVal;
                }
                variables[key] = currentVariable;
                i++;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION: {
            LOGI("Called RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION");
            if (data) {
                *((unsigned*) data) = 1;
            }
            return true;
        }

        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE: {
            LOGI("Called RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE");
            retro_disk_control_callback = (struct retro_disk_control_callback*) data;
            return true;
        }

        case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
            LOGI("Called RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY");
            *(const char**) data = systemDirectory.c_str();
            return !systemDirectory.empty();

        case RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS:
            LOGI("Called RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS");
            if (data) {
                *((unsigned*) data) = 4;
            }
            return true;

        case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
            LOGI("Called RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE");
            return true;

        case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
            LOGI("Called RETRO_ENVIRONMENT_GET_FASTFORWARDING");
            if (data) {
                *((bool*) data) = false;
            }
            return true;

        case RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE:
            LOGI("Called RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE");
            if (data) {
                *((float*) data) = 60.0f;
            }
            return true;

        case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
            LOGI("Called RETRO_ENVIRONMENT_GET_INPUT_BITMASKS");
            if (data) {
                *((bool*) data) = true;
            }
            return true;

        case RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE:
            LOGI("Called RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE");
            return environment_handle_get_microphone_interface(static_cast<struct retro_microphone_interface*>(data));

        case RETRO_ENVIRONMENT_REGISTER_WORKER_THREAD: {
            LOGI("Called RETRO_ENVIRONMENT_REGISTER_WORKER_THREAD");
            if (data) {
                pid_t tid = *static_cast<const pid_t*>(data);
                libretrodroid::ADPFManager::getInstance().registerThread(tid);
                return true;
            }
            return false;
        }

        case RETRO_ENVIRONMENT_UNREGISTER_WORKER_THREAD: {
            LOGI("Called RETRO_ENVIRONMENT_UNREGISTER_WORKER_THREAD");
            if (data) {
                pid_t tid = *static_cast<const pid_t*>(data);
                libretrodroid::ADPFManager::getInstance().unregisterThread(tid);
                return true;
            }
            return false;
        }

        case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
            LOGI("Called RETRO_ENVIRONMENT_SET_MEMORY_MAPS");
            return environment_handle_set_memory_maps(static_cast<const struct retro_memory_map*>(data));

        default:
            LOGI("Unhandled callback environment cmd: 0x%x (%u)", cmd, cmd);
            return false;
    }
}

bool Environment::environment_handle_set_memory_maps(const struct retro_memory_map* memory_map) {
    std::function<void()> cbCopy;
    {
        std::lock_guard<std::mutex> lock(memoryMapMutex);
        memoryDescriptors.clear();
        memoryAddrspaces.clear();

        if (memory_map && memory_map->descriptors && memory_map->num_descriptors > 0) {
            memoryDescriptors.reserve(memory_map->num_descriptors);
            for (unsigned i = 0; i < memory_map->num_descriptors; ++i) {
                struct retro_memory_descriptor copy = memory_map->descriptors[i];
                if (copy.addrspace) {
                    memoryAddrspaces.emplace_back(copy.addrspace);
                    copy.addrspace = memoryAddrspaces.back().c_str();
                }
                memoryDescriptors.push_back(copy);
            }
        }
        cbCopy = memoryMapChangedCallback;
    }
    if (cbCopy) {
        cbCopy();
    }
    return true;
}

size_t Environment::copyMemoryDescriptors(struct retro_memory_descriptor* outDescs, size_t maxCount) {
    std::lock_guard<std::mutex> lock(memoryMapMutex);
    const size_t total = memoryDescriptors.size();
    if (outDescs && maxCount > 0) {
        const size_t n = total < maxCount ? total : maxCount;
        std::memcpy(outDescs, memoryDescriptors.data(), n * sizeof(struct retro_memory_descriptor));
    }
    return total;
}

void Environment::setMemoryMapChangedCallback(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(memoryMapMutex);
    memoryMapChangedCallback = std::move(callback);
}

void Environment::setLanguage(const std::string& androidLanguage) {
    std::unordered_map<std::string, unsigned> languages {
            { "en", RETRO_LANGUAGE_ENGLISH },
            { "jp", RETRO_LANGUAGE_JAPANESE },
            { "fr", RETRO_LANGUAGE_FRENCH },
            { "es", RETRO_LANGUAGE_SPANISH },
            { "de", RETRO_LANGUAGE_GERMAN },
            { "it", RETRO_LANGUAGE_ITALIAN },
            { "nl", RETRO_LANGUAGE_DUTCH },
            { "pt", RETRO_LANGUAGE_PORTUGUESE_PORTUGAL },
            { "ru", RETRO_LANGUAGE_RUSSIAN },
            { "ko", RETRO_LANGUAGE_KOREAN },
            { "zh", RETRO_LANGUAGE_CHINESE_TRADITIONAL },
            { "eo", RETRO_LANGUAGE_ESPERANTO },
            { "pl", RETRO_LANGUAGE_POLISH },
            { "vi", RETRO_LANGUAGE_VIETNAMESE },
            { "ar", RETRO_LANGUAGE_ARABIC },
            { "el", RETRO_LANGUAGE_GREEK },
            { "tr", RETRO_LANGUAGE_TURKISH }
    };

    if (languages.find(androidLanguage) != languages.end()) {
        language = languages[androidLanguage];
    }
}

retro_hw_context_reset_t Environment::getHwContextReset() const {
    return hw_context_reset;
}

retro_hw_context_reset_t Environment::getHwContextDestroy() const {
    return hw_context_destroy;
}

struct retro_disk_control_callback* Environment::getRetroDiskControlCallback() const {
    return retro_disk_control_callback;
}

int Environment::getPixelFormat() const {
    return pixelFormat;
}

bool Environment::isUseHwAcceleration() const {
    return useHWAcceleration;
}

bool Environment::isUseDepth() const {
    return useDepth;
}

bool Environment::isUseStencil() const {
    return useStencil;
}

bool Environment::isBottomLeftOrigin() const {
    return bottomLeftOrigin;
}

float Environment::getScreenRotation() const {
    return screenRotation;
}

bool Environment::isGameGeometryUpdated() const {
    return gameGeometryUpdated;
}

void Environment::clearGameGeometryUpdated() {
    gameGeometryUpdated = false;
}

bool Environment::isSystemTimingUpdated() const {
    return systemTimingUpdated;
}

void Environment::clearSystemTimingUpdated() {
    systemTimingUpdated = false;
}

double Environment::getSystemTimingFps() const {
    return systemTimingFps;
}

double Environment::getSystemTimingSampleRate() const {
    return systemTimingSampleRate;
}

unsigned int Environment::getGameGeometryWidth() const {
    return gameGeometryWidth;
}

unsigned int Environment::getGameGeometryHeight() const {
    return gameGeometryHeight;
}

float Environment::getGameGeometryAspectRatio() const {
    return gameGeometryAspectRatio;
}

const std::vector<struct Variable> Environment::getVariables() const {
    std::vector<struct Variable> result;

    std::for_each(
        variables.begin(),
        variables.end(),
        [&](std::pair<std::string, struct Variable> item) {
            result.push_back(item.second);
        }
    );

    std::sort(
        result.begin(),
        result.end(),
        [](struct Variable v1, struct Variable v2) {
            return v1.key < v2.key;
        }
    );

    return result;
}

const std::vector<std::vector<struct Controller>> &Environment::getControllers() const {
    return controllers;
}

float Environment::retrieveGameSpecificAspectRatio() {
    if (getGameGeometryAspectRatio() > 0) {
        return getGameGeometryAspectRatio();
    }

    if (getGameGeometryWidth() > 0 && getGameGeometryHeight() > 0) {
        return (float) getGameGeometryWidth() / (float) getGameGeometryHeight();
    }

    return -1.0f;
}

bool Environment::isScreenRotationUpdated() const {
    return screenRotationUpdated;
}

void Environment::clearScreenRotationUpdated() {
    screenRotationUpdated = false;
}

void Environment::addMessage(const char* text, unsigned durationMillis) {
    constexpr size_t MAX_PENDING = 8;
    std::lock_guard<std::mutex> lock(messagesMutex);
    if (messages.size() < MAX_PENDING) messages.push_back({ text, durationMillis });
}

std::vector<Environment::CoreMessage> Environment::takeMessages() {
    std::lock_guard<std::mutex> lock(messagesMutex);
    return std::exchange(messages, {});
}

std::array<libretrodroid::RumbleState, 4>& Environment::getLastRumbleStates() {
    return rumbleStates;
}

void Environment::setEnableVirtualFileSystem(bool value) {
    this->useVirtualFileSystem = value;
}

void Environment::setEnableMicrophone(bool value) {
    this->enableMicrophone = value;
}
