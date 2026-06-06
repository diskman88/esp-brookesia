/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * @file device.cpp
 * @brief HAL 设备管理模块实现
 *
 * 该模块负责管理硬件抽象层 (HAL) 的所有设备，包括：
 * - 设备的初始化和反初始化
 * - 设备接口的注册和管理
 * - 全局和设备级别的回调函数管理
 * - 设备能力查询
 *
 * 主要功能：
 * - Device 类：单个设备的生命周期管理
 * - init_all_devices() / deinit_all_devices()：批量设备管理
 * - 回调函数机制：支持在初始化前后执行自定义操作
 * - 接口注册：将设备接口注册到全局接口注册表
 */
#include "brookesia/hal_interface/macro_configs.h"
#if !BROOKESIA_HAL_INTERFACE_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif
#include "private/utils.hpp"
#include "brookesia/hal_interface/device.hpp"

#include <cstdlib>

namespace esp_brookesia::hal {

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// 匿名命名空间 - 内部实现细节 /////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace {

// 全局回调函数：在所有设备初始化前执行
Device::PreInitCallback g_pre_init_callback;
// 全局回调函数：在所有设备反初始化后执行
Device::PostDeinitCallback g_post_deinit_callback;

/**
 * @brief 获取待处理的预初始化回调映射表
 *
 * 用于存储通过宏自动注册但尚未关联到具体设备的回调函数。
 * 当设备初始化时，这些回调会被应用到对应的设备上。
 */
std::map<std::string, Device::PreInitCallback> &get_pending_pre_init_callbacks()
{
    static std::map<std::string, Device::PreInitCallback> pending;
    return pending;
}

/**
 * @brief 获取待处理的后反初始化回调映射表
 *
 * 用于存储通过宏自动注册但尚未关联到具体设备的回调函数。
 * 当设备反初始化时，这些回调会被应用到对应的设备上。
 */
std::map<std::string, Device::PostDeinitCallback> &get_pending_post_deinit_callbacks()
{
    static std::map<std::string, Device::PostDeinitCallback> pending;
    return pending;
}

/**
 * @brief 将待处理的回调函数应用到指定设备
 *
 * 将通过自动注册宏排队的回调函数应用到指定的设备实例上。
 * 此函数在 init_device() 中调用，确保宏注册的回调能正确关联到设备。
 *
 * @param plugin_name 设备/插件名称
 * @param device 设备实例引用
 */
void apply_pending_callbacks_for(const std::string &plugin_name, Device &device)
{
    // 应用待处理的预初始化回调
    auto &pre = get_pending_pre_init_callbacks();
    if (auto it = pre.find(plugin_name); it != pre.end()) {
        device.register_pre_init_callback(std::move(it->second));
        pre.erase(it);  // 移除已应用的回调
    }

    // 应用待处理的后反初始化回调
    auto &post = get_pending_post_deinit_callbacks();
    if (auto it = post.find(plugin_name); it != post.end()) {
        device.register_post_deinit_callback(std::move(it->second));
        post.erase(it);  // 移除已应用的回调
    }
}

} // namespace

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// detail 命名空间 - 内部辅助函数 /////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace detail {

/**
 * @brief 将预初始化回调加入待处理队列
 *
 * 由自动注册宏调用，将回调函数排队等待设备初始化时应用。
 * 这允许插件在设备实例创建之前就注册回调。
 *
 * @param plugin_name 设备/插件名称
 * @param callback 预初始化回调函数
 */
void enqueue_pending_pre_init_callback(std::string plugin_name, Device::PreInitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: plugin_name(%1%), callback(%2%)", plugin_name, callback);

    BROOKESIA_CHECK_FALSE_EXIT(static_cast<bool>(callback),
                               "- [%1%] Pending pre-init callback is empty", plugin_name);

    auto &pending = get_pending_pre_init_callbacks();
    if (pending.find(plugin_name) != pending.end()) {
        BROOKESIA_LOGW("- [%1%] Pending pre-init callback already queued, overwriting", plugin_name);
    }
    pending[std::move(plugin_name)] = std::move(callback);
}

/**
 * @brief 将后反初始化回调加入待处理队列
 *
 * 由自动注册宏调用，将回调函数排队等待设备反初始化时应用。
 * 这允许插件在设备实例创建之前就注册回调。
 *
 * @param plugin_name 设备/插件名称
 * @param callback 后反初始化回调函数
 */
void enqueue_pending_post_deinit_callback(std::string plugin_name, Device::PostDeinitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: plugin_name(%1%), callback(%2%)", plugin_name, callback);

    BROOKESIA_CHECK_FALSE_EXIT(static_cast<bool>(callback),
                               "- [%1%] Pending post-deinit callback is empty", plugin_name);

    auto &pending = get_pending_post_deinit_callbacks();
    if (pending.find(plugin_name) != pending.end()) {
        BROOKESIA_LOGW("- [%1%] Pending post-deinit callback already queued, overwriting", plugin_name);
    }
    pending[std::move(plugin_name)] = std::move(callback);
}

} // namespace detail

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// Device 类实现 /////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * @brief Device 析构函数
 *
 * 注意：不要从基类析构函数中调用虚函数 deinit()（以及 on_deinit()）。
 * 当析构函数执行时，派生类部分已经被销毁，虚函数表会指向纯虚函数，
 * 导致调用 __cxa_pure_virtual 并触发 abort。
 *
 * 正确的反初始化流程是通过 deinit_all_devices()，它被注册为 atexit 处理器，
 * 确保即使进程通过 exit() 退出时也能正确执行（例如 LVGL 的 SDL 后端在窗口关闭时调用 exit()）。
 *
 * 如果 Device 在析构时仍处于初始化状态，说明 RAII 保护或 atexit 处理器未正常运行，
 * 此时执行尽力清理，只移除接口注册而不调用派生类的 on_deinit()。
 */
Device::~Device()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 注意：不要从基类析构函数调用虚函数 deinit()，因为派生类部分已被销毁
    // 正确的反初始化流程是通过 deinit_all_devices()，它被注册为 atexit 处理器
    if (is_initialized_) {
        BROOKESIA_LOGW(
            "- [%1%] Destroyed while still initialized; performing base-only cleanup "
            "(derived on_deinit was skipped to avoid pure-virtual call)",
            name_
        );
        // 执行尽力清理：移除接口注册但不调用派生类的 on_deinit()
        for (const auto &[iface_name, _] : interfaces_) {
            InterfaceRegistry::remove_plugin(iface_name);
        }
        interfaces_.clear();
        is_initialized_ = false;
    }
}

/**
 * @brief 注册预初始化回调函数
 *
 * 回调函数将在设备初始化之前执行，可用于执行前置检查或准备工作。
 *
 * @param callback 预初始化回调函数，返回 true 表示成功，false 表示失败
 * @return true 注册成功，false 回调函数为空
 */
bool Device::register_pre_init_callback(PreInitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: callback(%1%)", callback);

    BROOKESIA_CHECK_FALSE_RETURN(static_cast<bool>(callback), false, "- [%1%] Pre-init callback is empty", name_);

    if (pre_init_callback_) {
        BROOKESIA_LOGW("- [%1%] Pre-init callback already registered, overwriting", name_);
    }
    pre_init_callback_ = std::move(callback);

    BROOKESIA_LOGD("- [%1%] Registered pre-init callback", name_);

    return true;
}

/**
 * @brief 注册后反初始化回调函数
 *
 * 回调函数将在设备反初始化之后执行，可用于执行清理工作或状态通知。
 *
 * @param callback 后反初始化回调函数，返回 true 表示成功，false 表示失败
 * @return true 注册成功，false 回调函数为空
 */
bool Device::register_post_deinit_callback(PostDeinitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: callback(%1%)", callback);

    BROOKESIA_CHECK_FALSE_RETURN(static_cast<bool>(callback), false, "- [%1%] Post-deinit callback is empty", name_);

    if (post_deinit_callback_) {
        BROOKESIA_LOGW("- [%1%] Post-deinit callback already registered, overwriting", name_);
    }
    post_deinit_callback_ = std::move(callback);

    BROOKESIA_LOGD("- [%1%] Registered post-deinit callback", name_);

    return true;
}

/**
 * @brief 初始化设备
 *
 * 执行设备初始化流程：
 * 1. 检查是否已初始化（避免重复初始化）
 * 2. 执行预初始化回调（如果已注册）
 * 3. 调用派生类的 on_init() 执行实际初始化
 * 4. 将所有接口注册到全局接口注册表
 * 5. 标记为已初始化状态
 *
 * @return true 初始化成功，false 初始化失败
 */
bool Device::init()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (is_initialized()) {
        BROOKESIA_LOGD("Already initialized");
        return true;
    }

    BROOKESIA_LOGD("- [%1%] Initializing...", name_);

    if (pre_init_callback_) {
        BROOKESIA_LOGD("- [%1%] Invoking pre-init callback", name_);
        BROOKESIA_CHECK_FALSE_RETURN(pre_init_callback_(), false,
                                     "- [%1%] Pre-init callback failed", name_);
    }

    // 调用派生类的实际初始化逻辑
    BROOKESIA_CHECK_FALSE_RETURN(on_init(), false, "[%1%] Initialization failed", name_);

    // 将所有接口注册到全局接口注册表
    for (const auto &[name, interface] : interfaces_) {
        if (InterfaceRegistry::has_plugin(name)) {
            BROOKESIA_LOGW("- [%1%] Interface '%2%' already registered, skipping", name_, name);
            continue;
        }
        InterfaceRegistry::register_plugin<Interface>(name, [interface]() {
            return interface;
        });
        BROOKESIA_LOGI("- [%1%] Registered interface '%2%'", name_, name);
    }

    is_initialized_ = true;

    BROOKESIA_LOGI("- [%1%] Initialized", name_);

    return true;
}

/**
 * @brief 反初始化设备
 *
 * 执行设备反初始化流程：
 * 1. 检查是否已初始化（避免重复反初始化）
 * 2. 从全局接口注册表移除所有接口
 * 3. 调用派生类的 on_deinit() 执行实际反初始化
 * 4. 清空接口列表
 * 5. 执行后反初始化回调（如果已注册）
 */
void Device::deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_initialized()) {
        BROOKESIA_LOGD("Not initialized, skip");
        return;
    }

    BROOKESIA_LOGD("- [%1%] Deinitializing...", name_);

    // 从全局接口注册表移除所有接口
    for (const auto &[name, interface] : interfaces_) {
        BROOKESIA_LOGI("- [%1%] Unregistering interface '%2%'", name_, name);
        InterfaceRegistry::remove_plugin(name);
    }

    // 调用派生类的实际反初始化逻辑
    on_deinit();

    interfaces_.clear();
    is_initialized_ = false;

    // 执行后反初始化回调
    if (post_deinit_callback_) {
        BROOKESIA_LOGD("- [%1%] Invoking post-deinit callback", name_);
        if (!post_deinit_callback_()) {
            BROOKESIA_LOGW("- [%1%] Post-deinit callback reported failure", name_);
        }
    }

    BROOKESIA_LOGI("- [%1%] Deinitialized", name_);
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// 全局设备管理函数 ///////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * @brief 初始化所有设备
 *
 * 执行全局设备初始化流程：
 * 1. 执行全局预初始化回调
 * 2. 遍历并初始化所有已注册的设备
 * 3. 清理未匹配设备的待处理回调
 * 4. 注册 atexit 处理器（非 ESP 平台）
 *
 * 在非 ESP 平台（如模拟器），注册 deinit_all_devices() 为 atexit 处理器，
 * 确保进程通过 exit() 退出时设备能正确反初始化，避免纯虚函数调用导致的 abort。
 */
void init_all_devices()
{
    BROOKESIA_LOG_TRACE_GUARD();

    // 执行全局预初始化回调
    if (g_pre_init_callback) {
        BROOKESIA_LOGD("Invoking global pre-init callback");
        BROOKESIA_CHECK_FALSE_EXIT(g_pre_init_callback(), "Global pre-init callback failed");
    }

    BROOKESIA_LOGI("Found %1% devices", DeviceRegistry::get_plugin_count());
    size_t count = 0;
    // 遍历并初始化所有已注册的设备
    for (const auto &[name, _] : DeviceRegistry::get_all_instances()) {
        if (init_device(name)) {
            count++;
        }
    }
    BROOKESIA_LOGI("Initialized %1%/%2% devices", count, DeviceRegistry::get_plugin_count());

    // 清理未匹配设备的待处理回调
    for (const auto &[name, _] : get_pending_pre_init_callbacks()) {
        BROOKESIA_LOGW("- [%1%] Pending pre-init callback has no matching device, dropped", name);
    }
    get_pending_pre_init_callbacks().clear();
    for (const auto &[name, _] : get_pending_post_deinit_callbacks()) {
        BROOKESIA_LOGW("- [%1%] Pending post-deinit callback has no matching device, dropped", name);
    }
    get_pending_post_deinit_callbacks().clear();

#if !defined(ESP_PLATFORM)
    // 非 ESP 平台（如模拟器）：注册 atexit 处理器
    // 确保进程通过 exit() 退出时设备能正确反初始化
    // 例如 LVGL 的 SDL 后端在窗口关闭时调用 exit()，绕过 RAII 保护
    // deinit_all_devices() 是幂等的，因为每个设备的 deinit() 会检查 is_initialized_
    static bool atexit_registered = false;
    if (!atexit_registered) {
        if (std::atexit(&deinit_all_devices) == 0) {
            atexit_registered = true;
            BROOKESIA_LOGD("Registered deinit_all_devices() as atexit handler");
        } else {
            BROOKESIA_LOGW("Failed to register deinit_all_devices() as atexit handler");
        }
    }
#endif
}

/**
 * @brief 初始化指定设备
 *
 * 执行单个设备的初始化流程：
 * 1. 获取设备实例
 * 2. 应用待处理的回调函数
 * 3. 执行设备探测（probe）
 * 4. 执行设备初始化
 *
 * @param name 设备名称
 * @return true 初始化成功，false 初始化失败
 */
bool init_device(const std::string &name)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: name(%1%)", name);

    auto device = DeviceRegistry::get_instance(name);
    BROOKESIA_CHECK_NULL_RETURN(device, false, "- [%1%] Device not found", name);

    // 应用待处理的回调函数
    apply_pending_callbacks_for(name, *device);

    // 执行设备探测（检查硬件是否存在）
    BROOKESIA_LOGD("- [%1%] Probing...", name);
    BROOKESIA_CHECK_FALSE_RETURN(device->probe(), false, "- [%1%] Probe failed, skipped", name);
    BROOKESIA_LOGD("- [%1%] Probed", name);

    // 执行设备初始化
    BROOKESIA_CHECK_FALSE_RETURN(device->init(), false, "- [%1%] Initialization failed, skipped", name);

    return true;
}

/**
 * @brief 反初始化所有设备
 *
 * 执行全局设备反初始化流程：
 * 1. 遍历并反初始化所有已注册的设备
 * 2. 执行全局后反初始化回调
 */
void deinit_all_devices()
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Found %1% devices", DeviceRegistry::get_plugin_count());
    // 遍历并反初始化所有设备
    for (const auto &[name, _] : DeviceRegistry::get_all_instances()) {
        deinit_device(name);
    }

    // 执行全局后反初始化回调
    if (g_post_deinit_callback) {
        BROOKESIA_LOGD("Invoking global post-deinit callback");
        if (!g_post_deinit_callback()) {
            BROOKESIA_LOGW("Global post-deinit callback reported failure");
        }
    }
}

/**
 * @brief 反初始化指定设备
 *
 * @param name 设备名称
 */
void deinit_device(const std::string &name)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: name(%1%)", name);

    auto device = DeviceRegistry::get_instance(name);
    BROOKESIA_CHECK_NULL_EXIT(device, "- [%1%] Device not found", name);

    device->deinit();
}

/**
 * @brief 注册全局预初始化回调
 *
 * 回调将在所有设备初始化之前执行。
 *
 * @param callback 预初始化回调函数
 */
void register_pre_init_callback(Device::PreInitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: callback(%1%)", callback);

    if (g_pre_init_callback) {
        BROOKESIA_LOGW("Global pre-init callback already registered, overwriting");
    }
    g_pre_init_callback = std::move(callback);

    BROOKESIA_LOGD("Registered global pre-init callback");
}

/**
 * @brief 注册全局后反初始化回调
 *
 * 回调将在所有设备反初始化之后执行。
 *
 * @param callback 后反初始化回调函数
 */
void register_post_deinit_callback(Device::PostDeinitCallback callback)
{
    BROOKESIA_LOG_TRACE_GUARD();

    BROOKESIA_LOGD("Params: callback(%1%)", callback);

    if (g_post_deinit_callback) {
        BROOKESIA_LOGW("Global post-deinit callback already registered, overwriting");
    }
    g_post_deinit_callback = std::move(callback);

    BROOKESIA_LOGD("Registered global post-deinit callback");
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////// 设备能力查询函数 ///////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * @brief 获取所有设备能力
 *
 * 遍历全局接口注册表，收集所有已注册接口的能力信息。
 * 返回的 Capabilities 是一个映射表，键是接口类型名称，值是该类型的所有实例名称列表。
 *
 * @return 设备能力映射表
 */
Capabilities get_capabilities()
{
    BROOKESIA_LOG_TRACE_GUARD();

    Capabilities capabilities;
    // 遍历所有已注册的接口，构建能力映射表
    for (const auto &[instance_name, iface] : InterfaceRegistry::get_all_instances()) {
        if (!iface) {
            BROOKESIA_LOGW("Null interface registered: %1%", instance_name);
            continue;
        }
        // 将接口按类型分组：键是接口类型名称（如 AudioCodecPlayerIface），值是实例名称列表
        capabilities[std::string(iface->get_name())].push_back(instance_name);
    }

    return capabilities;
}

/**
 * @brief 检查是否存在指定类型的接口
 *
 * @param name 接口类型名称（如 AudioCodecPlayerIface）
 * @return true 存在该类型的接口，false 不存在
 */
bool has_interface(std::string_view name)
{
    BROOKESIA_LOG_TRACE_GUARD();

    // 遍历所有接口，查找匹配的类型名称
    for (const auto &[instance_name, iface] : InterfaceRegistry::get_all_instances()) {
        if (!iface) {
            BROOKESIA_LOGW("Null interface registered: %1%", instance_name);
            continue;
        }
        if (iface->get_name() == name) {
            return true;  // 找到匹配的接口类型
        }
    }

    return false;  // 未找到匹配的接口类型
}

} // namespace esp_brookesia::hal
