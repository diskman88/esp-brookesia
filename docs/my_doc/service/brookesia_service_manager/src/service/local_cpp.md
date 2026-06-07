# LocalTestRunner 详细解析

## 📋 文件概述

**LocalTestRunner** 是一个自动化测试框架的核心组件，用于在本地环境中运行服务测试序列。它提供了一套完整的测试流程管理机制，包括服务绑定、任务调度、结果验证和统计分析。

## 🏗️ 架构设计

```
┌─────────────────────────────────────────────────────────┐
│                  LocalTestRunner                         │
├─────────────────────────────────────────────────────────┤
│  核心组件                                                │
│  ┌──────────────────┐  ┌──────────────────┐          │
│  │  ServiceManager  │  │  TaskScheduler   │          │
│  │  (服务管理)       │  │  (任务调度)       │          │
│  └──────────────────┘  └──────────────────┘          │
├─────────────────────────────────────────────────────────┤
│  测试流程                                                │
│  ┌─────────┐  ┌─────────┐  ┌─────────┐  ┌─────────┐  │
│  │ 凑备阶段 │→ │ 调度阶段 │→ │ 执行阶段 │→ │ 统计阶段 │  │
│  └─────────┘  └─────────┘  └─────────┘  └─────────┘  │
├─────────────────────────────────────────────────────────┤
│  状态管理                                                │
│  ┌──────────────────────────────────────────────┐     │
│  │  test_results_ : std::vector<bool>            │     │
│  │  completed_count_ : std::atomic<int>          │     │
│  │  failed_count_ : std::atomic<int>             │     │
│  └──────────────────────────────────────────────┘     │
└─────────────────────────────────────────────────────────┘
```

## 🔑 关键数据结构

### 1. **RunTestsConfig - 测试运行配置**

```cpp
struct RunTestsConfig {
    std::string service_name;              // 目标服务名称
    TaskScheduler::StartConfig scheduler_config;  // 调度器配置
    uint32_t extra_timeout_ms;            // 额外超时时间
};
```

### 2. **LocalTestItem - 测试项配置**

```cpp
struct LocalTestItem {
    std::string name;                     // 测试名称
    std::string method;                   // 服务方法名
    FunctionParameterMap params;          // 方法参数
    uint32_t start_delay_ms;              // 启动延迟（毫秒）
    uint32_t run_duration_ms;             // 运行时长（毫秒）
    uint32_t call_timeout_ms;             // 调用超时（毫秒）
    std::function<bool(const FunctionValue&)> validator;  // 结果验证器
};
```

## 📊 核心流程详解

### **run_tests() - 运行测试序列**

```
┌─────────────────────────────────────────────────────────────────┐
│                        准备阶段                                   │
├─────────────────────────────────────────────────────────────────┤
│ 1. 获取 ServiceManager 实例                                      │
│    auto &service_manager = ServiceManager::get_instance();       │
│                                                                  │
│ 2. 检查服务管理器是否已初始化                                      │
│    BROOKESIA_CHECK_FALSE_RETURN(                                │
│        service_manager.is_initialized(),                        │
│        false, "Service manager not initialized"                 │
│    );                                                            │
│                                                                  │
│ 3. 绑定目标服务                                                   │
│    auto service_binding = service_manager.bind(config.service_name);│
│    ├→ 自动启动服务（首次绑定）                                     │
│    ├→ 自动管理服务生命周期                                         │
│    └→ 返回 ServiceBinding 对象                                   │
│                                                                  │
│ 4. 获取服务实例                                                   │
│    auto service = service_binding.get_service();                 │
│                                                                  │
│ 5. 创建并启动任务调度器                                            │
│    scheduler = std::make_shared<TaskScheduler>();                │
│    scheduler->start(config.scheduler_config);                    │
│                                                                  │
│ 6. 重置测试状态                                                   │
│    test_results_.resize(test_items.size(), false);               │
│    completed_count_ = 0;                                         │
│    failed_count_ = 0;                                            │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│                        调度阶段                                   │
├─────────────────────────────────────────────────────────────────┤
│ 计算累积延迟时间                                                  │
│                                                                  │
│ 示例：3个测试项                                                   │
│ ┌─────────────────────────────────────────────────────────────┐│
│ │ Test[0]: start_delay=100ms, duration=500ms                  ││
│ │          执行时间: 100ms                                      ││
│ │                                                              ││
│ │ Test[1]: start_delay=200ms, duration=300ms                  ││
│ │          执行时间: 100+500+200 = 800ms                       ││
│ │                                                              ││
│ │ Test[2]: start_delay=50ms, duration=400ms                   ││
│ │          执行时间: 800+300+50 = 1150ms                       ││
│ └─────────────────────────────────────────────────────────────┘│
│                                                                  │
│ 算法实现：                                                        │
│ uint32_t accumulated_delay = 0;                                 │
│ for (size_t j = 0; j < i; j++) {                                │
│     accumulated_delay += test_items[j].start_delay_ms;          │
│     accumulated_delay += test_items[j].run_duration_ms;         │
│ }                                                                │
│ accumulated_delay += item.start_delay_ms;                       │
│                                                                  │
│ 提交延迟任务：                                                    │
│ scheduler->post_delayed([this, i, service, &item]() {           │
│     execute_test(i, service, item);                             │
│ }, accumulated_delay);                                          │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│                        执行阶段                                   │
├─────────────────────────────────────────────────────────────────┤
│ execute_test(index, service, item)                              │
│                                                                  │
│ ┌─────────────────────────────────────────────────────────────┐│
│ │ 1. 执行服务函数调用                                           ││
│ │    {                                                         ││
│ │        BROOKESIA_TIME_PROFILER_SCOPE(item.method);           ││
│ │        result = service->call_function_sync(                 ││
│ │            item.method,                                      ││
│ │            item.params,                                      ││
│ │            item.call_timeout_ms                              ││
│ │        );                                                    ││
│ │    }                                                         ││
│ │                                                              ││
│ │ 2. 验证结果                                                   ││
│ │    if (result.success) {                                     ││
│ │        if (result.has_data() && item.validator) {            ││
│ │            test_passed = item.validator(result.data.value());││
│ │        } else {                                              ││
│ │            test_passed = true;                               ││
│ │        }                                                     ││
│ │    } else {                                                  ││
│ │        error_msg = result.error_message;                     ││
│ │    }                                                         ││
│ │                                                              ││
│ │ 3. 记录结果                                                   ││
│ │    test_results_[index] = test_passed;                       ││
│ │    completed_count_++;                                       ││
│ │    if (!test_passed) failed_count_++;                        ││
│ └─────────────────────────────────────────────────────────────┘│
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│                        等待阶段                                   │
├─────────────────────────────────────────────────────────────────┤
│ 1. 计算总超时时间                                                 │
│    uint32_t total_timeout = 0;                                  │
│    for (const auto &item : test_items) {                        │
│        total_timeout += item.start_delay_ms + item.run_duration_ms;│
│    }                                                             │
│    total_timeout += config.extra_timeout_ms;                    │
│                                                                  │
│ 2. 轮询等待                                                       │
│    uint32_t elapsed = 0;                                        │
│    const uint32_t poll_interval = 10;                           │
│    while (completed_count_ < test_items.size() ||               │
│           elapsed < total_timeout) {                            │
│        boost::this_thread::sleep_for(                           │
│            boost::chrono::milliseconds(poll_interval)           │
│        );                                                        │
│        elapsed += poll_interval;                                │
│    }                                                             │
│                                                                  │
│ 3. 等待调度器完成                                                 │
│    scheduler->wait_all(2000);                                   │
│                                                                  │
│ 4. 停止调度器                                                     │
│    scheduler->stop();                                            │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│                        统计阶段                                   │
├─────────────────────────────────────────────────────────────────┤
│ bool all_passed = (failed_count_ == 0) &&                       │
│                   (completed_count_ == test_items.size());      │
│                                                                  │
│ BROOKESIA_LOGI(                                                  │
│     "Test sequence completed: total=%1%, completed=%2%,         │
│      passed=%3%, failed=%4%",                                   │
│     test_items.size(),                                          │
│     completed_count_.load(),                                    │
│     completed_count_.load() - failed_count_.load(),             │
│     failed_count_.load()                                        │
│ );                                                               │
│                                                                  │
│ return all_passed;                                              │
└─────────────────────────────────────────────────────────────────┘
```

## 💡 设计亮点

### 1. **自动服务生命周期管理**

```cpp
// 通过 ServiceBinding 自动管理服务生命周期
auto service_binding = service_manager.bind(config.service_name);
// ServiceBinding 析构时自动调用 unbind()
// ref_count-- → ref_count == 0 → 自动停止服务
```

**优势**：
- 无需手动管理服务启动/停止
- RAII 机制确保资源安全释放
- 避免服务泄漏和资源浪费

### 2. **灵活的时间调度机制**

```cpp
// 累积延迟计算
uint32_t accumulated_delay = 0;
for (size_t j = 0; j < i; j++) {
    accumulated_delay += test_items[j].start_delay_ms;
    accumulated_delay += test_items[j].run_duration_ms;
}
accumulated_delay += item.start_delay_ms;

// 提交延迟任务
scheduler->post_delayed([this, i, service, &item]() {
    execute_test(i, service, item);
}, accumulated_delay);
```

**优势**：
- 支持自定义每个测试的启动延迟和运行时长
- 自动计算累积时间，确保按顺序执行
- 避免测试间的时序冲突

### 3. **可扩展的验证机制**

```cpp
// 支持自定义验证器
if (result.has_data() && item.validator) {
    test_passed = item.validator(result.data.value());
} else {
    test_passed = true;  // 无验证器，直接通过
}
```

**验证器示例**：
```cpp
// 验证返回状态
auto status_validator = [](const FunctionValue& data) {
    return data["status"] == "playing";
};

// 验证返回数值
auto value_validator = [](const FunctionValue& data) {
    return data["value"].as_int() > 0;
};

// 验证返回数组
auto array_validator = [](const FunctionValue& data) {
    return data["items"].as_array().size() > 0;
};
```

### 4. **性能分析集成**

```cpp
{
    BROOKESIA_TIME_PROFILER_SCOPE(item.method);
    result = service->call_function_sync(item.method, item.params, item.call_timeout_ms);
}
```

**优势**：
- 自动记录每个函数调用的执行时间
- 无需手动添加时间统计代码
- 便于性能分析和优化

### 5. **线程安全设计**

```cpp
// 使用原子计数器保证多线程安全
std::atomic<int> completed_count_;
std::atomic<int> failed_count_;

// 在 execute_test() 中更新计数
completed_count_++;  // 原子操作
if (!test_passed) {
    failed_count_++;  // 原子操作
}
```

**优势**：
- 支持多线程并发执行测试
- 避免数据竞争和计数错误
- 保证统计结果的准确性

## 📖 使用示例

### **示例 1：音频服务测试**

```cpp
// 定义测试配置
RunTestsConfig config = {
    .service_name = "audio_service",
    .scheduler_config = {
        .thread_num = 2,
        .stack_size = 4096
    },
    .extra_timeout_ms = 1000
};

// 定义测试项
std::vector<LocalTestItem> test_items = {
    {
        .name = "Test Play Audio",
        .method = "play",
        .params = {
            {"file", "test.mp3"},
            {"volume", 80}
        },
        .start_delay_ms = 100,
        .run_duration_ms = 500,
        .call_timeout_ms = 1000,
        .validator = [](const FunctionValue& data) {
            return data["status"] == "playing";
        }
    },
    {
        .name = "Test Pause Audio",
        .method = "pause",
        .params = {},
        .start_delay_ms = 200,
        .run_duration_ms = 300,
        .call_timeout_ms = 500,
        .validator = [](const FunctionValue& data) {
            return data["status"] == "paused";
        }
    },
    {
        .name = "Test Stop Audio",
        .method = "stop",
        .params = {},
        .start_delay_ms = 50,
        .run_duration_ms = 400,
        .call_timeout_ms = 500,
        .validator = nullptr  // 无验证器，直接通过
    }
};

// 运行测试
LocalTestRunner runner;
bool all_passed = runner.run_tests(config, test_items);

// 获取详细结果
const auto& results = runner.get_results();
for (size_t i = 0; i < results.size(); i++) {
    std::cout << "Test[" << i << "] " << test_items[i].name << ": "
              << (results[i] ? "PASS" : "FAIL") << std::endl;
}
```

### **示例 2：网络服务测试**

```cpp
std::vector<LocalTestItem> network_tests = {
    {
        .name = "Test Connect",
        .method = "connect",
        .params = {
            {"host", "192.168.1.100"},
            {"port", 8080}
        },
        .start_delay_ms = 0,
        .run_duration_ms = 1000,
        .call_timeout_ms = 2000,
        .validator = [](const FunctionValue& data) {
            return data["connected"].as_bool() == true;
        }
    },
    {
        .name = "Test Send Data",
        .method = "send",
        .params = {
            {"data", "Hello World"}
        },
        .start_delay_ms = 100,
        .run_duration_ms = 500,
        .call_timeout_ms = 1000,
        .validator = [](const FunctionValue& data) {
            return data["bytes_sent"].as_int() > 0;
        }
    },
    {
        .name = "Test Disconnect",
        .method = "disconnect",
        .params = {},
        .start_delay_ms = 50,
        .run_duration_ms = 200,
        .call_timeout_ms = 500,
        .validator = nullptr
    }
};
```

## 🎯 适用场景

### 1. **自动化功能测试**
- 验证服务功能是否正常工作
- 测试服务方法的返回值是否符合预期
- 检查服务状态转换是否正确

### 2. **性能测试**
- 测试服务响应时间
- 分析函数执行性能
- 优化服务性能瓶颈

### 3. **集成测试**
- 测试多个服务的协同工作
- 验证服务间通信是否正常
- 检查依赖服务的启动顺序

### 4. **回归测试**
- 自动化测试服务功能变更
- 确保新功能不影响现有功能
- 快速发现和定位问题

## 📊 测试结果分析

```
测试序列执行完成后的统计输出：

Test sequence completed: total=3, completed=3, passed=2, failed=1

详细结果：
Test[0] Test Play Audio: PASS
Test[1] Test Pause Audio: PASS
Test[2] Test Stop Audio: FAIL - Validation failed

性能分析：
play: 执行时间 150ms
pause: 执行时间 80ms
stop: 执行时间 200ms
```

## 🔧 扩展建议

### 1. **添加测试报告生成**
```cpp
class LocalTestRunner {
public:
    void generate_report(const std::string& filename) {
        // 生成 HTML/JSON/XML 测试报告
    }
};
```

### 2. **支持测试依赖**
```cpp
struct LocalTestItem {
    std::vector<std::string> dependencies;  // 测试依赖
    // ...
};
```

### 3. **添加测试钩子**
```cpp
struct LocalTestItem {
    std::function<void()> pre_hook;   // 测试前钩子
    std::function<void()> post_hook;  // 测试后钩子
    // ...
};
```

这个设计非常适合自动化测试服务功能，特别是需要按时间顺序执行和验证结果的测试场景！

# 用户是否需要

# LocalTestRunner 的用途分析

## 🎯 主要用途：自动化测试

**LocalTestRunner** 的设计初衷和核心功能是用于**自动化测试**，而不是用户应用：

### 测试专用特性

| 特性 | 说明 | 用户应用适用性 |
|------|------|--------------|
| **结果验证器** | 验证函数返回值是否符合预期 | ❌ 仅测试用途 |
| **测试状态统计** | 统计通过/失败数量 | ❌ 仅测试用途 |
| **测试报告生成** | 输出测试结果和日志 | ❌ 仅测试用途 |
| **性能分析器** | 记录函数执行时间 | ⚠️ 可用于性能优化，但主要是测试用途 |

## 💡 对用户应用有用的特性

虽然 LocalTestRunner 主要用于测试，但它使用的一些**底层机制**对用户应用非常有用：

### 1. **时间调度机制**

```cpp
// LocalTestRunner 使用的方式
scheduler->post_delayed([this, i, service, &item]() {
    execute_test(i, service, item);
}, accumulated_delay);

// 用户应用可以直接使用 TaskScheduler
auto scheduler = std::make_shared<TaskScheduler>();
scheduler->start(config);

// 延迟执行任务（例如：定时检查状态）
scheduler->post_delayed([]() {
    check_device_status();
}, 1000);  // 1秒后执行

// 定期执行任务（例如：心跳包）
scheduler->post_periodic([]() {
    send_heartbeat();
}, 5000);  // 每5秒执行一次
```

**用户应用场景**：
- 定时检查设备状态
- 定期发送心跳包
- 延迟执行初始化任务
- 定时更新UI显示

### 2. **服务绑定机制**

```cpp
// LocalTestRunner 使用的方式
auto service_binding = service_manager.bind(config.service_name);
// ServiceBinding 析构时自动停止服务

// 用户应用可以直接使用
void user_application() {
    // 绑定音频服务（自动启动）
    auto audio_binding = ServiceManager::get_instance().bind("audio_service");
    
    // 使用服务
    auto audio_service = audio_binding.get_service();
    audio_service->call_function_async("play", params);
    
    // 函数结束时，audio_binding 析构，自动停止服务
}
```

**用户应用场景**：
- 临时使用某个服务（如录音服务）
- 按需启动/停止服务
- 管理服务生命周期

### 3. **任务调度器**

```cpp
// 用户应用可以直接创建和使用 TaskScheduler
class MyApplication {
private:
    std::shared_ptr<TaskScheduler> scheduler_;
    
public:
    void init() {
        scheduler_ = std::make_shared<TaskScheduler>();
        scheduler_->start({
            .thread_num = 4,
            .stack_size = 4096
        });
    }
    
    void process_audio() {
        // 在专用线程中处理音频
        scheduler_->post([]() {
            audio_processing_task();
        }, "audio_task_group");
    }
    
    void update_ui() {
        // 在专用线程中更新UI
        scheduler_->post([]() {
            ui_update_task();
        }, "ui_task_group");
    }
};
```

**用户应用场景**：
- 多线程任务处理
- 任务分组管理
- 异步操作执行

## 📊 对比分析

### LocalTestRunner vs 用户应用直接使用底层组件

| 功能 | LocalTestRunner | 用户应用直接使用底层组件 |
|------|-----------------|------------------------|
| **目的** | 自动化测试 | 实现应用功能 |
| **服务绑定** | 用于测试 | 用于实际使用服务 |
| **任务调度** | 用于测试序列 | 用于实际任务处理 |
| **结果验证** | 测试验证 | ❌ 不需要 |
| **状态统计** | 测试统计 | ❌ 不需要 |
| **适用场景** | 开发/测试阶段 | 生产环境 |

## 🎯 用户应用的实际使用建议

### 推荐直接使用的组件

```cpp
// 1. ServiceManager - 服务管理
auto& manager = ServiceManager::get_instance();
manager.init();
manager.start();

// 2. ServiceBinding - 服务绑定（自动生命周期管理）
auto binding = manager.bind("audio_service");
auto service = binding.get_service();

// 3. TaskScheduler - 任务调度
auto scheduler = std::make_shared<TaskScheduler>();
scheduler->start(config);
scheduler->post_delayed(task, delay);
scheduler->post_periodic(task, interval);

// 4. ServiceBase - 服务功能调用
service->call_function_async("play", params, callback);
service->call_function_sync("stop", params, timeout);
service->publish_event("state_changed", data);
```

### 不推荐使用的组件

```cpp
// ❌ LocalTestRunner - 仅用于测试
LocalTestRunner runner;  // 不适合用户应用

// ❌ LocalTestItem - 测试配置
LocalTestItem item = {...};  // 仅测试用途

// ❌ RunTestsConfig - 测试配置
RunTestsConfig config = {...};  // 仅测试用途
```

## 💡 总结

### LocalTestRunner 的定位

```
┌─────────────────────────────────────────────────────────┐
│                  LocalTestRunner                         │
│                                                          │
│  定位：自动化测试工具                                     │
│  ├→ 用于开发/测试阶段                                    │
│  ├→ 验证服务功能                                         │
│  ├→ 统计测试结果                                         │
│  └→ 生成测试报告                                         │
│                                                          │
│  不适合：用户应用生产环境                                 │
│  ├→ 包含测试专用特性                                     │
│  ├→ 结果验证器                                           │
│  ├→ 测试状态统计                                         │
│  └→ 性能分析器                                           │
└─────────────────────────────────────────────────────────┘
```

### 用户应用应该使用的组件

```
┌─────────────────────────────────────────────────────────┐
│              用户应用推荐使用的组件                        │
│                                                          │
│  ✅ ServiceManager                                       │
│     ├→ 服务管理                                          │
│     ├→ 服务注册                                          │
│     └→ 服务发现                                          │
│                                                          │
│  ✅ ServiceBinding                                       │
│     ├→ 自动服务生命周期管理                               │
│     ├→ 按需启动/停止服务                                  │
│     └→ RAII 资源管理                                     │
│                                                          │
│  ✅ TaskScheduler                                        │
│     ├→ 任务调度                                          │
│     ├→ 延迟执行                                          │
│     ├→ 定期执行                                          │
│     └→ 任务分组                                          │
│                                                          │
│  ✅ ServiceBase                                          │
│     ├→ 函数调用                                          │
│     ├→ 事件发布                                          │
│     └→ RPC 通信                                          │
└─────────────────────────────────────────────────────────┘
```

## 🎯 实际应用示例

### 用户应用正确使用方式

```cpp
class SmartSpeakerApp {
private:
    std::shared_ptr<TaskScheduler> scheduler_;
    ServiceBinding audio_binding_;
    ServiceBinding network_binding_;
    
public:
    void init() {
        // 初始化服务管理器
        auto& manager = ServiceManager::get_instance();
        manager.init();
        manager.start();
        
        // 创建任务调度器
        scheduler_ = std::make_shared<TaskScheduler>();
        scheduler_->start({.thread_num = 4});
        
        // 绑定服务（自动启动）
        audio_binding_ = manager.bind("audio_service");
        network_binding_ = manager.bind("network_service");
        
        // 设置定期任务
        scheduler_->post_periodic([this]() {
            check_network_status();
        }, 5000);  // 每5秒检查网络状态
        
        scheduler_->post_periodic([this]() {
            send_heartbeat();
        }, 10000);  // 每10秒发送心跳
    }
    
    void play_audio(const std::string& file) {
        auto service = audio_binding_.get_service();
        service->call_function_async("play", {
            {"file", file},
            {"volume", 80}
        }, [this](const FunctionResult& result) {
            if (result.success) {
                update_ui("playing");
            }
        });
    }
    
    void cleanup() {
        // 自动停止服务（ServiceBinding析构）
        audio_binding_.release();
        network_binding_.release();
        
        // 停止调度器
        scheduler_->stop();
    }
};
```

**结论**：LocalTestRunner 主要用于自动化测试，但其底层的 ServiceManager、ServiceBinding、TaskScheduler 等组件对用户应用非常有用！用户应该直接使用这些底层组件，而不是使用 LocalTestRunner。