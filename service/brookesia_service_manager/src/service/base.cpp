/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "brookesia/service_manager/macro_configs.h"
#if !BROOKESIA_SERVICE_MANAGER_SERVICE_ENABLE_DEBUG_LOG
#   define BROOKESIA_LOG_DISABLE_DEBUG_TRACE 1
#endif
#include <exception>
#include <memory>
#include "private/utils.hpp"
#include "brookesia/service_manager/service/base.hpp"
#include "brookesia/service_manager/service/manager.hpp"

namespace esp_brookesia::service {

namespace {

/**
 * @brief 创建函数调用结果对象
 * 
 * @param name 函数名
 * @param result 函数执行结果
 * @return FunctionCallResult 封装后的函数调用结果
 */
FunctionCallResult make_call_result(const std::string &name, FunctionResult &&result)
{
    return {
        .name = name,
        .success = result.success,
        .error_message = std::move(result.error_message),
        .data = std::move(result.data),
    };
}

} // namespace

/**
 * @brief ServiceBase 析构函数
 * 
 * 销毁服务对象，确保在服务已初始化的情况下先反初始化
 * 捕获并记录可能的异常，防止异常传播导致程序崩溃
 */
ServiceBase::~ServiceBase()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    try {
        // 如果服务已初始化，先执行反初始化
        if (is_initialized()) {
            deinit();
        }
    } catch (const std::exception &e) {
        BROOKESIA_LOGE("Detected exception while destroying service '%1%': %2%", attributes_.name, e.what());
    } catch (...) {
        BROOKESIA_LOGE("Detected unknown exception while destroying service '%1%'", attributes_.name);
    }
}

/**
 * @brief 异步调用服务函数（参数为 map 形式）
 * 
 * @param name 函数名
 * @param parameters_map 函数参数 map
 * @param handler 结果处理回调函数
 * @return true 调用请求成功提交，false 调用失败
 */
bool ServiceBase::call_function_async(
    const std::string &name, FunctionParameterMap parameters_map, FunctionResultHandler handler
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_map(%2%), handler(%3%)", name, parameters_map, handler);

    // 构建错误信息前缀，便于追踪日志来源
    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // 检查服务是否已初始化
    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "%1%: service not initialized", error_prefix);

    // 线程安全地获取资源副本
    std::shared_ptr<FunctionRegistry> registry;
    std::shared_ptr<lib_utils::TaskScheduler> scheduler;
    bool require_scheduler = false;
    {
        // 使用读锁访问共享资源
        boost::shared_lock lock(resources_mutex_);

        // 检查函数注册表和任务调度器是否可用
        BROOKESIA_CHECK_NULL_RETURN(
            function_registry_ && task_scheduler_, false,
            "%1%: function registry or task scheduler is not available", error_prefix
        );

        // 获取资源副本
        registry = function_registry_;
        scheduler = task_scheduler_;

        // 获取函数 schema，检查函数是否存在
        auto *func_schema = registry->get_schema(name);
        BROOKESIA_CHECK_NULL_RETURN(func_schema, false, "%1%: not found", error_prefix);
        require_scheduler = func_schema->require_scheduler;
    }

    // 创建函数调用任务
    auto call_function_task =
    [this, error_prefix, registry, require_scheduler, name, parameters_map = std::move(parameters_map), handler]() mutable {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        // 锁定状态，防止服务状态变化
        boost::shared_lock lock(state_mutex_);

        FunctionResult result;
        // 如果服务正在运行，或者函数不需要调度器，则执行函数
        if (is_running() || !require_scheduler)
        {
            // 执行函数调用，捕获异常
            BROOKESIA_CHECK_EXCEPTION_EXECUTE(result = registry->call(name, std::move(parameters_map)), {
                result.success = false;
                result.error_message =
                (boost::format("%1%: detected exception: %2%") % error_prefix % e.what()).str();
            }, {});
        } else
        {
            // 服务未运行，返回错误
            result.success = false;
            result.error_message = (boost::format("%1%: service is not running") % error_prefix).str();
        }

        // 如果提供了回调函数，则调用它
        if (handler)
        {
            BROOKESIA_LOGD("Has handler, calling it");
            BROOKESIA_CHECK_EXCEPTION_EXECUTE(handler(std::move(result)), {
                BROOKESIA_LOGE("%1%: detected exception when calling handler: %2%", error_prefix, e.what());
            }, {});
        }

        BROOKESIA_LOGD("%1%: call completed, result: %2%", error_prefix, result);
    };

    // 如果函数不需要调度器，直接调用任务
    if (!require_scheduler) {
        BROOKESIA_LOGD("Not require scheduler, invoke the task directly");
        call_function_task();
        return true;
    }

    // 检查服务是否正在运行，否则调度器无法提交任务
    BROOKESIA_CHECK_FALSE_RETURN(is_running(), false, "%1%: service is not running", error_prefix);

    // 将函数调用任务提交到任务调度器
    auto post_result = scheduler->post(std::move(call_function_task), nullptr, get_call_task_group());
    BROOKESIA_CHECK_FALSE_RETURN(post_result, false, "%1%: failed to post task", error_prefix);

    return true;
}

/**
 * @brief 异步调用服务函数（参数为 vector 形式）
 * 
 * 将参数向量转换为参数 map，然后调用 map 形式的 call_function_async
 * 
 * @param name 函数名
 * @param parameters_values 函数参数向量（按函数定义顺序）
 * @param handler 结果处理回调函数
 * @return true 调用请求成功提交，false 调用失败
 */
bool ServiceBase::call_function_async(
    const std::string &name, std::vector<FunctionValue> parameters_values, FunctionResultHandler handler
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_values(%2%), handler(%3%)", name, parameters_values, handler);

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // 线程安全地将参数 vector 转换为 map
    FunctionParameterMap parameters_map;
    {
        boost::shared_lock lock(resources_mutex_);

        BROOKESIA_CHECK_NULL_RETURN(
            function_registry_, false, "%1%: function registry is not available", error_prefix
        );

        // 获取函数 schema
        auto *function_schema = function_registry_->get_schema(name);
        BROOKESIA_CHECK_NULL_RETURN(function_schema, false, "%1%: not found", error_prefix);

        // 根据函数定义的参数顺序，将 vector 转换为 map
        auto parameters_size = std::min(parameters_values.size(), function_schema->parameters.size());
        for (size_t i = 0; i < parameters_size; i++) {
            parameters_map[function_schema->parameters[i].name] = std::move(parameters_values[i]);
        }
    }

    // 调用 map 形式的异步函数调用
    return call_function_async(name, std::move(parameters_map), std::move(handler));
}

/**
 * @brief 异步调用服务函数（参数为 JSON 格式）
 * 
 * 将 JSON 参数转换为参数 map，然后调用 map 形式的 call_function_async
 * 
 * @param name 函数名
 * @param parameters_json 函数参数的 JSON 对象
 * @param handler 结果处理回调函数
 * @return true 调用请求成功提交，false 调用失败
 */
bool ServiceBase::call_function_async(
    const std::string &name, const boost::json::object &parameters_json, FunctionResultHandler handler
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_json(%2%), handler(%3%)", name, parameters_json, handler);

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // 将 JSON 转换为参数 map
    FunctionParameterMap parameters_map;
    auto result = BROOKESIA_DESCRIBE_FROM_JSON(parameters_json, parameters_map);
    BROOKESIA_CHECK_FALSE_RETURN(result, false, "%1%: failed to parse parameters", error_prefix);

    // 调用 map 形式的异步函数调用
    return call_function_async(name, std::move(parameters_map), std::move(handler));
}

/**
 * @brief 批量异步调用服务函数
 * 
 * 按顺序调用多个函数，任意一个函数失败都会中断后续调用
 * 
 * @param calls 函数调用列表
 * @param handler 批量结果处理回调函数
 * @return true 调用请求成功提交，false 调用失败
 */
bool ServiceBase::call_functions_async(std::vector<FunctionCall> calls, FunctionBatchResultHandler handler)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: calls(%1%), handler(%2%)", calls, handler);

    const std::string error_prefix = (boost::format("[%1%:batch] ") % attributes_.name).str();

    // 检查服务是否已初始化
    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "%1%: service not initialized", error_prefix);

    // 线程安全地获取资源和检查函数
    std::shared_ptr<FunctionRegistry> registry;
    std::shared_ptr<lib_utils::TaskScheduler> scheduler;
    bool require_scheduler = false;
    {
        boost::shared_lock lock(resources_mutex_);

        BROOKESIA_CHECK_NULL_RETURN(
            function_registry_ && task_scheduler_, false,
            "%1%: function registry or task scheduler is not available", error_prefix
        );

        registry = function_registry_;
        scheduler = task_scheduler_;

        // 检查所有函数是否存在，并确定是否需要调度器
        for (const auto &call : calls) {
            auto *func_schema = registry->get_schema(call.name);
            BROOKESIA_CHECK_NULL_RETURN(
                func_schema, false, "%1%: function '%2%' not found", error_prefix, call.name
            );
            require_scheduler = require_scheduler || func_schema->require_scheduler;
        }
    }

    // 创建批量函数调用任务
    auto call_functions_task =
    [this, error_prefix, registry, require_scheduler, calls = std::move(calls), handler]() mutable {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        // 锁定状态，防止服务状态变化
        boost::shared_lock lock(state_mutex_);

        FunctionBatchResult batch_result;
        batch_result.success = true;

        // 如果服务未运行且需要调度器，返回错误
        if (!is_running() && require_scheduler)
        {
            batch_result.success = false;
            batch_result.results.push_back({
                .name = "",
                .success = false,
                .error_message = (boost::format("%1%: service is not running") % error_prefix).str(),
            });
        } else
        {
            // 按顺序执行函数调用
            for (auto &call : calls) {
                FunctionResult result;
                // 执行单个函数调用，捕获异常
                BROOKESIA_CHECK_EXCEPTION_EXECUTE(result = registry->call(call.name, std::move(call.parameters)), {
                    result.success = false;
                    result.error_message =
                    (boost::format("%1%: function '%2%' detected exception: %3%") %
                     error_prefix % call.name % e.what()).str();
                }, {});

                const bool success = result.success;
                batch_result.results.push_back(make_call_result(call.name, std::move(result)));
                // 如果当前函数失败，中断后续调用
                if (!success) {
                    batch_result.success = false;
                    break;
                }
            }
        }

        // 如果提供了回调函数，则调用它
        if (handler)
        {
            BROOKESIA_LOGD("Has handler, calling it");
            BROOKESIA_CHECK_EXCEPTION_EXECUTE(handler(std::move(batch_result)), {
                BROOKESIA_LOGE("%1%: detected exception when calling batch handler: %2%", error_prefix, e.what());
            }, {});
        }
    };

    // 如果不需要调度器，直接调用任务
    if (!require_scheduler) {
        BROOKESIA_LOGD("No function requires scheduler, invoke the batch directly");
        call_functions_task();
        return true;
    }

    // 检查服务是否正在运行
    BROOKESIA_CHECK_FALSE_RETURN(is_running(), false, "%1%: service is not running", error_prefix);

    // 将批量调用任务提交到任务调度器
    auto post_result = scheduler->post(std::move(call_functions_task), nullptr, get_call_task_group());
    BROOKESIA_CHECK_FALSE_RETURN(post_result, false, "%1%: failed to post batch task", error_prefix);

    return true;
}

/**
 * @brief 同步调用服务函数（参数为 map 形式）
 * 
 * 通过异步调用 + future/promise 机制实现同步等待
 * 
 * @param name 函数名
 * @param parameters_map 函数参数 map
 * @param timeout_ms 等待超时时间（毫秒）
 * @return FunctionResult 函数执行结果
 */
FunctionResult ServiceBase::call_function_sync(
    const std::string &name, FunctionParameterMap parameters_map, uint32_t timeout_ms
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_map(%2%), timeout_ms(%3%)", name, parameters_map, timeout_ms);

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // 线程安全地获取资源副本
    std::shared_ptr<FunctionRegistry> registry;
    bool require_scheduler = false;
    {
        boost::shared_lock lock(resources_mutex_);

        // 检查函数注册表是否可用
        BROOKESIA_CHECK_NULL_RETURN(function_registry_, (FunctionResult{
            .success = false,
            .error_message = "%1%: function registry is not available",
        }), "%1%: function registry is not available", error_prefix);

        registry = function_registry_;

        // 获取函数 schema，检查函数是否存在
        auto *func_schema = registry->get_schema(name);
        BROOKESIA_CHECK_NULL_RETURN(func_schema, (FunctionResult{
            .success = false,
            .error_message = "Function not found",
        }), "%1%: not found", error_prefix);
        require_scheduler = func_schema->require_scheduler;
    }

    // 创建 promise/future 用于同步等待结果
    using ResultPromise = boost::promise<FunctionResult>;
    std::shared_ptr<ResultPromise> result_promise;
    BROOKESIA_CHECK_EXCEPTION_RETURN(result_promise = std::make_shared<ResultPromise>(), (FunctionResult{
        .success = false,
        .error_message = "No memory",
    }), "%1%: no memory", error_prefix);

    // 获取 future 对象
    auto result_future = result_promise->get_future();
    // 创建回调函数，用于将异步结果传递给 promise
    auto result_handler = [this, result_promise](FunctionResult && result) {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        result_promise->set_value(std::move(result));
    };

    // 调用异步函数，传入回调处理程序
    auto async_result = call_function_async(name, std::move(parameters_map), result_handler);
    BROOKESIA_CHECK_FALSE_RETURN(async_result, (FunctionResult{
        .success = false,
        .error_message = "Failed to call function asynchronously",
    }), "%1%: failed to call function asynchronously", error_prefix);

    // 如果需要调度器，则等待结果返回
    if (require_scheduler) {
        BROOKESIA_LOGD("Require scheduler, wait for the result");
        auto wait_result = result_future.wait_for(boost::chrono::milliseconds(timeout_ms));
        BROOKESIA_CHECK_FALSE_RETURN(wait_result == boost::future_status::ready, (FunctionResult{
            .success = false,
            .error_message = "Wait timeout after " + std::to_string(timeout_ms) + " ms",
        }), "%1%: wait timeout", error_prefix);
    }

    // 获取并返回结果
    return result_future.get();
}

FunctionResult ServiceBase::call_function_sync(
    const std::string &name, std::vector<FunctionValue> parameters_values, uint32_t timeout_ms
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_values(%2%), timeout_ms(%3%)", name, parameters_values, timeout_ms);

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // Thread-safe generate the parameters map
    FunctionParameterMap parameters_map;
    {
        boost::shared_lock lock(resources_mutex_);

        BROOKESIA_CHECK_NULL_RETURN(
        function_registry_, (FunctionResult{
            .success = false,
            .error_message = "%1%: function registry is not available",
        }), "%1%: function registry is not available", error_prefix
        );

        // Get the function schema
        auto *function_schema = function_registry_->get_schema(name);
        BROOKESIA_CHECK_NULL_RETURN(function_schema, (FunctionResult{
            .success = false,
            .error_message = "Function not found",
        }), "%1%: not found", error_prefix);

        // Convert the vector to map according to the function definition parameter order
        auto parameters_size = std::min(parameters_values.size(), function_schema->parameters.size());
        for (size_t i = 0; i < parameters_size; i++) {
            parameters_map[function_schema->parameters[i].name] = std::move(parameters_values[i]);
        }
    }

    return call_function_sync(name, std::move(parameters_map), timeout_ms);
}

FunctionResult ServiceBase::call_function_sync(
    const std::string &name, const boost::json::object &parameters_json, uint32_t timeout_ms
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: name(%1%), parameters_json(%2%), timeout_ms(%3%)", name, parameters_json, timeout_ms);

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % name).str();

    // Convert the JSON to map
    FunctionParameterMap parameters_map;
    auto result = BROOKESIA_DESCRIBE_FROM_JSON(parameters_json, parameters_map);
    BROOKESIA_CHECK_FALSE_RETURN(result, (FunctionResult{
        .success = false,
        .error_message = "%1%: failed to parse parameters",
    }), "%1%: failed to parse parameters", error_prefix);

    return call_function_sync(name, std::move(parameters_map), timeout_ms);
}

FunctionBatchResult ServiceBase::call_functions_sync(std::vector<FunctionCall> calls, uint32_t timeout_ms)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: calls(%1%), timeout_ms(%2%)", calls, timeout_ms);

    const std::string error_prefix = (boost::format("[%1%:batch] ") % attributes_.name).str();

    using ResultPromise = boost::promise<FunctionBatchResult>;
    std::shared_ptr<ResultPromise> result_promise;
    BROOKESIA_CHECK_EXCEPTION_RETURN(result_promise = std::make_shared<ResultPromise>(), (FunctionBatchResult{
        .success = false,
        .results = {{
                .name = "",
                .success = false,
                .error_message = "No memory",
            }
        },
    }), "%1%: no memory", error_prefix);

    auto result_future = result_promise->get_future();
    auto result_handler = [this, result_promise](FunctionBatchResult && result) {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        result_promise->set_value(std::move(result));
    };

    auto async_result = call_functions_async(std::move(calls), result_handler);
    BROOKESIA_CHECK_FALSE_RETURN(async_result, (FunctionBatchResult{
        .success = false,
        .results = {{
                .name = "",
                .success = false,
                .error_message = "Failed to call functions asynchronously",
            }
        },
    }), "%1%: failed to call functions asynchronously", error_prefix);

    auto wait_result = result_future.wait_for(boost::chrono::milliseconds(timeout_ms));
    BROOKESIA_CHECK_FALSE_RETURN(wait_result == boost::future_status::ready, (FunctionBatchResult{
        .success = false,
        .results = {{
                .name = "",
                .success = false,
                .error_message = "Wait timeout after " + std::to_string(timeout_ms) + " ms",
            }
        },
    }), "%1%: wait timeout", error_prefix);

    return result_future.get();
}

EventRegistry::SignalConnection ServiceBase::subscribe_event(
    const std::string &event_name, const EventRegistry::SignalSlot &slot
)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: event_name(%1%), slot(%2%)", event_name, BROOKESIA_DESCRIBE_TO_STR(slot));

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), EventRegistry::SignalConnection(), "Not initialized");

    std::string error_prefix = (boost::format("[%1%:%2%] ") % attributes_.name % event_name).str();

    // Thread-safe get the copy of event_registry
    std::shared_ptr<EventRegistry> registry;
    {
        boost::shared_lock lock(resources_mutex_);
        registry = event_registry_;
    }
    if (!registry) {
        BROOKESIA_LOGE("%1%: invalid state", error_prefix);
        return EventRegistry::SignalConnection();
    }

    auto signal = registry->get_signal(event_name);
    BROOKESIA_CHECK_NULL_RETURN(
        signal, EventRegistry::SignalConnection(), "%1%: event signal not found", error_prefix
    );

    return signal->connect(slot);
}

bool ServiceBase::register_functions(std::vector<FunctionSchema> schemas, FunctionHandlerMap handlers)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD(
        "Params: schemas(%1%), handlers(%2%)", BROOKESIA_DESCRIBE_TO_STR(schemas),
        BROOKESIA_DESCRIBE_TO_STR(handlers)
    );

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "Not initialized");

    // Use write lock to protect the registry modifications
    boost::lock_guard lock(resources_mutex_);

    size_t registered_count = 0;
    const size_t total_count = schemas.size();
    // Avoid compiler warning about unused variable
    (void)total_count;

    for (auto &&schema : schemas) {
        // Save name before moving (to avoid use-after-move in error logs)
        const std::string func_name = schema.name;
        BROOKESIA_LOGD("Registering function: %1%", func_name);

        auto it = handlers.find(func_name);
        if (it == handlers.end()) {
            BROOKESIA_LOGE("Handler not found for function: %1%", func_name);
            continue;
        }

        if (!function_registry_->add(std::move(schema), std::move(it->second))) {
            BROOKESIA_LOGE("Failed to register function: %1%", func_name);
            continue;
        }

        registered_count++;
    }

    BROOKESIA_LOGI("[%1%] Registered %2%/%3% functions", attributes_.name, registered_count, total_count);

    return true;
}

bool ServiceBase::unregister_functions(const std::vector<std::string> &names)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: names(%1%)", BROOKESIA_DESCRIBE_TO_STR(names));

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "Not initialized");

    // Use write lock to protect the registry modifications
    boost::lock_guard lock(resources_mutex_);
    for (const auto &name : names) {
        function_registry_->remove(name);
    }

    BROOKESIA_LOGI("[%1%] Unregistered %2% functions", attributes_.name, names.size());

    return true;
}

bool ServiceBase::register_events(std::vector<EventSchema> schemas)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: schemas(%1%)", BROOKESIA_DESCRIBE_TO_STR(schemas));

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "Not initialized");

    // Use write lock to protect the registry modifications
    boost::lock_guard lock(resources_mutex_);

    size_t registered_count = 0;
    const size_t total_count = schemas.size();
    // Avoid compiler warning about unused variable
    (void)total_count;

    for (auto &schema : schemas) {
        // Save name before moving (to avoid use-after-move in error logs)
        const std::string event_name = schema.name;
        BROOKESIA_LOGD("Registering event: %1%", event_name);

        if (!event_registry_->add(std::move(schema))) {
            BROOKESIA_LOGE("Failed to register event: %1%", event_name);
            continue;
        }

        registered_count++;
    }

    BROOKESIA_LOGI("[%1%] Registered %2%/%3% events", attributes_.name, registered_count, total_count);

    return true;
}

bool ServiceBase::unregister_events(const std::vector<std::string> &names)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD("Params: names(%1%)", BROOKESIA_DESCRIBE_TO_STR(names));

    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "Not initialized");

    // Use write lock to protect the registry modifications
    boost::lock_guard lock(resources_mutex_);
    for (const auto &name : names) {
        event_registry_->remove(name);
    }

    BROOKESIA_LOGI("[%1%] Unregistered %2% events", attributes_.name, names.size());

    return true;
}

bool ServiceBase::publish_event(const std::string &event_name, EventItemMap event_items, bool use_dispatch)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD(
        "Params: event_name(%1%), event_items(%2%), use_dispatch(%3%)", event_name,
        BROOKESIA_DESCRIBE_TO_STR(event_items), BROOKESIA_DESCRIBE_TO_STR(use_dispatch)
    );

    // Thread-safe get the copies of event_registry and task_scheduler
    std::shared_ptr<EventRegistry> registry;
    std::shared_ptr<lib_utils::TaskScheduler> scheduler;
    bool require_scheduler = false;
    {
        boost::shared_lock lock(resources_mutex_);

        BROOKESIA_CHECK_NULL_RETURN(
            event_registry_ && task_scheduler_, false,
            "Event '%1%': event registry or task scheduler is not available", event_name
        );

        auto signal = event_registry_->get_signal(event_name);
        BROOKESIA_CHECK_NULL_RETURN(signal, false, "Event '%1%': signal not found", event_name);
        if (signal->num_slots() == 0) {
            BROOKESIA_LOGD("Event '%1%': has no subscribers, skip publish", event_name);
            return true;
        }

        registry = event_registry_;
        scheduler = task_scheduler_;

        auto *event_schema = registry->get_schema(event_name);
        BROOKESIA_CHECK_NULL_RETURN(event_schema, false, "Event '%1%': schema not found", event_name);
        require_scheduler = event_schema->require_scheduler;
    }

    // Validate the event data
    BROOKESIA_CHECK_FALSE_RETURN(
        registry->validate_items(event_name, event_items), false, "Event '%1%': failed to validate data", event_name
    );

    // If connected to the server, publish to the server
    // Should be before the task posted to avoid event_items being moved
    if (is_server_connected()) {
        BROOKESIA_LOGD("Connected to server, publishing event to it");
        BROOKESIA_CHECK_FALSE_EXECUTE(server_connection_->publish_event(event_name, event_items), {}, {
            BROOKESIA_LOGE("Event '%1%': failed to publish to server", event_name);
        });
    }

    auto emit_signal_task = [this, registry, require_scheduler, event_name, event_items = std::move(event_items)]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        boost::shared_lock lock(state_mutex_);

        if (is_running() || !require_scheduler) {
            auto signal = registry->get_signal(event_name);
            if (signal) {
                BROOKESIA_CHECK_EXCEPTION_EXECUTE((*signal)(event_name, event_items), {}, {
                    BROOKESIA_LOGE("Event '%1%': failed to emit signal", event_name);
                });
            } else {
                BROOKESIA_LOGW("Event '%1%': signal not found", event_name);
            }
        } else {
            BROOKESIA_LOGW("Event '%1%': service is not running, skip emit signal", event_name);
        }
    };

    // If the event does not require scheduler, invoke the task directly
    if (!require_scheduler) {
        BROOKESIA_LOGD("Not require scheduler, invoke the task directly");
        emit_signal_task();
        return true;
    }

    // Check if the service is running, otherwise the scheduler will not be able to post the task
    BROOKESIA_CHECK_FALSE_RETURN(is_running(), false, "Event '%1%': service is not running", event_name);

    // Post the emit signal task to the task scheduler
    if (use_dispatch) {
        BROOKESIA_CHECK_FALSE_RETURN(
            scheduler->dispatch(emit_signal_task, nullptr, get_event_task_group()), false,
            "Event '%1%': failed to dispatch emit signal task", event_name
        );
    } else {
        BROOKESIA_CHECK_FALSE_RETURN(
            scheduler->post(emit_signal_task, nullptr, get_event_task_group()), false,
            "Event '%1%': failed to post emit signal task", event_name
        );
    }

    return true;
}

bool ServiceBase::publish_event(const std::string &event_name, std::vector<EventItem> data_values, bool use_dispatch)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD(
        "Params: event_name(%1%), data_values(%2%), use_dispatch(%3%)", event_name,
        BROOKESIA_DESCRIBE_TO_STR(data_values), BROOKESIA_DESCRIBE_TO_STR(use_dispatch)
    );

    // Thread-safe generate the event items map
    EventItemMap event_items;
    {
        boost::shared_lock lock(resources_mutex_);

        BROOKESIA_CHECK_NULL_RETURN(
            event_registry_, false, "Event '%1%': event registry is not available", event_name
        );

        auto *event_schema = event_registry_->get_schema(event_name);
        BROOKESIA_CHECK_NULL_RETURN(event_schema, false, "Event '%1%': schema not found", event_name);

        // Check if the value count matches
        BROOKESIA_CHECK_FALSE_RETURN(
            data_values.size() == event_schema->items.size(), false,
            "Event '%1%': value count mismatch: expected %2%, got %3%", event_name, event_schema->items.size(),
            data_values.size()
        );

        // Convert the vector to map according to the event schema data order
        for (size_t i = 0; i < event_schema->items.size(); i++) {
            event_items[event_schema->items[i].name] = std::move(data_values[i]);
        }
    }

    return publish_event(event_name, std::move(event_items), use_dispatch);
}

bool ServiceBase::publish_event(const std::string &event_name, boost::json::object data_json, bool use_dispatch)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_LOGD(
        "Params: event_name(%1%), data_json(%2%), use_dispatch(%3%)", event_name,
        BROOKESIA_DESCRIBE_TO_STR(data_json), BROOKESIA_DESCRIBE_TO_STR(use_dispatch)
    );

    EventItemMap event_items;
    BROOKESIA_CHECK_FALSE_RETURN(
        BROOKESIA_DESCRIBE_FROM_JSON(data_json, event_items), false, "Event '%1%': failed to parse data", event_name
    );

    return publish_event(event_name, std::move(event_items), use_dispatch);
}

bool ServiceBase::set_task_scheduler(std::shared_ptr<lib_utils::TaskScheduler> task_scheduler)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    BROOKESIA_CHECK_FALSE_RETURN(!is_running(), false, "Should not be called when service is running");

    boost::lock_guard lock(resources_mutex_);
    task_scheduler_ = task_scheduler;

    return true;
}

/**
 * @brief 初始化服务
 * 
 * 获取状态锁，然后调用内部初始化函数
 * 
 * @param task_scheduler 任务调度器
 * @return true 初始化成功，false 初始化失败
 */
bool ServiceBase::init(std::shared_ptr<lib_utils::TaskScheduler> task_scheduler)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 锁定状态，防止并发初始化
    boost::lock_guard lock(state_mutex_);
    return init_internal(task_scheduler);
}

/**
 * @brief 内部初始化服务实现
 * 
 * 初始化流程：
 * 1. 创建/设置任务调度器
 * 2. 创建函数注册表和事件注册表
 * 3. 调用 on_init() 回调
 * 4. 自动注册函数和事件
 * 
 * @param task_scheduler 任务调度器
 * @return true 初始化成功，false 初始化失败
 */
bool ServiceBase::init_internal(std::shared_ptr<lib_utils::TaskScheduler> task_scheduler)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 如果已初始化，直接返回成功
    if (is_initialized()) {
        BROOKESIA_LOGD("Already initialized");
        return true;
    }

    // 使用 FunctionGuard 确保初始化失败时正确清理资源
    lib_utils::FunctionGuard deinit_guard([this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        deinit_internal();
    });

    // 标记服务为已初始化
    is_initialized_.store(true);

    // 设置任务调度器
    if (attributes_.task_scheduler_config.has_value()) {
        // 如果服务配置了专用调度器，创建新的
        BROOKESIA_CHECK_EXCEPTION_RETURN(
            task_scheduler_ = std::make_shared<lib_utils::TaskScheduler>(), false, "Failed to create task scheduler"
        );
    } else {
        // 否则使用提供的调度器
        BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Invalid task scheduler");
        task_scheduler_ = task_scheduler;
    }

    // 创建函数注册表
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        function_registry_ = std::make_shared<FunctionRegistry>(), false, "Failed to create function registry"
    );
    // 创建事件注册表
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        event_registry_ = std::make_shared<EventRegistry>(), false, "Failed to create event registry"
    );

    // 调用子类的初始化回调
    BROOKESIA_CHECK_FALSE_RETURN(on_init(), false, "Failed to initialize service");

    // 自动注册函数
    auto function_schemas = get_function_schemas();
    auto function_handlers = get_function_handlers();
    if (!function_schemas.empty()) {
        BROOKESIA_CHECK_FALSE_RETURN(
            register_functions(std::move(function_schemas), std::move(function_handlers)), false,
            "Failed to register functions"
        );
    }

    // 自动注册事件
    auto event_schemas = get_event_schemas();
    if (!event_schemas.empty()) {
        BROOKESIA_CHECK_FALSE_RETURN(register_events(std::move(event_schemas)), false, "Failed to register events");
    }

    // 初始化成功，释放清理保护
    deinit_guard.release();

    BROOKESIA_LOGI("Initialized service: %1%", attributes_.name);

    return true;
}

/**
 * @brief 反初始化服务
 * 
 * 获取状态锁，然后调用内部反初始化函数
 */
void ServiceBase::deinit()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 锁定状态，防止并发操作
    boost::unique_lock<boost::shared_mutex> lock(state_mutex_);
    deinit_internal_locked(&lock);
}

/**
 * @brief 内部反初始化服务（无锁版本）
 * 
 * 调用带锁版本，传入 nullptr 表示外部未持有锁
 */
void ServiceBase::deinit_internal()
{
    deinit_internal_locked(nullptr);
}

/**
 * @brief 内部反初始化服务实现（带锁版本）
 * 
 * 反初始化流程：
 * 1. 如果服务正在运行，先停止服务
 * 2. 调用 on_deinit() 回调
 * 3. 清理所有资源（服务器连接、调度器、注册表等）
 * 
 * @param state_lock 状态锁指针（可能为 nullptr），stop_internal 可能临时释放锁
 */
void ServiceBase::deinit_internal_locked(boost::unique_lock<boost::shared_mutex> *state_lock)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 如果未初始化，直接返回
    if (!is_initialized()) {
        BROOKESIA_LOGD("Already deinitialized");
        return;
    }

    // 如果服务正在运行，先停止服务
    if (is_running()) {
        // stop_internal 可能临时释放 state_lock，以便安全地排空调度器队列
        stop_internal(state_lock);
        // 如果锁被释放了，重新获取，确保后续反初始化操作的序列化
        if (state_lock != nullptr && !state_lock->owns_lock()) {
            state_lock->lock();
        }
    }

    // 调用子类的反初始化回调
    on_deinit();

    // 使用写锁保护资源重置
    {
        boost::lock_guard lock(resources_mutex_);
        // 释放所有资源
        server_connection_.reset();
        task_scheduler_.reset();
        function_registry_.reset();
        event_registry_.reset();
    }

    // 标记服务为未初始化
    is_initialized_.store(false);

    BROOKESIA_LOGI("Deinitialized service: %1%", attributes_.name);
}

/**
 * @brief 启动服务
 * 
 * 获取状态锁，然后调用内部启动函数
 * 
 * @return true 启动成功，false 启动失败
 */
bool ServiceBase::start()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 锁定状态，防止并发操作
    boost::lock_guard lock(state_mutex_);
    return start_internal();
}

/**
 * @brief 内部启动服务实现
 * 
 * 启动流程：
 * 1. 启动/配置任务调度器
 * 2. 配置任务组（调用、事件、请求）
 * 3. 调用 on_start() 回调
 * 4. 激活服务器连接（如果有）
 * 
 * @return true 启动成功，false 启动失败
 */
bool ServiceBase::start_internal()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 如果已启动，直接返回成功
    if (is_running()) {
        BROOKESIA_LOGD("Already started");
        return true;
    }

    // 检查服务是否已初始化
    BROOKESIA_CHECK_FALSE_RETURN(is_initialized(), false, "Not initialized");

    BROOKESIA_LOGD("Starting service with attributes: %1%", BROOKESIA_DESCRIBE_TO_STR(attributes_));

    // 使用 FunctionGuard 确保启动失败时正确停止服务
    lib_utils::FunctionGuard stop_guard([this]() {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();
        stop_internal();
    });

    // 标记服务为已运行
    is_running_.store(true);

    // 获取资源副本（线程安全）
    std::shared_ptr<lib_utils::TaskScheduler> task_scheduler;
    std::shared_ptr<rpc::ServerConnection> server_connection;
    {
        boost::lock_guard lock(resources_mutex_);

        // 在锁的保护下获取资源副本
        task_scheduler = task_scheduler_;
        server_connection = server_connection_;
    }

    // 启动和配置任务调度器（在锁外完成，避免长时间持有锁）
    BROOKESIA_CHECK_NULL_RETURN(task_scheduler, false, "Task scheduler is not available");
    // 如果调度器未运行，启动它
    if (!task_scheduler->is_running()) {
        BROOKESIA_CHECK_FALSE_RETURN(
            get_attributes().has_scheduler(), false,
            "Service does not have own scheduler and also no one provided"
        );
        BROOKESIA_CHECK_FALSE_RETURN(
            task_scheduler->start(get_attributes().get_scheduler_config()), false, "Failed to start task scheduler"
        );
    }
    // 配置各个任务组，启用串行执行
    BROOKESIA_CHECK_FALSE_RETURN(task_scheduler->configure_group(get_call_task_group(), {
        .enable_serial_execution = true,
    }), false, "Failed to configure call task group");
    BROOKESIA_CHECK_FALSE_RETURN(task_scheduler->configure_group(get_event_task_group(), {
        .enable_serial_execution = true,
    }), false, "Failed to configure event task group");
    BROOKESIA_CHECK_FALSE_RETURN(task_scheduler->configure_group(get_request_task_group(), {
        .enable_serial_execution = true,
    }), false, "Failed to configure request task group");

    // 调用子类的启动回调
    BROOKESIA_CHECK_FALSE_RETURN(on_start(), false, "Failed to start service");

    // 如果有服务器连接，激活它
    if (server_connection) {
        server_connection->activate(true);
        // 重新获取锁，以便 try_override_connection_request_handler 安全访问资源
        {
            boost::lock_guard lock(resources_mutex_);
            try_override_connection_request_handler();
        }
    }

    // 启动成功，释放清理保护
    stop_guard.release();

    BROOKESIA_LOGI("Started service: %1%", attributes_.name);

    return true;
}

/**
 * @brief 停止服务
 * 
 * 获取状态锁，然后调用内部停止函数
 */
void ServiceBase::stop()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 锁定状态，防止并发操作
    boost::unique_lock<boost::shared_mutex> lock(state_mutex_);
    stop_internal(&lock);
}

/**
 * @brief 内部停止服务（无锁版本）
 * 
 * 调用带锁版本，传入 nullptr 表示外部未持有锁
 */
void ServiceBase::stop_internal()
{
    stop_internal(nullptr);
}

/**
 * @brief 内部停止服务实现（带锁版本）
 * 
 * 停止流程：
 * 1. 调用 on_stop() 回调
 * 2. 标记服务为停止状态
 * 3. 释放状态锁（防止死锁）
 * 4. 停用服务器连接
 * 5. 停止调度器或取消任务组
 * 
 * 关于锁的释放：为避免死锁，在可能耗时的操作前释放锁
 * 
 * @param state_lock 状态锁指针（可能为 nullptr）
 */
void ServiceBase::stop_internal(boost::unique_lock<boost::shared_mutex> *state_lock)
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // 如果已停止，直接返回
    if (!is_running()) {
        BROOKESIA_LOGD("Already stopped");
        return;
    }

    // 调用子类的停止回调
    on_stop();

    // 获取资源副本（线程安全）
    std::shared_ptr<rpc::ServerConnection> server_connection;
    std::shared_ptr<lib_utils::TaskScheduler> task_scheduler;
    {
        boost::lock_guard lock(resources_mutex_);

        // 在锁的保护下获取资源副本
        server_connection = server_connection_;
        task_scheduler = task_scheduler_;
    }

    // 立即标记服务为停止，这样任何阻塞在获取 shared_lock(state_mutex_) 的
    // publish_event::emit_signal_task 任务，在我们释放唯一锁后，会看到
    // is_running()==false，从而跳过事件发送，避免访问已销毁的状态
    is_running_.store(false);

    // 在调用可能耗时的 task_scheduler->stop() 前，释放调用者持有的 state_mutex_ 唯一锁
    // 调度器会 join 其工作线程；如果有任何工作线程阻塞在获取 shared_lock(state_mutex_) 上
    //（例如从 on_stop() 中投递的 emit_signal_task），在这里持有唯一锁会导致 join 死锁
    if (state_lock != nullptr && state_lock->owns_lock()) {
        state_lock->unlock();
    }

    // 停用服务器连接（在锁外完成，避免长时间持有锁）
    if (server_connection) {
        server_connection->activate(false);
    }

    // 停止任务调度器（在锁外完成，避免长时间持有锁）
    if (task_scheduler) {
        if (get_attributes().has_scheduler()) {
            // 如果服务有自己的调度器，停止它
            BROOKESIA_LOGD("Has own task scheduler, stop it");
            task_scheduler->stop();
        } else {
            // 否则，取消与该服务相关的任务组
            BROOKESIA_LOGD("No own task scheduler, cancel task groups");
            task_scheduler->cancel_group(get_call_task_group());
            task_scheduler->cancel_group(get_event_task_group());
            task_scheduler->cancel_group(get_request_task_group());
        }
    }

    BROOKESIA_LOGI("Stopped service: %1%", attributes_.name);
}

std::shared_ptr<rpc::ServerConnection> ServiceBase::connect_to_server()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // Use write lock to protect the server_connection_ and registries access
    boost::lock_guard lock(resources_mutex_);

    if (is_server_connected()) {
        BROOKESIA_LOGD("Already connected to server");
        return server_connection_;
    }

    BROOKESIA_CHECK_EXCEPTION_RETURN(
        server_connection_ = std::make_shared<rpc::ServerConnection>(
                                 attributes_.name, *function_registry_, *event_registry_
                             ), nullptr, "Failed to create server connection"
    );

    if (is_running()) {
        server_connection_->activate(true);
    }

    try_override_connection_request_handler();

    return server_connection_;
}

void ServiceBase::disconnect_from_server()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    // Use write lock to protect the server_connection_ access
    boost::lock_guard lock(resources_mutex_);
    server_connection_.reset();
}

void ServiceBase::try_override_connection_request_handler()
{
    BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

    if (!is_server_connected()) {
        BROOKESIA_LOGD("Not connected to server");
        return;
    }

    if (!task_scheduler_) {
        BROOKESIA_LOGD("Task scheduler is not supported");
        return;
    }

    // Use the task_scheduler to handle the request
    auto request_handler =
        [this]( size_t connection_id, std::string request_id, std::string method,
                FunctionParameterMap parameters
    ) {
        BROOKESIA_LOG_TRACE_GUARD_WITH_THIS();

        auto task = [
                        this, connection_id, request_id = std::move(request_id), method = std::move(method),
                        parameters = std::move(parameters)
        ]() mutable {
            rpc::Response response{
                .id = std::move(request_id),
            };
            auto result = function_registry_->call(method, std::move(parameters));
            if (result.success)
            {
                // Serialize the entire FunctionResult (success / error_message / data) so the
                // RPC client can deserialize it back into FunctionResult in
                // Client::on_response(). Sending only `result.data` here used to break the
                // client-side BROOKESIA_DESCRIBE_FROM_JSON whenever the function returned a
                // non-empty payload (e.g. NVS.List), producing "Failed to parse result".
                response.result = BROOKESIA_DESCRIBE_TO_JSON(result);
            } else
            {
                response.error = rpc::ResponseError{
                    .code = -1,
                    .message = result.error_message,
                };
            }
            BROOKESIA_CHECK_FALSE_EXIT(
                server_connection_->respond_request(connection_id, std::move(response)),
                "Failed to respond to request"
            );
        };
        BROOKESIA_CHECK_FALSE_RETURN(
            task_scheduler_->post(std::move(task), nullptr, get_request_task_group()),
            false, "Failed to post request task"
        );
        return true;
    };
    server_connection_->set_request_handler(request_handler);
}

} // namespace esp_brookesia::service
