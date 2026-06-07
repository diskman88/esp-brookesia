/**
 * @file dispatcher.cpp
 * @brief EventDispatcher 事件分发器实现
 * 
 * EventDispatcher 负责事件的通知和分发：
 * - 管理订阅回调函数
 * - 将事件数据分发给订阅者
 * - 支持订阅/取消订阅操作
 */

/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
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
// 引入事件分发器头文件
#include "brookesia/service_manager/event/dispatcher.hpp"

namespace esp_brookesia::service {

/**
 * @brief 订阅事件
 * 
 * 注册订阅回调函数，当事件发生时调用该回调
 * 
 * @param subscription_id 订阅ID（唯一标识一个订阅）
 * @param callback 通知回调函数（接收事件数据）
 * @return true 订阅成功，false 订阅失败（订阅ID为空）
 */
bool EventDispatcher::subscribe(const std::string &subscription_id, NotifyCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: subscription_id(%1%), callback(%2%)", subscription_id, BROOKESIA_DESCRIBE_TO_STR(callback));

    // 检查订阅ID是否有效
    BROOKESIA_CHECK_FALSE_RETURN(!subscription_id.empty(), false, "invalid subscription id");

    // 注册回调函数
    register_callback(subscription_id, callback);

    return true;
}

/**
 * @brief 取消订阅事件
 * 
 * 移除订阅回调函数，不再接收事件通知
 * 
 * @param subscription_id 订阅ID
 */
void EventDispatcher::unsubscribe(const std::string &subscription_id)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: subscription_id(%1%)", subscription_id);

    // 注销回调函数
    unregister_callback(subscription_id);
}

/**
 * @brief 事件通知
 * 
 * 将事件数据分发给订阅者
 * 流程：
 * 1. 查找订阅ID对应的回调函数
 * 2. 调用回调函数传递事件数据
 * 
 * @param subscription_ids 订阅ID列表（可能有多个订阅者）
 * @param event_items 事件数据（键值对形式）
 */
void EventDispatcher::on_notify(
    const std::vector<std::string> &subscription_ids, const EventItemMap &event_items
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD(
        "Params: subscription_ids(%1%), event_items(%2%)", BROOKESIA_DESCRIBE_TO_STR(subscription_ids),
        BROOKESIA_DESCRIBE_TO_STR(event_items)
    );

    NotifyCallback callback;

    {
        // 获取锁保护回调映射表
        boost::lock_guard lock(callbacks_mutex_);
        // 遍历所有订阅ID，找到第一个有效的回调
        for (const auto &subscription_id : subscription_ids) {
            auto it = callbacks_.find(subscription_id);
            if (it != callbacks_.end()) {
                // 找到回调，直接调用（注意：这里没有使用 callback 变量）
                it->second(event_items);
                break;  // 只调用第一个找到的回调
            }
        }
    }
    
    // 注意：下面的代码不会执行，因为上面已经直接调用了回调
    // 这可能是代码遗留问题，callback 变量未被使用
    if (callback) {
        callback(event_items);
    }
}

/**
 * @brief 注册回调函数（内部函数）
 * 
 * 将回调函数添加到回调映射表中
 * 
 * @param subscription_id 订阅ID
 * @param cb 回调函数
 */
void EventDispatcher::register_callback(const std::string &subscription_id, NotifyCallback cb)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: subscription_id(%1%), callback(%2%)", subscription_id, BROOKESIA_DESCRIBE_TO_STR(cb));

    // 获取锁并注册回调
    boost::lock_guard lock(callbacks_mutex_);
    callbacks_[subscription_id] = std::move(cb);  // 使用 move 避免复制
}

/**
 * @brief 注销回调函数（内部函数）
 * 
 * 从回调映射表中移除回调函数
 * 
 * @param subscription_id 订阅ID
 */
void EventDispatcher::unregister_callback(const std::string &subscription_id)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: subscription_id(%1%)", subscription_id);

    // 获取锁并注销回调
    boost::lock_guard lock(callbacks_mutex_);
    callbacks_.erase(subscription_id);  // 从映射表中删除
}

} // namespace esp_brookesia::service
