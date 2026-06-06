/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * @file ai_agents.hpp
 * @brief AI Agents 管理模块头文件
 *
 * 该模块负责管理 XiaoZhi、Coze、OpenAI 等 AI Agent 的初始化和事件处理，
 * 并通过表情服务 (EmoteHelper) 更新设备显示的表情和状态消息。
 *
 * 主要功能：
 * - AI Agent 的初始化（XiaoZhi、Coze、OpenAI）
 * - AFE (Audio Front-End) 音频前端配置（唤醒词和 VAD）
 * - Agent 事件处理（唤醒、休眠、启动、停止等）
 * - 表情动画更新（根据 Agent 状态显示对应表情）
 * - WiFi 连接状态监控
 * - 电池状态监控
 */
#pragma once

#include <atomic>
#include <vector>
#include "brookesia/service_manager/event/registry.hpp"
#include "brookesia/service_manager/service/manager.hpp"

/**
 * @brief AI Agents 管理类
 *
 * 单例模式，管理所有 AI Agent 的初始化、配置和事件处理
 */
class AI_Agents {
public:
    /**
     * @brief 配置结构体
     */
    struct Config {
        std::shared_ptr<esp_brookesia::lib_utils::TaskScheduler> task_scheduler;  //!< 任务调度器
        uint32_t afe_wakeup_start_timeout_ms = 30000;   //!< 唤醒后等待开始说话的超时时间（毫秒）
        uint32_t afe_wakeup_end_timeout_ms = 10000;     //!< 唤醒后等待结束说话的超时时间（毫秒）
        uint32_t emote_animation_duration_ms = 5000;    //!< 表情动画持续时间（毫秒）
        uint32_t agent_restart_delay_s = 30;             //!< Agent 重启延迟（秒）
        uint32_t coze_error_show_emote_delay_s = 2;     //!< Coze 错误显示延迟（秒）
    };

    /**
     * @brief 获取单例实例
     */
    static AI_Agents &get_instance()
    {
        static AI_Agents instance;
        return instance;
    }

    /**
     * @brief AI Agents 初始化
     * @param config 初始化配置
     * @return true 成功，false 失败
     */
    bool init(const Config &config);

    /**
     * @brief 检查是否已初始化
     */
    bool is_initialized() const
    {
        return task_scheduler_ != nullptr;
    }

    // 平台特定初始化函数
    void init_coze();      //!< 初始化 Coze Agent
    void init_openai();     //!< 初始化 OpenAI Agent
    void init_xiaozhi();    //!< 初始化 XiaoZhi Agent

private:
    AI_Agents() = default;
    ~AI_Agents() = default;
    AI_Agents(const AI_Agents &) = delete;
    AI_Agents &operator=(const AI_Agents &) = delete;

    bool start_agent();
    void stop_agent();

    void process_agent_general_events();
    void process_agent_general_unexpected_events();
    void process_agent_general_suspend_status_changed();

    void process_emote();
    void process_emote_when_general_action_triggered();
    void process_emote_when_general_event_happened();
    void process_emote_when_suspend_status_changed();
    void process_emote_when_speaking_status_changed();
    void process_emote_when_listening_status_changed();
    void process_emote_when_agent_speaking_text_got();
    void process_emote_when_user_speaking_text_got();
    void process_emote_when_emote_got();
    void process_emote_when_power_battery_state_changed();
    void process_emote_when_coze_event_happened();

    void process_wifi_events();

    // 状态查询函数
    bool is_listening() const { return is_listening_; }        //!< 是否正在聆听
    bool is_speaking() const { return is_speaking_; }        //!< 是否正在说话
    bool is_suspended() const { return is_suspended_; }        //!< 是否被挂起
    bool is_sleeping() const { return is_sleeping_; }         //!< 是否处于休眠状态
    bool is_stopped() const { return is_stopped_; }           //!< 是否已停止
    bool is_inactive() const { return is_sleeping() || is_suspended() || is_stopped(); }  //!< 是否处于非活跃状态
    bool is_wifi_connected() const { return is_wifi_connected_; }  //!< WiFi 是否已连接

    static boost::json::object get_agent_coze_info();   //!< 获取 Coze Agent 配置信息
    static boost::json::object get_agent_openai_info();  //!< 获取 OpenAI Agent 配置信息

    // 配置参数
    std::shared_ptr<esp_brookesia::lib_utils::TaskScheduler> task_scheduler_;  //!< 任务调度器
    uint32_t emote_animation_duration_ms_ = 0;   //!< 表情动画持续时间
    uint32_t agent_restart_delay_s_ = 0;         //!< Agent 重启延迟
    uint32_t coze_error_show_emote_delay_s_ = 0; //!< Coze 错误显示延迟

    // 状态标志
    bool is_listening_ = false;      //!< 是否正在聆听
    bool is_speaking_ = false;      //!< 是否正在说话
    bool is_suspended_ = false;     //!< 是否被挂起
    bool is_sleeping_ = false;      //!< 是否处于休眠状态
    bool is_stopped_ = false;       //!< 是否已停止
    bool is_wifi_connected_ = false; //!< WiFi 连接状态

    // 服务绑定和事件连接
    std::vector<esp_brookesia::service::ServiceBinding> service_bindings_;  //!< 保持服务绑定，避免频繁启停
    std::vector<esp_brookesia::service::EventRegistry::SignalConnection> service_connections_; //!< 保持事件连接
};
