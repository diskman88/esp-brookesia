/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * @file ai_agents.cpp
 * @brief AI Agents 管理模块 - 管理 XiaoZhi、Coze、OpenAI 等 AI Agent 的初始化和事件处理
 *
 * 该模块负责：
 * - AI Agent 的初始化和配置（包括 AFE 音频前端配置）
 * - Agent 通用事件的处理（唤醒、休眠、启动、停止等）
 * - 表情动画的更新（根据 Agent 状态显示对应表情）
 * - WiFi 连接状态监控
 * - XiaoZhi 激活码接收和处理
 * - Coze 积分余额不足等事件处理
 */
#include "sdkconfig.h"
#include "brookesia/service_manager.hpp"
#include "brookesia/service_helper.hpp"
#include "brookesia/agent_helper.hpp"
#include "brookesia/mcp_utils/mcp_utils.hpp"
#include "brookesia/hal_interface.hpp"
#include "private/utils.hpp"
#include "ai_agents.hpp"

using namespace esp_brookesia;

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// 类型别名定义 //////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/*
 * 使用 AgentHelper    - Agent 管理器助手，用于管理 Agent 的生命周期和配置
 * 使用 CozeHelper     - Coze Agent 助手，用于 Coze 平台集成
 * 使用 OpenaiHelper  - OpenAI Agent 助手，用于 OpenAI 平台集成
 * 使用 XiaoZhiHelper - 讯飞智心 Agent 助手，用于讯飞语音交互
 * 使用 EmoteHelper   - 表情动画助手，用于更新设备显示的表情
 * 使用 AudioHelper   - 音频助手，用于音频播放和控制
 * 使用 WifiHelper    - WiFi 助手，用于 WiFi 连接状态监控
 * 使用 DeviceHelper  - 设备助手，用于获取设备能力和配置设备功能
 */

using AgentHelper = esp_brookesia::agent::helper::Manager;
using CozeHelper = esp_brookesia::agent::helper::Coze;
using OpenaiHelper = esp_brookesia::agent::helper::Openai;
using XiaoZhiHelper = esp_brookesia::agent::helper::XiaoZhi;
using EmoteHelper = esp_brookesia::service::helper::ExpressionEmote;
using AudioHelper = esp_brookesia::service::helper::Audio;
using WifiHelper = esp_brookesia::service::helper::Wifi;
using DeviceHelper = esp_brookesia::service::helper::Device;

#define XIAO_ZHI_AUDIO_URL_PREFIX "file://littlefs/xiaozhi/"

/*
 * 唤醒词模型相关配置
 * - AUDIO_WAKEUP_WORD_MODEL_PARTITION_LABEL: 唤醒词模型存储的 Flash 分区名称
 * - AUDIO_WAKEUP_WORD_MN_LANGUAGE: 唤醒词模型语言，"cn" 表示中文
 */
constexpr const char *AUDIO_WAKEUP_WORD_MODEL_PARTITION_LABEL = "model";
constexpr const char *AUDIO_WAKEUP_WORD_MN_LANGUAGE = "cn";

#if CONFIG_EXAMPLE_AGENTS_ENABLE_COZE
extern const char coze_private_key_pem_start[] asm("_binary_private_key_pem_start");
extern const char coze_private_key_pem_end[]   asm("_binary_private_key_pem_end");
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_COZE

/**
 * @brief AI Agents 初始化函数
 *
 * 初始化 AI Agents 管理系统，包括：
 * 1. 配置 AFE (Audio Front-End) 音频前端，包括 VAD 和唤醒词检测
 * 2. 注册 Agent 通用事件处理器
 * 3. 注册表情动画处理器
 * 4. 注册 WiFi 事件处理器
 * 5. 绑定 Agent 管理器服务
 *
 * @param config 初始化配置，包含任务调度器、AFE 超时时间等参数
 * @return true 初始化成功，false 初始化失败
 */
bool AI_Agents::init(const Config &config)
{
    BROOKESIA_CHECK_NULL_RETURN(config.task_scheduler, false, "Task scheduler is not available");

    if (is_initialized()) {
        BROOKESIA_LOGW("AI agents are already initialized");
        return true;
    }

    if (!AgentHelper::is_available()) {
        BROOKESIA_LOGW("Agent manager is not available, skip initialization");
        return false;
    }

    // 配置 AFE 音频前端
    // AFE 包含两个核心功能：
    // 1. VAD (Voice Activity Detection) - 语音活动检测，用于检测用户是否在说话
    // 2. WakeNet - 唤醒词检测，用于检测"Hi ESP"等唤醒词
    AudioHelper::AFE_Config afe_config{
        .vad = AudioHelper::AFE_VAD_Config{},
        .wakenet = AudioHelper::AFE_WakeNetConfig{
            .model_partition_label = AUDIO_WAKEUP_WORD_MODEL_PARTITION_LABEL,
            .mn_language = AUDIO_WAKEUP_WORD_MN_LANGUAGE,
            .start_timeout_ms = config.afe_wakeup_start_timeout_ms,
            .end_timeout_ms = config.afe_wakeup_end_timeout_ms,
        },
    };
    auto set_afe_result = AudioHelper::call_function_sync(
                              AudioHelper::FunctionId::SetAFE_Config, BROOKESIA_DESCRIBE_TO_JSON(afe_config).as_object()
                          );
    BROOKESIA_CHECK_FALSE_RETURN(set_afe_result, false, "Failed to set audio AFE config: %1%", set_afe_result.error());

    // 保存配置参数
    task_scheduler_ = config.task_scheduler;
    emote_animation_duration_ms_ = config.emote_animation_duration_ms;
    agent_restart_delay_s_ = config.agent_restart_delay_s;
    coze_error_show_emote_delay_s_ = config.coze_error_show_emote_delay_s;

    // 注册各种事件处理器
    process_agent_general_events();  // 处理 Agent 通用事件（启动、停止、唤醒、休眠等）
    process_emote();                  // 处理表情动画事件（根据 Agent 状态更新表情）
    process_wifi_events();            // 处理 WiFi 事件（连接、断开等）

    // 绑定 Agent 管理器服务，建立通信连接
    auto binding = service::ServiceManager::get_instance().bind(AgentHelper::get_name().data());
    BROOKESIA_CHECK_FALSE_RETURN(binding.is_valid(), false, "Failed to bind Agent manager service");

    service_bindings_.push_back(std::move(binding));

    BROOKESIA_LOGI("AI agents initialized successfully");

    return true;
}

/**
 * @brief Coze Agent 初始化函数
 *
 * 初始化 Coze 平台集成的 Agent，包括：
 * 1. 设置 Coze Agent 的配置信息（API 密钥、设备信息等）
 * 2. 订阅 Coze 平台事件（如积分余额不足）
 *
 * 注意：需要先调用 init() 完成基础初始化
 */
void AI_Agents::init_coze()
{
    if (!CozeHelper::is_available()) {
        BROOKESIA_LOGW("Coze agent is not available, skip initialization");
        return;
    }

    BROOKESIA_CHECK_FALSE_EXIT(is_initialized(), "AI agents are not initialized");

#if !CONFIG_EXAMPLE_AGENTS_ENABLE_COZE
    BROOKESIA_LOGW("Coze agent is not enabled, skip initialization");
#else
    BROOKESIA_LOGI("Setting Coze agent info...");
    // 设置 Coze Agent 配置信息，包括 Coze API 密钥和设备信息
    auto result = AgentHelper::call_function_sync(
                      AgentHelper::FunctionId::SetAgentInfo, CozeHelper::get_name().data(), get_agent_coze_info()
                  );
    if (!result) {
        BROOKESIA_LOGE("Failed to set Coze agent info: %1%", result.error());
    } else {
        BROOKESIA_LOGI("Set Coze agent info successfully");
    }

    // 订阅 Coze 平台事件
    // 当 Coze 平台发生事件时（如积分不足、错误等），此回调会被触发
    auto coze_event_happened_slot = [this](const std::string & event_name, const std::string & coze_event) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), coze_event(%2%)", event_name, coze_event);

        CozeHelper::CozeEvent coze_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(coze_event, coze_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert coze event: %1%", coze_event);

        switch (coze_event_enum) {
        case CozeHelper::CozeEvent::InsufficientCreditsBalance: {
            // Coze 积分余额不足事件
            // 延迟后自动重启 Agent，让用户有机会充值
            BROOKESIA_LOGE("Insufficient credits balance");
            BROOKESIA_LOGW("Try to restart agent in %1% seconds...", agent_restart_delay_s_);

            auto task_func = []() {
                BROOKESIA_LOG_TRACE_GUARD();
                BROOKESIA_LOGW("Restarting agent...");
                AgentHelper::call_function_async(
                    AgentHelper::FunctionId::TriggerGeneralAction,
                    BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Start)
                );
            };
            auto result = task_scheduler_->post_delayed(std::move(task_func), agent_restart_delay_s_ * 1000);
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post restart agent task");
            break;
        }
        default:
            // 其他事件暂不处理
            break;
        }
    };
    auto coze_event_happened_connection = CozeHelper::subscribe_event(
            CozeHelper::EventId::CozeEventHappened, coze_event_happened_slot
                                          );
    if (coze_event_happened_connection.connected()) {
        service_connections_.push_back(std::move(coze_event_happened_connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent coze event happened event");
    }
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_COZE
}

/**
 * @brief OpenAI Agent 初始化函数
 *
 * 初始化 OpenAI 平台集成的 Agent，包括：
 * 设置 OpenAI Agent 的配置信息（API 密钥、模型名称等）
 *
 * 注意：需要先调用 init() 完成基础初始化
 */
void AI_Agents::init_openai()
{
    if (!OpenaiHelper::is_available()) {
        BROOKESIA_LOGW("Openai agent is not available, skip initialization");
        return;
    }

    BROOKESIA_CHECK_FALSE_EXIT(is_initialized(), "AI agents are not initialized");

#if !CONFIG_EXAMPLE_AGENTS_ENABLE_OPENAI
    BROOKESIA_LOGW("Openai agent is not enabled, skip initialization");
#else
    BROOKESIA_LOGI("Setting Openai agent info...");
    // 设置 OpenAI Agent 配置信息，包括 API 密钥和模型参数
    auto result = AgentHelper::call_function_sync(
                      AgentHelper::FunctionId::SetAgentInfo, OpenaiHelper::get_name().data(), get_agent_openai_info()
                  );
    if (!result) {
        BROOKESIA_LOGE("Failed to set Openai agent info: %1%", result.error());
    } else {
        BROOKESIA_LOGI("Set Openai agent info successfully");
    }
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_OPENAI
}

/**
 * @brief XiaoZhi Agent 初始化函数
 *
 * 初始化讯飞智心 XiaoZhi Agent，包括：
 * 1. 获取设备能力列表（音频播放、显示背光、存储、电池等）
 * 2. 根据设备能力注册对应的 MCP 服务工具
 * 3. 订阅 XiaoZhi 激活码接收事件
 *
 * XiaoZhi Agent 通过 MCP (Model Context Protocol) 访问设备功能，
 * 支持音频播放控制、显示控制、存储访问、电池管理等
 *
 * 注意：需要先调用 init() 完成基础初始化
 */
void AI_Agents::init_xiaozhi()
{
    if (!XiaoZhiHelper::is_available()) {
        BROOKESIA_LOGW("XiaoZhi agent is not available, skip initialization");
        return;
    }

    BROOKESIA_CHECK_FALSE_EXIT(is_initialized(), "AI agents are not initialized");

#if !CONFIG_EXAMPLE_AGENTS_ENABLE_XIAOZHI
    BROOKESIA_LOGW("XiaoZhi agent is not enabled, skip initialization");
#else
    // 第一步：获取设备能力列表
    // 设备能力描述了硬件支持哪些功能，用于决定注册哪些 MCP 工具
    auto get_device_capabilities_result = DeviceHelper::call_function_sync<boost::json::object>(
            DeviceHelper::FunctionId::GetCapabilities
                                          );
    BROOKESIA_CHECK_FALSE_EXIT(
        get_device_capabilities_result, "Failed to get device capabilities: %1%", get_device_capabilities_result.error()
    );
    BROOKESIA_LOGI("Device capabilities: %1%", get_device_capabilities_result.value());
    DeviceHelper::Capabilities device_capabilities;
    auto convert_result = BROOKESIA_DESCRIBE_FROM_JSON(get_device_capabilities_result.value(), device_capabilities);
    BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert device capabilities");

    // 第二步：根据设备能力构建可用的 MCP 服务工具列表
    std::vector<DeviceHelper::FunctionId> device_functions{
        DeviceHelper::FunctionId::GetCapabilities,
        DeviceHelper::FunctionId::GetBoardInfo,
        DeviceHelper::FunctionId::ResetData
    };
    // 如果设备支持音频播放器，则添加音量控制、静音控制等工具
    if (device_capabilities.find(std::string(hal::AudioCodecPlayerIface::NAME)) != device_capabilities.end()) {
        device_functions.push_back(DeviceHelper::FunctionId::SetAudioPlayerVolume);
        device_functions.push_back(DeviceHelper::FunctionId::GetAudioPlayerVolume);
        device_functions.push_back(DeviceHelper::FunctionId::SetAudioPlayerMute);
        device_functions.push_back(DeviceHelper::FunctionId::GetAudioPlayerMute);
    }
    // 如果设备支持显示背光控制，则添加亮度调节、开关控制等工具
    if (device_capabilities.find(std::string(hal::DisplayBacklightIface::NAME)) != device_capabilities.end()) {
        device_functions.push_back(DeviceHelper::FunctionId::SetDisplayBacklightBrightness);
        device_functions.push_back(DeviceHelper::FunctionId::GetDisplayBacklightBrightness);
        device_functions.push_back(DeviceHelper::FunctionId::SetDisplayBacklightOnOff);
        device_functions.push_back(DeviceHelper::FunctionId::GetDisplayBacklightOnOff);
    }
    // 如果设备支持文件系统存储，则添加文件系统查询工具
    if (device_capabilities.find(std::string(hal::StorageFsIface::NAME)) != device_capabilities.end()) {
        device_functions.push_back(DeviceHelper::FunctionId::GetStorageFileSystems);
    }
    // 如果设备支持电池管理，则添加电池信息、充电控制等工具
    if (device_capabilities.find(std::string(hal::PowerBatteryIface::NAME)) != device_capabilities.end()) {
        device_functions.push_back(DeviceHelper::FunctionId::GetPowerBatteryInfo);
        device_functions.push_back(DeviceHelper::FunctionId::GetPowerBatteryState);
        device_functions.push_back(DeviceHelper::FunctionId::SetPowerBatteryChargingEnabled);
    }

    // 第三步：向 XiaoZhi Agent 注册设备服务工具
    // 注册后，XiaoZhi Agent 可以通过 MCP 协议调用这些工具访问设备硬件
    auto add_device_service_tools_result = XiaoZhiHelper::call_function_sync<boost::json::array>(
            XiaoZhiHelper::FunctionId::AddMCP_ToolsWithServiceFunction,
            std::string(DeviceHelper::get_name()),
            BROOKESIA_DESCRIBE_TO_JSON(device_functions).as_array()
                                           );
    BROOKESIA_CHECK_FALSE_EXIT(
        add_device_service_tools_result, "Failed to add device service tools: %1%",
        add_device_service_tools_result.error()
    );
    BROOKESIA_LOGI("Added device service tools: %1%", add_device_service_tools_result.value());

    // 第四步：订阅激活码接收事件
    // 当 XiaoZhi 配网成功后会收到激活码，此时播放语音提示用户
    auto activation_code_received_slot = [this](const std::string & event_name, const std::string & code) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), code(%2%)", event_name, code);

        BROOKESIA_LOGI("[Agent] Got activation code: %1%", code);

        // 在屏幕上显示激活码
        if (EmoteHelper::is_available()) {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), code
            );
        }

        // 构建音频 URL 列表：先播放 activation.mp3，然后按顺序播放激活码数字
        // 例如激活码 "123" 会播放: activation.mp3 -> 1.mp3 -> 2.mp3 -> 3.mp3
        std::vector<std::string> urls;
        urls.reserve(code.size() + 1);
        urls.push_back(XIAO_ZHI_AUDIO_URL_PREFIX "activation.mp3");  // "配网成功" 语音
        for (char c : code) {
            if (c >= '0' && c <= '9') {
                urls.push_back(XIAO_ZHI_AUDIO_URL_PREFIX + std::string(1, c) + ".mp3");  // 数字发音
            }
        }
        // 异步播放激活码语音，引导用户完成激活流程
        AudioHelper::call_function_async(
            AudioHelper::FunctionId::PlayUrls,
            BROOKESIA_DESCRIBE_TO_JSON(urls).as_array(),
            BROOKESIA_DESCRIBE_TO_JSON(AudioHelper::PlayUrlConfig{}).as_object()
        );
    };
    auto activation_code_received_connection = XiaoZhiHelper::subscribe_event(
                XiaoZhiHelper::EventId::ActivationCodeReceived, activation_code_received_slot
            );
    if (activation_code_received_connection.connected()) {
        service_connections_.push_back(std::move(activation_code_received_connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to XiaoZhi activation code received event");
    }
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_XIAOZHI
}

/**
 * @brief 处理 Agent 通用意外事件
 *
 * 订阅 Agent 管理器的通用事件，当发生意外事件时进行相应处理。
 * 目前主要处理 Agent 意外停止事件，自动延迟重启 Agent。
 */
void AI_Agents::process_agent_general_unexpected_events()
{
    auto general_event_happened_slot =
    [this](const std::string & event_name, const std::string & general_event, bool is_unexpected) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD(
            "Params: event_name(%1%), general_event(%2%), is_unexpected(%3%)", event_name, general_event,
            BROOKESIA_DESCRIBE_TO_STR(is_unexpected)
        );

        if (!is_unexpected) {
            return;
        }

        BROOKESIA_LOGW("Detected unexpected general event: %1%", general_event);

        AgentHelper::GeneralEvent general_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(general_event, general_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert general event: %1%", general_event);

        switch (general_event_enum) {
        case AgentHelper::GeneralEvent::Stopped: {
            if (!is_wifi_connected()) {
                BROOKESIA_LOGW("WiFi is not connected, skip restart agent");
                return;
            }

            BROOKESIA_LOGW("Try to restart agent in %1% seconds...", agent_restart_delay_s_);

            auto task_func = []() {
                BROOKESIA_LOG_TRACE_GUARD();
                BROOKESIA_LOGW("Restarting agent...");
                AgentHelper::call_function_sync(
                    AgentHelper::FunctionId::TriggerGeneralAction,
                    BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Start)
                );
            };
            auto result = task_scheduler_->post_delayed(std::move(task_func), agent_restart_delay_s_ * 1000);
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post restart agent task");
            break;
        }
        default:
            break;
        }
    };
    auto connection = AgentHelper::subscribe_event(
                          AgentHelper::EventId::GeneralEventHappened, general_event_happened_slot
                      );
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent general event happened event");
    }
}

/**
 * @brief 处理 Agent 挂起状态变化
 *
 * 订阅 Agent 挂起状态变化事件。当 Agent 被挂起时，触发休眠动作。
 * 挂起通常发生在系统需要进入低功耗模式时。
 *
 * @note 挂起与休眠的区别：
 *       - 挂起 (Suspended): Agent 被暂停，但可能很快恢复
 *       - 休眠 (Sleeping): Agent 进入深度休眠状态，需要唤醒词才能恢复
 */
void AI_Agents::process_agent_general_suspend_status_changed()
{
    auto slot = [this](const std::string & event_name, bool is_suspended) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), is_suspended(%2%)", event_name, is_suspended);

        if (is_suspended) {
            // 当 Agent 被挂起时，触发休眠动作进入低功耗模式
            AgentHelper::call_function_async(
                AgentHelper::FunctionId::TriggerGeneralAction,
                BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Sleep)
            );
        }
        is_suspended_ = is_suspended;
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::SuspendStatusChanged, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent general suspend status changed event");
    }
}

/**
 * @brief 启动 Agent
 *
 * 执行 Agent 激活和启动操作：
 * 1. 先激活目标 Agent（切换到对应的 Agent）
 * 2. 然后触发启动动作，开始语音交互
 *
 * @return true 启动请求发送成功，false 启动请求发送失败
 */
bool AI_Agents::start_agent()
{
    // 确保切换到目标 Agent 后再启动
    auto activate_handler = [this](service::FunctionResult && result) {
        if (!result.success) {
            BROOKESIA_LOGE("Failed to activate agent: %1%", result.error_message);
        }
    };
    auto activate_result = AgentHelper::call_function_async(
                               AgentHelper::FunctionId::TriggerGeneralAction,
                               BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Activate), activate_handler
                           );
    BROOKESIA_CHECK_FALSE_RETURN(activate_result, false, "Failed to activate agent");

    // 触发启动动作
    auto start_handler = [this](service::FunctionResult && result) {
        if (!result.success) {
            BROOKESIA_LOGE("Failed to trigger general action: %1%", result.error_message);
        }
    };
    auto trigger_general_action_result = AgentHelper::call_function_async(
            AgentHelper::FunctionId::TriggerGeneralAction,
            BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Start), start_handler
                                         );
    BROOKESIA_CHECK_FALSE_RETURN(trigger_general_action_result, false, "Failed to trigger general action");

    return true;
}

/**
 * @brief 停止 Agent
 *
 * 异步触发停止动作，停止语音交互
 */
void AI_Agents::stop_agent()
{
    AgentHelper::call_function_async(
        AgentHelper::FunctionId::TriggerGeneralAction, BROOKESIA_DESCRIBE_TO_STR(AgentHelper::GeneralAction::Stop)
    );
}

/**
 * @brief 处理 Agent 通用事件
 *
 * 注册处理 Agent 通用事件的处理器，包括：
 * - 意外事件处理（Agent 停止后自动重启）
 * - 挂起状态变化处理（系统挂起时触发休眠）
 */
void AI_Agents::process_agent_general_events()
{
    // 处理意外事件：Agent 意外停止后延迟自动重启
    process_agent_general_unexpected_events();
    // 处理挂起状态变化：系统挂起时触发休眠
    process_agent_general_suspend_status_changed();
}

/**
 * @brief 处理触发通用动作时的表情更新
 *
 * 订阅 Agent 通用动作触发事件，根据不同的动作更新设备显示的表情：
 * - TimeSync: 显示眨眼表情，显示"时间同步中..."
 * - Activate: 显示眨眼表情，显示"激活中..."
 * - Start: 清除停止和休眠状态，显示"启动中..."
 * - Sleep: 显示困倦表情，如果未挂起则显示空闲状态
 * - WakeUp: 显示"唤醒中..."
 * - Stop: 隐藏表情，显示"停止中..."
 */
void AI_Agents::process_emote_when_general_action_triggered()
{
    auto slot = [this](const std::string & event_name, const std::string & general_action) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), general_action(%2%)", event_name, general_action);

        AgentHelper::GeneralAction general_action_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(general_action, general_action_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert general action: %1%", general_action);

        switch (general_action_enum) {
        case AgentHelper::GeneralAction::TimeSync:
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "winking");
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Time Syncing..."
            );
            break;
        case AgentHelper::GeneralAction::Activate:
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "winking");
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Activating..."
            );
            break;
        case AgentHelper::GeneralAction::Start:
            // 清除停止和休眠状态，标记为运行中
            is_sleeping_ = false;
            is_suspended_ = false;
            is_stopped_ = false;
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Starting..."
            );
            break;
        case AgentHelper::GeneralAction::Sleep: {
            is_sleeping_ = true;
            // 显示困倦表情
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "sleepy");
            // 如果未挂起（真正进入休眠而非挂起），则显示空闲状态
            if (!is_suspended()) {
                EmoteHelper::call_function_async(
                    EmoteHelper::FunctionId::SetEventMessage,
                    BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Idle)
                );
            }
            break;
        }
        case AgentHelper::GeneralAction::WakeUp:
            is_sleeping_ = false;
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Waking Up..."
            );
            break;
        case AgentHelper::GeneralAction::Stop:
            is_stopped_ = true;
            // 停止时隐藏表情
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::HideEmoji);
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Stopping..."
            );
            break;
        default:
            break;
        }
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::GeneralActionTriggered, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent general action triggered event");
    }
}

/**
 * @brief 处理发生通用事件时的表情更新
 *
 * 订阅 Agent 通用事件，根据不同的事件更新设备显示的状态消息：
 * - TimeSynced: 显示"时间同步完成"
 * - Activated: 显示"已激活"
 * - Started: 显示中性表情和"已启动"
 * - Awake: 显示中性表情和"已唤醒"
 * - Stopped: 显示空闲状态
 */
void AI_Agents::process_emote_when_general_event_happened()
{
    auto slot = [this](const std::string & event_name, const std::string & general_event, bool is_unexpected) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD(
            "Params: event_name(%1%), general_event(%2%), is_unexpected(%3%)", event_name, general_event,
            BROOKESIA_DESCRIBE_TO_STR(is_unexpected)
        );

        AgentHelper::GeneralEvent general_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(general_event, general_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert general event: %1%", general_event);

        switch (general_event_enum) {
        case AgentHelper::GeneralEvent::TimeSynced: {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Time Synced"
            );
            break;
        }
        case AgentHelper::GeneralEvent::Activated: {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Activated"
            );
            break;
        }
        case AgentHelper::GeneralEvent::Started: {
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "neutral");
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Started"
            );
            break;
        }
        case AgentHelper::GeneralEvent::Awake: {
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "neutral");
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Awake"
            );
            break;
        }
        case AgentHelper::GeneralEvent::Stopped: {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage, BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Idle)
            );
            break;
        }
        default:
            break;
        }
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::GeneralEventHappened, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent general event happened event");
    }
}

/**
 * @brief 处理挂起状态变化时的表情更新
 *
 * 订阅 Agent 挂起状态变化事件，当系统挂起/恢复时更新显示的状态消息：
 * - 挂起时: 显示"[Agent] Suspended"
 * - 恢复时: 显示空闲状态
 */
void AI_Agents::process_emote_when_suspend_status_changed()
{
    auto slot = [this](const std::string & event_name, bool is_suspended) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), is_suspended(%2%)", event_name, is_suspended);

        BROOKESIA_LOGI("Suspend status changed to %1%", BROOKESIA_DESCRIBE_TO_STR(is_suspended));

        if (is_suspended) {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), "[Agent] Suspended"
            );
        } else {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Idle)
            );
        }
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::SuspendStatusChanged, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent suspend status changed event");
    }
}

/**
 * @brief 处理说话状态变化时的表情更新
 *
 * 订阅 Agent 说话状态变化事件：
 * - 开始说话时: 显示说话状态消息
 * - 停止说话时（且不在聆听）: 隐藏事件消息
 */
void AI_Agents::process_emote_when_speaking_status_changed()
{
    auto slot = [this](const std::string & event_name, bool is_speaking) {
        BROOKESIA_LOG_TRACE_GUARD();

        auto speaking_status = BROOKESIA_DESCRIBE_TO_STR(is_speaking);
        BROOKESIA_LOGD(
            "Params: event_name(%1%), is_speaking(%2%)", event_name, speaking_status
        );

        BROOKESIA_LOGI("Speaking status changed to %1%", speaking_status);

        // 如果 Agent 未激活（休眠/停止），跳过更新
        if (is_inactive()) {
            BROOKESIA_LOGD("Agent is inactive, skip");
            return;
        }

        if (is_speaking) {
            // 开始说话时显示说话状态
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Speak)
            );
        } else if (!is_listening()) {
            // 只有当 Agent 不在聆听时才隐藏事件消息
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::HideEventMessage);
        }
        is_speaking_ = is_speaking;
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::SpeakingStatusChanged, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent speaking status changed event");
    }
}

/**
 * @brief 处理聆听状态变化时的表情更新
 *
 * 订阅 Agent 聆听状态变化事件：
 * - 开始聆听时: 显示聆听状态消息
 * - 停止聆听时（且不在说话）: 隐藏事件消息
 */
void AI_Agents::process_emote_when_listening_status_changed()
{
    auto slot = [this](const std::string & event_name, bool is_listening) {
        BROOKESIA_LOG_TRACE_GUARD();

        auto listening_status = BROOKESIA_DESCRIBE_TO_STR(is_listening);
        BROOKESIA_LOGD(
            "Params: event_name(%1%), is_listening(%2%)", event_name, listening_status
        );

        BROOKESIA_LOGI("Listening status changed to %1%", listening_status);

        if (is_inactive()) {
            BROOKESIA_LOGD("Agent is inactive, skip");
            return;
        }

        if (is_listening) {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Listen)
            );
        } else if (!is_speaking()) {
            // Only hide event message when the agent is not speaking
            EmoteHelper::call_function_async(EmoteHelper::FunctionId::HideEventMessage);
        }
        is_listening_ = is_listening;
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::ListeningStatusChanged, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent listening status changed event");
    }
}

/**
 * @brief 处理 Agent 说话文本时的表情更新
 *
 * 订阅 Agent 说话文本事件，当 Agent 生成回复文本时显示在屏幕上
 */
void AI_Agents::process_emote_when_agent_speaking_text_got()
{
    auto slot = [this](const std::string & event_name, const std::string & text) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), text(%2%)", event_name, text);

        BROOKESIA_LOGI("Got agent speaking text: %1%", text);

        if (is_inactive()) {
            BROOKESIA_LOGD("Agent is inactive, skip");
            return;
        }

        EmoteHelper::call_function_async(
            EmoteHelper::FunctionId::SetEventMessage,
            BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Speak), text
        );
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::AgentSpeakingTextGot, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent agent speaking text got event");
    }
}

/**
 * @brief 处理用户说话文本时的表情更新
 *
 * 订阅用户说话文本事件，当识别到用户说话时将文本显示在屏幕上
 */
void AI_Agents::process_emote_when_user_speaking_text_got()
{
    auto slot = [this](const std::string & event_name, const std::string & text) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), text(%2%)", event_name, text);

        BROOKESIA_LOGI("Got user speaking text: %1%", text);

        if (is_inactive()) {
            BROOKESIA_LOGD("Agent is inactive, skip");
            return;
        }

        EmoteHelper::call_function_async(
            EmoteHelper::FunctionId::SetEventMessage,
            BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::User), text
        );
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::UserSpeakingTextGot, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent user speaking text got event");
    }
}

/**
 * @brief 处理 Coze 事件时的表情更新
 *
 * 订阅 Coze 平台事件，当发生错误（如积分不足）时更新表情和显示错误信息
 */
void AI_Agents::process_emote_when_coze_event_happened()
{
    if (!CozeHelper::is_available()) {
        return;
    }

    auto slot = [this](const std::string & event_name, const std::string & coze_event) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), coze_event(%2%)", event_name, coze_event);

        CozeHelper::CozeEvent coze_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(coze_event, coze_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert coze event: %1%", coze_event);

        switch (coze_event_enum) {
        case CozeHelper::CozeEvent::InsufficientCreditsBalance: {
            auto task_func = [this]() {
                BROOKESIA_LOG_TRACE_GUARD();
                EmoteHelper::call_function_async(EmoteHelper::FunctionId::SetEmoji, "sad");
                EmoteHelper::call_function_async(
                    EmoteHelper::FunctionId::SetEventMessage,
                    BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System),
                    (boost::format(
                         "[Agent] Insufficient credits balance, please top up balance, will restart in %1% seconds..."
                     ) % (agent_restart_delay_s_ - coze_error_show_emote_delay_s_)).str()
                );
            };
            auto result = task_scheduler_->post_delayed(
                              std::move(task_func), coze_error_show_emote_delay_s_ * 1000
                          );
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post restart agent task");
            break;
        }
        default:
            break;
        }
    };
    auto connection = CozeHelper::subscribe_event(CozeHelper::EventId::CozeEventHappened, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent coze event happened event");
    }
}

/**
 * @brief 处理电池状态变化时的表情更新
 *
 * 订阅电池状态变化事件，当电池状态改变时更新显示的电池信息：
 * - 消息格式: "充电状态,电量百分比" (例如 "1,75" 表示充电中，电量75%)
 * - 充电状态: 0=未充电, 1=充电中
 */
void AI_Agents::process_emote_when_power_battery_state_changed()
{
    auto slot = [this](const std::string & event_name, const boost::json::object & state) {
        BROOKESIA_LOG_TRACE_GUARD();
        BROOKESIA_LOGD("Params: event_name(%1%), state(%2%)", event_name, state);

        // 如果 Agent 未激活，跳过更新
        if (!is_inactive()) {
            BROOKESIA_LOGD("Agent is inactive, skip");
        }

        hal::PowerBatteryIface::State battery_state;
        auto parse_result = BROOKESIA_DESCRIBE_FROM_JSON(state, battery_state);
        BROOKESIA_CHECK_FALSE_EXIT(parse_result, "Failed to parse power battery state");

        // 构建电池消息：充电状态,电量百分比
        std::string battery_message = "";
        if ((battery_state.charge_state == hal::PowerBatteryIface::ChargeState::Unknown) ||
                (battery_state.charge_state == hal::PowerBatteryIface::ChargeState::NotCharging)) {
            battery_message = "0,";  // 未充电
        } else {
            battery_message = "1,";  // 充电中
        }
        battery_message += std::to_string(battery_state.percentage.value_or(0));
        BROOKESIA_LOGD("Battery message: %1%", battery_message);

        // 显示电池状态消息
        EmoteHelper::call_function_async(
            EmoteHelper::FunctionId::SetEventMessage, BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::Battery),
            battery_message
        );
    };
    auto connection = DeviceHelper::subscribe_event(DeviceHelper::EventId::PowerBatteryStateChanged, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent power battery state changed event");
    }
}

/**
 * @brief 处理接收到的表情动画
 *
 * 订阅 Agent 发送的表情动画事件，在设备上播放对应的表情动画：
 * - 如果 Agent 未激活（休眠/挂起/停止），则忽略
 * - "cool" 表情映射为 "winking"（因为 emote.json 中没有 cool 表情）
 */
void AI_Agents::process_emote_when_emote_got()
{
    auto slot = [this](const std::string & event_name, std::string emote) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), emote(%2%)", event_name, emote);

        BROOKESIA_LOGI("Got emote: %1%", emote);

        // 如果 Agent 未激活，跳过表情动画
        if (is_inactive()) {
            BROOKESIA_LOGD("Agent is sleeping or suspended or stopped, skip");
            return;
        }

        // "cool" 表情映射为 "winking"（因为 emote.json 中没有 cool 表情）
        if (emote == "cool") {
            emote = "winking";
        }

        // 播放表情动画
        EmoteHelper::call_function_async(
            EmoteHelper::FunctionId::InsertAnimation, emote, emote_animation_duration_ms_
        );
    };
    auto connection = AgentHelper::subscribe_event(AgentHelper::EventId::EmoteGot, slot);
    if (connection.connected()) {
        service_connections_.push_back(std::move(connection));
    } else {
        BROOKESIA_LOGE("Failed to subscribe to Agent emote got event");
    }
}

/**
 * @brief 处理表情动画事件
 *
 * 注册所有表情相关的处理器，包括：
 * - 通用动作触发时的表情更新
 * - 通用事件发生时的表情更新
 * - 挂起状态变化时的表情更新
 * - 说话/聆听状态变化时的表情更新
 * - Agent/用户说话文本显示
 * - 表情动画接收处理
 * - 电池状态变化处理
 * - Coze 事件处理
 */
void AI_Agents::process_emote()
{
    if (!EmoteHelper::is_available()) {
        BROOKESIA_LOGW("Emote service is not available, skip");
        return;
    }

    // 注册各种表情更新事件处理器
    process_emote_when_general_action_triggered();      // 通用动作触发
    process_emote_when_general_event_happened();       // 通用事件发生
    process_emote_when_suspend_status_changed();        // 挂起状态变化
    process_emote_when_speaking_status_changed();       // 说话状态变化
    process_emote_when_listening_status_changed();      // 聆听状态变化
    process_emote_when_agent_speaking_text_got();      // Agent 说话文本
    process_emote_when_user_speaking_text_got();       // 用户说话文本
    process_emote_when_emote_got();                    // 表情动画接收
    process_emote_when_power_battery_state_changed();  // 电池状态变化
    process_emote_when_coze_event_happened();         // Coze 事件
}

/**
 * @brief 处理 WiFi 事件
 *
 * 订阅 WiFi 事件，根据不同的事件更新显示的状态消息：
 *
 * 通用动作触发事件:
 * - Start: 显示"[WiFi] Starting..."
 * - Connect: 显示"[WiFi] Connecting to <SSID> ..."
 * - Disconnect: 显示"[WiFi] Disconnecting..."
 * - Stop: 显示"[WiFi] Stopping..."
 *
 * 通用事件:
 * - Connected: WiFi 连接成功，显示消息并自动启动 Agent
 * - Disconnected: WiFi 断开，显示消息并停止 Agent
 *
 * SoftAP 事件:
 * - Started: SoftAP 模式启动，显示 SSID/密码并显示二维码供用户扫描连接
 */
void AI_Agents::process_wifi_events()
{
    auto general_action_triggered_slot =
    [this](const std::string & event_name, const std::string & general_action) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), general_action(%2%)", event_name, general_action);

        WifiHelper::GeneralAction general_action_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(general_action, general_action_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert general action: %1%", general_action);

        std::string emote_message = "";
        lib_utils::TaskScheduler::OnceTask task_func;

        switch (general_action_enum) {
        case WifiHelper::GeneralAction::Start:
            emote_message = "[WiFi] Starting...";
            break;
        case WifiHelper::GeneralAction::Connect:
            task_func = [this]() {
                BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

                auto get_ap_result = WifiHelper::call_function_sync<boost::json::object>(
                                         WifiHelper::FunctionId::GetConnectAp
                                     );
                BROOKESIA_CHECK_FALSE_EXIT(get_ap_result, "Failed to get connect AP");

                WifiHelper::ConnectApInfo connect_ap_info;
                auto parse_result = BROOKESIA_DESCRIBE_FROM_JSON(get_ap_result.value(), connect_ap_info);
                BROOKESIA_CHECK_FALSE_EXIT(parse_result, "Failed to parse connect AP info");

                auto emote_message = (boost::format("[WiFi] Connecting to %1% ...") % connect_ap_info.ssid).str();
                auto set_emote_result = EmoteHelper::call_function_async(
                                            EmoteHelper::FunctionId::SetEventMessage,
                                            BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), emote_message
                                        );
                BROOKESIA_CHECK_FALSE_EXIT(set_emote_result, "Failed to set event message");
            };
            break;
        case WifiHelper::GeneralAction::Disconnect:
            emote_message = "[WiFi] Disconnecting...";
            break;
        case WifiHelper::GeneralAction::Stop:
            emote_message = "[WiFi] Stopping...";
            break;
        default:
            break;
        }

        if (!emote_message.empty()) {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), emote_message
            );
        }
        if (task_func) {
            auto result = task_scheduler_->post(std::move(task_func));
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post task function");
        }
    };
    auto general_action_triggered_connection = WifiHelper::subscribe_event(
                WifiHelper::EventId::GeneralActionTriggered, general_action_triggered_slot
            );
    BROOKESIA_CHECK_FALSE_EXIT(
        general_action_triggered_connection.connected(), "Failed to subscribe to Agent WiFi general action triggered event"
    );
    service_connections_.push_back(std::move(general_action_triggered_connection));

    auto general_event_happened_slot =
    [this](const std::string & event_name, const std::string & wifi_event, bool is_unexpected) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD(
            "Params: event_name(%1%), wifi_event(%2%), is_unexpected(%3%)", event_name, wifi_event, is_unexpected
        );

        WifiHelper::GeneralEvent wifi_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(wifi_event, wifi_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert wifi event: %1%", wifi_event);

        std::string emote_message = "";
        lib_utils::TaskScheduler::OnceTask task_func;

        switch (wifi_event_enum) {
        case WifiHelper::GeneralEvent::Connected: {
            emote_message = "[WiFi] Connected";
            is_wifi_connected_ = true;
            task_func = [this]() {
                BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
                BROOKESIA_CHECK_FALSE_EXIT(start_agent(), "Failed to start agent");
            };
            break;
        }
        case WifiHelper::GeneralEvent::Disconnected: {
            emote_message = "[WiFi] Disconnected";
            is_wifi_connected_ = false;
            task_func = [this]() {
                BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
                stop_agent();
            };
            break;
        }
        default:
            break;
        }

        if (!emote_message.empty()) {
            EmoteHelper::call_function_async(
                EmoteHelper::FunctionId::SetEventMessage,
                BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), emote_message
            );
        }
        if (task_func) {
            auto result = task_scheduler_->post(std::move(task_func));
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post task function");
        }
    };
    auto general_event_happened_connection = WifiHelper::subscribe_event(
                WifiHelper::EventId::GeneralEventHappened, general_event_happened_slot
            );
    BROOKESIA_CHECK_FALSE_EXIT(
        general_event_happened_connection.connected(), "Failed to subscribe to Agent WiFi general event happened event"
    );
    service_connections_.push_back(std::move(general_event_happened_connection));

    auto soft_ap_event_happened_slot =
    [this](const std::string & event_name, const std::string & soft_ap_event) {
        BROOKESIA_LOG_TRACE_GUARD();

        BROOKESIA_LOGD("Params: event_name(%1%), soft_ap_event(%2%)", event_name, soft_ap_event);

        WifiHelper::SoftApEvent soft_ap_event_enum;
        auto convert_result = BROOKESIA_DESCRIBE_STR_TO_ENUM(soft_ap_event, soft_ap_event_enum);
        BROOKESIA_CHECK_FALSE_EXIT(convert_result, "Failed to convert soft AP event: %1%", soft_ap_event);

        switch (soft_ap_event_enum) {
        case WifiHelper::SoftApEvent::Started: {
            auto task_func = [this]() {
                BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
                auto get_soft_ap_params_result = WifiHelper::call_function_sync<boost::json::object>(
                                                     WifiHelper::FunctionId::GetSoftApParams
                                                 );
                BROOKESIA_CHECK_FALSE_EXIT(get_soft_ap_params_result, "Failed to get soft AP params");

                WifiHelper::SoftApParams soft_ap_params;
                auto parse_result = BROOKESIA_DESCRIBE_FROM_JSON(get_soft_ap_params_result.value(), soft_ap_params);
                BROOKESIA_CHECK_FALSE_EXIT(parse_result, "Failed to parse soft AP params");

                auto emote_message = (boost::format("[WiFi] SoftAP started. Please scan the QR code or connect to %1%(PWD:%2%)") %
                                      soft_ap_params.ssid % soft_ap_params.password).str();
                auto set_emote_result = EmoteHelper::call_function_async(
                                            EmoteHelper::FunctionId::SetEventMessage,
                                            BROOKESIA_DESCRIBE_TO_STR(EmoteHelper::EventMessageType::System), emote_message
                                        );
                BROOKESIA_CHECK_FALSE_EXIT(set_emote_result, "Failed to set event message");

                std::string qr_string = "WIFI:T:nopass;S:" + soft_ap_params.ssid + ";P:" + soft_ap_params.password + ";;";
                auto set_qr_result = EmoteHelper::call_function_async(
                                         EmoteHelper::FunctionId::SetQrcode, qr_string
                                     );
                BROOKESIA_CHECK_FALSE_EXIT(set_qr_result, "Failed to set QR code");
            };
            auto result = task_scheduler_->post(std::move(task_func));
            BROOKESIA_CHECK_FALSE_EXIT(result, "Failed to post task function");
            break;
        }
        default:
            break;
        }
    };
    auto soft_ap_event_happened_connection = WifiHelper::subscribe_event(
                WifiHelper::EventId::SoftApEventHappened, soft_ap_event_happened_slot
            );
    BROOKESIA_CHECK_FALSE_EXIT(
        soft_ap_event_happened_connection.connected(), "Failed to subscribe to Agent WiFi soft AP event happened event"
    );
    service_connections_.push_back(std::move(soft_ap_event_happened_connection));
}

/**
 * @brief 获取 Coze Agent 配置信息
 *
 * 从 sdkconfig 中读取 Coze 平台的配置参数，包括：
 * - App ID 和公钥
 * - 机器人列表（名称、ID、语音ID、描述）
 *
 * @return Coze 配置信息的 JSON 对象
 */
boost::json::object AI_Agents::get_agent_coze_info()
{
#if CONFIG_EXAMPLE_AGENTS_ENABLE_COZE
    CozeHelper::Info coze_info {
        .authorization = {
            .session_name = "",
            .device_id = "",
            .custom_consumer = "",
            .app_id = CONFIG_EXAMPLE_AGENTS_COZE_APP_ID,
            .user_id = "",
            .public_key = CONFIG_EXAMPLE_AGENTS_COZE_PUBLIC_KEY,
            .private_key = std::string(
                coze_private_key_pem_start, coze_private_key_pem_end - coze_private_key_pem_start
            ) + "\0",
        },
        .robots = {
#if CONFIG_EXAMPLE_AGENTS_COZE_BOT1_ENABLE
            {
                .name = CONFIG_EXAMPLE_AGENTS_COZE_BOT1_NAME,
                .bot_id = CONFIG_EXAMPLE_AGENTS_COZE_BOT1_ID,
                .voice_id = CONFIG_EXAMPLE_AGENTS_COZE_BOT1_VOICE_ID,
                .description = CONFIG_EXAMPLE_AGENTS_COZE_BOT1_DESCRIPTION,
            },
#endif // CONFIG_EXAMPLE_AGENTS_COZE_BOT1_ENABLE
#if CONFIG_EXAMPLE_AGENTS_COZE_BOT2_ENABLE
            {
                .name = CONFIG_EXAMPLE_AGENTS_COZE_BOT2_NAME,
                .bot_id = CONFIG_EXAMPLE_AGENTS_COZE_BOT2_ID,
                .voice_id = CONFIG_EXAMPLE_AGENTS_COZE_BOT2_VOICE_ID,
                .description = CONFIG_EXAMPLE_AGENTS_COZE_BOT2_DESCRIPTION,
            },
#endif // CONFIG_EXAMPLE_AGENTS_COZE_BOT2_ENABLE
        },
    };
    return BROOKESIA_DESCRIBE_TO_JSON(coze_info).as_object();
#else
    return boost::json::object {};
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_COZE
}

/**
 * @brief 获取 OpenAI Agent 配置信息
 *
 * 从 sdkconfig 中读取 OpenAI 平台的配置参数，包括：
 * - 模型名称
 * - API 密钥
 * - 语音配置
 *
 * @return OpenAI 配置信息的 JSON 对象
 */
boost::json::object AI_Agents::get_agent_openai_info()
{
#if CONFIG_EXAMPLE_AGENTS_ENABLE_OPENAI
    OpenaiHelper::Info openai_info {
        .model = CONFIG_EXAMPLE_AGENTS_OPENAI_MODEL,
        .api_key = CONFIG_EXAMPLE_AGENTS_OPENAI_API_KEY,
        .voice = CONFIG_EXAMPLE_AGENTS_OPENAI_VOICE,
    };
    return BROOKESIA_DESCRIBE_TO_JSON(openai_info).as_object();
#else
    return boost::json::object {};
#endif // CONFIG_EXAMPLE_AGENTS_ENABLE_OPENAI
}
