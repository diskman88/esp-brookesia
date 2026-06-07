/**
 * @file service_audio.cpp
 * @brief Audio 服务实现
 * 
 * Audio 服务是音频功能的核心管理器，负责：
 * - 音频播放（通过 AudioCodecPlayer 接口）
 * - 音频录制（通过 AudioCodecRecorder 接口）
 * - AFE（Audio Front-End）配置（唤醒词检测和VAD）
 * - 音频编解码（Encoder/Decoder）
 * - 播放列表管理
 * 
 * 该服务继承了 ServiceBase，提供了标准的函数调用和事件发布接口
 */

/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// 标准库头文件
#include <cmath>
#include <chrono>
#include <algorithm>
#include <mutex>
#include <string>

// Boost 库头文件
#include "boost/format.hpp"
#include "boost/thread.hpp"

// ESP-IDF 头文件
#include "esp_bit_defs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_gmf_afe.h"
#include "model_path.h"

// Brookesia 服务音频配置
#include "brookesia/service_audio/macro_configs.h"

// 调试日志控制：如果禁用了调试日志，则禁用跟踪日志
#if !BROOKESIA_SERVICE_AUDIO_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif

// 私有工具函数
#include "private/utils.hpp"
#include "private/type_converter.hpp"
#include "audio_processor.h"

// Brookesia 库
#include "brookesia/lib_utils/plugin.hpp"
#include "brookesia/lib_utils/function_guard.hpp"
#include "brookesia/service_manager/macro_configs.h"
#include "brookesia/service_helper/device.hpp"

// HAL 接口
#include "brookesia/hal_interface/interfaces/audio/codec_player.hpp"
#include "brookesia/hal_interface/interfaces/audio/codec_recorder.hpp"
#include "brookesia/hal_interface/device.hpp"

// 服务音频头文件
#include "brookesia/service_audio/service_audio.hpp"

namespace esp_brookesia::service {

// 使用 Device Helper 类型别名
using DeviceHelper = helper::Device;

// 常量定义
constexpr size_t ENCODER_FETCH_DATA_SIZE_MORE = 100;      // 编码器额外获取数据大小
constexpr size_t GET_WAKE_WORDS_THREAD_STACK_SIZE = 5 * 1024;  // 获取唤醒词线程栈大小
constexpr size_t RECORDER_THREAD_STACK_SIZE = 5 * 1024;     // 录音线程栈大小

namespace {
/**
 * @brief 获取当前时间（毫秒）
 * 
 * 使用 std::chrono 获取系统启动以来的时间
 * 
 * @return int64_t 当前时间戳（毫秒）
 */
inline int64_t get_current_time_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

/**
 * @brief 获取播放器配置
 * 
 * 根据编译配置获取音频播放器配置
 * 包括：位深、通道数、采样率
 * 
 * @return hal::AudioCodecPlayerIface::Config 播放器配置
 */
inline hal::AudioCodecPlayerIface::Config get_player_config()
{
    hal::AudioCodecPlayerIface::Config config{
#if CONFIG_AUDIO_SIMPLE_PLAYER_BIT_CVT_DEST_24BIT
        // 如果配置了24位输出
        .bits = 24,
#elif CONFIG_AUDIO_SIMPLE_PLAYER_BIT_CVT_DEST_32BIT
        // 如果配置了32位输出
        .bits = 32,
#else
        // 默认16位输出
        .bits = 16,
#endif
#ifdef CONFIG_AUDIO_SIMPLE_PLAYER_CH_CVT_DEST
        // 如果配置了目标通道数
        .channels = CONFIG_AUDIO_SIMPLE_PLAYER_CH_CVT_DEST,
#else
        // 默认双声道
        .channels = 2,
#endif
        // 采样率配置
        .sample_rate = CONFIG_AUDIO_SIMPLE_PLAYER_RESAMPLE_DEST_RATE,
    };
    return config;
}

/**
 * @brief 录音设备打开包装器
 * 
 * 由于 audio_recorder_open() 需要访问 Flash，
 * 如果当前线程栈在 Flash 缓存区域，会导致崩溃。
 * 因此，当检测到栈不在 SRAM 时，需要在新线程中打开录音设备。
 * 
 * @param config 录音配置
 * @param recorder_handle [out] 录音句柄
 * @return true 打开成功，false 打开失败
 */
bool audio_recorder_open_wrapper(const audio_recorder_config_t *config, audio_recorder_handle_t *recorder_handle)
{
    BROOKESIA_LOG_TRACE_GUARD();

    esp_err_t recorder_open_result = ESP_OK;
    
    // 录音设备打开函数
    auto recorder_open_func = [&]() {
        BROOKESIA_LOG_TRACE_GUARD();
        recorder_open_result = audio_recorder_open(const_cast<audio_recorder_config_t *>(config), recorder_handle);
    };
    
    // 检查线程栈缓存安全
    if (!lib_utils::ThreadConfig::check_stack_cache_safe()) {
        // 栈不安全，需要在新线程中打开（栈在SRAM中）
        BROOKESIA_LOGD("Opening recorder in new thread");
        BROOKESIA_THREAD_CONFIG_GUARD({
            .stack_size = RECORDER_THREAD_STACK_SIZE,
            .stack_in_ext = false,  // 栈在内部RAM，不在Flash缓存区域
        });
        BROOKESIA_CHECK_EXCEPTION_RETURN(
            boost::thread(recorder_open_func).join(), false, "Failed to open recorder in new thread"
        );
    } else {
        // 栈安全，可以在当前线程中打开
        BROOKESIA_LOGD("Opening recorder in current thread");
        recorder_open_func();
    }
    BROOKESIA_CHECK_ESP_ERR_RETURN(recorder_open_result, false, "Failed to open recorder");

    return true;
}

/**
 * @brief 录音设备关闭包装器
 * 
 * 与打开类似，关闭录音设备也需要访问 Flash，
 * 如果当前线程栈在 Flash 缓存区域，需要在新线程中关闭。
 * 
 * @param recorder_handle 录音句柄
 * @return true 关闭成功，false 关闭失败
 */
bool audio_recorder_close_wrapper(audio_recorder_handle_t recorder_handle)
{
    BROOKESIA_LOG_TRACE_GUARD();

    esp_err_t recorder_close_result = ESP_OK;
    
    // 录音设备关闭函数
    auto recorder_close_func = [&]() {
        BROOKESIA_LOG_TRACE_GUARD();
        recorder_close_result = audio_recorder_close(recorder_handle);
    };
    
    // 检查线程栈缓存安全
    if (!lib_utils::ThreadConfig::check_stack_cache_safe()) {
        // 栈不安全，需要在新线程中关闭
        BROOKESIA_LOGD("Closing recorder in new thread");
        BROOKESIA_THREAD_CONFIG_GUARD({
            .stack_size = RECORDER_THREAD_STACK_SIZE,
            .stack_in_ext = false,
        });
        BROOKESIA_CHECK_EXCEPTION_RETURN(
            boost::thread(recorder_close_func).join(), false, "Failed to close recorder in new thread"
        );
    } else {
        // 栈安全，可以在当前线程中关闭
        BROOKESIA_LOGD("Closing recorder in current thread");
        recorder_close_func();
    }
    BROOKESIA_CHECK_ESP_ERR_RETURN(recorder_close_result, false, "Failed to close recorder");

    return true;
}
} // namespace

/**
 * @brief 服务初始化回调
 * 
 * 在服务生命周期中调用一次，用于初始化资源
 * 这里仅打印版本信息
 * 
 * @return true 初始化成功
 */
bool Audio::on_init()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGI(
        "Version: %1%.%2%.%3%", BROOKESIA_SERVICE_AUDIO_VER_MAJOR, BROOKESIA_SERVICE_AUDIO_VER_MINOR,
        BROOKESIA_SERVICE_AUDIO_VER_PATCH
    );

    return true;
}

/**
 * @brief 服务反初始化回调
 * 
 * 在服务销毁前调用，用于释放资源
 */
void Audio::on_deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGI("Deinitialized");
}

/**
 * @brief 服务启动回调
 * 
 * 启动音频服务的核心流程：
 * 1. 获取并打开音频播放接口
 * 2. 获取并打开音频录制接口
 * 3. 初始化音频管理器
 * 4. 打开播放会话
 * 
 * 使用 FunctionGuard 确保失败时正确清理资源
 * 
 * @return true 启动成功，false 启动失败
 */
bool Audio::on_start()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 1. 获取音频播放接口
    auto [player_name, player_iface] = hal::get_first_interface<hal::AudioCodecPlayerIface>();
    BROOKESIA_CHECK_NULL_RETURN(player_iface, false, "Failed to get audio player interface");
    
    // 打开播放器
    BROOKESIA_CHECK_FALSE_RETURN(player_iface->open(get_player_config()), false, "Failed to open audio dac");
    
    // 使用 FunctionGuard 确保失败时关闭播放器
    lib_utils::FunctionGuard close_player_guard([this, player_iface]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        player_iface->close();
    });

    // 2. 获取音频录制接口
    auto [recorder_name, recorder_iface] = hal::get_first_interface<hal::AudioCodecRecorderIface>();
    BROOKESIA_CHECK_NULL_RETURN(recorder_iface, false, "Failed to get audio recorder interface");
    
    // 打开录音设备（可能在新线程中）
    BROOKESIA_CHECK_FALSE_RETURN(recorder_iface->open(), false, "Failed to open audio adc");
    
    // 使用 FunctionGuard 确保失败时关闭录音设备
    lib_utils::FunctionGuard close_recorder_guard([this, recorder_iface]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        recorder_iface->close();
    });

    // 3. 初始化音频管理器
    auto &recorder_info = recorder_iface->get_info();
    
    // 播放器写入回调：将数据写入硬件
    auto player_write_cb = +[](uint8_t *data, int size, void *ctx) {
        auto player_iface = static_cast<hal::AudioCodecPlayerIface *>(ctx);
        BROOKESIA_CHECK_NULL_RETURN(player_iface, ESP_FAIL, "Invalid context");

        return player_iface->write_data(data, size) ? ESP_OK : ESP_FAIL;
    };
    
    // 录音读取回调：从硬件读取数据
    auto recorder_read_cb = +[](uint8_t *data, int size, void *ctx) {
        auto recorder_iface = static_cast<hal::AudioCodecRecorderIface *>(ctx);
        BROOKESIA_CHECK_NULL_RETURN(recorder_iface, ESP_FAIL, "Invalid context");

        auto result = recorder_iface->read_data(data, size);
        if (result) {
            // 通知 Audio 实例有新的录音数据
            Audio::get_instance().on_recorder_input_data(data, size);
        }

        return result ? ESP_OK : ESP_FAIL;
    };
    
    // 配置音频管理器
    audio_manager_config_t manager_config = {
        .play_io = {
            .read_cb = nullptr,                    // 播放器不需要读取
            .read_ctx = nullptr,
            .write_cb = player_write_cb,          // 写入回调
            .write_ctx = player_iface.get(),
        },
        .rec_io = {
            .read_cb = recorder_read_cb,           // 读取回调
            .read_ctx = recorder_iface.get(),
            .write_cb = nullptr,                  // 录音机不需要写入
            .write_ctx = nullptr,
        },
        .mic_layout = {0},
        .board_sample_rate = static_cast<int>(recorder_info.sample_rate),  // 板级采样率
        .board_bits = static_cast<int>(recorder_info.bits),               // 板级位深
        .board_channels = static_cast<int>(recorder_info.channels),       // 板级通道数
    };
    
    // 安全复制麦克风布局字符串
    if (!recorder_info.mic_layout.empty()) {
        std::strncpy(
            manager_config.mic_layout, recorder_info.mic_layout.c_str(), sizeof(manager_config.mic_layout) - 1
        );
        manager_config.mic_layout[sizeof(manager_config.mic_layout) - 1] = '\0';
    }
    
    // 初始化音频管理器
    BROOKESIA_CHECK_ESP_ERR_RETURN(audio_manager_init(&manager_config), false, "Failed to initialize audio manager");

    // 4. 打开播放会话
    auto playback_event_cb = +[](audio_play_state_t state, void *ctx) {
        auto self = static_cast<Audio *>(ctx);
        BROOKESIA_CHECK_NULL_EXIT(self, "Invalid context");
        self->on_playback_event(state);
    };
    
    // 转换播放配置
    auto playback_config = TypeConverter::convert(
                               playback_config_, reinterpret_cast<const void *>(playback_event_cb), this
                           );
    
    // 打开播放会话
    BROOKESIA_CHECK_ESP_ERR_RETURN(
        audio_playback_open(&playback_config, reinterpret_cast<audio_playback_handle_t *>(&playback_handle_)),
        false, "Failed to open playback"
    );

    // 更新状态
    play_state_ = AudioPlayState::Idle;
    player_iface_ = player_iface;
    recorder_iface_ = recorder_iface;

    // 释放清理保护（成功路径）
    close_player_guard.release();
    close_recorder_guard.release();

    return true;
}

/**
 * @brief 服务停止回调
 * 
 * 停止音频服务的核心流程：
 * 1. 清空播放队列
 * 2. 关闭播放会话
 * 3. 停止编码器和解码器
 * 4. 关闭音频管理器
 * 5. 关闭录音和播放接口
 * 
 */
void Audio::on_stop()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 1. 清空播放 URL 队列和播放列表状态
    std::queue<PlayUrlRequest>().swap(play_url_queue_);
    is_processing_queue_ = false;

    // 取消播放列表定时任务
    cancel_playlist_scheduled_task();

    // 2. 关闭播放会话
    BROOKESIA_CHECK_ESP_ERR_EXECUTE(
    audio_playback_close(TypeConverter::to_playback_handle(playback_handle_)), {}, {
        BROOKESIA_LOGE("Failed to close playback");
    });
    playback_handle_ = nullptr;

    // 3. 停止编码器和解码器
    stop_encoder();
    stop_decoder();

    // 4. 关闭音频管理器
    BROOKESIA_CHECK_ESP_ERR_EXECUTE(audio_manager_deinit(), {}, {
        BROOKESIA_LOGE("Failed to deinitialize audio manager");
    });

    // 5. 关闭录音和播放接口
    if (player_iface_) {
        player_iface_->close();
    }
    if (recorder_iface_) {
        recorder_iface_->close();
    }

    // 释放接口指针
    player_iface_.reset();
    recorder_iface_.reset();
}

/**
 * @brief 设置播放配置
 * 
 * 配置音频播放参数，如任务优先级、混音增益等
 * 
 * @param config 播放配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_playback_config(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    // 从 JSON 解析配置
    AudioPlaybackConfig playback_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, playback_config)) {
        return std::unexpected("Invalid playback config");
    }

    // 保存配置
    playback_config_ = playback_config;

    return {};
}

/**
 * @brief 设置编码器静态配置
 * 
 * 配置音频编码器的任务参数，如线程栈大小、优先级等
 * 
 * @param config 编码器静态配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_encoder_static_config(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    // 从 JSON 解析配置
    AudioEncoderStaticConfig encoder_static_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, encoder_static_config)) {
        return std::unexpected("Invalid encoder static config");
    }

    // 保存配置
    encoder_static_config_ = encoder_static_config;

    return {};
}

/**
 * @brief 设置解码器静态配置
 * 
 * 配置音频解码器的任务参数
 * 
 * @param config 解码器静态配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_decoder_static_config(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    // 从 JSON 解析配置
    AudioDecoderStaticConfig decoder_static_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, decoder_static_config)) {
        return std::unexpected("Invalid decoder static config");
    }

    // 保存配置
    decoder_static_config_ = decoder_static_config;

    return {};
}

/**
 * @brief 设置 AFE 配置
 * 
 * 配置音频前端参数，包括：
 * - WakeNet：唤醒词检测
 * - VAD：语音活动检测
 * 
 * @param config AFE 配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_afe_config(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    // 从 JSON 解析配置
    AudioAFE_Config afe_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, afe_config)) {
        return std::unexpected("Invalid AFE config");
    }

    // 保存配置
    afe_config_ = afe_config;

    return {};
}

/**
 * @brief 获取 AFE 唤醒词列表
 * 
 * 从模型分区中读取所有可用的唤醒词
 * 
 * @return boost::json::array 唤醒词数组
 */
std::expected<boost::json::array, std::string> Audio::function_get_afe_wake_words()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查是否配置了 WakeNet
    if (!afe_config_.wakenet.has_value()) {
        return boost::json::array();
    }

    auto partition_label = afe_config_.wakenet.value().model_partition_label;
    if (partition_label.empty()) {
        return boost::json::array();
    }

    std::vector<std::string> wake_words_array;
    
    // 获取唤醒词的内部函数
    auto get_wake_words = [&wake_words_array, partition_label]() {
        // 初始化 SR 模型
        auto models = esp_srmodel_init(partition_label.c_str());
        BROOKESIA_CHECK_NULL_EXIT(models, "Failed to get models");

        // 遍历所有模型
        for (size_t i = 0; i < models->num; i++) {
            // 获取单个模型的唤醒词
            auto wake_words_str = esp_srmodel_get_wake_words(models, models->model_name[i]);
            if (!wake_words_str) {
                BROOKESIA_LOGE("Failed to get wake words for model: %1%", models->model_name[i]);
                continue;
            }

            BROOKESIA_LOGD("Wake words for model: %1%: %2%", models->model_name[i], wake_words_str);

            // 如果多个唤醒词用分号分隔，需要拆分
            std::string wake_words(wake_words_str);
            free(wake_words_str);

            // 按分号拆分
            size_t pos = 0;
            while ((pos = wake_words.find(';')) != std::string::npos) {
                std::string wake_word = wake_words.substr(0, pos);
                // 去除首尾空白
                wake_word.erase(0, wake_word.find_first_not_of(" \t"));
                wake_word.erase(wake_word.find_last_not_of(" \t") + 1);
                if (!wake_word.empty()) {
                    wake_words_array.push_back(wake_word);
                }
                wake_words.erase(0, pos + 1);
            }
            
            // 处理最后一个唤醒词（如果没有分号）
            wake_words.erase(0, wake_words.find_first_not_of(" \t"));
            wake_words.erase(wake_words.find_last_not_of(" \t") + 1);
            if (!wake_words.empty()) {
                wake_words_array.push_back(wake_words);
            }
        }
    };

    // 检查是否可以在当前线程中执行
    if (lib_utils::ThreadConfig::check_stack_cache_safe() || (get_static_srmodels() != nullptr)) {
        // 可以在当前线程执行
        BROOKESIA_LOGD("Getting wake words in current thread");
        get_wake_words();
    } else {
        // 需要在新线程中执行（访问 Flash）
        BROOKESIA_LOGD("Getting wake words in new thread");
        BROOKESIA_THREAD_CONFIG_GUARD({
            .stack_size = GET_WAKE_WORDS_THREAD_STACK_SIZE,
            .stack_in_ext = false,
        });
        BROOKESIA_CHECK_EXCEPTION_RETURN(
            boost::thread(get_wake_words).join(), boost::json::array(), "Failed to get wake words in new thread"
        );
    }

    return BROOKESIA_DESCRIBE_TO_JSON(wake_words_array).as_array();
}

/**
 * @brief 暂停 AFE 唤醒结束任务
 * 
 * 暂停正在运行的唤醒结束检测任务
 * 
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_pause_afe_wakeup_end()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查任务是否在运行
    if (!is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Not running, skip");
        return {};
    }

    // 暂停任务
    if (!pause_afe_wakeup_end_task()) {
        return std::unexpected("Pause afe wakeup end task failed");
    }

    return {};
}

/**
 * @brief 恢复 AFE 唤醒结束任务
 * 
 * 恢复之前暂停的唤醒结束检测任务
 * 
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_resume_afe_wakeup_end()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 检查任务是否在运行
    if (!is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Not running, skip");
        return {};
    }

    // 更新任务
    if (!update_afe_wakeup_end_task()) {
        return std::unexpected("Update afe wakeup end task failed");
    }

    return {};
}

/**
 * @brief 播放单个 URL
 * 
 * @param url 音频文件 URL
 * @param config 播放配置（延迟、循环次数等）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_play_url(const std::string &url, const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: url(%1%), config(%2%)", url, BROOKESIA_DESCRIBE_TO_STR(config));

    // 从 JSON 解析播放配置
    AudioPlayUrlConfig play_url_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, play_url_config)) {
        return std::unexpected("Invalid play URL config");
    }

    if (play_url_config.interrupt) {
        // interrupt=true：中断当前播放，清空队列
        std::queue<PlayUrlRequest>().swap(play_url_queue_);
        is_processing_queue_ = false;

        // 取消播放列表定时任务
        cancel_playlist_scheduled_task();
        // 立即开始播放新 URL
        start_playlist({url}, play_url_config);
    } else {
        // interrupt=false：添加到队列
        play_url_queue_.push({{url}, play_url_config});
        is_processing_queue_ = true;
        BROOKESIA_LOGD("Added URL to queue, queue size: %1%", play_url_queue_.size());

        // 如果当前空闲，开始处理队列
        if (play_state_ == AudioPlayState::Idle && !playlist_state_.is_active) {
            process_play_url_queue();
        }
    }

    return {};
}

/**
 * @brief 播放多个 URL（播放列表）
 * 
 * @param urls 音频文件 URL 数组
 * @param config 播放配置
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_play_urls(const boost::json::array &urls, const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: urls(%1%), config(%2%)", urls.size(), BROOKESIA_DESCRIBE_TO_STR(config));

    // 检查 URL 数组是否为空
    if (urls.empty()) {
        return std::unexpected("URLs array is empty");
    }

    // 从 JSON 数组解析 URL 列表
    std::vector<std::string> url_list;
    url_list.reserve(urls.size());
    for (const auto &url_value : urls) {
        if (url_value.is_string()) {
            url_list.push_back(std::string(url_value.as_string()));
        } else {
            return std::unexpected("Invalid URL in array: expected string");
        }
    }

    // 从 JSON 解析播放配置
    AudioPlayUrlConfig play_url_config = {};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, play_url_config)) {
        return std::unexpected("Invalid play URL config");
    }

    if (play_url_config.interrupt) {
        // 中断模式：清空队列，立即播放
        std::queue<PlayUrlRequest>().swap(play_url_queue_);
        is_processing_queue_ = false;

        cancel_playlist_scheduled_task();
        start_playlist(std::move(url_list), play_url_config);
    } else {
        // 队列模式：添加到队列
        play_url_queue_.push({std::move(url_list), play_url_config});
        is_processing_queue_ = true;
        BROOKESIA_LOGD("Queued playlist request, queue size: %1%", play_url_queue_.size());

        // 如果当前空闲，开始处理队列
        if (play_state_ == AudioPlayState::Idle && !playlist_state_.is_active) {
            process_play_url_queue();
        }
    }

    return {};
}

/**
 * @brief 开始播放播放列表
 * 
 * 初始化播放列表状态并开始播放第一个 URL
 * 
 * @param urls URL 列表
 * @param config 播放配置
 */
void Audio::start_playlist(std::vector<std::string> urls, const AudioPlayUrlConfig &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 计算总循环次数（0 表示无限循环，这里限制为1）
    uint32_t total_loops = (config.loop_count == 0) ? 1 : config.loop_count;
    uint32_t new_session_id = 0;

    // 重置播放列表状态
    playlist_state_.is_active = false;
    playlist_state_.urls = std::move(urls);
    playlist_state_.config = config;
    playlist_state_.current_url_index = 0;
    playlist_state_.current_loop = 0;
    playlist_state_.total_loops = total_loops;
    playlist_state_.scheduled_task_id = 0;
    playlist_state_.pause_start_ms = 0;
    playlist_state_.paused_duration_ms = 0;
    playlist_state_.start_time_ms = 0;
    
    // 生成新的会话 ID（用于区分不同的播放会话）
    new_session_id = ++playlist_session_counter_;
    playlist_state_.session_id = new_session_id;

    BROOKESIA_LOGD("Starting playlist: %1% URLs x %2% loops, session %3%", urls.size(), total_loops, new_session_id);

    // 开始播放第一个 URL
    play_playlist_url_at_index(0);
}

/**
 * @brief 播放播放列表中指定索引的 URL
 * 
 * 通过任务调度器延迟播放（支持 delay_ms 延迟配置）：
 * 1. 检查索引是否有效
 * 2. 获取当前播放信息（URL、会话ID、循环计数）
 * 3. 计算延迟时间
 * 4. 使用任务调度器 post 延迟任务
 * 
 * 延迟机制允许播放列表中相邻 URL 之间有一定时间间隔
 * 
 * @param index 播放列表中的索引
 */
void Audio::play_playlist_url_at_index(size_t index)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    std::string url;
    uint32_t delay_ms = 0;
    uint32_t session_id = 0;
    uint32_t current_loop = 0;
    uint32_t total_loops = 0;

    // 检查索引是否有效
    if (index >= playlist_state_.urls.size()) {
        return;
    }
    
    // 获取当前播放信息
    url = playlist_state_.urls[index];
    session_id = playlist_state_.session_id;
    current_loop = playlist_state_.current_loop;
    total_loops = playlist_state_.total_loops;

    // 计算延迟时间
    if (index == 0) {
        delay_ms = (current_loop == 0)
                   ? playlist_state_.config.delay_ms      // 第一次播放：使用配置的延迟
                   : playlist_state_.config.loop_interval_ms;  // 循环播放：使用循环间隔
    }

    size_t url_count = playlist_state_.urls.size();

    // 实际播放的函数
    auto do_play = [this, url, session_id, index, current_loop, total_loops, url_count]() {
        // 检查会话是否有效（可能被取消）
        if (playlist_state_.session_id != session_id) {
            BROOKESIA_LOGD("Playlist playback cancelled (session %1% vs current %2%)",
                           session_id, playlist_state_.session_id);
            return;
        }
        
        // 记录开始播放时间
        if (index == 0 && current_loop == 0) {
            playlist_state_.start_time_ms = get_current_time_ms();
        }
        playlist_state_.is_active = true;
        playlist_state_.scheduled_task_id = 0;

        // 打印播放信息
        BROOKESIA_LOGI(
            "Playing [loop %1%/%2%, url %3%/%4%]: %5%", current_loop + 1, total_loops, index + 1, url_count, url
        );

        // 调用播放接口
        if (audio_playback_play(TypeConverter::to_playback_handle(playback_handle_), url.c_str()) != ESP_OK) {
            BROOKESIA_LOGE("Failed to play URL: %1%", url);
            playlist_state_.is_active = false;
        }
    };

    // 使用任务调度器进行延迟播放
    auto scheduler = get_task_scheduler();
    if (scheduler) {
        lib_utils::TaskScheduler::TaskId task_id = 0;
        if (delay_ms > 0) {
            BROOKESIA_LOGD("Scheduling playback after %1% ms delay", delay_ms);
            scheduler->post_delayed(std::move(do_play), delay_ms, &task_id, get_call_task_group());
        } else {
            scheduler->post(std::move(do_play), &task_id, get_call_task_group());
        }
        if (playlist_state_.session_id == session_id) {
            playlist_state_.scheduled_task_id = task_id;
        }
    } else {
        BROOKESIA_LOGW("TaskScheduler not available, executing directly");
        do_play();
    }
}

/**
 * @brief 推进播放列表到下一个 URL
 * 
 * 处理播放列表前进逻辑：
 * 1. 当前 URL 播放完成后，切换到下一个 URL
 * 2. 如果是最后一个 URL，检查是否需要开始下一轮循环
 * 3. 如果是最后一轮循环的最后一个 URL，播放完成
 * 4. 支持超时检测，如果播放超时则停止播放
 * 5. 如果正在处理队列，播放完成后开始处理队列中的下一个请求
 */
void Audio::advance_playlist()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    bool play_next_url = false;
    bool start_next_loop = false;
    bool playlist_finished = false;
    size_t next_url_index = 0;

    if (!playlist_state_.is_active) {
        return;
    }

    playlist_state_.current_url_index++;

    if (playlist_state_.current_url_index < playlist_state_.urls.size()) {
        play_next_url = true;
        next_url_index = playlist_state_.current_url_index;
    } else {
        // Current loop iteration complete
        playlist_state_.current_loop++;

        // Check timeout
        if (playlist_state_.config.timeout_ms > 0) {
            int64_t total_elapsed = get_current_time_ms() - playlist_state_.start_time_ms;
            int64_t effective_elapsed = total_elapsed - playlist_state_.paused_duration_ms;
            if (effective_elapsed >= static_cast<int64_t>(playlist_state_.config.timeout_ms)) {
                BROOKESIA_LOGI("Playlist timeout after %1% ms (effective)", effective_elapsed);
                playlist_state_.is_active = false;
                playlist_finished = true;
            }
        }

        if (!playlist_finished) {
            bool more_loops = (playlist_state_.total_loops == UINT32_MAX) ||
                              (playlist_state_.current_loop < playlist_state_.total_loops);
            if (more_loops) {
                playlist_state_.current_url_index = 0;
                start_next_loop = true;
                BROOKESIA_LOGD("Loop %1%/%2% complete, starting next",
                               playlist_state_.current_loop, playlist_state_.total_loops);
            } else {
                playlist_state_.is_active = false;
                playlist_finished = true;
                BROOKESIA_LOGD("Playlist completed all %1% loops", playlist_state_.total_loops);
            }
        }
    }

    if (play_next_url) {
        play_playlist_url_at_index(next_url_index);
    } else if (start_next_loop) {
        // Publish Idle at loop boundary before starting next loop
        auto idle_result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::PlayStateChanged), {
            BROOKESIA_DESCRIBE_TO_STR(AudioPlayState::Idle)
        });
        BROOKESIA_CHECK_FALSE_EXECUTE(idle_result, {}, {
            BROOKESIA_LOGE("Failed to publish play state changed event");
        });
        play_playlist_url_at_index(0);
    } else if (playlist_finished) {
        auto result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::PlayStateChanged), {
            BROOKESIA_DESCRIBE_TO_STR(AudioPlayState::Idle)
        });
        BROOKESIA_CHECK_FALSE_EXECUTE(result, {}, {
            BROOKESIA_LOGE("Failed to publish play state changed event");
        });

        if (is_processing_queue_) {
            process_play_url_queue();
        }
    }
}

/**
 * @brief 取消播放列表定时任务
 * 
 * 取消已调度的延迟播放任务，通常在：
 * 1. 用户停止播放时
 * 2. 用户中断播放新内容时
 * 3. 服务停止时
 */
void Audio::cancel_playlist_scheduled_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    lib_utils::TaskScheduler::TaskId task_id = 0;
    task_id = playlist_state_.scheduled_task_id;
    playlist_state_.scheduled_task_id = 0;
    playlist_state_.is_active = false;

    if (task_id != 0) {
        auto scheduler = get_task_scheduler();
        if (scheduler) {
            scheduler->cancel(task_id);
            BROOKESIA_LOGD("Cancelled playlist scheduled task: %1%", task_id);
        }
    }
}

/**
 * @brief 暂停播放列表定时任务
 * 
 * 暂停播放列表超时计时器，通常在：
 * 1. 用户暂停播放时
 * 2. VAD 检测到语音活动时
 * 
 * 暂停期间不计入超时计时，以支持语音打断场景
 */
void Audio::suspend_playlist_scheduled_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    lib_utils::TaskScheduler::TaskId task_id = 0;
    task_id = playlist_state_.scheduled_task_id;
    if (playlist_state_.is_active && playlist_state_.pause_start_ms == 0) {
        playlist_state_.pause_start_ms = get_current_time_ms();
        BROOKESIA_LOGD("Playlist timeout paused at %1% ms", playlist_state_.pause_start_ms);
    }

    if (task_id != 0) {
        auto scheduler = get_task_scheduler();
        if (scheduler) {
            if (scheduler->suspend(task_id)) {
                BROOKESIA_LOGD("Suspended playlist scheduled task: %1%", task_id);
            }
        }
    }
}

/**
 * @brief 恢复播放列表定时任务
 * 
 * 恢复之前暂停的播放列表超时计时器：
 * 1. 记录暂停时长并累加到总暂停时间
 * 2. 重启任务调度器中的定时任务
 * 
 * 确保语音活动结束后的超时计时能正确延续
 */
void Audio::resume_playlist_scheduled_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    lib_utils::TaskScheduler::TaskId task_id = 0;
    task_id = playlist_state_.scheduled_task_id;
    if (playlist_state_.is_active && playlist_state_.pause_start_ms != 0) {
        int64_t current_time_ms = get_current_time_ms();
        int64_t pause_duration = current_time_ms - playlist_state_.pause_start_ms;
        playlist_state_.paused_duration_ms += pause_duration;
        playlist_state_.pause_start_ms = 0;
        BROOKESIA_LOGD("Playlist timeout resumed, paused for %1% ms, total paused: %2% ms",
                       pause_duration, playlist_state_.paused_duration_ms);
    }

    if (task_id != 0) {
        auto scheduler = get_task_scheduler();
        if (scheduler) {
            if (scheduler->resume(task_id)) {
                BROOKESIA_LOGD("Resumed playlist scheduled task: %1%", task_id);
            }
        }
    }
}

/**
 * @brief 处理播放 URL 队列
 * 
 * 从队列中取出下一个播放请求并开始播放：
 * 1. 检查队列是否为空
 * 2. 取出队首请求
 * 3. 调用 start_playlist 开始播放
 * 
 * 队列机制支持批量添加播放任务，按 FIFO 顺序执行
 */
void Audio::process_play_url_queue()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    PlayUrlRequest request;
    if (play_url_queue_.empty()) {
        BROOKESIA_LOGD("Play URL queue is empty");
        is_processing_queue_ = false;
        return;
    }
    request = std::move(play_url_queue_.front());
    play_url_queue_.pop();
    is_processing_queue_ = true;
    BROOKESIA_LOGD("Processing request from queue, remaining: %1%", play_url_queue_.size());

    start_playlist(std::move(request.urls), request.config);
}

/**
 * @brief 播放控制函数
 * 
 * 支持的播放控制操作：
 * - Pause：暂停播放，同时暂停超时计时器
 * - Resume：恢复播放，同时恢复超时计时器
 * - Stop：停止播放，取消超时计时器
 * 
 * @param action 控制动作（字符串形式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_play_control(const std::string &action)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: action(%1%)", action);

    AudioPlayControlAction action_enum;
    if (!BROOKESIA_DESCRIBE_STR_TO_ENUM(action, action_enum)) {
        return std::unexpected("Invalid action: " + action);
    }

    auto playback_handle = TypeConverter::to_playback_handle(playback_handle_);

    switch (action_enum) {
    case AudioPlayControlAction::Pause:
        if (audio_playback_pause(playback_handle) != ESP_OK) {
            return std::unexpected("Failed to pause playback");
        }
        suspend_playlist_scheduled_task();
        break;
    case AudioPlayControlAction::Resume:
        if (audio_playback_resume(playback_handle) != ESP_OK) {
            return std::unexpected("Failed to resume playback");
        }
        resume_playlist_scheduled_task();
        break;
    case AudioPlayControlAction::Stop:
        cancel_playlist_scheduled_task();
        if (audio_playback_stop(playback_handle) != ESP_OK) {
            return std::unexpected("Failed to stop playback");
        }
        break;
    }

    return {};
}

/**
 * @brief 设置音量（已废弃）
 * 
 * @deprecated 请使用 Device::SetAudioPlayerVolume
 * 
 * @param volume 音量值（0.0 - 1.0）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_volume(double volume)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: volume(%1%)", volume);

    BROOKESIA_LOGW("[Deprecated] Use `Device::SetAudioPlayerVolume` instead.");

    return DeviceHelper::call_function_sync(DeviceHelper::FunctionId::SetAudioPlayerVolume, volume);
}

/**
 * @brief 获取音量（已废弃）
 * 
 * @deprecated 请使用 Device::GetAudioPlayerVolume
 * 
 * @return 音量值（0.0 - 1.0）或错误信息
 */
std::expected<double, std::string> Audio::function_get_volume()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGW("[Deprecated] Use `Device::GetAudioPlayerVolume` instead.");

    return DeviceHelper::call_function_sync<double>(DeviceHelper::FunctionId::GetAudioPlayerVolume);
}

/**
 * @brief 设置静音（已废弃）
 * 
 * @deprecated 请使用 Device::SetAudioPlayerMute
 * 
 * @param enable 是否静音
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_set_mute(bool enable)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: enable(%1%)", enable);

    BROOKESIA_LOGW("[Deprecated] Use `Device::SetAudioPlayerMute` instead.");

    return DeviceHelper::call_function_sync(DeviceHelper::FunctionId::SetAudioPlayerMute, enable);
}

/**
 * @brief 开始编码器
 * 
 * 启动音频编码器，用于录音数据采集：
 * 1. 配置录音器参数（采样率、通道数、位深等）
 * 2. 打开录音设备
 * 3. 创建数据获取线程，持续读取录音数据
 * 4. 通过事件发布录音数据（EncoderDataReady 事件）
 * 
 * 支持 PCM、Opus 等多种编码格式
 * 
 * @param config 编码器动态配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_start_encoder(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    AudioEncoderDynamicConfig encoder_config;
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, encoder_config)) {
        return std::unexpected("Failed to parse encoder dynamic config");
    }
    if (encoder_config.type == Helper::CodecFormat::PCM) {
        auto &general = encoder_config.general;
        auto target_fetch_data_size = general.frame_duration * general.sample_rate * general.channels *
                                      general.sample_bits / 8 / 1000 + ENCODER_FETCH_DATA_SIZE_MORE;
        if (encoder_config.fetch_data_size != target_fetch_data_size) {
            BROOKESIA_LOGW(
                "Detected different fetch data size for PCM type, adjusted from %1% to %2%",
                encoder_config.fetch_data_size, target_fetch_data_size
            );
            encoder_config.fetch_data_size = target_fetch_data_size;
        }
    }

    if (!start_encoder(encoder_config)) {
        return std::unexpected("Failed to start encoder");
    }

    return {};
}

/**
 * @brief 停止编码器
 * 
 * 停止音频编码器：
 * 1. 中断并等待录音获取线程结束
 * 2. 关闭录音设备
 * 3. 重置编码器状态
 */
std::expected<void, std::string> Audio::function_stop_encoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    stop_encoder();

    return {};
}

/**
 * @brief 暂停编码器
 * 
 * 暂停录音数据采集，但保持录音设备打开状态
 */
std::expected<void, std::string> Audio::function_pause_encoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    set_encoder_paused(true);

    return {};
}

/**
 * @brief 恢复编码器
 * 
 * 恢复之前暂停的录音数据采集
 */
std::expected<void, std::string> Audio::function_resume_encoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    set_encoder_paused(false);

    return {};
}

/**
 * @brief 开始解码器
 * 
 * 启动音频解码器，用于播放编码音频数据：
 * 1. 配置解码器参数
 * 2. 打开音频混合器（Mixer）
 * 3. 打开数据供给器（Feeder）
 * 4. 开始解码播放
 * 
 * 解码器接收外部输入的数据（通过 function_feed_decoder_data）
 * 
 * @param config 解码器动态配置（JSON 格式）
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_start_decoder(const boost::json::object &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    AudioDecoderDynamicConfig decoder_config;
    if (!BROOKESIA_DESCRIBE_FROM_JSON(config, decoder_config)) {
        return std::unexpected("Failed to parse decoder dynamic config");
    }

    if (!start_decoder(decoder_config)) {
        return std::unexpected("Failed to start decoder");
    }

    return {};
}

/**
 * @brief 停止解码器
 * 
 * 停止音频解码器：
 * 1. 关闭数据供给器（Feeder）
 * 2. 关闭音频混合器（Mixer）
 * 3. 重置解码器状态
 */
std::expected<void, std::string> Audio::function_stop_decoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    stop_decoder();

    return {};
}

/**
 * @brief 喂数据给解码器
 * 
 * 将编码后的音频数据送给解码器进行解码播放
 * 
 * @param data 原始音频数据
 * @return 成功或错误信息
 */
std::expected<void, std::string> Audio::function_feed_decoder_data(const RawBuffer &data)
{
    // BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // BROOKESIA_LOGD("Params: data(%1%)", BROOKESIA_DESCRIBE_TO_STR(data));

    if (!is_decoder_started_) {
        return std::unexpected("Decoder is not running");
    }

    auto feeder_handle = TypeConverter::to_feeder_handle(feeder_handle_);
    auto result = audio_feeder_feed_data(feeder_handle, const_cast<uint8_t *>(data.data_ptr), data.data_size);
    if (result != ESP_OK) {
        return std::unexpected((boost::format("Failed to feed decoder data: %1%") % esp_err_to_name(result)).str());
    }

    return {};
}

/**
 * @brief 重置数据（已废弃）
 * 
 * @deprecated 请使用 Device::ResetData
 */
std::expected<void, std::string> Audio::function_reset_data()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGW("[Deprecated] Use `Device::ResetData` instead.");

    return {};
}

/**
 * @brief 启动编码器内部实现
 * 
 * 核心初始化流程：
 * 1. 检查编码器是否已启动
 * 2. 配置录音器参数（包含 AFE 配置用于唤醒词和 VAD 检测）
 * 3. 打开录音设备
 * 4. 创建录音数据获取线程，持续读取并发布数据
 * 
 * 使用 FunctionGuard 确保失败时正确清理资源
 * 
 * @param config 编码器动态配置
 * @return true 启动成功，false 启动失败
 */
bool Audio::start_encoder(const AudioEncoderDynamicConfig &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (is_encoder_started()) {
        BROOKESIA_LOGD("Encoder is already running");
        return true;
    }

    BROOKESIA_LOGD(
        "Start encoder with AFE config:\n%1% \n and static config:\n%2% \n and dynamic config:\n%3%",
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(afe_config_, BROOKESIA_DESCRIBE_FORMAT_VERBOSE),
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(encoder_static_config_, BROOKESIA_DESCRIBE_FORMAT_VERBOSE),
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(config, BROOKESIA_DESCRIBE_FORMAT_VERBOSE)
    );

    auto event_cb = +[](audio_recorder_handle_t recorder, void *event, void *ctx) {
        // BROOKESIA_LOG_TRACE_GUARD();
        auto self = static_cast<Audio *>(ctx);
        BROOKESIA_CHECK_NULL_EXIT(self, "Invalid context");
        self->on_recorder_event(event);
    };
    auto recorder_config = TypeConverter::convert(
                               encoder_static_config_, config, afe_config_, afe_model_partition_label_,
                               afe_mn_language_, reinterpret_cast<const void *>(event_cb), this
                           );
    auto *recorder_handle_ptr = reinterpret_cast<audio_recorder_handle_t *>(&recorder_handle_);

    BROOKESIA_CHECK_FALSE_RETURN(
        audio_recorder_open_wrapper(&recorder_config, recorder_handle_ptr), false, "Failed to open recorder"
    );

    auto recorder_handle = TypeConverter::to_recorder_handle(recorder_handle_);
    lib_utils::FunctionGuard close_recorder_guard([this, recorder_handle]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        BROOKESIA_CHECK_FALSE_EXECUTE(audio_recorder_close_wrapper(recorder_handle), {}, {
            BROOKESIA_LOGE("Failed to close recorder");
        });
    });

    auto recorder_fetch_thread_func =
    [this, recorder_handle, fetch_data_size = config.fetch_data_size, fetch_interval_ms = config.fetch_interval_ms]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        BROOKESIA_LOGD("recorder fetch thread started (fetch data size: %1%)", fetch_data_size);

        std::unique_ptr<uint8_t[]> data(new (std::nothrow) uint8_t[fetch_data_size]);
        BROOKESIA_CHECK_NULL_EXIT(data, "Failed to allocate memory");

        int ret_size = 0;
        try {
            while (!boost::this_thread::interruption_requested()) {
                if (!is_encoder_paused()) {
                    ret_size = audio_recorder_read_data(recorder_handle, data.get(), fetch_data_size);
                }
                // BROOKESIA_LOGD("Reading data from recorder (%1%)", ret_size);
                if (ret_size > 0) {
                    BROOKESIA_CHECK_FALSE_EXIT(
                    publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::EncoderDataReady), {
                        RawBuffer(static_cast<const uint8_t *>(data.get()), ret_size)
                    }), "Failed to publish recorder data ready event"
                    );
                    ret_size = 0;
                } else {
                    boost::this_thread::sleep_for(boost::chrono::milliseconds(fetch_interval_ms));
                }
            }
        } catch (const boost::thread_interrupted &e) {
            BROOKESIA_LOGW("recorder fetch thread interrupted");
        }

        BROOKESIA_LOGD("recorder fetch thread stopped");
    };
    {
        BROOKESIA_THREAD_CONFIG_GUARD(encoder_static_config_.fetcher_task);
        BROOKESIA_CHECK_EXCEPTION_RETURN(
            recorder_fetcher_thread_ = boost::thread(recorder_fetch_thread_func), false,
            "Failed to create recorder fetch thread"
        );
    }

    close_recorder_guard.release();

    is_encoder_started_ = true;

    BROOKESIA_LOGI("Encoder started");

    return true;
}

/**
 * @brief 停止编码器内部实现
 * 
 * 停止流程：
 * 1. 中断并等待录音获取线程结束
 * 2. 关闭录音设备
 * 3. 重置编码器状态和暂停标志
 */
void Audio::stop_encoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_encoder_started()) {
        BROOKESIA_LOGD("Encoder is not running");
        return;
    }

    if (recorder_fetcher_thread_.joinable()) {
        recorder_fetcher_thread_.interrupt();
        recorder_fetcher_thread_.join();
    }

    auto recorder_handle = TypeConverter::to_recorder_handle(recorder_handle_);
    BROOKESIA_CHECK_FALSE_EXECUTE(audio_recorder_close_wrapper(recorder_handle), {}, {
        BROOKESIA_LOGE("Failed to close recorder");
    });
    recorder_handle_ = nullptr;
    is_encoder_started_ = false;

    set_encoder_paused(false);

    BROOKESIA_LOGI("Encoder stopped");
}

/**
 * @brief 设置编码器暂停状态
 * 
 * @param paused true 暂停，false 恢复
 */
void Audio::set_encoder_paused(bool paused)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: paused(%1%)", BROOKESIA_DESCRIBE_TO_STR(paused));

    is_encoder_paused_ = paused;
}

/**
 * @brief 启动解码器内部实现
 * 
 * 核心初始化流程：
 * 1. 检查解码器是否已启动
 * 2. 配置解码器参数
 * 3. 打开数据供给器（Feeder）
 * 4. 打开音频混合器（Mixer），用于混音
 * 5. 启动数据供给器
 * 
 * 使用 FunctionGuard 确保失败时正确清理资源
 * 
 * @param config 解码器动态配置
 * @return true 启动成功，false 启动失败
 */
bool Audio::start_decoder(const AudioDecoderDynamicConfig &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (is_decoder_started()) {
        BROOKESIA_LOGD("Decoder is already running");
        return true;
    }

    BROOKESIA_LOGD(
        "Start decoder with static config:\n%1% \n and dynamic config:\n%2%",
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(decoder_static_config_, BROOKESIA_DESCRIBE_FORMAT_VERBOSE),
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(config, BROOKESIA_DESCRIBE_FORMAT_VERBOSE)
    );

    auto feeder_config = TypeConverter::convert(decoder_static_config_, config);

    BROOKESIA_CHECK_ESP_ERR_RETURN(audio_feeder_open(
                                       &feeder_config, reinterpret_cast<audio_feeder_handle_t *>(&feeder_handle_)), false, "Failed to open feeder"
                                  );
    auto feeder_handle = TypeConverter::to_feeder_handle(feeder_handle_);
    lib_utils::FunctionGuard close_feeder_guard([this, feeder_handle]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        BROOKESIA_CHECK_ESP_ERR_EXECUTE(audio_feeder_close(feeder_handle), {}, {
            BROOKESIA_LOGE("Failed to close feeder");
        });
    });

    auto playback_handle = TypeConverter::to_playback_handle(playback_handle_);
    BROOKESIA_CHECK_ESP_ERR_RETURN(
        audio_processor_mixer_open(playback_handle, feeder_handle), false, "Failed to open mixer"
    );
    lib_utils::FunctionGuard close_mixer_guard([this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        BROOKESIA_CHECK_ESP_ERR_EXECUTE(audio_processor_mixer_close(), {}, {
            BROOKESIA_LOGE("Failed to close mixer");
        });
    });

    BROOKESIA_CHECK_ESP_ERR_RETURN(audio_feeder_start(feeder_handle), false, "Failed to start feeder");

    close_feeder_guard.release();
    close_mixer_guard.release();

    is_decoder_started_ = true;

    BROOKESIA_LOGI("Decoder started");

    return true;
}

/**
 * @brief 停止解码器内部实现
 * 
 * 停止流程：
 * 1. 关闭数据供给器（Feeder）
 * 2. 关闭音频混合器（Mixer）
 * 3. 重置解码器状态
 * 
 * 注意：Feeder 必须在 Mixer 之前关闭
 */
void Audio::stop_decoder()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_decoder_started()) {
        BROOKESIA_LOGD("Decoder is not running");
        return;
    }

    // Feeder must be closed before mixer
    BROOKESIA_CHECK_ESP_ERR_EXECUTE(audio_feeder_close(TypeConverter::to_feeder_handle(feeder_handle_)), {}, {
        BROOKESIA_LOGE("Failed to close feeder");
    });
    feeder_handle_ = nullptr;
    BROOKESIA_CHECK_ESP_ERR_EXECUTE(audio_processor_mixer_close(), {}, {
        BROOKESIA_LOGE("Failed to close mixer");
    });
    is_decoder_started_ = false;

    BROOKESIA_LOGI("Decoder stopped");
}

/**
 * @brief 播放事件回调
 * 
 * 处理底层播放状态变化事件：
 * 1. 将底层播放状态转换为 AudioPlayState 枚举
 * 2. 更新内部播放状态
 * 3. 发布播放状态变化事件（PlayStateChanged）
 * 4. 如果是播放完成，处理播放列表前进逻辑
 * 
 * 事件包括：IDLE、PLAYING、PAUSED、FINISHED、STOPPED
 * 
 * @param state 播放状态（底层枚举值）
 */
void Audio::on_playback_event(uint8_t state)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: state(%1%)", state);

    audio_play_state_t state_enum = static_cast<audio_play_state_t>(state);
    AudioPlayState new_state;
    switch (state_enum) {
    case AUDIO_PLAY_STATE_IDLE:
        new_state = AudioPlayState::Idle;
        break;
    case AUDIO_PLAY_STATE_PLAYING:
        new_state = AudioPlayState::Playing;
        break;
    case AUDIO_PLAY_STATE_PAUSED:
        new_state = AudioPlayState::Paused;
        break;
    case AUDIO_PLAY_STATE_FINISHED:
    case AUDIO_PLAY_STATE_STOPPED:
        new_state = AudioPlayState::Idle;
        break;
    default:
        BROOKESIA_LOGE("Invalid playback state: %1%", state_enum);
        return;
    }

    if (new_state == play_state_) {
        BROOKESIA_LOGD("Play state not changed, skip");
        return;
    }

    auto task_func = [this, new_state]() {
        bool playlist_active = false;
        bool is_first_url_of_loop = false;
        {
            playlist_active = playlist_state_.is_active;
            is_first_url_of_loop = (playlist_state_.current_url_index == 0);
        }

        play_state_ = new_state;
        BROOKESIA_LOGD("Play state changed to: %1%", BROOKESIA_DESCRIBE_TO_STR(play_state_));

        // Event suppression: publish Playing at loop start, suppress Idle (advance_playlist decides)
        bool should_publish_event = true;
        if (playlist_active) {
            if (new_state == AudioPlayState::Playing && !is_first_url_of_loop) {
                should_publish_event = false;
            } else if (new_state == AudioPlayState::Idle) {
                should_publish_event = false;
            }
        }

        if (should_publish_event) {
            auto result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::PlayStateChanged), {
                BROOKESIA_DESCRIBE_TO_STR(new_state)
            });
            BROOKESIA_CHECK_FALSE_EXECUTE(result, {}, {
                BROOKESIA_LOGE("Failed to publish play state changed event");
            });
        }

        if (new_state == AudioPlayState::Idle) {
            if (playlist_active) {
                advance_playlist();
            } else if (is_processing_queue_) {
                process_play_url_queue();
            }
        }
    };
    auto task_scheduler = get_task_scheduler();
    BROOKESIA_CHECK_NULL_EXIT(task_scheduler, "Task scheduler is not available");
    auto result = task_scheduler->post(task_func, nullptr, get_call_task_group());
    BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post play state changed task");
}

/**
 * @brief 录音器事件回调（AFE 事件处理）
 * 
 * 处理来自 AFE（Audio Front-End）的事件：
 * - ESP_GMF_AFE_EVT_WAKEUP_START：唤醒词检测开始
 * - ESP_GMF_AFE_EVT_VAD_START：语音活动检测开始
 * - ESP_GMF_AFE_EVT_VAD_END：语音活动检测结束
 * - ESP_GMF_AFE_EVT_VCMD_DECTECTED：Voice Command 检测到
 * - ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT：Voice Command 检测超时
 * 
 * 事件处理流程：
 * 1. 解析 AFE 事件类型
 * 2. 转换为 Helper::AFE_Event 枚举
 * 3. 发布 AFE_EventHappened 事件
 * 4. 对于 WakeStart 事件，启动唤醒结束超时任务
 * 5. 对于 VAD 事件，暂停/更新唤醒结束超时任务
 * 
 * @param event AFE 事件指针
 */
void Audio::on_recorder_event(void *event)
{
    // BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // BROOKESIA_LOGD("Params: event(%1%)", BROOKESIA_DESCRIBE_TO_STR(event));

    auto afe_evt = static_cast<esp_gmf_afe_evt_t *>(event);
    BROOKESIA_CHECK_NULL_EXIT(afe_evt, "AFE event is null");

    lib_utils::TaskScheduler::OnceTask task_func = nullptr;

    Helper::AFE_Event afe_event = Helper::AFE_Event::Max;
    switch (afe_evt->type) {
    case ESP_GMF_AFE_EVT_WAKEUP_START: {
        BROOKESIA_LOGD("AFE wakeup start");
        afe_event = Helper::AFE_Event::WakeStart;
        task_func = [this]() {
            // Start the afe wakeup end task with the `start_timeout_ms` timeout
            BROOKESIA_CHECK_FALSE_EXIT(
                start_afe_wakeup_end_task(afe_config_.wakenet->start_timeout_ms), "Failed to start afe wakeup end task"
            );
        };
        break;
    }
    case ESP_GMF_AFE_EVT_VAD_START:
        BROOKESIA_LOGD("AFE VAD start");
        afe_event = Helper::AFE_Event::VAD_Start;
        task_func = [this]() {
            if (is_afe_wakeup_end_task_running()) {
                BROOKESIA_CHECK_FALSE_EXIT(pause_afe_wakeup_end_task(), "Failed to pause afe wakeup end task");
            }
        };
        break;
    case ESP_GMF_AFE_EVT_VAD_END:
        BROOKESIA_LOGD("AFE VAD end");
        afe_event = Helper::AFE_Event::VAD_End;
        task_func = [this]() {
            if (is_afe_wakeup_end_task_running()) {
                if (!is_afe_vad_detected_) {
                    // Detect the first VAD event after wakeup start, start the afe wakeup end task with the
                    // `end_timeout_ms` timeout
                    BROOKESIA_CHECK_FALSE_EXIT(
                        start_afe_wakeup_end_task(afe_config_.wakenet->end_timeout_ms),
                        "Failed to start afe wakeup end task"
                    );
                    is_afe_vad_detected_ = true;
                } else {
                    BROOKESIA_CHECK_FALSE_EXIT(update_afe_wakeup_end_task(), "Failed to update afe wakeup end task");
                }
            }
        };
        break;
    case ESP_GMF_AFE_EVT_VCMD_DECTECTED: {
        BROOKESIA_LOGD("AFE VCMD detected");
#if !AV_PROCESSOR_AFE_USE_CUSTOM
        afe_event = Helper::AFE_Event::Max;
#else
        // In the current mode, wakeup is triggered by the this event, not the start event, so handle it as a start event.
        // And since no end event is supported, the task function is not needed.
        afe_event = Helper::AFE_Event::WakeStart;
#endif
        break;
    }
    case ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT:
        BROOKESIA_LOGD("AFE VCMD detection timeout");
        afe_event = Helper::AFE_Event::Max;
        break;
    default:
        break;
    }

    if (afe_event == Helper::AFE_Event::Max) {
        BROOKESIA_LOGD("Unsupported AFE event: %1%", afe_evt->type);
        return;
    }

    auto result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::AFE_EventHappened), {
        BROOKESIA_DESCRIBE_TO_STR(afe_event)
    });
    BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to publish afe event happened event");

    if (task_func) {
        auto task_scheduler = get_task_scheduler();
        BROOKESIA_CHECK_NULL_EXIT(task_scheduler, "Task scheduler is not available");
        auto result = task_scheduler->post(task_func, nullptr, get_call_task_group());
        BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post afe event task");
    }
}

/**
 * @brief 录音器输入数据回调
 * 
 * 当有新的录音数据时由 HAL 层调用：
 * 1. 发布 RecorderDataReady 事件，将原始 PCM 数据传递给订阅者
 * 2. 数据格式为原始 PCM（未编码）
 * 
 * 该回调在录音读取线程中被调用，用于实时传输录音数据
 * 
 * @param data 录音数据指针
 * @param size 数据大小（字节）
 */
void Audio::on_recorder_input_data(const uint8_t *data, size_t size)
{
    // BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // BROOKESIA_LOGD("Params: data(%1%), size(%2%)", BROOKESIA_DESCRIBE_TO_STR(data), size);

    auto result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::RecorderDataReady), {
        RawBuffer(data, size)
    });
    BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to publish recorder data ready event");
}

/**
 * @brief 启动唤醒结束超时任务
 * 
 * 在唤醒词检测后启动一个一次性定时任务：
 * - 用于在规定时间内没有检测到语音结束时自动触发 WakeEnd 事件
 * - 这个机制确保即使 VAD 没有正确检测到语音结束，也能超时触发
 * 
 * 超时时间由配置决定：
 * - start_timeout_ms：唤醒后的初始超时
 * - end_timeout_ms：VAD 检测后的后续超时
 * 
 * @param timeout_ms 超时时间（毫秒）
 * @return true 启动成功，false 启动失败
 */
bool Audio::start_afe_wakeup_end_task(uint32_t timeout_ms)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Already running, stop it first");
        BROOKESIA_CHECK_FALSE_RETURN(stop_afe_wakeup_end_task(), false, "Failed to stop afe wakeup end task");
    }

    auto task_scheduler = get_task_scheduler();
    BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Task scheduler is not available");

    auto task_func = [this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        BROOKESIA_LOGD("AFE wakeup end");

        auto result = publish_event(BROOKESIA_DESCRIBE_TO_STR(Helper::EventId::AFE_EventHappened), {
            BROOKESIA_DESCRIBE_TO_STR(Helper::AFE_Event::WakeEnd)
        });
        BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to publish afe event happened event");
        BROOKESIA_CHECK_FALSE_EXIT(stop_afe_wakeup_end_task(), "Failed to stop afe wakeup end task");
    };
    auto result = task_scheduler->post_delayed(
                      task_func, timeout_ms, &afe_wakeup_end_task_, get_call_task_group()
                  );
    BROOKESIA_CHECK_FALSE_RETURN(result, false, "Failed to post delayed task");

    is_afe_vad_detected_ = false;
    BROOKESIA_LOGD("AFE wakeup end task created (timeout: %1%ms)", timeout_ms);

    return true;
}

/**
 * @brief 停止唤醒结束超时任务
 * 
 * 取消正在运行的唤醒结束超时任务
 * 
 * @return true 停止成功
 */
bool Audio::stop_afe_wakeup_end_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Not running, skip");
        return true;
    }

    auto task_scheduler = get_task_scheduler();
    BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Task scheduler is not available");

    task_scheduler->cancel(afe_wakeup_end_task_);
    afe_wakeup_end_task_ = 0;

    return true;
}

/**
 * @brief 暂停唤醒结束超时任务
 * 
 * 暂停任务计时器，通常在 VAD 检测到语音活动时调用
 * 暂停期间不计入超时计时
 */
bool Audio::pause_afe_wakeup_end_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Not running, skip");
        return true;
    }

    auto task_scheduler = get_task_scheduler();
    BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Task scheduler is not available");

    if (task_scheduler->get_state(afe_wakeup_end_task_) != lib_utils::TaskScheduler::TaskState::Running) {
        BROOKESIA_LOGD("Task is not running, skip");
        return true;
    }

    auto result = task_scheduler->suspend(afe_wakeup_end_task_);
    BROOKESIA_CHECK_FALSE_RETURN(result, false, "Failed to suspend afe wakeup end task");

    BROOKESIA_LOGD("AFE wakeup end task paused");

    return true;
}

/**
 * @brief 更新唤醒结束超时任务
 * 
 * 重启任务计时器并重置超时时间：
 * 1. 如果任务处于暂停状态，先恢复任务
 * 2. 重启定时器，使用新的超时时间（end_timeout_ms）
 * 
 * 每次 VAD_END 事件触发时调用，延长唤醒超时时间
 */
bool Audio::update_afe_wakeup_end_task()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_afe_wakeup_end_task_running()) {
        BROOKESIA_LOGD("Not running, skip");
        return true;
    }

    auto task_scheduler = get_task_scheduler();
    BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Task scheduler is not available");

    if (task_scheduler->get_state(afe_wakeup_end_task_) == lib_utils::TaskScheduler::TaskState::Suspended) {
        task_scheduler->resume(afe_wakeup_end_task_);
    }
    task_scheduler->restart_timer(afe_wakeup_end_task_);

    BROOKESIA_LOGD("AFE wakeup end task updated (timeout: %1%ms)", afe_config_.wakenet->end_timeout_ms);

    return true;
}

#if BROOKESIA_SERVICE_AUDIO_ENABLE_AUTO_REGISTER
BROOKESIA_PLUGIN_REGISTER_SINGLETON_WITH_SYMBOL(
    ServiceBase, Audio, Audio::get_instance().get_attributes().name, Audio::get_instance(),
    BROOKESIA_SERVICE_AUDIO_PLUGIN_SYMBOL
);
#endif // BROOKESIA_SERVICE_AUDIO_ENABLE_AUTO_REGISTER

} // namespace esp_brookesia::service
