# brookesia_service_helper 与 brookesia_service_manager 详解

## 📋 概述

| 组件 | 定位 | 核心功能 |
|------|------|---------|
| **service_manager** | 核心框架 | 服务生命周期管理、RPC通信、事件系统 |
| **service_helper** | 工具库 | 自动生成Schema、简化服务开发 |

---

## 🎯 brookesia_service_manager 详解

### **核心组件**

```
brookesia_service_manager/
├── include/brookesia/service_manager/
│   ├── service/
│   │   ├── base.hpp         # ServiceBase 基类
│   │   ├── manager.hpp      # ServiceManager 类
│   │   └── local_runner.hpp # 本地测试运行器
│   ├── function/
│   │   ├── registry.hpp     # FunctionRegistry 函数注册表
│   │   └── definition.hpp   # FunctionSchema 定义
│   └── event/
│       ├── registry.hpp     # EventRegistry 事件注册表
│       ├── dispatcher.hpp   # EventDispatcher 事件分发器
│       └── definition.hpp   # EventSchema 定义
└── src/
    ├── service/
    ├── function/
    └── event/
```

### **1. ServiceBase**

```cpp
class ServiceBase {
public:
    // 生命周期管理
    bool init(std::shared_ptr<TaskScheduler>);
    void deinit();
    bool start();
    void stop();
    
    // 函数调用
    bool call_function_async(...);
    FunctionResult call_function_sync(...);
    
    // 事件发布
    bool publish_event(...);
    
    // 获取组件
    std::shared_ptr<FunctionRegistry> get_function_registry();
    std::shared_ptr<EventRegistry> get_event_registry();
    
protected:
    // 子类实现的虚函数
    virtual bool on_init() { return true; }
    virtual bool on_start() { return true; }
    virtual void on_stop() {}
    virtual void on_deinit() {}
    
    virtual std::vector<FunctionSchema> get_function_schemas() { return {}; }
    virtual FunctionMap get_function_handlers() { return {}; }
    virtual std::vector<EventSchema> get_event_schemas() { return {}; }
};
```

### **2. ServiceManager**

```cpp
class ServiceManager {
public:
    static ServiceManager &get_instance();
    
    // 生命周期管理
    bool init();
    bool start();
    void stop();
    void deinit();
    
    // 服务管理
    bool add_service(std::shared_ptr<ServiceBase>);
    bool remove_service(const std::string &);
    
    // 服务绑定（引用计数管理）
    ServiceBinding bind(const std::string &);
    
    // RPC服务器管理
    bool start_rpc_server(...);
    void stop_rpc_server();
    
    // 拓扑排序
    std::vector<std::string> topological_sort(...);
};
```

### **3. FunctionRegistry**

```cpp
class FunctionRegistry {
public:
    bool add(FunctionSchema, FunctionHandler);
    bool remove(const std::string &);
    void remove_all();
    
    FunctionResult call(const std::string &, FunctionParameterMap);
    
    std::vector<FunctionSchema> get_schemas() const;
};
```

### **4. EventRegistry**

```cpp
class EventRegistry {
public:
    bool add(EventSchema);
    bool remove(const std::string &);
    void remove_all();
    
    bool validate_items(const std::string &, const EventItemMap &);
    
    bool on_rpc_subscribe(const std::string &, ...);
    void on_rpc_unsubscribe_by_subscriptions(...);
    
    std::vector<EventSchema> get_schemas() const;
    Signal *get_signal(const std::string &);
};
```

---

## 🔧 brookesia_service_helper 详解

### **核心组件**

```
brookesia_service_helper/
└── include/brookesia/service_helper/
    ├── base.hpp                 # Base<Derived> CRTP模板类
    ├── audio.hpp                # Audio Helper
    ├── device.hpp               # Device Helper
    ├── wifi.hpp                 # WiFi Helper
    ├── nvs.hpp                  # NVS Helper
    ├── sntp.hpp                 # SNTP Helper
    ├── video.hpp                # Video Helper
    ├── expression/emote.hpp     # Emote Helper
    └── service_helper.hpp       # 统一头文件
```

### **1. Base<Derived> 模板类**

```cpp
template <typename Derived>
class Base {
public:
    // 获取服务名称
    static std::string_view get_name();
    
    // 获取 Schema
    static const FunctionSchema *get_function_schema(FunctionIdType);
    static const EventSchema *get_event_schema(EventIdType);
    
    // 状态检查
    static bool is_available();
    static bool is_running();
    
    // 函数调用（类型安全）
    template <typename... Args>
    static auto call_function_async(FunctionIdType, Args &&...);
    
    template <typename... Args>
    static auto call_function_sync(FunctionIdType, Args &&...);
    
    // 事件订阅
    template <typename Callback>
    static void subscribe(EventIdType, Callback &&);
    
    static void unsubscribe(EventIdType);
};
```

### **2. Helper 类实现示例**

```cpp
// audio.hpp
class Audio : public Base<Audio> {
public:
    // 函数 ID 枚举
    enum class FunctionId {
        PlayUrl,
        SetVolume,
        GetVolume,
        StartEncoder,
        // ...
        Max,
    };
    
    // 事件 ID 枚举
    enum class EventId {
        PlayStateChanged,
        AFE_WakeWordDetected,
        // ...
        Max,
    };
    
    // 配置类型
    struct PlayUrlConfig { /* ... */ };
    struct EncoderDynamicConfig { /* ... */ };
    
    // 获取服务名称
    static std::string_view get_name() {
        return "audio_service";
    }
    
    // 获取函数 Schema
    static const std::vector<FunctionSchema> &get_function_schemas();
    
    // 获取事件 Schema
    static const std::vector<EventSchema> &get_event_schemas();
};
```

---

## 🔗 两者关系

### **架构层级图**

```
┌─────────────────────────────────────────────────────────┐
│                    调用方 / App                          │
│  (调用 Audio::call_function_async())                   │
└─────────────────────────────────────────────────────────┘
                      ↓
┌─────────────────────────────────────────────────────────┐
│              brookesia_service_helper                    │
│  (提供类型安全的调用接口)                                │
│                                                          │
│  ┌──────────────────────────────────────────────────┐  │
│  │  Audio : Base<Audio>                            │  │
│  │  ├─ call_function_sync()                       │  │
│  │  ├─ subscribe()                                │  │
│  │  └─ get_function_schemas()                     │  │
│  └──────────────────────────────────────────────────┘  │
└─────────────────────────────────────────────────────────┘
                      ↓
┌─────────────────────────────────────────────────────────┐
│              brookesia_service_manager                   │
│  (核心服务框架)                                         │
│                                                          │
│  ┌──────────────────────────────────────────────────┐  │
│  │  ServiceManager                                  │  │
│  │  ├─ bind("audio_service")                       │  │
│  │  └─ get_service()                               │  │
│  └──────────────────────────────────────────────────┘  │
│                      ↓                                │
│  ┌──────────────────────────────────────────────────┐  │
│  │  AudioService (继承 ServiceBase)                 │  │
│  │  ├─ get_function_schemas()                       │  │
│  │  ├─ get_function_handlers()                     │  │
│  │  └─ get_event_schemas()                         │  │
│  └──────────────────────────────────────────────────┘  │
│                      ↓                                │
│  ┌──────────────────────────────────────────────────┐  │
│  │  FunctionRegistry                                │  │
│  │  ├─ add()                                       │  │
│  │  └─ call()                                      │  │
│  └──────────────────────────────────────────────────┘  │
│                      ↓                                │
│  ┌──────────────────────────────────────────────────┐  │
│  │  EventRegistry                                   │  │
│  │  ├─ add()                                       │  │
│  │  └─ get_signal()                                │  │
│  └──────────────────────────────────────────────────┘  │
│                      ↓                                │
│  ┌──────────────────────────────────────────────────┐  │
│  │  TaskScheduler                                   │  │
│  │  ├─ post()                                      │  │
│  │  └─ post_delayed()                              │  │
│  └──────────────────────────────────────────────────┘  │
└─────────────────────────────────────────────────────────┘
```

### **数据流程图**

```
1. 调用方调用 Audio Helper
   └→ Audio::call_function_sync(Audio::FunctionId::SetVolume, 80.0)
                          ↓
2. Helper 转换参数
   └→ FunctionParameterMap{{"volume", 80.0}}
                          ↓
3. Helper 调用 ServiceManager
   └→ ServiceManager::get_instance().get_service("audio_service")
                          ↓
4. ServiceManager 获取服务
   └→ auto service = ServiceManager::get_service("audio_service")
                          ↓
5. Service 调用 FunctionRegistry
   └→ service->call_function_sync("SetVolume", params)
                          ↓
6. FunctionRegistry 查找并调用
   └→ function_registry->call("SetVolume", params)
                          ↓
7. 执行处理函数
   └→ function_handler(params)
                          ↓
8. 返回结果
   └→ FunctionResult{.success = true}
```

---

## 💡 详细功能对比

### **service_manager 功能**

| 功能模块 | 详细说明 |
|---------|---------|
| **生命周期管理** | Service::init()、start()、stop()、deinit() |
| **服务注册与发现** | ServiceManager::add_service()、remove_service() |
| **服务绑定机制** | ServiceBinding（引用计数管理） |
| **函数系统** | FunctionRegistry::add()、call() |
| **事件系统** | EventRegistry、EventDispatcher、Signal |
| **任务调度** | TaskScheduler（异步任务、延迟任务） |
| **RPC通信** | RPC服务器、客户端订阅 |
| **拓扑排序** | 依赖关系解析与排序 |
| **状态同步** | 分布式状态同步（可选） |

### **service_helper 功能**

| 功能模块 | 详细说明 |
|---------|---------|
| **Schema 自动生成** | get_function_schemas()、get_event_schemas() |
| **类型安全调用** | 编译期参数类型检查 |
| **宏生成工具** | BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_* |
| **枚举定义** | FunctionId、EventId |
| **参数默认值** | 自动填充可选参数默认值 |
| **CRTP模板** | Base<Derived> 基类 |

---

## 📊 典型使用场景

### **场景1：使用 service_manager 开发服务**

```cpp
// 直接继承 ServiceBase
class MyAudioService : public ServiceBase {
public:
    MyAudioService() : ServiceBase({
        .name = "my_audio_service",
        .dependencies = {"device_service"},
    }) {}
    
protected:
    // 手动实现函数 Schema
    std::vector<FunctionSchema> get_function_schemas() override {
        return {
            FunctionSchema{
                .name = "SetVolume",
                .parameters = {
                    {
                        .name = "volume",
                        .type = FunctionValueType::Number,
                        .is_required = true
                    }
                }
            }
        };
    }
    
    // 手动实现函数 Handler
    FunctionMap get_function_handlers() override {
        return {
            {
                "SetVolume",
                [this](const FunctionParameterMap &params) -> FunctionResult {
                    try {
                        double volume = std::get<double>(params.at("volume"));
                        set_volume_impl(volume);
                        return FunctionResult{.success = true};
                    } catch (const std::exception &e) {
                        return FunctionResult{
                            .success = false,
                            .error_message = e.what()
                        };
                    }
                }
            }
        };
    }
    
private:
    void set_volume_impl(double volume) {
        // 实际实现
    }
};
```

### **场景2：使用 service_helper 开发服务**

```cpp
// 使用 Audio Helper
class MyAudioService : public ServiceBase {
public:
    MyAudioService() : ServiceBase({
        .name = "my_audio_service",
        .dependencies = {"device_service"},
    }) {}
    
protected:
    // 使用 Helper 的函数 Schema
    std::vector<FunctionSchema> get_function_schemas() override {
        auto schemas = Helper::get_function_schemas();
        return std::vector<FunctionSchema>(schemas.begin(), schemas.end());
    }
    
    // 使用 Helper 的宏注册 Handler
    FunctionMap get_function_handlers() override {
        return {
            BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
                Helper,
                Helper::FunctionId::SetVolume,
                double,
                function_set_volume(PARAM)
            ),
        };
    }
    
    // 实现具体函数
    std::expected<void, std::string> function_set_volume(double volume) {
        set_volume_impl(volume);
        return {};
    }
    
private:
    using Helper = helper::Audio;
    void set_volume_impl(double volume) {
        // 实际实现
    }
};
```

### **场景3：调用方使用**

```cpp
// ✅ 使用 Helper（推荐）
void play_audio_with_helper() {
    if (!Audio::is_available()) {
        printf("Audio service not available\n");
        return;
    }
    
    // 类型安全的调用
    Audio::call_function_async(
        Audio::FunctionId::PlayUrl,
        "https://example.com/audio.mp3",
        boost::json::object{{"volume", 80.0}},
        [](const auto &result) {
            if (result.success) {
                printf("Playback started\n");
            }
        }
    );
}

// ❌ 直接使用 service_manager（复杂）
void play_audio_without_helper() {
    auto audio_service = ServiceManager::get_instance().get_service("audio_service");
    if (!audio_service) {
        printf("Audio service not available\n");
        return;
    }
    
    // 需要自己构造参数
    FunctionParameterMap params = {
        {"url", "https://example.com/audio.mp3"},
        {"config", boost::json::object{{"volume", 80.0}}}
    };
    
    // 调用
    audio_service->call_function_async(
        "PlayUrl",
        params,
        [](const auto &result) {
            if (result.success) {
                printf("Playback started\n");
            }
        }
    );
}
```

---

## 🎯 依赖关系

### **服务层依赖图**

```
┌─────────────────────────────────────────────────────────┐
│                     用户应用                            │
│  ├─ Audio::call_function_sync()                        │
│  ├─ Device::call_function_sync()                       │
│  └─ WiFi::call_function_sync()                         │
└─────────────────────────────────────────────────────────┘
                      ↓
┌─────────────────────────────────────────────────────────┐
│          brookesia_service_helper (Header-only)       │
│  ├─ Audio : Base<Audio>                               │
│  ├─ Device : Base<Device>                             │
│  └─ WiFi : Base<WiFi>                                │
└─────────────────────────────────────────────────────────┘
                      ↓
┌─────────────────────────────────────────────────────────┐
│          brookesia_service_manager (Runtime)          │
│  ├─ ServiceManager                                    │
│  ├─ ServiceBase                                       │
│  ├─ FunctionRegistry                                  │
│  └─ EventRegistry                                     │
└─────────────────────────────────────────────────────────┘
                      ↓
┌─────────────────────────────────────────────────────────┐
│                 底层依赖                               │
│  ├─ Boost (Boost.Asio, Boost.Serialization)           │
│  ├─ brookesia_lib_utils                                │
│  ├─ brookesia_hal_interface                            │
│  └─ ESP-IDF (if on ESP platform)                       │
└─────────────────────────────────────────────────────────┘
```

### **编译期 vs 运行期**

| 组件 | 阶段 | 说明 |
|------|------|------|
| **service_helper** | 编译期 | 模板、宏、类型检查 |
| **service_manager** | 运行期 | 服务管理、内存分配、线程调度 |

---

## 🔍 架构优势

### **1. 分离关注点**

```cpp
// service_manager 负责运行时机制
class ServiceBase {
public:
    bool call_function_sync(...) {
        // 处理函数调用
        // 内部使用 FunctionRegistry
    }
};

// service_helper 负责开发便利性
template <typename Derived>
class Base {
public:
    template <typename... Args>
    static auto call_function_sync(...) {
        // 提供类型安全的接口
        // 内部调用 ServiceBase
    }
};
```

### **2. 可插拔性**

```cpp
// service_manager 是核心框架
// 可以独立使用 service_manager（不使用 helper）
class SimpleService : public ServiceBase {
    // 可以直接写，不需要 helper
};

// 也可以同时使用 helper（推荐）
class AdvancedService : public ServiceBase {
    // 使用 helper 简化开发
    using Helper = helper::Audio;
};
```

### **3. 分层架构**

| 层级 | 责任 | 组件 |
|------|------|------|
| **应用层** | 使用服务 | App |
| **Helper层** | 类型安全、简化开发 | service_helper |
| **服务层** | 业务逻辑 | 具体Service |
| **框架层** | 生命周期、通信 | service_manager |
| **HAL层** | 硬件抽象 | hal_interface |
| **硬件层** | 具体硬件 | ESP32-S3等 |

---

## 📚 最佳实践

### **1. 何时使用 service_helper**

```cpp
// ✅ 推荐：对于标准服务，使用 helper
class AudioService : public ServiceBase {
protected:
    std::vector<FunctionSchema> get_function_schemas() override {
        return Helper::get_function_schemas();
    }
    FunctionMap get_function_handlers() override {
        return {
            BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(...)
        };
    }
private:
    using Helper = helper::Audio;
};

// ❌ 不推荐：自定义服务（完全手写）
class CustomService : public ServiceBase {
protected:
    std::vector<FunctionSchema> get_function_schemas() override {
        return {
            // 手动写所有 Schema，容易出错
        };
    }
};
```

### **2. 调用方选择**

```cpp
// ✅ 推荐：使用 Helper 调用
void control_device() {
    Device::call_function_sync(
        Device::FunctionId::SetAudioPlayerVolume,
        80.0
    );
}

// ❌ 不推荐：直接使用 service_manager
void control_device_raw() {
    auto device_service = ServiceManager::get_instance().get_service("device_service");
    FunctionParameterMap params{{"volume", 80.0}};
    device_service->call_function_sync("SetAudioPlayerVolume", params);
}
```

### **3. 自定义服务**

```cpp
// 场景：完全自定义一个新服务
// 步骤1：创建 Helper（可选，如果是标准服务，推荐先创建Helper）
namespace helper {
    class MyService : public Base<MyService> {
    public:
        enum class FunctionId { /* ... */ };
        static std::string_view get_name() { return "my_service"; }
    };
}

// 步骤2：实现具体服务
class MyServiceImpl : public ServiceBase {
protected:
    std::vector<FunctionSchema> get_function_schemas() override {
        return helper::MyService::get_function_schemas();
    }
};
```

---

## 🎯 总结

### **核心关系**

```
service_helper （便利层）
    ↓ 调用
service_manager（核心框架）
    ↓ 使用
底层依赖（Boost、HAL、ESP-IDF等）
```

### **各自定位**

| 组件 | 定位 | 推荐使用场景 |
|------|------|-------------|
| **service_manager** | 运行时核心框架 | 服务开发框架层 |
| **service_helper** | 开发便利工具库 | 标准服务开发、用户应用 |

### **技术演进**

1. **仅使用 service_manager**：原始、灵活但繁琐
2. **结合 service_helper**：便捷、类型安全（推荐）
3. **扩展 service_helper**：支持新服务类型

通过这种分层设计，系统既保持了灵活性，又提供了开发便利！