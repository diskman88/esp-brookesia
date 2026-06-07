/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "brookesia/lib_utils/describe_helpers.hpp"
#include "brookesia/lib_utils/thread_config.hpp"
#include "brookesia/service_helper/base.hpp"

namespace esp_brookesia::service::helper {

/**
 * @brief 音频服务助手类
 * 
 * 继承自 Base<Audio>，使用 CRTP 模式提供类型安全的音频服务调用接口。
 * 包含播放控制、编解码器配置、AFE（Audio Front-End）配置等功能。
 */
class Audio: public Base<Audio> {
public:
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////// The following are the service specific types and enumerations ///////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief 混音器增益配置结构
     * 
     * 用于控制音频播放时的音量渐变效果，实现平滑的音量过渡。
     */
    struct MixerGainConfig {
        float initial_gain;   /*!< 初始增益值（0.0 ~ 1.0），播放开始时的初始音量 */
        float target_gain;    /*!< 目标增益值（0.0 ~ 1.0），过渡完成后的最终音量 */
        int transition_time;  /*!< 过渡时间（毫秒），从初始增益到目标增益的渐变时长 */
    };

    /**
     * @brief 播放相关配置结构
     * 
     * 包含播放器任务配置和混音器增益配置。
     * 需要在启动服务前调用 SetPlaybackConfig 设置。
     */
    struct PlaybackConfig {
        lib_utils::ThreadConfig player_task{
            .core_id = 0,
            .priority = 5,
            .stack_size = 4 * 1024,
            .stack_in_ext = false,
        };              /*!< 播放器任务配置（核心ID、优先级、栈大小等） */
        MixerGainConfig mixer_gain{
            .initial_gain = 0.6,
            .target_gain = 1.0,
            .transition_time = 1500,
        };              /*!< 混音器增益配置，默认 1.5 秒渐变到最大音量 */
    };

    /**
     * @brief 播放控制动作枚举
     * 
     * 用于 PlayControl 函数控制播放状态。
     */
    enum class PlayControlAction : uint8_t {
        Pause,           /*!< 暂停播放 */
        Resume,          /*!< 恢复播放 */
        Stop,            /*!< 停止播放 */
    };

    /**
     * @brief 播放状态枚举
     * 
     * 表示音频播放的当前状态，通过 PlayStateChanged 事件通知状态变化。
     */
    enum class PlayState : uint8_t {
        Idle,            /*!< 空闲状态，无播放活动 */
        Playing,         /*!< 正在播放 */
        Paused,          /*!< 已暂停 */
    };

    /**
     * @brief 播放 URL 时的运行时配置选项
     * 
     * 用于 PlayUrl 和 PlayUrls 函数，控制播放行为。
     */
    struct PlayUrlConfig {
        bool interrupt = true;          /*!< 是否允许中断当前播放（默认 true） */
        uint32_t delay_ms = 0;          /*!< 播放开始前的延迟时间（毫秒） */
        uint32_t loop_count = 0;        /*!< 额外循环次数（0 表示不循环，1 表示播放 2 次） */
        uint32_t loop_interval_ms = 0;  /*!< 循环间隔时间（毫秒） */
        uint32_t timeout_ms = 0;        /*!< 播放完成超时时间（毫秒，0 表示无超时） */
    };

    /**
     * @brief 编解码器格式枚举
     * 
     * 支持的音频编解码器类型，用于编码器和解码器配置。
     */
    enum class CodecFormat : uint8_t {
        PCM,             /*!< 脉冲编码调制（无压缩原始音频） */
        OPUS,            /*!< Opus 编码（低延迟、高质量音频编码） */
        G711A,           /*!< G.711 A-law 编码（电话语音编码） */
        Max,             /*!< 枚举边界，用于数组大小计算 */
    };

    /**
     * @brief 编解码器通用配置结构
     * 
     * 定义音频编解码的基本参数，适用于编码器和解码器。
     */
    struct CodecGeneralConfig {
        uint8_t   channels;        /*!< 音频通道数（1-4，如单声道、立体声） */
        uint8_t   sample_bits;     /*!< 采样位深度（如 8、16、24、32 位） */
        uint32_t  sample_rate;     /*!< 采样率（Hz），支持 8000、16000、24000、32000、44100、48000 */
        uint8_t  frame_duration;   /*!< 帧时长（毫秒），影响编码延迟和效率 */
    };

    /**
     * @brief 编码器静态配置结构
     * 
     * 包含编码器相关的任务配置，需要在启动服务前设置。
     */
    struct EncoderStaticConfig {
        lib_utils::ThreadConfig recorder_task{
            .core_id = 0,
            .priority = 10,
            .stack_size = 4 * 1024,
            .stack_in_ext = true,
        };              /*!< 录音任务配置 */
        lib_utils::ThreadConfig fetcher_task{
            .name = "EncoderFetcher",
            .core_id = 1,
            .priority = 12,
            .stack_size = 6 * 1024,
            .stack_in_ext = true,
        };              /*!< 编码器数据获取任务配置 */
    };

    /**
     * @brief Opus 编码器额外配置结构
     * 
     * Opus 编码器特有的配置参数。
     */
    struct EncoderExtraConfigOpus {
        bool enable_vbr;      /*!< 是否启用可变比特率（VBR） */
        uint32_t bitrate;     /*!< 比特率（bps），影响音频质量和文件大小 */
    };

    /**
     * @brief 编码器动态配置结构
     * 
     * 编码器运行时可配置的参数，用于 StartEncoder 函数。
     */
    struct EncoderDynamicConfig {
        CodecFormat type;                                                     /*!< 编码器类型 */
        CodecGeneralConfig general;                                           /*!< 通用编解码器配置 */
        std::variant<std::monostate, EncoderExtraConfigOpus> extra = std::monostate{}; /*!< 编解码器特定配置（Opus） */
        uint32_t fetch_interval_ms = 10;                                      /*!< 编码器数据获取间隔（毫秒） */
        uint32_t fetch_data_size = 4096;                                      /*!< 每次获取的数据大小（字节） */
    };

    /**
     * @brief 解码器静态配置结构
     * 
     * 包含解码器相关的任务配置，需要在启动服务前设置。
     */
    struct DecoderStaticConfig {
        lib_utils::ThreadConfig feeder_task{
            .core_id = 1,
            .priority = 5,
            .stack_size = 4 * 1024,
            .stack_in_ext = true,
        };              /*!< 解码器数据供给任务配置 */
        MixerGainConfig mixer_gain{
            .initial_gain = 0.9,
            .target_gain = 1.0,
            .transition_time = 1500,
        };              /*!< 解码器混音器增益配置 */
    };

    /**
     * @brief 解码器动态配置结构
     * 
     * 解码器运行时可配置的参数，用于 StartDecoder 函数。
     */
    struct DecoderDynamicConfig {
        CodecFormat type;           /*!< 解码器类型 */
        CodecGeneralConfig general; /*!< 通用编解码器配置 */
    };

    /**
     * @brief AFE（Audio Front-End）相关配置
     * 
     * AFE 负责音频前端处理，包括语音活动检测（VAD）和唤醒词检测（WakeNet）。
     */

    /**
     * @brief VAD（语音活动检测）配置结构
     * 
     * VAD 用于检测音频流中的语音活动，区分语音和静音/噪音。
     */
    struct AFE_VAD_Config {
        uint8_t mode = 4;             /*!< VAD 模式（0-4），模式越高灵敏度越高 */
        uint32_t min_speech_ms = 64;  /*!< 最小语音持续时间（毫秒），低于此值不视为语音 */
        uint32_t min_noise_ms = 1000; /*!< 最小噪音持续时间（毫秒），低于此值不视为静音 */
    };

    /**
     * @brief WakeNet（唤醒词检测）配置结构
     * 
     * WakeNet 用于检测预定义的唤醒词，触发语音助手唤醒。
     */
    struct AFE_WakeNetConfig {
        std::string model_partition_label = "model"; /*!< 唤醒词模型分区标签 */
        std::string mn_language = "cn";              /*!< 唤醒词模型语言（如 "cn" 表示中文） */
        uint32_t start_timeout_ms = 30000;           /*!< 唤醒开始超时时间（毫秒） */
        uint32_t end_timeout_ms = 10000;             /*!< 唤醒结束超时时间（毫秒） */
    };

    /**
     * @brief AFE 整体配置结构
     * 
     * 包含 AFE 任务配置和可选的 VAD、WakeNet 配置。
     * 需要在启动服务前调用 SetAFE_Config 设置。
     */
    struct AFE_Config {
        lib_utils::ThreadConfig feeder_task{
            .core_id = 1,
            .priority = 5,
            .stack_size = 40 * 1024,
            .stack_in_ext = true,
        };              /*!< AFE 数据供给任务配置 */
        lib_utils::ThreadConfig fetcher_task{
            .core_id = 0,
            .priority = 5,
            .stack_size = 6 * 1024,
            .stack_in_ext = true,
        };              /*!< AFE 数据获取任务配置 */
        std::optional<AFE_VAD_Config> vad = std::nullopt;       /*!< VAD 配置（可选） */
        std::optional<AFE_WakeNetConfig> wakenet = std::nullopt; /*!< WakeNet 配置（可选） */
    };

    /**
     * @brief AFE 事件枚举
     * 
     * 表示 AFE 产生的事件类型，通过 AFE_EventHappened 事件通知。
     */
    enum class AFE_Event : uint8_t {
        VAD_Start,       /*!< VAD 检测到语音开始 */
        VAD_End,         /*!< VAD 检测到语音结束 */
        WakeStart,       /*!< 检测到唤醒词，开始唤醒 */
        WakeEnd,         /*!< 唤醒结束 */
        Max,             /*!< 枚举边界 */
    };

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the types required by the Base class /////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief 音频服务函数标识符枚举
     * 
     * 定义音频服务提供的所有函数接口，用于类型安全的服务调用。
     */
    enum class FunctionId : uint8_t {
        SetPlaybackConfig,         /*!< 设置播放配置（需在服务启动前调用） */
        SetEncoderStaticConfig,    /*!< 设置编码器静态配置（需在服务启动前调用） */
        SetDecoderStaticConfig,    /*!< 设置解码器静态配置（需在服务启动前调用） */
        SetAFE_Config,             /*!< 设置 AFE 配置（需在服务启动前调用） */
        GetAFE_WakeWords,          /*!< 获取当前配置的唤醒词列表 */
        PauseAFE_WakeupEnd,        /*!< 暂停 AFE 唤醒结束任务 */
        ResumeAFE_WakeupEnd,       /*!< 恢复 AFE 唤醒结束任务 */
        PlayUrl,                   /*!< 播放单个 URL 音频 */
        PlayUrls,                  /*!< 播放多个 URL 音频 */
        PlayControl,               /*!< 控制播放状态（暂停/恢复/停止） */
        SetVolume,                 /*!< 设置播放音量 [已废弃] */
        GetVolume,                 /*!< 获取播放音量 [已废弃] */
        SetMute,                   /*!< 设置静音 [已废弃] */
        StartEncoder,              /*!< 启动音频编码器 */
        StopEncoder,               /*!< 停止音频编码器 */
        PauseEncoder,              /*!< 暂停音频编码器 */
        ResumeEncoder,             /*!< 恢复音频编码器 */
        StartDecoder,              /*!< 启动音频解码器 */
        StopDecoder,               /*!< 停止音频解码器 */
        FeedDecoderData,           /*!< 向解码器输入数据 */
        ResetData,                 /*!< 重置音频数据 [已废弃] */
        Max,                       /*!< 枚举边界 */
    };

    /**
     * @brief 音频服务事件标识符枚举
     * 
     * 定义音频服务产生的所有事件类型，用于事件订阅和监听。
     */
    enum class EventId : uint8_t {
        PlayStateChanged,          /*!< 播放状态变化事件 */
        AFE_EventHappened,         /*!< AFE 事件发生 */
        EncoderDataReady,          /*!< 编码器数据就绪 */
        RecorderDataReady,         /*!< 录音器数据就绪 */
        Max,                       /*!< 枚举边界 */
    };

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the function parameter types ////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief SetPlaybackConfig 函数参数键枚举
     */
    enum class FunctionSetPlaybackConfigParam : uint8_t {
        Config,           /*!< 播放配置参数 */
    };

    /**
     * @brief SetEncoderStaticConfig 函数参数键枚举
     */
    enum class FunctionSetEncoderStaticConfigParam : uint8_t {
        Config,           /*!< 编码器静态配置参数 */
    };

    /**
     * @brief SetDecoderStaticConfig 函数参数键枚举
     */
    enum class FunctionSetDecoderStaticConfigParam : uint8_t {
        Config,           /*!< 解码器静态配置参数 */
    };

    /**
     * @brief SetAFE_Config 函数参数键枚举
     */
    enum class FunctionSetAFE_ConfigParam : uint8_t {
        Config,           /*!< AFE 配置参数 */
    };

    /**
     * @brief PlayUrl 函数参数键枚举
     */
    enum class FunctionPlayUrlParam : uint8_t {
        Url,              /*!< 音频 URL */
        Config,           /*!< 播放配置（可选） */
    };

    /**
     * @brief PlayUrls 函数参数键枚举
     */
    enum class FunctionPlayUrlsParam : uint8_t {
        Urls,             /*!< 音频 URL 列表 */
        Config,           /*!< 播放配置（可选） */
    };

    /**
     * @brief PlayControl 函数参数键枚举
     */
    enum class FunctionPlayControlParam : uint8_t {
        Action,           /*!< 播放控制动作 */
    };

    /**
     * @brief SetVolume 函数参数键枚举 [已废弃]
     */
    enum class FunctionSetVolumeParam : uint8_t {
        Volume,           /*!< 音量值（0-100） */
    };

    /**
     * @brief SetMute 函数参数键枚举 [已废弃]
     */
    enum class FunctionSetMuteParam : uint8_t {
        Enable,           /*!< 是否启用静音 */
    };

    /**
     * @brief StartEncoder 函数参数键枚举
     */
    enum class FunctionStartEncoderParam : uint8_t {
        Config,           /*!< 编码器动态配置 */
    };

    /**
     * @brief StartDecoder 函数参数键枚举
     */
    enum class FunctionStartDecoderParam : uint8_t {
        Config,           /*!< 解码器动态配置 */
    };

    /**
     * @brief FeedDecoderData 函数参数键枚举
     */
    enum class FunctionFeedDecoderDataParam : uint8_t {
        Data,             /*!< 音频数据 */
    };

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the event parameter types ///////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief PlayStateChanged 事件参数键枚举
     */
    enum class EventPlayStateChangedParam : uint8_t {
        State,            /*!< 当前播放状态 */
    };

    /**
     * @brief AFE_EventHappened 事件参数键枚举
     */
    enum class EventAFE_EventHappenedParam : uint8_t {
        Event,            /*!< AFE 事件类型 */
    };

    /**
     * @brief EncoderDataReady 事件参数键枚举
     */
    enum class EventEncoderDataReadyParam : uint8_t {
        Data,             /*!< 编码后的数据 */
    };

    /**
     * @brief RecorderDataReady 事件参数键枚举
     */
    enum class EventRecorderDataReadyParam : uint8_t {
        Data,             /*!< 录音原始数据 */
    };

private:
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the function schemas /////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief 获取 SetPlaybackConfig 函数的 Schema 定义
     * 
     * 设置播放配置，需在服务启动前调用。
     */
    static FunctionSchema function_schema_set_playback_config()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetPlaybackConfig),
            .description = "Set playback config. Call before starting the service.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetPlaybackConfigParam::Config),
                    .description = (boost::format("Playback config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(PlaybackConfig{})).str(),
                    .type = FunctionValueType::Object
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 SetEncoderStaticConfig 函数的 Schema 定义
     * 
     * 设置编码器静态配置，需在服务启动前调用。
     */
    static FunctionSchema function_schema_set_encoder_static_config()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetEncoderStaticConfig),
            .description = "Set encoder static config. Call before starting the service.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetEncoderStaticConfigParam::Config),
                    .description = (boost::format("Encoder static config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(EncoderStaticConfig{})).str(),
                    .type = FunctionValueType::Object
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 SetDecoderStaticConfig 函数的 Schema 定义
     * 
     * 设置解码器静态配置，需在服务启动前调用。
     */
    static FunctionSchema function_schema_set_decoder_static_config()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetDecoderStaticConfig),
            .description = "Set decoder static config. Call before starting the service.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetDecoderStaticConfigParam::Config),
                    .description = (boost::format("Decoder static config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(DecoderStaticConfig{})).str(),
                    .type = FunctionValueType::Object
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 SetAFE_Config 函数的 Schema 定义
     * 
     * 设置 AFE 配置，需在服务启动前调用。
     */
    static FunctionSchema function_schema_set_afe_config()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetAFE_Config),
            .description = "Set AFE config. Call before starting the service.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetAFE_ConfigParam::Config),
                    .description = (boost::format("AFE config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(AFE_Config{})).str(),
                    .type = FunctionValueType::Object
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 GetAFE_WakeWords 函数的 Schema 定义
     * 
     * 获取当前配置的唤醒词列表，返回 JSON 字符串数组。
     */
    static FunctionSchema function_schema_get_afe_wake_words()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::GetAFE_WakeWords),
            .description = (boost::format("Get AFE wake words. Return type: JSON array<string>. "
                                          "Example: %1%")
            % BROOKESIA_DESCRIBE_JSON_SERIALIZE(std::vector<std::string>({
                "ni hao xiao zhi",
                "hello brookesia"
            }))).str(),
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 PauseAFE_WakeupEnd 函数的 Schema 定义
     * 
     * 暂停 AFE 唤醒结束任务。
     */
    static FunctionSchema function_schema_pause_afe_wakeup_end()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::PauseAFE_WakeupEnd),
            .description = "Pause AFE wakeup-end task.",
        };
    }

    /**
     * @brief 获取 ResumeAFE_WakeupEnd 函数的 Schema 定义
     * 
     * 恢复 AFE 唤醒结束任务。
     */
    static FunctionSchema function_schema_resume_afe_wakeup_end()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::ResumeAFE_WakeupEnd),
            .description = "Resume AFE wakeup-end task.",
        };
    }

    /**
     * @brief 获取 PlayUrl 函数的 Schema 定义
     * 
     * 从单个 URL 播放音频，支持循环和中断播放。
     */
    static FunctionSchema function_schema_play_url()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::PlayUrl),
            .description = "Play audio from a URL. Supports loop and interrupt playback.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionPlayUrlParam::Url),
                    .description = "Audio URL, for example: \"file://littlefs/example.mp3\".",
                    .type = FunctionValueType::String
                },
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionPlayUrlParam::Config),
                    .description = (boost::format("Playback config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(PlayUrlConfig{})).str(),
                    .type = FunctionValueType::Object,
                    .default_value = FunctionValue(BROOKESIA_DESCRIBE_TO_JSON(PlayUrlConfig{}).as_object()),
                }
            },
        };
    }

    /**
     * @brief 获取 PlayUrls 函数的 Schema 定义
     * 
     * 从多个 URL 播放音频，按顺序播放列表中的音频文件。
     */
    static FunctionSchema function_schema_play_urls()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::PlayUrls),
            .description = "Play audio from multiple URLs. Supports loop and interrupt playback.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionPlayUrlsParam::Urls),
                    .description = (boost::format("Audio URL list. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(std::vector<std::string>({
                        "file://littlefs/example1.mp3",
                        "file://littlefs/example2.mp3"
                    }))).str(),
                    .type = FunctionValueType::Array,
                },
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionPlayUrlsParam::Config),
                    .description = (boost::format("Playback config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(PlayUrlConfig{})).str(),
                    .type = FunctionValueType::Object,
                    .default_value = FunctionValue(BROOKESIA_DESCRIBE_TO_JSON(PlayUrlConfig{}).as_object()),
                }
            },
        };
    }

    /**
     * @brief 获取 PlayControl 函数的 Schema 定义
     * 
     * 控制音频播放状态（暂停/恢复/停止）。
     */
    static FunctionSchema function_schema_play_control()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::PlayControl),
            .description = "Control audio playback.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionPlayControlParam::Action),
                    .description = (boost::format("Playback action. Allowed values: %1%")
                    % BROOKESIA_DESCRIBE_TO_STR(std::vector<PlayControlAction>({
                        PlayControlAction::Pause, PlayControlAction::Resume, PlayControlAction::Stop
                    }))).str(),
                    .type = FunctionValueType::String
                }
            },
        };
    }

    /**
     * @brief 获取 SetVolume 函数的 Schema 定义 [已废弃]
     * 
     * 设置播放音量，建议使用 Device::SetAudioPlayerVolume 替代。
     */
    static FunctionSchema function_schema_set_volume()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetVolume),
            .description = "Set playback volume. [Deprecated] Use `Device::SetAudioPlayerVolume` instead.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetVolumeParam::Volume),
                    .description = "Volume in range [0, 100].",
                    .type = FunctionValueType::Number
                }
            },
        };
    }

    /**
     * @brief 获取 GetVolume 函数的 Schema 定义 [已废弃]
     * 
     * 获取播放音量，建议使用 Device::GetAudioPlayerVolume 替代。
     */
    static FunctionSchema function_schema_get_volume()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::GetVolume),
            .description = "Get playback volume. Return type: number. Example: 70. [Deprecated] Use `Device::GetAudioPlayerVolume` instead.",
            .require_scheduler = false
        };
    }

    /**
     * @brief 获取 SetMute 函数的 Schema 定义 [已废弃]
     * 
     * 设置静音状态，建议使用 Device::SetAudioPlayerMute 替代。
     */
    static FunctionSchema function_schema_set_mute()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::SetMute),
            .description = "Set playback mute. [Deprecated] Use `Device::SetAudioPlayerMute` instead.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionSetMuteParam::Enable),
                    .description = "Enable mute.",
                    .type = FunctionValueType::Boolean
                }
            },
        };
    }

    /**
     * @brief 获取 StartEncoder 函数的 Schema 定义
     * 
     * 启动音频编码器，开始录制和编码音频数据。
     */
    static FunctionSchema function_schema_start_encoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::StartEncoder),
            .description = "Start audio encoder.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionStartEncoderParam::Config),
                    .description = (boost::format("Audio encoder config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(EncoderDynamicConfig{})).str(),
                    .type = FunctionValueType::Object
                }
            },
        };
    }

    /**
     * @brief 获取 StopEncoder 函数的 Schema 定义
     * 
     * 停止音频编码器。
     */
    static FunctionSchema function_schema_stop_encoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::StopEncoder),
            .description = "Stop audio encoder.",
        };
    }

    /**
     * @brief 获取 PauseEncoder 函数的 Schema 定义
     * 
     * 暂停音频编码器。
     */
    static FunctionSchema function_schema_pause_encoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::PauseEncoder),
            .description = "Pause audio encoder.",
        };
    }

    /**
     * @brief 获取 ResumeEncoder 函数的 Schema 定义
     * 
     * 恢复音频编码器。
     */
    static FunctionSchema function_schema_resume_encoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::ResumeEncoder),
            .description = "Resume audio encoder.",
        };
    }

    /**
     * @brief 获取 StartDecoder 函数的 Schema 定义
     * 
     * 启动音频解码器，开始解码音频数据。
     */
    static FunctionSchema function_schema_start_decoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::StartDecoder),
            .description = "Start audio decoder.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionStartDecoderParam::Config),
                    .description = (boost::format("Audio decoder config. Example: %1%")
                    % BROOKESIA_DESCRIBE_JSON_SERIALIZE(DecoderDynamicConfig{})).str(),
                    .type = FunctionValueType::Object
                }
            },
        };
    }

    /**
     * @brief 获取 StopDecoder 函数的 Schema 定义
     * 
     * 停止音频解码器。
     */
    static FunctionSchema function_schema_stop_decoder()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::StopDecoder),
            .description = "Stop audio decoder.",
        };
    }

    /**
     * @brief 获取 FeedDecoderData 函数的 Schema 定义
     * 
     * 向解码器输入音频数据，用于流式解码场景。
     */
    static FunctionSchema function_schema_feed_decoder_data()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::FeedDecoderData),
            .description = "Feed audio data to the decoder.",
            .parameters = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(FunctionFeedDecoderDataParam::Data),
                    .description = "Audio data to decode.",
                    .type = FunctionValueType::RawBuffer
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 ResetData 函数的 Schema 定义 [已废弃]
     * 
     * 重置音频数据，建议使用 Device::ResetData 替代。
     */
    static FunctionSchema function_schema_reset_data()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(FunctionId::ResetData),
            .description = "Reset audio data. Includes player volume. [Deprecated] Use `Device::ResetData` instead.",
        };
    }

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the event schemas /////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief 获取 PlayStateChanged 事件的 Schema 定义
     * 
     * 播放状态变化时触发的事件。
     */
    static EventSchema event_schema_play_state_changed()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(EventId::PlayStateChanged),
            .description = "Emitted when playback state changes.",
            .items = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(EventPlayStateChangedParam::State),
                    .description = (boost::format("Playback state. Allowed values: %1%") %
                    BROOKESIA_DESCRIBE_TO_STR(std::vector<PlayState>({
                        PlayState::Idle, PlayState::Playing, PlayState::Paused
                    }))).str(),
                    .type = EventItemType::String
                }
            },
        };
    }

    /**
     * @brief 获取 AFE_EventHappened 事件的 Schema 定义
     * 
     * AFE 事件发生时触发，包括 VAD 和唤醒词检测事件。
     */
    static EventSchema event_schema_afe_event_happened()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(EventId::AFE_EventHappened),
            .description = "Emitted when an AFE event occurs.",
            .items = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(EventAFE_EventHappenedParam::Event),
                    .description = (boost::format("AFE event. Allowed values: %1%")
                                    %
                    BROOKESIA_DESCRIBE_TO_STR(std::vector<AFE_Event>({
                        AFE_Event::VAD_Start, AFE_Event::VAD_End, AFE_Event::WakeStart, AFE_Event::WakeEnd
                    }))).str(),
                    .type = EventItemType::String
                }
            },
        };
    }

    /**
     * @brief 获取 EncoderDataReady 事件的 Schema 定义
     * 
     * 编码器数据就绪时触发，包含编码后的音频数据。
     */
    static EventSchema event_schema_encoder_data_ready()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(EventId::EncoderDataReady),
            .description = "Emitted when encoder data is ready.",
            .items = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(EventEncoderDataReadyParam::Data),
                    .description = "Encoded audio data.",
                    .type = EventItemType::RawBuffer
                }
            },
            .require_scheduler = false,
        };
    }

    /**
     * @brief 获取 RecorderDataReady 事件的 Schema 定义
     * 
     * 录音器数据就绪时触发，包含原始录音数据。
     */
    static EventSchema event_schema_recorder_data_ready()
    {
        return {
            .name = BROOKESIA_DESCRIBE_TO_STR(EventId::RecorderDataReady),
            .description = "Emitted when recorder data is ready.",
            .items = {
                {
                    .name = BROOKESIA_DESCRIBE_TO_STR(EventRecorderDataReadyParam::Data),
                    .description = "Recorded raw audio data.",
                    .type = EventItemType::RawBuffer
                }
            },
            .require_scheduler = false,
        };
    }

public:
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the functions required by the Base class /////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
    /**
     * @brief Service name used by `ServiceManager`.
     *
     * @return std::string_view Stable service name.
     */
    static constexpr std::string_view get_name()
    {
        return "Audio";
    }

    /**
     * @brief Get function schemas exported by audio service.
     *
     * @return std::span<const FunctionSchema> Static function schema span.
     */
    static std::span<const FunctionSchema> get_function_schemas()
    {
        static const std::array<FunctionSchema, BROOKESIA_DESCRIBE_ENUM_TO_NUM(FunctionId::Max)> FUNCTION_SCHEMAS = {{
                function_schema_set_playback_config(),
                function_schema_set_encoder_static_config(),
                function_schema_set_decoder_static_config(),
                function_schema_set_afe_config(),
                function_schema_get_afe_wake_words(),
                function_schema_pause_afe_wakeup_end(),
                function_schema_resume_afe_wakeup_end(),
                function_schema_play_url(),
                function_schema_play_urls(),
                function_schema_play_control(),
                function_schema_set_volume(),
                function_schema_get_volume(),
                function_schema_set_mute(),
                function_schema_start_encoder(),
                function_schema_stop_encoder(),
                function_schema_pause_encoder(),
                function_schema_resume_encoder(),
                function_schema_start_decoder(),
                function_schema_stop_decoder(),
                function_schema_feed_decoder_data(),
                function_schema_reset_data(),
            }
        };
        return std::span<const FunctionSchema>(FUNCTION_SCHEMAS);
    }

    /**
     * @brief Get event schemas exported by audio service.
     *
     * @return std::span<const EventSchema> Static event schema span.
     */
    static std::span<const EventSchema> get_event_schemas()
    {
        static const std::array<EventSchema, BROOKESIA_DESCRIBE_ENUM_TO_NUM(EventId::Max)> EVENT_SCHEMAS = {{
                event_schema_play_state_changed(),
                event_schema_afe_event_happened(),
                event_schema_encoder_data_ready(),
                event_schema_recorder_data_ready(),
            }
        };
        return std::span<const EventSchema>(EVENT_SCHEMAS);
    }
};

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// The following are the describe macros //////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/**
 * @brief  Mixer related configurations
 */
BROOKESIA_DESCRIBE_STRUCT(Audio::MixerGainConfig, (), (initial_gain, target_gain, transition_time));

/**
 * @brief  Playback related configurations
 */
BROOKESIA_DESCRIBE_STRUCT(Audio::PlaybackConfig, (), (player_task, mixer_gain));
BROOKESIA_DESCRIBE_ENUM(Audio::PlayControlAction, Pause, Resume, Stop);
BROOKESIA_DESCRIBE_ENUM(Audio::PlayState, Idle, Playing, Paused);

/**
 * @brief  Codec related configurations
 */
BROOKESIA_DESCRIBE_ENUM(Audio::CodecFormat, PCM, OPUS, G711A, Max);
BROOKESIA_DESCRIBE_STRUCT(Audio::CodecGeneralConfig, (), (channels, sample_bits, sample_rate, frame_duration));

/**
 * @brief  Encoder related configurations
 */
BROOKESIA_DESCRIBE_STRUCT(Audio::EncoderStaticConfig, (), (recorder_task, fetcher_task));
BROOKESIA_DESCRIBE_STRUCT(Audio::EncoderExtraConfigOpus, (), (enable_vbr, bitrate));
BROOKESIA_DESCRIBE_STRUCT(Audio::EncoderDynamicConfig, (), (type, general, extra, fetch_interval_ms, fetch_data_size));

/**
 * @brief  Decoder related configurations
 */
BROOKESIA_DESCRIBE_STRUCT(Audio::DecoderStaticConfig, (), (feeder_task, mixer_gain));
BROOKESIA_DESCRIBE_STRUCT(Audio::DecoderDynamicConfig, (), (type, general));

/**
 * @brief  AFE related configurations
 */
BROOKESIA_DESCRIBE_STRUCT(Audio::AFE_VAD_Config, (), (mode, min_speech_ms, min_noise_ms));
BROOKESIA_DESCRIBE_STRUCT(Audio::AFE_WakeNetConfig, (), (
                              model_partition_label, mn_language, start_timeout_ms, end_timeout_ms
                          ));
BROOKESIA_DESCRIBE_STRUCT(Audio::AFE_Config, (), (feeder_task, fetcher_task, vad, wakenet));
BROOKESIA_DESCRIBE_STRUCT(Audio::PlayUrlConfig, (), (interrupt, delay_ms, loop_count, loop_interval_ms, timeout_ms));
BROOKESIA_DESCRIBE_ENUM(Audio::AFE_Event, VAD_Start, VAD_End, WakeStart, WakeEnd, Max);

/**
 * @brief  Function related
 */
BROOKESIA_DESCRIBE_ENUM(
    Audio::FunctionId, SetPlaybackConfig, SetEncoderStaticConfig, SetDecoderStaticConfig,
    SetAFE_Config, GetAFE_WakeWords, PauseAFE_WakeupEnd, ResumeAFE_WakeupEnd,
    PlayUrl, PlayUrls, PlayControl, SetVolume, GetVolume, SetMute, StartEncoder,
    StopEncoder, PauseEncoder, ResumeEncoder, StartDecoder, StopDecoder, FeedDecoderData, ResetData, Max
);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetPlaybackConfigParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetEncoderStaticConfigParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetDecoderStaticConfigParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetAFE_ConfigParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionPlayUrlParam, Url, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionPlayUrlsParam, Urls, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionPlayControlParam, Action);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetVolumeParam, Volume);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionSetMuteParam, Enable);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionStartEncoderParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionStartDecoderParam, Config);
BROOKESIA_DESCRIBE_ENUM(Audio::FunctionFeedDecoderDataParam, Data);

/**
 * @brief  Event related
 */
BROOKESIA_DESCRIBE_ENUM(
    Audio::EventId, PlayStateChanged, AFE_EventHappened, EncoderDataReady, RecorderDataReady, Max
);
BROOKESIA_DESCRIBE_ENUM(Audio::EventPlayStateChangedParam, State);
BROOKESIA_DESCRIBE_ENUM(Audio::EventAFE_EventHappenedParam, Event);
BROOKESIA_DESCRIBE_ENUM(Audio::EventEncoderDataReadyParam, Data);
BROOKESIA_DESCRIBE_ENUM(Audio::EventRecorderDataReadyParam, Data);

} // namespace esp_brookesia::service::helper
