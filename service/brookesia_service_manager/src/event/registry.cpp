/**
 * @file registry.cpp
 * @brief EventRegistry 事件注册表实现
 * 
 * EventRegistry 负责事件的管理和注册：
 * - 存储事件定义（EventSchema）
 * - 管理事件订阅列表（Subscriptions）
 * - 提供事件信号（Signal）用于通知
 * - 验证事件数据是否符合定义
 */

/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// 引入宏配置
#include "brookesia/service_manager/macro_configs.h"

// 如果禁用了调试日志，则定义此宏来禁用跟踪日志
#if !BROOKESIA_SERVICE_MANAGER_EVENT_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif

// 引入私有工具函数
#include "private/utils.hpp"
// 引入事件注册表头文件
#include "brookesia/service_manager/event/registry.hpp"

namespace esp_brookesia::service {

/**
 * @brief 添加事件定义
 * 
 * 将事件定义添加到注册表中
 * 流程：
 * 1. 检查事件名称是否有效
 * 2. 检查事件是否已存在
 * 3. 创建事件信号（Signal）
 * 4. 存储事件信息（订阅列表 + 定义 + 信号）
 * 
 * @param event_schema 事件定义（包含名称、数据项定义等）
 * @return true 添加成功，false 添加失败
 */
bool EventRegistry::add(EventSchema event_schema)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_schema(%1%)", BROOKESIA_DESCRIBE_TO_STR(event_schema));

    // 检查事件名称是否为空
    BROOKESIA_CHECK_FALSE_RETURN(!event_schema.name.empty(), false, "Event name is empty");

    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 检查事件是否已存在
    if (event_infos_.find(event_schema.name) != event_infos_.end()) {
        BROOKESIA_LOGD("Event already exists, skip register");
        return true;  // 已存在，直接返回成功
    }

    // 创建事件信号（用于通知订阅者）
    std::unique_ptr<Signal> signal;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        signal = std::make_unique<Signal>(), false, "Failed to create signal"
    );
    
    // 存储事件信息：订阅列表 + 事件定义 + 信号
    event_infos_[event_schema.name] = std::make_tuple(
        Subscriptions(),          // 空的订阅列表
        event_schema,             // 事件定义
        std::move(signal)         // 事件信号
    );

    return true;
}

/**
 * @brief 移除事件定义
 * 
 * 从注册表中删除事件定义及相关信息
 * 
 * @param event_name 事件名称
 */
void EventRegistry::remove(const std::string &event_name)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_name(%1%)", event_name);

    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 查找事件
    auto event_it = event_infos_.find(event_name);
    if (event_it == event_infos_.end()) {
        BROOKESIA_LOGD("Event not found, skip unregister");
        return;  // 未找到，直接返回
    }
    
    // 删除事件信息
    event_infos_.erase(event_it);
}

/**
 * @brief 移除所有事件定义
 * 
 * 清空注册表中的所有事件信息
 */
void EventRegistry::remove_all()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 获取锁并清空映射表
    boost::lock_guard lock(event_infos_mutex_);
    event_infos_.clear();
}

/**
 * @brief 验证事件数据项
 * 
 * 检查事件数据是否符合事件定义：
 * 1. 检查所有必需的数据项是否存在
 * 2. 检查数据项的值是否符合类型定义
 * 3. 检查是否有未知的数据项（警告）
 * 
 * @param event_name 事件名称
 * @param event_items 事件数据项（键值对）
 * @return true 验证通过，false 验证失败
 */
bool EventRegistry::validate_items(const std::string &event_name, const EventItemMap &event_items)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_name(%1%), event_items(%2%)", event_name, BROOKESIA_DESCRIBE_TO_STR(event_items));

    // 检查事件数据是否为空
    BROOKESIA_CHECK_FALSE_RETURN(!event_items.empty(), false, "Event items map is empty");

    // 获取事件定义
    EventSchema event_schema;
    {
        boost::lock_guard lock(event_infos_mutex_);
        auto event_it = event_infos_.find(event_name);
        BROOKESIA_CHECK_FALSE_RETURN(event_it != event_infos_.end(), false, "Event not found");

        event_schema = std::get<1>(event_it->second);  // 从 tuple 中获取事件定义
    }

    // 验证事件数据项是否符合定义
    // 1. 检查所有必需的数据项是否存在且类型正确
    for (const auto &item_schema : event_schema.items) {
        auto item_it = event_items.find(item_schema.name);
        BROOKESIA_CHECK_FALSE_RETURN(
            item_it != event_items.end(), false, "Missing event item: `%1%`", item_schema.name
        );
        BROOKESIA_CHECK_FALSE_RETURN(
            item_schema.is_compatible_item(item_it->second), false,
            "Invalid value for event item: `%1%`", item_schema.name
        );
    }

    // 2. 检查是否有未知的数据项（仅警告，不报错）
    for (const auto& [item_name, item_value] : event_items) {
        bool found = false;
        for (const auto &item_schema : event_schema.items) {
            if (item_schema.name == item_name) {
                found = true;
                break;
            }
        }
        if (!found) {
            BROOKESIA_LOGW("Unknown event item: '%1%', ignored", item_name);
        }
    }

    return true;
}

/**
 * @brief RPC订阅事件
 * 
 * 为RPC客户端创建事件订阅
 * 流程：
 * 1. 查找事件定义
 * 2. 生成订阅ID（UUID）
 * 3. 将订阅ID添加到订阅列表
 * 
 * @param event_name 事件名称
 * @param subscription_id [out] 生成的订阅ID
 * @param error_message [out] 错误信息
 * @return true 订阅成功，false 订阅失败
 */
bool EventRegistry::on_rpc_subscribe(const std::string &event_name, std::string &subscription_id, std::string &error_message)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_name(%1%)", event_name);

    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 查找事件
    auto event_it = event_infos_.find(event_name);
    if (event_it == event_infos_.end()) {
        error_message = "Event not found";
#if BROOKESIA_UTILS_LOG_LEVEL <= BROOKESIA_UTILS_LOG_LEVEL_DEBUG
        BROOKESIA_LOGE("%s", error_message.c_str());
#endif
        return false;
    }

    // 获取订阅列表
    auto &subscriptions = std::get<0>(event_it->second);
    
    // 生成订阅ID（UUID格式）
    subscription_id = utils_generate_uuid();
    
    // 将订阅ID添加到订阅列表
    subscriptions.insert(subscription_id);

    return true;
}

/**
 * @brief RPC取消订阅（按事件名称）
 * 
 * 删除指定事件的订阅信息
 * 
 * @param event_name 事件名称
 */
void EventRegistry::on_rpc_unsubscribe_by_name(const std::string &event_name)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_name(%1%)", event_name);

    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 查找并删除事件
    auto it = event_infos_.find(event_name);
    if (it != event_infos_.end()) {
        event_infos_.erase(it);
    }
}

/**
 * @brief RPC取消订阅（按订阅ID列表）
 * 
 * 从所有事件中删除指定的订阅ID
 * 
 * @param subscriptions 订阅ID列表
 */
void EventRegistry::on_rpc_unsubscribe_by_subscriptions(const Subscriptions &subscriptions)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: subscriptions(%1%)", BROOKESIA_DESCRIBE_TO_STR(subscriptions));

    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 遍历所有订阅ID
    for (const auto &subscription_id : subscriptions) {
        // 遍历所有事件
        for (auto& [name, event_info] : event_infos_) {
            auto &[subscriptions, schema, signal] = event_info;
            // 查找并删除订阅ID
            auto it = subscriptions.find(subscription_id);
            if (it != subscriptions.end()) {
                subscriptions.erase(it);
            }
        }
    }
}

/**
 * @brief 获取所有事件定义
 * 
 * @return std::vector<EventSchema> 事件定义列表
 */
std::vector<EventSchema> EventRegistry::get_schemas() const
{
    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    std::vector<EventSchema> schemas;
    // 遍历所有事件，提取事件定义
    for (const auto& [name, event_info] : event_infos_) {
        auto &[subscriptions, schema, signal] = event_info;
        schemas.push_back(schema);  // 添加事件定义到列表
    }
    return schemas;
}

/**
 * @brief 获取所有事件定义（JSON格式）
 * 
 * @return boost::json::array 事件定义JSON数组
 */
boost::json::array EventRegistry::get_schemas_json()
{
    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    boost::json::array schemas;
    // 遍历所有事件，转换为JSON格式
    for (const auto& [name, event_info] : event_infos_) {
        auto &[subscriptions, schema, signal] = event_info;
        schemas.push_back(BROOKESIA_DESCRIBE_TO_JSON(schema));  // 转换为JSON
    }

    return schemas;
}

/**
 * @brief 获取事件的订阅列表
 * 
 * @param event_name 事件名称
 * @return Subscriptions 订阅ID集合，失败时返回空集合
 */
EventRegistry::Subscriptions EventRegistry::get_subscriptions(const std::string &event_name)
{
    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 查找事件
    auto it = event_infos_.find(event_name);
    BROOKESIA_CHECK_FALSE_RETURN(it != event_infos_.end(), Subscriptions(), "Event not found");

    // 返回订阅列表
    return std::get<0>(it->second);
}

/**
 * @brief 获取事件的信号对象
 * 
 * Signal 用于通知订阅者事件发生
 * 
 * @param event_name 事件名称
 * @return Signal* 信号对象指针，失败时返回 nullptr
 */
EventRegistry::Signal *EventRegistry::get_signal(const std::string &event_name)
{
    // 获取锁保护事件信息映射表
    boost::lock_guard lock(event_infos_mutex_);

    // 查找事件
    auto it = event_infos_.find(event_name);
    BROOKESIA_CHECK_FALSE_RETURN(it != event_infos_.end(), nullptr, "Event not found");

    // 返回信号对象
    return std::get<2>(it->second).get();
}

} // namespace esp_brookesia::service
