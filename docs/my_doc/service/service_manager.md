filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_manager/include/brookesia/service_manager/service/base.hpp
          
## ServiceManager 详细解析

**ServiceManager** 是 Brookesia 框架的**核心服务管理器**，采用**单例模式**管理所有服务的生命周期、依赖关系和 RPC 通信。

---

## 一、核心架构

```
┌─────────────────────────────────────────────────────────────────────────────┐
│                            ServiceManager (单例)                             │
├─────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│  ┌─────────────────┐    ┌─────────────────┐    ┌─────────────────┐           │
│  │   Services     │    │ TaskScheduler  │    │   RPC Server   │           │
│  │  (服务映射表)   │    │  (任务调度器)   │    │   (RPC 服务器)  │           │
│  │  Map<Name,    │    │                │    │                │           │
│  │   ServiceInfo>│    │ - Worker0     │    │ - Port: 8080   │           │
│  │               │    │ - Worker1     │    │ - 客户端连接    │           │
│  └───────┬───────┘    └───────┬────────┘    └───────┬────────┘           │
│          │                    │                     │                     │
│          ▼                    ▼                     ▼                     │
│  ┌─────────────────────────────────────────────────────────────────────┐   │
│  │                      ServiceRegistry                                │   │
│  │                   (静态注册的插件)                                   │   │
│  │  ┌──────────┐  ┌──────────┐  ┌──────────┐  ┌──────────┐             │   │
│  │  │  Audio  │  │  Event   │  │   Net   │  │  Power   │  ...       │   │
│  │  │ Service │  │ Service  │  │ Service │  │ Service  │             │   │
│  │  └──────────┘  └──────────┘  └──────────┘  └──────────┘             │   │
│  └─────────────────────────────────────────────────────────────────────┘   │
│                                                                             │
└─────────────────────────────────────────────────────────────────────────────┘
```

---

## 二、核心组件

### 1. ServiceRegistry - 服务注册表

```cpp
using ServiceRegistry = lib_utils::PluginRegistry<ServiceBase>;
```

- 继承自 `PluginRegistry`，管理**静态注册**的服务插件
- 使用工厂函数模式延迟创建服务实例

### 2. ServiceBinding - 服务绑定句柄（RAII）

```cpp
class ServiceBinding {
public:
    // 析构时自动释放服务和依赖
    ~ServiceBinding() { release(); }
    
    // 获取绑定的服务
    std::shared_ptr<ServiceBase> get_service() const;
    
    // 获取依赖服务
    std::shared_ptr<ServiceBase> get_dependency_service(const std::string &name);
    
    // 显式转换为 bool
    explicit operator bool() const;
};
```

**RAII 设计**：当 `ServiceBinding` 超出作用域时，自动调用 `release()` 释放服务和依赖。

### 3. ServiceInfo - 服务运行时信息

```cpp
struct ServiceInfo {
    size_t ref_count;                              // 活跃绑定引用计数
    std::shared_ptr<ServiceBase> service;          // 服务实例
    ServiceState state;                            // 生命周期状态
    boost::condition_variable_any start_cv;         // 启动完成信号
};
```

### 4. ServiceState - 服务状态机

```cpp
enum class ServiceState {
    Idle,      // 已注册但未运行 (ref_count == 0)
    Starting,  // 启动中（在另一线程执行）
    Running,   // 运行中（有活跃绑定）
};
```

---

## 三、生命周期管理

### 1. 完整生命周期流程

```
                    ┌────────────────────────────────────┐
                    │         ServiceManager::init()     │
                    │   1. 添加所有已注册的服务            │
                    │   2. 按拓扑排序确定初始化顺序         │
                    │   3. 调用各服务的 init()             │
                    └─────────────────┬──────────────────┘
                                      │
                                      ▼
                    ┌────────────────────────────────────┐
                    │        ServiceManager::start()     │
                    │   1. 启动 TaskScheduler            │
                    │   2. 按拓扑排序启动依赖服务          │
                    │   3. 调用各服务的 start()           │
                    └─────────────────┬──────────────────┘
                                      │
                                      ▼
                    ┌────────────────────────────────────┐
                    │           运行中状态                │
                    │   - bind() 增加 ref_count          │
                    │   - unbind() 减少 ref_count        │
                    │   - 服务间通过 RPC 通信             │
                    └─────────────────┬──────────────────┘
                                      │
                                      ▼
                    ┌────────────────────────────────────┐
                    │        ServiceManager::stop()      │
                    │   1. 逆序停止所有服务               │
                    │   2. 停止 TaskScheduler           │
                    └─────────────────┬──────────────────┘
                                      │
                                      ▼
                    ┌────────────────────────────────────┐
                    │       ServiceManager::deinit()    │
                    │   1. 移除所有服务注册              │
                    │   2. 清理资源                      │
                    └────────────────────────────────────┘
```

### 2. 依赖管理与拓扑排序

```cpp
// 服务依赖示例
Audio Service 依赖 Event Service 和 Net Service
     │
     ▼
拓扑排序结果：Event → Net → Audio
```

**拓扑排序算法**：确保依赖服务先于依赖它的服务启动。

### 3. 引用计数管理

```cpp
// bind() 增加引用计数
ServiceBinding ServiceManager::bind(const std::string &name) {
    auto it = services_.find(name);
    it->second.ref_count++;  // 引用计数 +1
    
    // 如果服务未运行，启动它
    if (it->second.state == ServiceState::Idle) {
        start_service_thread(name);
    }
    
    return ServiceBinding(...);  // 绑定超出作用域时 ref_count--
}

// unbind() 减少引用计数
void ServiceManager::unbind(const std::string &name) {
    auto it = services_.find(name);
    it->second.ref_count--;  // 引用计数 -1
    
    // 如果 ref_count == 0，停止服务
    if (it->second.ref_count == 0) {
        stop_service(name);
    }
}
```

---

## 四、RPC 通信机制

### 1. RPC Server 配置

```cpp
struct RPC_ClientConfig {
    rpc::Client::DisconnectCallback on_disconnect_callback;  // 断开连接回调
    rpc::Client::DeinitCallback on_deinit_callback;          // 客户端反初始化回调
};

// 启动 RPC 服务器
bool start_rpc_server(
    const rpc::Server::Config &config = rpc::Server::Config(), 
    uint32_t timeout_ms = 100
);

// 创建 RPC 客户端
std::shared_ptr<rpc::Client> new_rpc_client(const RPC_ClientConfig &config);
```

### 2. 同步 RPC 调用

```cpp
FunctionResult call_rpc_function_sync(
    std::string host, 
    const std::string &service_name, 
    const std::string &function_name, 
    boost::json::object params,
    uint32_t timeout_ms = 100,
    uint16_t port = 8080
);
```

### 3. 连接管理

```cpp
// 连接 RPC 服务器到指定服务
bool connect_rpc_server_to_services(std::vector<std::string> names = {});

// 断开 RPC 服务器连接
bool disconnect_rpc_server_from_services(std::vector<std::string> names = {});
```

---

## 五、ServiceBase 基类

### 1. 服务属性

```cpp
struct Attributes {
    std::string name;                                   // 服务名称
    std::vector<std::string> dependencies = {};         // 依赖服务列表
    std::optional<TaskScheduler::StartConfig>          // 可选专用调度器配置
        task_scheduler_config = std::nullopt;
    bool bindable = true;                               // 是否可绑定
};
```

### 2. 生命周期回调

```cpp
class ServiceBase {
protected:
    virtual bool on_init() { return true; }   // 初始化回调
    virtual void on_deinit() {}              // 反初始化回调
    virtual bool on_start() { return true; } // 启动回调
    virtual void on_stop() {}                 // 停止回调
};
```

### 3. 函数与事件注册

```cpp
// 注册函数
bool register_functions(
    std::vector<FunctionSchema> schemas,      // 函数模式列表
    FunctionHandlerMap handlers                // 函数处理函数映射
);

// 订阅事件
EventRegistry::SignalConnection subscribe_event(
    const std::string &event_name, 
    const EventRegistry::SignalSlot &slot     // 回调槽
);

// 发布事件
bool publish_event(
    const std::string &event_name, 
    boost::json::object data_json, 
    bool use_dispatch = false
);
```

### 4. 同步/异步调用

```cpp
// 异步调用（非阻塞）
bool call_function_async(
    const std::string &name, 
    const boost::json::object &parameters_json,
    FunctionResultHandler handler = nullptr
);

// 同步调用（阻塞等待）
FunctionResult call_function_sync(
    const std::string &name, 
    const boost::json::object &parameters_json,
    uint32_t timeout_ms = 100
);
```

---

## 六、使用示例

### 示例 1：初始化 ServiceManager

```cpp
int main() {
    auto &service_manager = ServiceManager::get_instance();
    
    // 初始化（添加所有已注册服务并初始化）
    if (!service_manager.init()) {
        ESP_LOGE(TAG, "Failed to init service manager");
        return -1;
    }
    
    // 启动（启动 TaskScheduler 和所有服务）
    if (!service_manager.start()) {
        ESP_LOGE(TAG, "Failed to start service manager");
        return -1;
    }
    
    // 主循环
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
```

### 示例 2：绑定服务

```cpp
void my_function() {
    // 绑定 Audio Service（RAII 自动管理）
    auto audio_binding = ServiceManager::get_instance().bind("Audio");
    if (!audio_binding) {
        ESP_LOGE(TAG, "Failed to bind Audio service");
        return;
    }
    
    auto audio_service = audio_binding.get_service();
    
    // 使用服务...
    // 当 audio_binding 超出作用域时，自动释放
}
```

### 示例 3：服务依赖

```cpp
// Audio Service 定义依赖
Attributes audio_attributes = {
    .name = "Audio",
    .dependencies = {"Event", "Net"},  // Audio 依赖 Event 和 Net
};

class AudioService : public ServiceBase {
public:
    AudioService() : ServiceBase(audio_attributes) {}
};
```

---

## 七、设计优势

| 设计特点 | 优势 |
|----------|------|
| **单例模式** | 全局唯一实例，便于统一管理 |
| **RAII 绑定** | `ServiceBinding` 自动管理引用计数和资源释放 |
| **拓扑排序** | 自动处理服务依赖顺序 |
| **TaskScheduler** | 支持多线程任务调度，避免阻塞 |
| **RPC 通信** | 支持跨进程/跨芯片的服务调用 |
| **线程安全** | 使用 `mutex` 和原子变量保护共享状态 |