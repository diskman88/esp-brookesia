/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * @file device.cpp
 * @brief HAL 适配层 - 音频设备实现
 *
 * 该文件实现了 AudioDevice 类，负责管理音频编解码器的播放和录音接口。
 * 通过 esp_board_manager 初始化底层音频硬件，并将接口注册到 HAL 接口注册表。
 */

#include "esp_board_manager_includes.h"           // 板级管理器头文件
#include "brookesia/hal_adaptor/macro_configs.h"  // HAL 适配层配置宏
#if !BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1     // 禁用调试日志
#endif
#include "private/utils.hpp"                       // 私有工具函数
#include "brookesia/lib_utils/function_guard.hpp"  // RAII 函数守卫
#include "brookesia/hal_adaptor/audio/device.hpp"  // 音频设备头文件
#include "codec_player_impl.hpp"                   // 播放接口实现
#include "codec_recorder_impl.hpp"                 // 录音接口实现

namespace esp_brookesia::hal {

/**
 * @brief 设置录音接口的配置信息
 *
 * 此函数必须在录音接口初始化之前调用，用于预设录音参数。
 *
 * @param info 录音能力信息（位宽、声道数、采样率、增益等）
 * @return true 设置成功，false 设置失败（已初始化时失败）
 */
bool AudioDevice::set_codec_recorder_info(AudioCodecRecorderIface::Info info)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();  // RAII 日志守卫

    BROOKESIA_LOGD("Params: info(%1%)", BROOKESIA_DESCRIBE_TO_STR(info));  // 打印配置参数

    // 检查录音接口是否已初始化，必须在初始化前调用
    BROOKESIA_CHECK_FALSE_RETURN(
        !is_iface_initialized(CODEC_RECORDER_IMPL_NAME), false, 
        "Should called before initializing codec recorder"
    );

    // 保存配置信息，供后续 init_codec_recorder 使用
    codec_recorder_info_ = info;

    return true;
}

/**
 * @brief 设备探测函数
 *
 * 检查音频设备是否存在。对于音频编解码器，通常总是存在的，
 * 因此直接返回 true。
 *
 * @return true 设备存在，false 设备不存在
 */
bool AudioDevice::probe()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    return true;  // 音频设备通常总是存在
}

/**
 * @brief 设备初始化函数（由 Device::init() 调用）
 *
 * 初始化流程：
 * 1. 初始化编解码器播放接口（如果启用）
 * 2. 初始化编解码器录音接口（如果启用）
 * 3. 检查是否至少有一个有效接口被初始化
 *
 * @return true 初始化成功，false 初始化失败
 */
bool AudioDevice::on_init()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 初始化播放接口（条件编译）
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
    BROOKESIA_CHECK_FALSE_EXECUTE(init_codec_player(), {}, 
        { BROOKESIA_LOGE("Failed to init codec player"); });
#endif

    // 初始化录音接口（条件编译）
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
    BROOKESIA_CHECK_FALSE_EXECUTE(init_codec_recorder(), {}, 
        { BROOKESIA_LOGE("Failed to init codec recorder"); });
#endif

    // 确保至少有一个接口被初始化
    BROOKESIA_CHECK_FALSE_RETURN(!interfaces_.empty(), false, "No valid audio interfaces initialized");

    return true;
}

/**
 * @brief 设备反初始化函数（由 Device::deinit() 调用）
 *
 * 反初始化流程：
 * 1. 反初始化录音接口（如果启用）
 * 2. 反初始化播放接口（如果启用）
 *
 * 注意：反初始化顺序与初始化顺序相反，确保资源正确释放。
 */
void AudioDevice::on_deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 反初始化录音接口（条件编译）
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
    deinit_codec_recorder();
#endif

    // 反初始化播放接口（条件编译）
#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
    deinit_codec_player();
#endif
}

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_PLAYER_IMPL
/**
 * @brief 初始化编解码器播放接口
 *
 * 初始化流程：
 * 1. 检查是否已初始化（避免重复初始化）
 * 2. 创建 AudioCodecPlayerImpl 实例
 * 3. 设置 RAII 异常保护（确保创建失败时清理资源）
 * 4. 验证接口实例有效性
 * 5. 将接口注册到设备的接口列表
 * 6. 释放异常保护（表示初始化成功）
 *
 * @return true 初始化成功，false 初始化失败
 */
bool AudioDevice::init_codec_player()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();  // RAII 日志守卫

    // 检查播放接口是否已初始化
    if (is_iface_initialized(CODEC_PLAYER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec player is already initialized, skip");
        return true;  // 已初始化，直接返回成功
    }

    // 创建播放接口实现实例
    std::shared_ptr<AudioCodecPlayerImpl> iface = nullptr;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        iface = std::make_shared<AudioCodecPlayerImpl>(), false, 
        "Failed to create codec player interface"
    );

    // 设置 RAII 异常保护
    lib_utils::FunctionGuard iface_delete_guard([this, &iface]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        iface.reset();  // 清理资源
    });

    // 验证接口实例有效性
    BROOKESIA_CHECK_FALSE_RETURN(iface->is_valid(), false, "Failed to create codec player interface");

    // 将接口注册到设备的接口列表
    // KEY: "Audio:CodecPlayer"，VALUE: AudioCodecPlayerImpl 实例
    interfaces_.emplace(CODEC_PLAYER_IMPL_NAME, iface);

    // 释放异常保护（表示初始化成功）
    iface_delete_guard.release();

    return true;
}

/**
 * @brief 反初始化编解码器播放接口
 *
 * 清理流程：
 * 1. 检查是否已初始化（避免重复反初始化）
 * 2. 从设备接口列表中移除播放接口
 *
 * 注意：接口对象会通过智能指针自动释放。
 */
void AudioDevice::deinit_codec_player()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查播放接口是否已初始化
    if (!is_iface_initialized(CODEC_PLAYER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec player is not initialized, skip");
        return;
    }

    // 从接口列表中移除，智能指针会自动释放资源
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

/**
 * @brief 反初始化编解码器录音接口
 *
 * 清理流程：
 * 1. 检查是否已初始化（避免重复反初始化）
 * 2. 从设备接口列表中移除录音接口
 *
 * 注意：接口对象会通过智能指针自动释放。
 */
void AudioDevice::deinit_codec_recorder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查录音接口是否已初始化
    if (!is_iface_initialized(CODEC_RECORDER_IMPL_NAME)) {
        BROOKESIA_LOGD("Codec recorder is not initialized, skip");
        return;
    }

    // 从接口列表中移除，智能指针会自动释放资源
    interfaces_.erase(CODEC_RECORDER_IMPL_NAME);
}
#endif // BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL

/**
 * @brief 音频设备单例插件注册
 *
 * 通过插件系统注册 AudioDevice 为 HAL 设备，使其能够被 DeviceRegistry 发现和管理。
 *
 * 参数说明：
 * - Device: 基类类型
 * - AudioDevice: 派生类类型
 * - AudioDevice::DEVICE_NAME: 设备名称（"Audio"）
 * - AudioDevice::get_instance(): 单例获取函数
 * - BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_PLUGIN_SYMBOL: 插件符号（用于动态加载）
 */
#if BROOKESIA_HAL_ADAPTOR_ENABLE_AUDIO_DEVICE
BROOKESIA_PLUGIN_REGISTER_SINGLETON_WITH_SYMBOL(
    Device, AudioDevice, AudioDevice::DEVICE_NAME, AudioDevice::get_instance(),
    BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_PLUGIN_SYMBOL
);
#endif

} // namespace esp_brookesia::hal
