/**
 * @file manager.cpp
 * @brief ServiceManager 服务管理器实现
 * 
 * ServiceManager 是整个服务框架的核心组件，负责：
 * - 服务的注册、初始化、启动和停止
 * - 服务间依赖关系管理（拓扑排序）
 * - 服务绑定/解绑定（引用计数管理）
 * - RPC 服务器和客户端管理
 * - 任务调度器管理
 */

/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// 标准库头文件
#include <chrono>      // 时间相关功能
#include <exception>   // 异常处理

// ESP-IDF 平台特定头文件
#if defined(ESP_PLATFORM)
#   include "esp_err.h"     // ESP 错误码定义
#   include "esp_netif.h"   // ESP-NETIF 网络接口
#endif

// 服务管理器内部头文件
#include "brookesia/service_manager/macro_configs.h"

// 如果禁用了调试日志，则定义此宏来禁用跟踪日志
#if !BROOKESIA_SERVICE_MANAGER_SERVICE_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif

#include "private/utils.hpp"
#include "brookesia/service_manager/service/manager.hpp"

namespace esp_brookesia::service {

namespace {

/**
 * @brief 确保网络协议栈已初始化
 * 
 * 在 ESP 平台上初始化 ESP-NETIF，如果已经初始化过则返回成功
 * 在其他平台上直接返回成功
 * 
 * @return true 网络栈已就绪或初始化成功，false 初始化失败
 */
bool ensure_network_stack_ready()
{
#if defined(ESP_PLATFORM)
    const esp_err_t err = esp_netif_init();
    // ESP_OK 表示初始化成功，ESP_ERR_INVALID_STATE 表示已经初始化过
    if ((err == ESP_OK) || (err == ESP_ERR_INVALID_STATE)) {
        return true;
    }
    BROOKESIA_LOGE("Failed to initialize ESP-NETIF: %1%", static_cast<int>(err));
    return false;
#else
    return true;
#endif
}

} // namespace

/**
 * @brief ServiceBinding 移动构造函数
 * 
 * 将另一个 ServiceBinding 的所有权转移过来
 */
ServiceBinding::ServiceBinding(ServiceBinding &&other) noexcept
    : unbind_callback_(std::move(other.unbind_callback_))
    , service_(std::move(other.service_))
    , dependencies_(std::move(other.dependencies_))
{
    BROOKESIA_LOGD("Moving binding: %1%", service_ ? service_->get_attributes().name : "null");
    // 将源对象置空，避免重复释放
    other.unbind_callback_ = nullptr;
    other.service_ = nullptr;
}

/**
 * @brief ServiceBinding 移动赋值运算符
 * 
 * 先释放当前绑定，再获取新绑定
 */
ServiceBinding &ServiceBinding::operator=(ServiceBinding &&other) noexcept
{
    if (this != &other) {
        BROOKESIA_LOGD("Move assignment: %1%", other.service_ ? other.service_->get_attributes().name : "null");
        // 在移动新绑定之前释放当前绑定，避免资源泄漏
        release();
        unbind_callback_ = std::move(other.unbind_callback_);
        service_ = other.service_;
        dependencies_ = std::move(other.dependencies_);
        // 将源对象置空
        other.unbind_callback_ = nullptr;
        other.service_ = nullptr;
    }
    return *this;
}

/**
 * @brief 释放服务绑定
 * 
 * 执行解绑定操作：
 * 1. 调用解绑定回调
 * 2. 清理依赖绑定
 */
void ServiceBinding::release()
{
    if (unbind_callback_ && service_) {
        BROOKESIA_LOGD("Releasing binding: %1%", service_->get_attributes().name);
        // 首先释放自身
        unbind_callback_(service_->get_attributes().name);
        unbind_callback_ = nullptr;
        service_ = nullptr;
        // 然后按逆序释放依赖绑定
        dependencies_.clear();
    }
}

/**
 * @brief ServiceManager 析构函数
 * 
 * 确保在销毁前正确反初始化所有资源
 */
ServiceManager::~ServiceManager()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    try {
        if (is_initialized()) {
            deinit();
        }
    } catch (const std::exception &e) {
        BROOKESIA_LOGE("Detected exception while destroying service manager: %1%", e.what());
    } catch (...) {
        BROOKESIA_LOGE("Detected unknown exception while destroying service manager");
    }
}

/**
 * @brief 初始化服务管理器
 * 
 * 获取状态锁，然后调用内部初始化函数
 * 
 * @return true 初始化成功，false 初始化失败
 */
bool ServiceManager::init()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 锁定状态，防止并发初始化
    boost::lock_guard lock(state_mutex_);
    return init_internal();
}

/**
 * @brief 内部初始化实现
 * 
 * 初始化流程：
 * 1. 打印版本信息
 * 2. 创建任务调度器
 * 3. 添加所有已注册的服务
 * 4. 标记为已初始化
 * 
 * @return true 初始化成功，false 初始化失败
 */
bool ServiceManager::init_internal()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 如果已初始化，直接返回成功
    if (is_initialized()) {
        BROOKESIA_LOGD("Already initialized");
        return true;
    }

    // 打印版本信息
    BROOKESIA_LOGI(
        "Version: %1%.%2%.%3%",
        BROOKESIA_SERVICE_MANAGER_VER_MAJOR, BROOKESIA_SERVICE_MANAGER_VER_MINOR, BROOKESIA_SERVICE_MANAGER_VER_PATCH
    );

    // 创建任务调度器
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        task_scheduler_ = std::make_shared<lib_utils::TaskScheduler>(), false, "Failed to create task scheduler"
    );

    // 初始化所有已注册的服务
    add_all_registered_services();

    // 标记为已初始化
    is_initialized_.store(true);

    return true;
}

/**
 * @brief 反初始化服务管理器
 * 
 * 获取状态锁，然后调用内部反初始化函数
 */
void ServiceManager::deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard lock(state_mutex_);

    if (!is_initialized()) {
        BROOKESIA_LOGD("Already deinitialized");
        return;
    }

    // 如果正在运行，先停止
    if (is_running()) {
        stop_internal();  // 调用内部版本以避免死锁
    }

    // 反初始化所有已注册的服务
    remove_all_registered_services();

    // 重置任务调度器
    task_scheduler_.reset();

    // 标记为未初始化
    is_initialized_.store(false);
}

/**
 * @brief 启动服务管理器
 * 
 * 启动流程：
 * 1. 如果未初始化，先初始化
 * 2. 启动任务调度器
 * 3. 标记为运行中
 * 
 * @param config 任务调度器启动配置
 * @return true 启动成功，false 启动失败
 */
bool ServiceManager::start(const lib_utils::TaskScheduler::StartConfig &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard lock(state_mutex_);

    // 如果已运行，直接返回成功
    if (is_running()) {
        BROOKESIA_LOGD("Already running");
        return true;
    }

    BROOKESIA_LOGD("Params: config(%1%)", BROOKESIA_DESCRIBE_TO_STR(config));

    // 如果未初始化，先初始化
    if (!is_initialized()) {
        BROOKESIA_LOGI("Not initialized, initializing...");
        BROOKESIA_CHECK_FALSE_RETURN(init_internal(), false, "Failed to initialize");
    }

    // 使用 FunctionGuard 确保启动失败时正确停止
    lib_utils::FunctionGuard stop_guard([this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        stop_internal();
    });

    // 启动任务调度器
    BROOKESIA_CHECK_FALSE_RETURN(task_scheduler_->start(config), false, "Failed to start task scheduler");

    // 标记为运行中
    is_running_.store(true);

    // 启动成功，释放清理保护
    stop_guard.release();

    BROOKESIA_LOGI("Service manager started");

    return true;
}

/**
 * @brief 停止服务管理器
 * 
 * 获取状态锁，然后调用内部停止函数
 */
void ServiceManager::stop()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    boost::lock_guard lock(state_mutex_);
    stop_internal();
}

/**
 * @brief 内部停止实现
 * 
 * 停止流程：
 * 1. 先停止 RPC 服务器
 * 2. 停止任务调度器
 * 3. 标记为未运行
 */
void ServiceManager::stop_internal()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_running()) {
        BROOKESIA_LOGD("Already stopped");
        return;
    }

    // 首先停止 RPC 服务器
    if (is_rpc_server_running()) {
        stop_rpc_server();
    }

    // 停止任务调度器
    task_scheduler_->stop();

    // 标记为未运行
    is_running_.store(false);

    BROOKESIA_LOGI("Service manager stopped");
}

/**
 * @brief 添加服务到管理器
 * 
 * 添加流程：
 * 1. 检查服务是否已存在
 * 2. 如果服务未初始化，则初始化
 * 3. 将服务添加到服务映射表中
 * 
 * @param service 要添加的服务实例
 * @return true 添加成功，false 添加失败
 */
bool ServiceManager::add_service(std::shared_ptr<ServiceBase> service)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: service(%1%)", BROOKESIA_DESCRIBE_TO_STR(service));

    BROOKESIA_CHECK_NULL_RETURN(service, false, "Invalid service");

    auto name = service->get_attributes().name;
    {
        // 检查服务是否已存在
        boost::lock_guard lock(service_mutex_);
        if (services_.find(name) != services_.end()) {
            BROOKESIA_LOGD("Service already exists: %1%", name);
            return true;
        }
    }

    // 如果服务未初始化，则初始化
    if (!service->is_initialized()) {
        BROOKESIA_LOGI("Initializing service: %1%", name);
        BROOKESIA_CHECK_FALSE_RETURN(service->init(task_scheduler_), false, "Failed to initialize service");
    }

    {
        boost::lock_guard lock(service_mutex_);
        // 使用 emplace 避免复制/移动 condition_variable_any
        auto result = services_.emplace(std::piecewise_construct, std::forward_as_tuple(name), std::forward_as_tuple());
        if (result.second) {
            auto &info = result.first->second;
            info.ref_count = 0;  // 初始引用计数为 0
            info.service = service;
            info.state = ServiceState::Idle;  // 初始状态为空闲
            service_init_order_.push_back(name);  // 记录初始化顺序
        }
    }

    BROOKESIA_LOGI("Service added: %1%", name);

    return true;
}

/**
 * @brief 从管理器移除服务
 * 
 * 移除流程：
 * 1. 查找服务
 * 2. 如果服务已初始化，则反初始化
 * 3. 从服务映射表中删除
 * 
 * @param name 服务名称
 * @return true 移除成功，false 移除失败
 */
bool ServiceManager::remove_service(const std::string &name)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%)", name);

    BROOKESIA_CHECK_FALSE_RETURN(!name.empty(), false, "Invalid service name");

    std::shared_ptr<ServiceBase> service;
    {
        boost::lock_guard lock(service_mutex_);
        auto service_it = services_.find(name);
        if (service_it == services_.end()) {
            BROOKESIA_LOGD("Service not found: %1%", name);
            return true;
        }
        service = service_it->second.service;
    }
    BROOKESIA_CHECK_NULL_RETURN(service, false, "Service instance is null: %1%", name);

    // 如果服务已初始化，则反初始化
    if (service->is_initialized()) {
        BROOKESIA_LOGI("Deinitializing service: %1%", name);
        service->deinit();
    }

    {
        boost::lock_guard lock(service_mutex_);
        services_.erase(name);  // 从映射表中删除
        service_init_order_.remove(name);  // 从初始化顺序列表中删除
    }

    BROOKESIA_LOGI("Service removed: %1%", name);

    return true;
}

/**
 * @brief 绑定服务
 * 
 * 绑定是使用服务的入口点，它实现了引用计数机制：
 * - 首次绑定时启动服务
 * - 每次绑定递增引用计数
 * - 解绑定时递减引用计数，归零时停止服务
 * 
 * 绑定流程：
 * 1. 递归绑定所有依赖服务
 * 2. 获取独占锁
 * 3. 如果服务空闲，则启动服务
 * 4. 增加引用计数
 * 5. 返回 ServiceBinding 对象
 * 
 * @param name 服务名称
 * @return ServiceBinding 绑定对象，失败时返回无效绑定
 */
ServiceBinding ServiceManager::bind(const std::string &name)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%)", name);

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), ServiceBinding(), "Not initialized");

    // 首先在不持有锁的情况下收集依赖信息
    std::vector<std::string> dependencies;
    {
        boost::shared_lock lock(service_mutex_);
        auto service_it = services_.find(name);
        if (service_it == services_.end()) {
            BROOKESIA_LOGW("Service not found: %1%", name);
            return ServiceBinding();
        }
        auto &service_info = service_it->second;
        BROOKESIA_CHECK_NULL_RETURN(service_info.service, ServiceBinding(), "Service instance is null: %1%", name);
        // 检查服务是否可绑定
        BROOKESIA_CHECK_FALSE_RETURN(
            service_info.service->get_attributes().bindable, ServiceBinding(), "Service is not bindable: %1%", name
        );
        dependencies = service_info.service->get_attributes().dependencies;
    }

    // 在不持有锁的情况下绑定所有依赖，避免死锁
    std::vector<ServiceBinding> dependency_bindings;
    for (const auto &dep_name : dependencies) {
        BROOKESIA_LOGD("ServiceBinding dependency: %1% for service: %2%", dep_name, name);
        auto dep_binding = bind(dep_name);
        BROOKESIA_CHECK_FALSE_RETURN(
            dep_binding.is_valid(), ServiceBinding(), "Failed to bind dependency: %1% for service: %2%",
            dep_name, name
        );
        dependency_bindings.push_back(std::move(dep_binding));
    }

    // 现在获取独占锁用于启动服务
    boost::unique_lock lock(service_mutex_);

    // 重新检查服务是否仍然存在
    auto service_it = services_.find(name);
    if (service_it == services_.end()) {
        BROOKESIA_LOGW("Service not found after binding dependencies: %1%", name);
        return ServiceBinding();
    }

    auto &service_info = service_it->second;
    BROOKESIA_CHECK_NULL_RETURN(service_info.service, ServiceBinding(), "Service instance is null: %1%", name);

    // 如果另一个线程正在启动服务，则等待
    while (service_info.state == ServiceState::Starting) {
        BROOKESIA_LOGD("Service %1% is being started by another thread, waiting...", name);
        service_info.start_cv.wait(lock);
    }

    // 检查是否需要启动服务
    bool need_start = (service_info.state == ServiceState::Idle);

    if (need_start) {
        // 标记服务正在启动并增加引用计数
        service_info.state = ServiceState::Starting;
        service_info.ref_count++;
        std::shared_ptr<ServiceBase> service_to_start = service_info.service;

        // 在调用 start() 前释放锁，避免阻塞其他操作
        lock.unlock();

        // 启动服务
        bool start_success = service_to_start->start();

        // 重新获取锁以更新状态
        lock.lock();

        // 重新查找服务，以防在解锁期间映射表被修改
        service_it = services_.find(name);
        if (service_it == services_.end()) {
            BROOKESIA_LOGE("Service removed while starting: %1%", name);
            // 服务被移除了，如果已启动则需要停止它
            if (start_success) {
                lock.unlock();
                service_to_start->stop();
                lock.lock();
            }
            return ServiceBinding();
        }

        // 重新获取服务信息引用
        auto &service_info_after = service_it->second;

        if (!start_success) {
            // 启动失败，减少引用计数并重置状态
            service_info_after.ref_count--;
            service_info_after.state = ServiceState::Idle;
            // 通知所有等待的线程启动失败
            service_info_after.start_cv.notify_all();
            BROOKESIA_LOGE("Failed to start service: %1%", name);
            return ServiceBinding();
        }

        // 启动成功，标记为运行中
        service_info_after.state = ServiceState::Running;
        // 通知所有等待的线程启动完成
        service_info_after.start_cv.notify_all();

        if (service_info_after.ref_count == 1) {
            BROOKESIA_LOGI("Service started: %1%", name);
        } else {
            // 在我们启动期间，其他线程也进行了绑定
            BROOKESIA_LOGD("Service started and bound by multiple threads: %1% (ref_count: %2%)",
                           name, service_info_after.ref_count);
        }

        BROOKESIA_LOGD("Service bound: %1% (ref_count: %2%)", name, service_info_after.ref_count);
    } else {
        // 服务已在运行，只需增加引用计数
        service_info.ref_count++;
        BROOKESIA_LOGD("Service bound: %1% (ref_count: %2%)", name, service_info.ref_count);
    }

    // 创建解绑定回调函数
    auto unbind_callback = [this](const std::string & service_name) {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        BROOKESIA_LOGD("Params: service_name(%1%)", service_name);
        if (is_initialized()) {
            this->unbind(service_name);
        }
    };

    // 返回有效的绑定对象（包括依赖绑定）
    return ServiceBinding(unbind_callback, service_info.service, std::move(dependency_bindings));
}

bool ServiceManager::start_rpc_server(const rpc::Server::Config &config, uint32_t timeout_ms)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: config(%1%), timeout_ms(%2%)", BROOKESIA_DESCRIBE_TO_STR(config), timeout_ms);

    // Use write lock to protect RPC server operations
    boost::unique_lock lock(rpc_mutex_);

    if (rpc_server_ && rpc_server_->is_running()) {
        BROOKESIA_LOGD("RPC server already started");
        return true;
    }

    BROOKESIA_CHECK_FALSE_RETURN(is_running(), false, "Not running");

    lib_utils::FunctionGuard stop_guard([this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        // Directly operate in the guard, no need to acquire the lock again (already held externally)
        if (rpc_server_ && rpc_server_->is_running()) {
            rpc_server_->stop();
        }
        rpc_server_.reset();
    });

    BROOKESIA_CHECK_FALSE_RETURN(ensure_network_stack_ready(), false, "Failed to initialize network stack");

    BROOKESIA_CHECK_EXCEPTION_RETURN(
        rpc_server_ = std::make_unique<rpc::Server>(*task_scheduler_->get_executor(), config), false,
        "Failed to create RPC server"
    );
    BROOKESIA_CHECK_FALSE_RETURN(rpc_server_->start(timeout_ms), false, "Failed to start RPC server");

    stop_guard.release();

    BROOKESIA_LOGI("RPC server started with config: %1%", BROOKESIA_DESCRIBE_TO_STR(config));

    return true;
}

void ServiceManager::stop_rpc_server()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // Use write lock to protect RPC server operations
    boost::unique_lock lock(rpc_mutex_);

    if (rpc_server_ && rpc_server_->is_running()) {
        rpc_server_->stop();
    }
    rpc_server_.reset();

    BROOKESIA_LOGI("RPC server stopped");
}

bool ServiceManager::connect_rpc_server_to_services(std::vector<std::string> names)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // Use read lock to check the RPC server status
    {
        boost::shared_lock lock(rpc_mutex_);
        BROOKESIA_CHECK_FALSE_RETURN(rpc_server_ && rpc_server_->is_running(), false, "RPC server is not running");
    }

    if (names.empty()) {
        boost::lock_guard lock(service_mutex_);
        names = std::vector<std::string>(service_init_order_.begin(), service_init_order_.end());
    }

    for (const auto &name : names) {
        boost::lock_guard lock(service_mutex_);
        auto service_it = services_.find(name);
        BROOKESIA_CHECK_FALSE_RETURN(
            service_it != services_.end(), false, "Service not found: %1%", name
        );

        auto &service_info = service_it->second;
        if (!service_info.service) {
            BROOKESIA_LOGW("Service instance is null: %1%", name);
            continue;
        }

        auto connection = service_info.service->connect_to_server();
        if (!connection) {
            BROOKESIA_LOGW("Failed to connect to server: %1%", name);
            continue;
        }

        auto service_ptr = service_info.service;
        lib_utils::FunctionGuard disconnect_guard([this, service_ptr]() {
            BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
            service_ptr->disconnect_from_server();
        });

        // Again acquire the read lock to access rpc_server_
        {
            boost::shared_lock rpc_lock(rpc_mutex_);
            if (!rpc_server_) {
                BROOKESIA_LOGE("RPC server was stopped");
                return false;
            }
            BROOKESIA_CHECK_FALSE_RETURN(
                rpc_server_->add_connection(connection), false, "Failed to add RPC server connection to server"
            );
        }

        disconnect_guard.release();

        BROOKESIA_LOGI("Connected RPC server to service: %1%", name);
    }

    return true;
}

bool ServiceManager::disconnect_rpc_server_from_services(std::vector<std::string> names)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // Use read lock to check the RPC server status
    {
        boost::shared_lock lock(rpc_mutex_);
        if (!rpc_server_ || !rpc_server_->is_running()) {
            BROOKESIA_LOGE("RPC server not started");
            return false;
        }
    }

    if (names.empty()) {
        boost::lock_guard lock(service_mutex_);
        names = std::vector<std::string>(service_init_order_.begin(), service_init_order_.end());
    }

    for (const auto &name : names) {
        boost::lock_guard lock(service_mutex_);
        auto service_it = services_.find(name);
        BROOKESIA_CHECK_FALSE_RETURN(
            service_it != services_.end(), false, "Service not found: %1%", name
        );

        auto &service_info = service_it->second;
        if (!service_info.service) {
            BROOKESIA_LOGW("Service instance is null: %1%", name);
            continue;
        }

        // Again acquire the read lock to access rpc_server_
        {
            boost::shared_lock rpc_lock(rpc_mutex_);
            if (!rpc_server_) {
                BROOKESIA_LOGE("RPC server was stopped");
                return false;
            }
            rpc_server_->remove_connection(name);
        }
        service_info.service->disconnect_from_server();

        BROOKESIA_LOGI("Disconnected RPC server from service: %1%", name);
    }

    return true;
}

std::shared_ptr<rpc::Client> ServiceManager::new_rpc_client(const RPC_ClientConfig &config)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_CHECK_FALSE_RETURN(is_running(), nullptr, "Not running");

    std::shared_ptr<rpc::Client> client;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        client = std::make_shared<rpc::Client>(config.on_deinit_callback), nullptr,
        "Failed to create RPC client"
    );

    BROOKESIA_CHECK_FALSE_RETURN(
        client->init(*task_scheduler_->get_executor(), config.on_disconnect_callback), nullptr,
        "Failed to initialize RPC client"
    );

    // Use write lock to add the client to the list (for tracking)
    {
        boost::unique_lock lock(rpc_mutex_);
        rpc_clients_.push_back(client);
    }

    return client;
}

FunctionResult ServiceManager::call_rpc_function_sync(
    std::string host, const std::string &service_name, const std::string &function_name,
    boost::json::object params, uint32_t timeout_ms, uint16_t port
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    FunctionResult result{
        .success = false,
    };
    auto &error_message = result.error_message;

    BROOKESIA_LOGD(
        "Params: host(%1%), service_name(%2%), function_name(%3%), params(%4%), timeout_ms(%5%), port(%6%)",
        host, service_name, function_name, boost::json::serialize(params), timeout_ms, port
    );

    auto start_time = std::chrono::steady_clock::now();

    std::shared_ptr<rpc::Client> client = new_rpc_client();
    if (!client) {
        error_message = "Failed to create RPC client";
        BROOKESIA_LOGE("%1%", error_message);
        return result;
    }

    if (!client->connect(host, port, timeout_ms)) {
        error_message = (boost::format("Failed to connect to RPC server: %1%:%2%") % host % port).str();
        BROOKESIA_LOGE("%1%", error_message);
        return result;
    }

    // Calculate the remaining timeout after connection
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time);
    auto remaining_ms = (elapsed < std::chrono::milliseconds(timeout_ms))
                        ? (std::chrono::milliseconds(timeout_ms) - elapsed).count()
                        : 0;

    if (remaining_ms <= 0) {
        error_message = (boost::format("Timeout after connection, elapsed: %1%ms") % elapsed.count()).str();
        BROOKESIA_LOGE("%1%", error_message);
        return result;
    }

    BROOKESIA_LOGD("Calling RPC function with remaining timeout: %1%ms", remaining_ms);

    result = client->call_function_sync(service_name, function_name, std::move(params), remaining_ms);
    if (!result.success) {
        BROOKESIA_LOGE("Failed to call RPC function: %1%", result.error_message);
        return result;
    }

    return result;
}

/**
 * @brief 解绑定服务
 * 
 * 解绑定是使用完服务后的清理操作，实现引用计数递减：
 * - 递减引用计数
 * - 当引用计数归零时，停止服务
 * 
 * 解绑定流程：
 * 1. 获取独占锁
 * 2. 递减引用计数
 * 3. 如果引用计数归零，停止服务
 * 4. 释放锁
 * 5. 执行服务停止操作
 * 
 * @param name 服务名称
 */
void ServiceManager::unbind(const std::string &name)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%)", name);

    BROOKESIA_CHECK_FALSE_EXIT(is_initialized(), "Not initialized");

    std::shared_ptr<ServiceBase> service_to_stop;
    bool should_stop = false;
    {
        boost::unique_lock lock(service_mutex_);

        // 检查服务是否存在
        auto service_it = services_.find(name);
        if (service_it == services_.end()) {
            BROOKESIA_LOGW("Service not found: %1%", name);
            return;
        }

        auto &service_info = service_it->second;
        if (service_info.ref_count <= 0) {
            BROOKESIA_LOGW("Service ref_count is not greater than 0: %1%", name);
            return;
        }

        // 在减少引用计数之前检查是否需要停止服务
        // 这可以防止竞态条件：bind() 看到 ref_count == 0 并启动服务，
        // 而我们正在尝试停止它
        if ((service_info.ref_count == 1) && service_info.service && service_info.service->is_running()) {
            service_to_stop = service_info.service;
            should_stop = true;
        }

        // 在确定是否需要停止之后，减少引用计数
        service_info.ref_count--;
        BROOKESIA_LOGD("Service unbound: %1% (ref_count: %2%)", name, service_info.ref_count);

        // 如果引用计数归零，更新状态为空闲
        if (service_info.ref_count == 0) {
            service_info.state = ServiceState::Idle;
        }
    }

    // 释放锁后停止服务，避免死锁
    // 但我们已经在递减之前检查了 ref_count == 1，所以 bind() 不会干扰
    if (should_stop && service_to_stop) {
        service_to_stop->stop();
        // 必要时移除 RPC 连接（不持有 service_mutex_）
        {
            boost::shared_lock rpc_lock(rpc_mutex_);
            if (rpc_server_ && rpc_server_->is_running()) {
                rpc_server_->remove_connection(name);
            }
        }

        BROOKESIA_LOGI("Service stopped: %1%", name);
    }
}

/**
 * @brief 拓扑排序服务依赖关系
 * 
 * 使用 Kahn 算法对服务进行拓扑排序，确保依赖服务在依赖它的服务之前初始化
 * 
 * 算法流程：
 * 1. 构建有向图和入度表
 * 2. 将入度为 0 的节点加入队列（无依赖的服务）
 * 3. 依次取出队列中的服务，将其加入结果
 * 4. 更新相邻服务的入度
 * 5. 重复步骤 2-4 直到队列为空
 * 
 * @param all_services 所有服务的映射表
 * @return std::vector<std::string> 排序后的服务名称列表，循环依赖时返回空向量
 */
std::vector<std::string> ServiceManager::topological_sort(
    const std::map<std::string, std::shared_ptr<ServiceBase>> &all_services
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    std::vector<std::string> result;
    std::map<std::string, int> in_degree;  // 入度表：记录每个服务被多少服务依赖
    std::map<std::string, std::vector<std::string>> adj_list;  // 邻接表：记录每个服务被哪些服务依赖

    // 构建图和入度表
    for (const auto &[name, service] : all_services) {
        in_degree[name] = 0;
        adj_list[name] = {};
    }

    // 填充依赖关系
    for (const auto &[name, service] : all_services) {
        for (const auto &dep : service->get_attributes().dependencies) {
            if (all_services.find(dep) != all_services.end()) {
                // 服务 'name' 依赖于 'dep'
                // 所以 'dep' 的入度加 1
                adj_list[dep].push_back(name);
                in_degree[name]++;
            } else {
                // 依赖的服务未注册
                BROOKESIA_LOGW("Service %1% depends on %2%, but %3% is not registered", name, dep, dep);
            }
        }
    }

    // 使用 Kahn 算法进行拓扑排序
    std::vector<std::string> queue;
    // 首先将入度为 0 的服务加入队列（无依赖的服务）
    for (const auto &[name, degree] : in_degree) {
        if (degree == 0) {
            queue.push_back(name);
        }
    }

    // 处理队列中的服务
    while (!queue.empty()) {
        // 取出队列中的服务
        std::string current = queue.back();
        queue.pop_back();
        result.push_back(current);

        // 更新被该服务依赖的服务的入度
        for (const auto &neighbor : adj_list[current]) {
            in_degree[neighbor]--;
            if (in_degree[neighbor] == 0) {
                // 入度变为 0，加入队列
                queue.push_back(neighbor);
            }
        }
    }

    // 检查是否存在循环依赖
    if (result.size() != all_services.size()) {
        BROOKESIA_LOGE("Circular dependency detected in services");
        // 找出参与循环依赖的服务
        for (const auto &[name, degree] : in_degree) {
            if (degree > 0) {
                BROOKESIA_LOGE("Service %1% is part of circular dependency (in_degree: %2%)", name, degree);
            }
        }
        return {};
    }

    // 打印服务初始化顺序
    BROOKESIA_LOGI("Service initialization order: ");
    for (size_t i = 0; i < result.size(); i++) {
        BROOKESIA_LOGI("  %1%. %2%", i + 1, result[i]);
    }

    return result;
}

void ServiceManager::add_all_registered_services()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 从服务注册表获取所有已注册的服务
    auto service_instances = ServiceRegistry::get_all_instances();
    if (service_instances.empty()) {
        BROOKESIA_LOGD("No services registered");
        return;
    }

    // 使用拓扑排序计算初始化顺序
    auto sorted_order = topological_sort(service_instances);
    if (sorted_order.empty() && !service_instances.empty()) {
        BROOKESIA_LOGE("Failed to determine service initialization order");
        return;
    }

    // 按拓扑排序的顺序使用 add_service 添加服务
    for (const auto &name : sorted_order) {
        auto service = service_instances[name];
        if (!add_service(service)) {
            BROOKESIA_LOGE("Failed to add service: %1%", name);
        }
    }

    BROOKESIA_LOGI("All services added");
}

/**
 * @brief 移除所有已注册的服务
 * 
 * 按初始化顺序的逆序移除所有服务
 * 确保依赖服务在依赖它的服务之后移除
 */
void ServiceManager::remove_all_registered_services()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 按初始化顺序的逆序移除服务
    // 从后往前处理，因为 remove_service 会修改 service_init_order_
    while (true) {
        std::shared_ptr<ServiceBase> service_to_stop;
        std::string name;

        // 在锁保护下安全地获取最后一个服务名称
        {
            boost::lock_guard lock(service_mutex_);
            if (service_init_order_.empty()) {
                break;
            }
            name = service_init_order_.back();

            // 如果服务仍在运行，停止它
            auto service_it = services_.find(name);
            if (service_it != services_.end()) {
                auto &service_info = service_it->second;
                if (service_info.service && service_info.service->is_running()) {
                    service_to_stop = service_info.service;
                }
            }
        }
        // 在锁外停止服务
        if (service_to_stop) {
            service_to_stop->stop();
        }

        // 使用 remove_service 移除服务（有自己的锁）
        if (!remove_service(name)) {
            BROOKESIA_LOGW("Failed to remove service: %1%", name);
            // 如果 remove_service 失败，手动从列表中移除以避免无限循环
            boost::lock_guard lock(service_mutex_);
            service_init_order_.remove(name);
        }
    }

    BROOKESIA_LOGI("All services removed");
}

} // namespace esp_brookesia::service
