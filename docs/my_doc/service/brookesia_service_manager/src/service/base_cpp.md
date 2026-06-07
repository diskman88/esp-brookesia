## ServiceBase 对象概述

**ServiceBase** 是整个服务框架的核心基类，位于 `/home/jiang/share/esp-brookesia/service/brookesia_service_manager/src/service/base.cpp`，它为所有服务提供了统一的基础设施和生命周期管理。

## 核心设计理念

### 1. **事件驱动架构**
- 基于事件和函数调用的通信模型
- 支持服务间的异步/同步通信
- 提供事件发布和订阅机制

### 2. **生命周期管理**
- 完整的服务生命周期：初始化 → 启动 → 运行 → 停止 → 反初始化
- 使用 `FunctionGuard` 确保资源安全清理
- 状态原子性（`is_initialized_` 和 `is_running_` 使用 `std::atomic`）

### 3. **线程安全设计**
- **双重互斥锁策略**：
  - `state_mutex_` (boost::shared_mutex)：保护服务状态（初始化、运行中）
  - `resources_mutex_` (boost::shared_mutex)：保护共享资源（调度器、注册表等）
- 资源访问时使用副本，避免长时间持有锁

### 4. **任务调度**
- 集成 `TaskScheduler` 实现异步任务执行
- 三个专用任务组：
  - `get_call_task_group()` - 函数调用任务
  - `get_event_task_group()` - 事件处理任务
  - `get_request_task_group()` - 请求处理任务
- 所有任务组默认启用串行执行（`enable_serial_execution = true`）

## 关键成员变量

| 成员变量 | 类型 | 说明 |
|---------|------|------|
| `attributes_` | `ServiceAttributes` | 服务属性（名称、依赖、调度器配置等） |
| `task_scheduler_` | `std::shared_ptr<TaskScheduler>` | 任务调度器 |
| `function_registry_` | `std::shared_ptr<FunctionRegistry>` | 函数注册表 |
| `event_registry_` | `std::shared_ptr<EventRegistry>` | 事件注册表 |
| `server_connection_` | `std::shared_ptr<rpc::ServerConnection>` | RPC 服务器连接 |
| `is_initialized_` | `std::atomic<bool>` | 是否已初始化 |
| `is_running_` | `std::atomic<bool>` | 是否正在运行 |
| `state_mutex_` | `boost::shared_mutex` | 状态保护互斥锁 |
| `resources_mutex_` | `boost::shared_mutex` | 资源保护互斥锁 |

## 核心功能模块

### 1. **函数调用系统**
```cpp
// 异步调用
bool call_function_async(name, params, callback);

// 同步调用（内部使用 promise/future）
FunctionResult call_function_sync(name, params, timeout);

// 批量调用
bool call_functions_async(functions, callback);
```

**特点**：
- 支持三种参数格式：`FunctionParameterMap`、`std::vector<FunctionValue>`、JSON
- 同步调用通过异步调用 + future/promise 实现
- 函数通过 `FunctionRegistry` 注册和查找

### 2. **事件发布系统**
```cpp
bool publish_event(name, data, use_dispatch);
```

**特点**：
- 支持三种数据格式：`EventItemMap`、`std::vector<EventItem>`、JSON
- 可选直接调用或通过调度器分发
- 可同时发送到本地信号和服务器（如果已连接）

### 3. **生命周期管理**

| 状态 | 方法 | 说明 |
|-----|------|------|
| 初始化 | `init()` | 初始化服务，创建注册表，调用 `on_init()` |
| 启动 | `start()` | 启动服务，激活调度器，调用 `on_start()` |
| 停止 | `stop()` | 停止服务，停用调度器，调用 `on_stop()` |
| 反初始化 | `deinit()` | 清理资源，调用 `on_deinit()` |

## 子类扩展点

ServiceBase 定义了以下虚函数供子类实现：

```cpp
// 生命周期回调
virtual bool on_init() { return true; }
virtual bool on_start() { return true; }
virtual void on_stop() {}
virtual void on_deinit() {}

// 注册函数和事件
virtual std::vector<FunctionSchema> get_function_schemas() { return {}; }
virtual FunctionMap get_function_handlers() { return {}; }
virtual std::vector<EventSchema> get_event_schemas() { return {}; }

// 服务器连接相关
virtual std::shared_ptr<rpc::ServerConnection> on_create_server_connection() { return nullptr; }
virtual void try_override_connection_request_handler() {}
```

## 线程安全设计详解

### 1. **读多写少的互斥锁**
使用 `boost::shared_mutex`（读写锁）：
- 多个线程可以同时读（`shared_lock`）
- 写操作独占（`unique_lock`/`lock_guard`）

### 2. **资源副本策略**
```cpp
// 在锁内获取资源副本
std::shared_ptr<TaskScheduler> task_scheduler;
{
    boost::shared_lock lock(resources_mutex_);
    task_scheduler = task_scheduler_;
}
// 在锁外使用副本，避免长时间持有锁
task_scheduler->do_something();
```

### 3. **防止死锁的技巧**
在 `stop_internal()` 中的设计：
```cpp
// 先标记服务为停止状态
is_running_.store(false);

// 释放锁，避免在调度器 join 时死锁
if (state_lock != nullptr && state_lock->owns_lock()) {
    state_lock->unlock();
}

// 然后执行可能耗时的操作
task_scheduler->stop();
```

## 与 ServiceManager 的关系

ServiceBase 是单个服务的基类，而 **ServiceManager** 负责：
- 管理多个 ServiceBase 实例
- 处理服务间依赖关系（拓扑排序）
- 按正确顺序启动/停止服务
- 提供服务发现和访问接口

## 使用示例

一个典型的服务实现：

```cpp
class MyService : public ServiceBase {
public:
    MyService() : ServiceBase({
        .name = "my_service",
        .dependencies = {"other_service"},
        .task_scheduler_config = TaskSchedulerConfig{...}
    }) {}

protected:
    bool on_init() override {
        // 初始化资源
        return true;
    }

    std::vector<FunctionSchema> get_function_schemas() override {
        return {
            {"my_function", {
                {"param1", FunctionValueType::STRING},
                {"param2", FunctionValueType::INT}
            }, {
                {"result", FunctionValueType::BOOL}
            }}
        };
    }

    FunctionMap get_function_handlers() override {
        return {
            {"my_function", [this](auto& params, auto& result) {
                // 函数实现
                return true;
            }}
        };
    }
};
```

这个设计使得服务开发变得简单、安全且可扩展，同时保证了复杂系统的稳定性和可维护性。