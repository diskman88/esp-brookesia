/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * @file codec_recorder_impl.cpp
 * @brief HAL 适配层 - 音频编解码器录音接口实现
 *
 * 该文件实现了 AudioCodecRecorderIface 抽象接口，通过 esp_board_manager 和 esp_codec_dev
 * 驱动实现实际的音频录音功能。
 */
#include <cstring>
#include <string>
#include <utility>
#include "esp_board_manager_includes.h"           // 板级管理器头文件
#include "brookesia/hal_adaptor/macro_configs.h"  // HAL 适配层配置宏
#if !BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_IMPL_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1     // 禁用调试日志
#endif
#include "private/utils.hpp"                       // 私有工具函数
#include "codec_recorder_impl.hpp"                 // 录音接口实现头文件

#if BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
#include "esp_codec_dev.h"                         // ESP 编解码器驱动

namespace esp_brookesia::hal {

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// 匿名命名空间 - 内部辅助函数 /////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace {

/**
 * @brief 从设备句柄结构体中提取编解码器句柄
 *
 * @param handles 板级管理器返回的设备句柄结构体指针
 * @return 编解码器设备句柄
 */
esp_codec_dev_handle_t get_codec_handle(void *handles)
{
    // 将通用指针转换为音频编解码器句柄结构体，然后提取 codec_dev 字段
    return reinterpret_cast<dev_audio_codec_handles_t *>(handles)->codec_dev;
}

/**
 * @brief 从 Kconfig 配置生成录音能力信息
 *
 * 从编译时配置宏中读取录音参数：位宽、声道数、采样率、麦克风布局、增益等。
 *
 * @return 录音能力信息结构体
 */
AudioCodecRecorderIface::Info generate_info()
{
    // 初始化录音能力信息结构体，从 Kconfig 宏读取配置
    AudioCodecRecorderIface::Info info = {
        .bits = BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_BITS,           // 采样位宽（如 16 bits）
        .channels = BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_CHANNELS,   // 声道数（如 1 单声道）
        .sample_rate = BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_SAMPLE_RATE, // 采样率（如 16000 Hz）
        .mic_layout = BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_MIC_LAYOUT,   // 麦克风布局描述
        .general_gain = std::stof(BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_GENERAL_GAIN), // 全局增益
        .channel_gains = {},        // 通道增益映射表（初始为空）
    };

    // 从 JSON 配置中解析通道增益
    auto result = BROOKESIA_DESCRIBE_JSON_DESERIALIZE(
                      BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_CHANNEL_GAINS, info.channel_gains
                  );
    if (!result) {
        // 解析失败时记录错误日志，但不中断执行
        BROOKESIA_LOGE("Invalid channel gains config: %1%", BROOKESIA_HAL_ADAPTOR_AUDIO_CODEC_RECORDER_CHANNEL_GAINS);
    }

    return info;
}

} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// AudioCodecRecorderImpl 类实现 ///////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * @brief 构造函数 - 初始化录音接口实现
 *
 * 初始化流程：
 * 1. 调用基类构造函数，传入录音能力信息（如果未提供则从配置生成）
 * 2. 通过 esp_board_manager 初始化音频 ADC 设备
 * 3. 获取音频编解码器设备句柄
 *
 * @param info 录音能力信息（可选，如果为空则从 Kconfig 配置生成）
 */
AudioCodecRecorderImpl::AudioCodecRecorderImpl(std::optional<AudioCodecRecorderIface::Info> info)
    : AudioCodecRecorderIface(info.has_value() ? info.value() : generate_info())  // 初始化基类
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();  // RAII 日志守卫，自动记录函数进入/退出

    BROOKESIA_LOGD("Params: info(%1%)", get_info());  // 打印初始化参数

    // 步骤1：通过板级管理器初始化音频 ADC 设备
    auto ret = esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_ADC);
    BROOKESIA_CHECK_ESP_ERR_EXIT(ret, "Failed to init codec ADC");

    // 步骤2：获取音频编解码器设备句柄
    ret = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_ADC, &handles_);
    BROOKESIA_CHECK_ESP_ERR_EXIT(ret, "Failed to get handles");
    BROOKESIA_CHECK_NULL_EXIT(handles_, "Failed to get handles");
}

/**
 * @brief 析构函数 - 清理录音接口资源
 *
 * 清理流程：
 * 1. 调用 close() 关闭录音设备（如果已打开）
 * 2. 通过 esp_board_manager 反初始化音频 ADC 设备
 */
AudioCodecRecorderImpl::~AudioCodecRecorderImpl()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    close();  // 确保录音设备已关闭

    // 反初始化音频 ADC 设备，释放底层资源
    esp_board_manager_deinit_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_ADC);
}

/**
 * @brief 打开录音设备
 *
 * 打开流程：
 * 1. 获取互斥锁（线程安全）
 * 2. 检查是否已打开（避免重复打开）
 * 3. 检查设备是否已初始化
 * 4. 配置采样参数并打开编解码器设备
 * 5. 设置增益参数
 *
 * @return true 打开成功，false 打开失败
 */
bool AudioCodecRecorderImpl::open()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard<boost::mutex> lock(mutex_);  // 线程安全保护

    // 检查是否已打开
    if (is_opened_internal()) {
        BROOKESIA_LOGD("Recorder is already opened, skip");
        return true;
    }

    // 检查设备是否已初始化
    BROOKESIA_CHECK_FALSE_RETURN(is_valid_internal(), false, "Recorder is not initialized");

    // 获取录音能力信息
    auto &info = get_info();

    // 配置采样参数结构体（禁用未初始化字段警告）
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    esp_codec_dev_sample_info_t sample_info = {
        .bits_per_sample = info.bits,     // 采样位宽
        .channel = info.channels,         // 声道数
        .sample_rate = info.sample_rate,  // 采样率
    };
#pragma GCC diagnostic pop

    // 调用底层驱动打开录音设备
    auto ret = esp_codec_dev_open(get_codec_handle(handles_), &sample_info);
    BROOKESIA_CHECK_FALSE_RETURN(ret == ESP_CODEC_DEV_OK, false, "Failed to open recorder: %1%", ret);

    // 标记设备已打开
    is_opened_ = true;

    // 设置全局增益（非阻塞，失败仅记录日志）
    BROOKESIA_CHECK_FALSE_EXECUTE(
        set_general_gain_internal(info.general_gain), {}, 
        { BROOKESIA_LOGE("Failed to set general gain: %1%", ret); }
    );

    // 设置通道增益（非阻塞，失败仅记录日志）
    BROOKESIA_CHECK_FALSE_EXECUTE(
        set_channel_gains_internal(info.channel_gains), {}, 
        { BROOKESIA_LOGE("Failed to set channel gains: %1%", ret); }
    );

    return true;
}

/**
 * @brief 关闭录音设备
 *
 * 关闭流程：
 * 1. 获取互斥锁（线程安全）
 * 2. 检查是否已关闭（避免重复关闭）
 * 3. 调用底层驱动关闭录音设备
 * 4. 标记设备为关闭状态
 */
void AudioCodecRecorderImpl::close()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard<boost::mutex> lock(mutex_);  // 线程安全保护

    // 检查是否已关闭
    if (!is_opened_internal()) {
        BROOKESIA_LOGD("Recorder is not opened, skip");
        return;
    }

    // 调用底层驱动关闭录音设备
    auto ret = esp_codec_dev_close(get_codec_handle(handles_));
    BROOKESIA_CHECK_FALSE_EXECUTE(ret == ESP_CODEC_DEV_OK, {}, 
        { BROOKESIA_LOGE("Failed to close recorder: %1%", ret); });

    // 标记设备已关闭
    is_opened_ = false;
}

/**
 * @brief 读取录音数据
 *
 * 从音频编解码器读取原始 PCM 数据。
 * 注意：此函数被高频调用，已注释掉 trace 日志以避免性能问题。
 *
 * @param data 数据缓冲区指针
 * @param size 要读取的数据字节数
 * @return true 读取成功，false 读取失败
 */
bool AudioCodecRecorderImpl::read_data(uint8_t *data, size_t size)
{
    // BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();  // 高频调用，禁用 trace 日志

    boost::lock_guard<boost::mutex> lock(mutex_);  // 线程安全保护

    // 检查设备是否已打开
    BROOKESIA_CHECK_FALSE_RETURN(is_opened_internal(), false, "Recorder is not opened");

    // 检查数据指针有效性
    BROOKESIA_CHECK_NULL_RETURN(data, false, "Invalid audio data");

    // 调用底层驱动读取音频数据
    auto ret = esp_codec_dev_read(get_codec_handle(handles_), data, size);
    BROOKESIA_CHECK_FALSE_RETURN(ret == ESP_CODEC_DEV_OK, false, "Failed to read audio data: %1%", ret);

    return true;
}

/**
 * @brief 设置全局输入增益（线程安全版本）
 *
 * 获取互斥锁后调用内部实现函数。
 *
 * @param gain 增益值（通常范围 -12dB ~ +12dB）
 * @return true 设置成功，false 设置失败
 */
bool AudioCodecRecorderImpl::set_general_gain(float gain)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard<boost::mutex> lock(mutex_);  // 线程安全保护

    return set_general_gain_internal(gain);
}

/**
 * @brief 设置各通道输入增益（线程安全版本）
 *
 * 获取互斥锁后调用内部实现函数。
 *
 * @param gains 通道增益映射表（键：通道索引，值：增益值）
 * @return true 设置成功，false 设置失败
 */
bool AudioCodecRecorderImpl::set_channel_gains(const std::map<uint8_t, float> &gains)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard<boost::mutex> lock(mutex_);  // 线程安全保护

    return set_channel_gains_internal(gains);
}

/**
 * @brief 设置全局输入增益（内部实现，非线程安全）
 *
 * 直接调用底层驱动设置所有通道的统一增益。
 *
 * @param gain 增益值（通常范围 -12dB ~ +12dB）
 * @return true 设置成功，false 设置失败
 */
bool AudioCodecRecorderImpl::set_general_gain_internal(float gain)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查设备是否已打开
    BROOKESIA_CHECK_FALSE_RETURN(is_opened_internal(), false, "Recorder is not opened");

    // 调用底层驱动设置全局输入增益
    auto ret = esp_codec_dev_set_in_gain(get_codec_handle(handles_), gain);
    BROOKESIA_CHECK_FALSE_RETURN(ret == ESP_CODEC_DEV_OK, false, "Failed to set general gain: %1%", ret);

    return true;
}

/**
 * @brief 设置各通道输入增益（内部实现，非线程安全）
 *
 * 遍历通道增益映射表，为每个通道设置独立的增益值。
 *
 * @param gains 通道增益映射表（键：通道索引，值：增益值）
 * @return true 设置成功，false 设置失败
 */
bool AudioCodecRecorderImpl::set_channel_gains_internal(const std::map<uint8_t, float> &gains)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查设备是否已打开
    BROOKESIA_CHECK_FALSE_RETURN(is_opened_internal(), false, "Recorder is not opened");

    // 遍历所有通道，逐个设置增益
    for (const auto &[channel, gain] : gains) {
        // 使用位掩码指定通道（1 << channel）
        auto ret = esp_codec_dev_set_in_channel_gain(get_codec_handle(handles_), 1UL << channel, gain);
        BROOKESIA_CHECK_FALSE_EXECUTE(ret == ESP_CODEC_DEV_OK, {}, {
            BROOKESIA_LOGE("Failed to set channel(%1%) gain(%2%): %3%", channel, gain, ret);
        });
    }

    return true;
}

} // namespace esp_brookesia::hal
#endif // BROOKESIA_HAL_ADAPTOR_AUDIO_ENABLE_CODEC_RECORDER_IMPL
