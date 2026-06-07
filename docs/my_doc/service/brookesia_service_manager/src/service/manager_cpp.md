# ServiceManager 详解

我已为该文件添加了详细的中文注释，现在为您做一个全面的解析。

## 📐 整体架构

**ServiceManager** 是服务框架的核心管理器，采用以下设计：

```
┌─────────────────────────────────────────────────────────┐
│                    ServiceManager                        │
├─────────────────────────────────────────────────────────┤
│  生命周期管理                                            │
│  ┌─────────┐  ┌─────────┐  ┌─────────┐  ┌─────────┐  │
│  │  init   │→ │  start  │→ │ running │→ │  stop   │  │
│  └─────────┘  └─────────┘  └─────────┘  └─────────┘  │
├─────────────────────────────────────────────────────────┤
│  核心组件                                                │
│  ┌──────────────────┐  ┌──────────────────┐          │
│  │  TaskScheduler    │  │  RPC Server       │          │
│  │  (任务调度器)      │  │  (远程过程调用)    │          │
│  └──────────────────┘  └──────────────────┘          │
├─────────────────────────────────────────────────────────┤
│  服务管理                                                │
│  ┌──────────────────────────────────────────────┐     │
│  │  services_ : std::map<string, ServiceInfo>    │     │
│  │  ├── ref_count (引用计数)                     │     │
│  │  ├── state (Idle/Starting/Running)           │     │
│  │  └── service (shared_ptr<ServiceBase>)      │     │
│  └──────────────────────────────────────────────┘     │
└─────────────────────────────────────────────────────────┘
```

## 🔑 核心设计理念

### 1. **引用计数机制**

```cpp
struct ServiceInfo {
    int ref_count;                    // 引用计数
    ServiceState state;               // 服务状态
    std::shared_ptr<ServiceBase> service;
    std::condition_variable_any start_cv;  // 启动条件变量
};
```

**工作原理**：
- 首次 `bind()` → ref_count = 1 → 启动服务
- 再次 `bind()` → ref_count++
- `unbind()` → ref_count--
- ref_count = 0 → 停止服务

### 2. **自动依赖管理**

```cpp
ServiceBinding bind("service_A") {
    // 自动绑定依赖
    for (dep : service_A.dependencies) {
        bind(dep);  // 递归绑定
    }
    // 启动 service_A
    return ServiceBinding(...);
}
```

### 3. **线程安全设计**

**双重锁策略**：
```cpp
boost::shared_mutex state_mutex_;    // 保护状态（初始化/运行）
boost::shared_mutex service_mutex_;  // 保护服务映射表
boost::shared_mutex rpc_mutex_;     // 保护 RPC 相关操作
```

**关键技巧**：在 `bind()` 中避免死锁
```cpp
// 1. 先获取共享锁，收集依赖信息
boost::shared_lock lock(service_mutex_);
dependencies = service_info.service->get_attributes().dependencies;

// 2. 在不持有锁的情况下绑定依赖
for (dep : dependencies) {
    bind(dep);  // 递归调用，可能再次获取锁
}

// 3. 最后获取独占锁，启动服务
boost::unique_lock lock(service_mutex_);
```

## 📝 关键函数详解

### 1. **生命周期管理**

| 状态 | 函数 | 作用 |
|------|------|------|
| **初始化** | `init()` | 创建调度器，添加所有已注册服务 |
| **启动** | `start()` | 启动任务调度器，标记为运行 |
| **停止** | `stop()` | 停止 RPC 服务器和调度器 |
| **反初始化** | `deinit()` | 移除所有服务，释放资源 |

### 2. **服务绑定机制 (`bind()`)**

```
用户调用 bind("service_A")
    ↓
┌─────────────────────────────────────────┐
│ 1. 检查服务是否存在                       │
│ 2. 递归绑定所有依赖服务                   │
│    └→ bind("service_B")                  │
│    └→ bind("service_C")                  │
│ 3. 获取独占锁                           │
│ 4. 如果状态为 Idle：                     │
│    ├→ 标记为 Starting                   │
│    ├→ 调用 service->start()              │
│    └→ 标记为 Running                    │
│ 5. ref_count++                         │
│ 6. 返回 ServiceBinding                  │
└─────────────────────────────────────────┘
    ↓
ServiceBinding 析构时自动调用 unbind()
```

### 3. **拓扑排序 (`topological_sort()`)**

使用 **Kahn 算法** 确保正确的初始化顺序：

```
示例依赖关系：
  Service_A 依赖 Service_B
  Service_B 依赖 Service_C
  Service_C 无依赖

拓扑排序结果：Service_C → Service_B → Service_A

算法流程：
┌────────────────────────────────────────┐
│ 1. 构建入度表                           │
│    Service_A: in_degree = 1            │
│    Service_B: in_degree = 1            │
│    Service_C: in_degree = 0  ← 入度为0  │
├────────────────────────────────────────┤
│ 2. Kahn 算法                           │
│    queue = [Service_C]                 │
│    pop Service_C → result = [C]        │
│    更新: Service_B in_degree = 0       │
│    queue = [Service_B]                │
│    pop Service_B → result = [C, B]    │
│    更新: Service_A in_degree = 0       │
│    queue = [Service_A]                │
│    pop Service_A → result = [C, B, A] │
└────────────────────────────────────────┘
```

### 4. **RPC 服务器管理**

```cpp
// 启动 RPC 服务器
start_rpc_server(config) {
    1. 创建 rpc::Server 实例
    2. 启动服务器
    3. 将服务连接到 RPC 服务器
}

// 连接服务到 RPC
connect_rpc_server_to_services(names) {
    for service_name in names:
        connection = service->connect_to_server()
        rpc_server->add_connection(connection)
}
```

## 🔄 完整生命周期流程

```
┌─────────────────────────────────────────────────────────────────┐
│                      应用程序启动                                 │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 1. ServiceManager::init()                                        │
│    ├→ 创建 TaskScheduler                                         │
│    ├→ 调用 add_all_registered_services()                         │
│    │   └→ 从 ServiceRegistry 获取所有服务                        │
│    │   └→ topological_sort() 排序                               │
│    │   └→ 按顺序 add_service()                                   │
│    └→ 标记为已初始化                                              │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 2. 用户代码: ServiceManager::bind("service_name")                 │
│    ├→ 递归绑定依赖                                                │
│    ├→ 首次绑定启动服务                                             │
│    └→ 返回 ServiceBinding                                         │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 3. ServiceManager::start()                                       │
│    ├→ 调用每个服务的 on_start()                                   │
│    └→ 标记为运行中                                                │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│                      应用程序运行中                               │
│    ├→ 服务间通过函数调用通信 (call_function_async/sync)           │
│    ├→ 服务间通过事件通信 (publish_event)                          │
│    └→ RPC 调用远程服务                                            │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 4. 用户代码: ServiceBinding 析构                                  │
│    └→ 调用 unbind()                                              │
│        └→ ref_count--                                            │
│        └→ ref_count == 0 → 停止服务                               │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 5. ServiceManager::stop()                                        │
│    ├→ 停止 RPC 服务器                                            │
│    ├→ 停止 TaskScheduler                                        │
│    └→ 标记为未运行                                                │
└─────────────────────────────────────────────────────────────────┘
                              ↓
┌─────────────────────────────────────────────────────────────────┐
│ 6. ServiceManager::deinit()                                      │
│    ├→ 调用 remove_all_registered_services()                       │
│    │   └→ 按逆序停止和移除服务                                    │
│    └→ 释放所有资源                                                │
└─────────────────────────────────────────────────────────────────┘
```

## 💡 设计亮点

### 1. **RAII + FunctionGuard**
```cpp
lib_utils::FunctionGuard stop_guard([this]() {
    stop_internal();  // 出作用域自动调用
});
```

### 2. **避免死锁**
- 在 `bind()` 中分阶段获取锁
- 在 `stop_internal()` 中先标记停止，再释放锁

### 3. **条件变量等待**
```cpp
while (service_info.state == ServiceState::Starting) {
    service_info.start_cv.wait(lock);  // 等待其他线程启动完成
}
```

### 4. **循环依赖检测**
```cpp
if (result.size() != all_services.size()) {
    // 存在循环依赖
    BROOKESIA_LOGE("Circular dependency detected");
}
```

## 🎯 与其他组件的关系

```
┌─────────────────────────────────────────────────────────────┐
│                      ServiceManager                          │
├─────────────────────────────────────────────────────────────┤
│  ┌─────────────┐    ┌─────────────┐    ┌─────────────┐     │
│  │ ServiceBase │◄───│ServiceInfo │◄───│  services_  │     │
│  └─────────────┘    └─────────────┘    └─────────────┘     │
│        ↑                                       ↑             │
│        │                                       │             │
│  ┌─────┴─────┐                         ┌──────┴──────┐     │
│  │  子类服务   │                         │ServiceRegistry│     │
│  │ (派生类)   │                         │ (单例模式)    │     │
│  └───────────┘                         └─────────────┘     │
│                                                              │
│  ┌──────────────────┐          ┌────────────────────┐     │
│  │  TaskScheduler   │◄─────────│ TaskSchedulerConfig │     │
│  └──────────────────┘          └────────────────────┘     │
│                                                              │
│  ┌──────────────────┐          ┌────────────────────┐     │
│  │   RPC Server     │◄─────────│  rpc::ServerConfig │     │
│  └──────────────────┘          └────────────────────┘     │
└─────────────────────────────────────────────────────────────┘
```

## 📊 数据流示例：服务间通信

```
Service_A                          Service_B
    │                                   │
    │  bind("service_B")                │
    │──────────┬────────────────────────►│
    │          │                        │
    │          │ call_function_async()   │
    │          │───────────────────────►│
    │          │   (通过 TaskScheduler)  │
    │          │                        │
    │          │    publish_event()     │
    │          │◄──────────────────────│
    │          │                        │
    │   事件处理                        │
    │  (on_event)                       │
```

这个设计实现了松耦合的服务架构，支持热插拔、依赖管理和远程通信！