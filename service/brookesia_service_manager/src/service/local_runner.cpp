/**
 * @file local_runner.cpp
 * @brief LocalTestRunner 本地测试运行器实现
 * 
 * LocalTestRunner 用于在本地环境中运行服务测试序列：
 * - 绑定目标服务
 * - 按时间顺序调度测试任务
 * - 执行服务函数调用
 * - 验证结果并记录测试状态
 */

/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// 引入工具库
#include "brookesia/lib_utils.hpp"
// 引入服务管理器
#include "brookesia/service_manager/service/manager.hpp"
// 引入本地运行器头文件
#include "brookesia/service_manager/service/local_runner.hpp"

using namespace esp_brookesia::lib_utils;
using namespace esp_brookesia::service;

/**
 * @brief 运行测试序列
 * 
 * 执行完整的测试流程：
 * 1. 绑定目标服务
 * 2. 创建并启动任务调度器
 * 3. 按时间顺序调度所有测试任务
 * 4. 等待所有测试完成
 * 5. 统计并返回测试结果
 * 
 * @param config 测试运行配置（服务名称、调度器配置、超时时间等）
 * @param test_items 测试项列表（包含方法名、参数、验证器等）
 * @return true 所有测试通过，false 有测试失败或未完成
 */
bool LocalTestRunner::run_tests(const RunTestsConfig &config, const std::vector<LocalTestItem> &test_items)
{
    BROOKESIA_LOGI(
        "Starting test sequence with config: %1%",
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(config, DESCRIBE_FORMAT_VERBOSE)
    );

    // 获取服务管理器实例
    auto &service_manager = ServiceManager::get_instance();

    // 检查服务管理器是否已初始化
    BROOKESIA_CHECK_FALSE_RETURN(service_manager.is_initialized(), false, "Service manager not initialized");

    // 绑定目标服务（通过 ServiceBinding 自动管理服务生命周期）
    auto service_binding = service_manager.bind(config.service_name);
    BROOKESIA_CHECK_FALSE_RETURN(service_binding.is_valid(), false, "Failed to bind service");

    // 获取服务实例
    auto service = service_binding.get_service();
    BROOKESIA_CHECK_NULL_RETURN(service, false, "Failed to get service");

    // 创建并启动任务调度器
    std::shared_ptr<TaskScheduler> scheduler;
    BROOKESIA_CHECK_EXCEPTION_RETURN(
        scheduler = std::make_shared<TaskScheduler>(), false, "Failed to create scheduler"
    );
    BROOKESIA_CHECK_FALSE_RETURN(scheduler->start(config.scheduler_config), false, "Failed to start scheduler");

    // 重置测试状态
    test_results_.clear();
    test_results_.resize(test_items.size(), false);  // 初始化所有测试结果为 false
    completed_count_ = 0;  // 已完成测试计数
    failed_count_ = 0;     // 失败测试计数

    // 按顺序提交测试任务
    for (size_t i = 0; i < test_items.size(); i++) {
        const auto &item = test_items[i];

        // 计算累积延迟时间（前面所有测试的延迟 + 当前测试的启动延迟）
        uint32_t accumulated_delay = 0;
        for (size_t j = 0; j < i; j++) {
            accumulated_delay += test_items[j].start_delay_ms;      // 前面测试的启动延迟
            accumulated_delay += test_items[j].run_duration_ms;    // 前面测试的运行时长
        }
        accumulated_delay += item.start_delay_ms;  // 当前测试的启动延迟

        BROOKESIA_LOGI("Scheduling test[%1%] at %2%ms", i, accumulated_delay);

        // 提交延迟任务（在 accumulated_delay 毫秒后执行）
        scheduler->post_delayed([this, i, service, &item]() {
            execute_test(i, service, item);  // 执行单个测试
        }, static_cast<int>(accumulated_delay));
    }

    // 计算总超时时间（所有测试的总时长 + 额外超时）
    uint32_t total_timeout = 0;
    for (const auto &item : test_items) {
        total_timeout += item.start_delay_ms + item.run_duration_ms;
    }
    total_timeout += config.extra_timeout_ms;

    BROOKESIA_LOGI("Waiting for all tests to complete, timeout: %1% ms", total_timeout);

    // 等待所有测试完成（轮询方式）
    uint32_t elapsed = 0;
    const uint32_t poll_interval = 10;  // 轮询间隔 10ms
    while (completed_count_ < test_items.size() || elapsed < total_timeout) {
        boost::this_thread::sleep_for(boost::chrono::milliseconds(poll_interval));
        elapsed += poll_interval;
    }

    // 等待调度器完成所有任务（最多等待 2000ms）
    BROOKESIA_CHECK_FALSE_RETURN(scheduler->wait_all(2000), false, "Wait for all tests to complete timeout");

    // 停止调度器
    scheduler->stop();

    // 统计测试结果
    bool all_passed = (failed_count_ == 0) && (completed_count_ == test_items.size());

    BROOKESIA_LOGI("Test sequence completed: total=%1%, completed=%2%, passed=%3%, failed=%4%",
                   test_items.size(), completed_count_.load(),
                   completed_count_.load() - failed_count_.load(), failed_count_.load());

    return all_passed;
}

/**
 * @brief 获取测试结果
 * 
 * @return const std::vector<bool>& 测试结果数组，每个元素对应一个测试项的结果
 */
const std::vector<bool> &LocalTestRunner::get_results() const
{
    return test_results_;
}

/**
 * @brief 执行单个测试
 * 
 * 执行流程：
 * 1. 调用服务函数（同步调用）
 * 2. 验证返回结果（如果有验证器）
 * 3. 记录测试结果
 * 4. 更新统计计数
 * 
 * @param index 测试索引
 * @param service 服务实例
 * @param item 测试项配置
 */
void LocalTestRunner::execute_test(
    size_t index, std::shared_ptr<ServiceBase> service, const LocalTestItem &item
)
{
    BROOKESIA_LOGI(
        "Executing test[%1%]: %2%", index,
        BROOKESIA_DESCRIBE_TO_STR_WITH_FMT(item, DESCRIBE_FORMAT_VERBOSE)
    );

    bool test_passed = false;
    std::string error_msg;

    // 执行服务函数调用
    FunctionResult result;
    {
        // 使用时间性能分析器记录函数执行时间
        BROOKESIA_TIME_PROFILER_SCOPE(item.method);
        // 同步调用服务函数，等待结果返回
        result = service->call_function_sync(item.method, item.params, item.call_timeout_ms);
    }

    // 验证结果
    if (result.success) {
        // 如果函数调用成功，且有返回数据和验证器
        if (result.has_data() && item.validator) {
            // 使用验证器验证返回数据
            test_passed = item.validator(result.data.value());
            if (!test_passed) {
                error_msg = "Validation failed";  // 验证失败
            }
        } else {
            // 没有验证器或无返回数据，直接认为测试通过
            test_passed = true;
        }
    } else {
        // 函数调用失败，记录错误信息
        error_msg = result.error_message;
    }

    // 记录测试结果
    test_results_[index] = test_passed;
    completed_count_++;  // 增加已完成计数

    if (!test_passed) {
        failed_count_++;  // 增加失败计数
        BROOKESIA_LOGE("Test[%1%] FAILED: %2% - %3%", index, item.name, error_msg);
    } else {
        BROOKESIA_LOGI("Test[%1%] PASSED: %2%", index, item.name);
    }
}
