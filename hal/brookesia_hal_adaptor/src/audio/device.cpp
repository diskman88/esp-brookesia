/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_board_manager_includes.h"
#include "brookesia/hal_adaptor/macro_configs.h"
#if !BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif
#include "private/utils.hpp"
#include "brookesia/lib_utils/function_guard.hpp"
#include "brookesia/hal_adaptor/audio/device.hpp"
#include "codec_player_impl.hpp"
#include "codec_recorder_impl.hpp"

namespace esp_brookesia::hal {

bool AudioDevice::set_codec_recorder_info(AudioCodecRecorderIface::Info info)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: info(%1%)", BROOKESIA_DESCRIBE_TO_STR(info));

    BROOKESIA_CHECK_FALSE_RETURN(
        !is_iface_initialized(CODEC_RECORDER_IMPL_NAME), false, "Should called before initializing codec recorder"
    );

    codec_recorder_info_ = info;

    return true;
}

bool AudioDevice::probe()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    return true;
}

bool AudioDevice::on_init()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
    BROOKESIA_CHECK_FALSE_EXECUTE(init_codec_player(), {}, { BROOKESIA_LOGE("Failed to init codec player"); });
#endif
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
    BROOKESIA_CHECK_FALSE_EXECUTE(init_codec_recorder(), {}, { BROOKESIA_LOGE("Failed to init codec recorder"); });
#endif
    BROOKESIA_CHECK_FALSE_RETURN(!interfaces_.empty(), false, "No valid audio interfaces initialized");

    return true;
}

void AudioDevice::on_deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
    deinit_codec_recorder();
#endif
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
    deinit_codec_player();
#endif
}

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
bool AudioDevice::init_codec_player()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (is_iface_initialized(CODEC_PLAYER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec player is already initialized, skip");
        return true;
    }

    std::shared_ptr<AudioCodecPlayerImpl> iface = nullptr;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        iface = std::make_shared<AudioCodecPlayerImpl>(), false, "Failed to create codec player interface"
    );
    lib_utils::FunctionGuard iface_delete_guard([this, &iface]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        iface.reset();
    });

    BROOKESIA_CHECK_FALSE_RETURN(iface->is_valid(), false, "Failed to create codec player interface");

    interfaces_.emplace(CODEC_PLAYER_IMPL_NAME, iface);

    iface_delete_guard.release();

    return true;
}

void AudioDevice::deinit_codec_player()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_iface_initialized(CODEC_PLAYER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec player is not initialized, skip");
        return;
    }

    interfaces_.erase(CODEC_PLAYER_IMPL_NAME);
}
#endif // BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
/**
 * @brief 初始化编解码器录音接口
 *
 * 初始化流程：
 * 1. 检查是否已初始化（避免重复初始化）
 * 2. 创建 AudioCodecRecorderImpl 实例
 * 3. 设置 RAII 异常保护（确保创建失败时清理资源）
 * 4. 验证接口实例有效性
 * 5. 将接口注册到设备的接口列表
 * 6. 释放异常保护（表示初始化成功）
 *
 * @return true 初始化成功，false 初始化失败
 */
bool AudioDevice::init_codec_recorder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();  // RAII日志守卫，自动记录函数进入/退出

    // 步骤1：检查录音接口是否已初始化
    if (is_iface_initialized(CODEC_RECORDER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec recorder is already initialized, skip");
        return true;  // 已初始化，直接返回成功
    }

    // 步骤2：创建录音接口实现实例
    // 使用智能指针管理资源，传入预设的录音配置信息
    std::shared_ptr<AudioCodecRecorderImpl> iface = nullptr;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        iface = std::make_shared<AudioCodecRecorderImpl>(codec_recorder_info_), false,
        "Failed to create codec recorder interface"
    );

    // 步骤3：设置 RAII 异常保护
    // 如果后续操作失败（如验证失败、注册失败），自动释放 iface 资源
    lib_utils::FunctionGuard iface_delete_guard([this, &iface]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        iface.reset();  // 清理资源
    });

    // 步骤4：验证接口实例有效性
    // 检查底层驱动是否正确初始化
    BROOKESIA_CHECK_FALSE_RETURN(iface->is_valid(), false, "Failed to create codec recorder interface");

    // 步骤5：将接口注册到设备的接口列表
    // KEY: "Audio:CodecRecorder"，VALUE: AudioCodecRecorderImpl 实例
    interfaces_.emplace(CODEC_RECORDER_IMPL_NAME, iface);

    // 步骤6：释放异常保护（表示初始化成功，不需要清理）
    iface_delete_guard.release();

    return true;
}

void AudioDevice::deinit_codec_recorder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_iface_initialized(CODEC_RECORDER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec recorder is not initialized, skip");
        return;
    }

    interfaces_.erase(CODEC_RECORDER_IMPL_NAME);
}
#endif // BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL

#if BROOKESIA_HAL_ADAPTOR_ENABLE_AUDIO_DEVICE
BROOKESIA_PLUGIN_REGISTER_SINGLETON_WITH_SYMBOL(
    Device, AudioDevice, AudioDevice::DEVICE_NAME, AudioDevice::get_instance(),
    BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_PLUGIN_SYMBOL
);
#endif

} // namespace esp_brookesia::hal
