**Service 层详细解析**

Service 层是 Brookesia 框架的核心服务层，负责管理系统级服务（如音频、网络、事件等）。让我为你详细解析其架构和实现。

## 一、Service 架构

```
┌─────────────────────────────────────────────────────────────────────────┐
│                           Service Layer                                 │
│  ┌─────────────┐  ┌─────────────┐  ┌─────────────┐  ┌─────────────┐     │
│  │ AudioService│  │ EventService│  │  NetService │  │   ...       │     │
│  │  (音频服务) │  │  (事件服务) │  │  (网络服务) │  │  (其他服务)      │     │
│  └──────┬──────┘  └──────┬──────┘  └──────┬──────┘  └──────┬──────┘     │
│         │                │                │                │            │
│         ▼                ▼                ▼                ▼            │
│  ┌──────────────────────────────────────────────────────────────────┐   │
│  │                   ServiceManager                                 │   │
│  │   - 服务生命周期管理（初始化/启动/停止/销毁）                          │   │
│  │   - 服务依赖关系管理                                               │   │
│  │   - 服务注册与发现                                                 │   │
│  └──────────────────────────────────────────────────────────────────┘   │
│                                    │                                  │
│                                    ▼                                  │
│  ┌──────────────────────────────────────────────────────────────────┐   │
│  │                        HAL Layer                                │   │
│  │   (硬件抽象层 - 音频接口、网络接口等)                             │   │
│  └──────────────────────────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────────────────────────┘
```

## 二、Service 类型与职责

| Service | 职责 | 关键功能 |
|---------|------|----------|
| **AudioService** | 音频编解码、录音/播放管理 | AFE配置、编码/解码、音频事件处理 |
| **EventService** | 事件分发与订阅 | 事件注册、发布、订阅管理 |
| **NetService** | 网络连接管理 | WiFi、TCP/UDP、WebSocket |
| **PowerService** | 电源管理 | 休眠、唤醒、电量监测 |
| **StorageService** | 存储管理 | 文件系统、分区管理 |

## 三、核心 Service 实现解析

### 1. ServiceManager - 服务管理器

**文件**: [service_manager.cpp](file:///home/jiang/share/esp-brookesia/service/brookesia_service_manager/src/service_manager.cpp)

#### 核心职责
- 管理所有服务的生命周期
- 处理服务间依赖关系
- 提供服务注册和查询接口

#### 关键方法

```cpp
class ServiceManager {
public:
    // 初始化所有服务（按依赖顺序）
    void init();
    
    // 启动所有服务
    void start();
    
    // 停止所有服务（逆序）
    void stop();
    
    // 获取服务实例
    template<typename T>
    std::shared_ptr<T> get_service();
    
    // 注册服务
    void register_service(std::shared_ptr<ServiceBase> service);
};
```

#### 服务依赖管理

```cpp
// 服务依赖关系定义
// AudioService 依赖 EventService 和 NetService
std::map<std::string, std::vector<std::string>> dependencies = {
    {"AudioService", {"EventService", "NetService"}},
    {"NetService", {"EventService"}},
};

// 初始化时按拓扑排序顺序启动
```

### 2. AudioService - 音频服务

**文件**: [service_audio.cpp](file:///home/jiang/share/esp-brookesia/service/brookesia_service_audio/src/service_audio.cpp)

#### 核心职责
- 管理音频编码器（Opus/PCM）
- 处理 AFE 事件（唤醒、VAD）
- 协调音频数据流向

#### 关键组件

```cpp
class Audio {
public:
    // 编码器管理
    std::shared_ptr<AudioEncoder> encoder_;
    
    // AFE 配置
    AudioAFE_Config afe_config_;
    
    // 音频数据回调
    std::function<void(const uint8_t*, size_t)> on_audio_data_;
    
    // 编码器工厂
    enum class EncoderType {
        PCM,
        OPUS,
    };
    
    // 创建编码器
    std::shared_ptr<AudioEncoder> create_encoder(EncoderType type);
};
```

#### AFE 事件处理流程

```cpp
// AFE 事件回调
void afe_event_happened_callback(esp_gmf_afe_evt_t *evt) {
    switch (evt->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START:
            // 唤醒开始事件
            start_afe_wakeup_end_task(afe_config_.wakenet->start_timeout_ms);
            break;
        case ESP_GMF_AFE_EVT_WAKEUP_END:
            // 唤醒结束事件
            stop_afe_wakeup_end_task();
            break;
        case ESP_GMF_AFE_EVT_VAD_START:
            // VAD 开始事件
            break;
        case ESP_GMF_AFE_EVT_VAD_END:
            // VAD 结束事件
            break;
    }
}
```

#### 音频数据流程

```
麦克风 → HAL录音接口 → AudioService → 编码器 → 网络传输 → 服务器
     ↑                                                    │
     └───────────────── 唤醒词检测 ←──────────────────────┘
```

### 3. EventService - 事件服务

**文件**: [service_event.cpp](file:///home/jiang/share/esp-brookesia/service/brookesia_service_event/src/service_event.cpp)

#### 核心职责
- 提供事件发布/订阅机制
- 管理事件回调函数
- 支持事件过滤和优先级

#### 关键方法

```cpp
class EventService {
public:
    // 订阅事件
    template<typename T>
    Subscription subscribe(EventId id, std::function<void(const T&)> callback);
    
    // 发布事件
    template<typename T>
    void publish(EventId id, const T& data);
    
    // 取消订阅
    void unsubscribe(Subscription sub);
};
```

#### 事件类型

```cpp
enum class EventId {
    // 系统事件
    SystemBoot,
    SystemShutdown,
    
    // 网络事件
    WiFiConnected,
    WiFiDisconnected,
    
    // 音频事件
    AudioWakeup,
    AudioRecordingStart,
    AudioRecordingEnd,
    
    // Agent 事件
    AgentWake,
    AgentSleep,
    AgentError,
};
```

## 四、Service 通信机制

### 1. 函数调用方式

#### 同步调用

```cpp
// Audio Service 中设置 AFE 配置
auto result = AudioHelper::call_function_sync(
    AudioHelper::FunctionId::SetAFE_Config,
    BROOKESIA_DESCRIBE_TO_JSON(afe_config).as_object()
);
```

#### 异步调用

```cpp
// 异步调用并设置回调
AudioHelper::call_function_async(
    AudioHelper::FunctionId::StartRecording,
    json::object(),
    [](const std::expected<void, std::string>& result) {
        if (result) {
            // 成功处理
        } else {
            // 失败处理
        }
    }
);
```

### 2. 事件订阅方式

```cpp
// 订阅唤醒事件
event_subscription_ = EventHelper::subscribe(
    EventHelper::EventId::AudioWakeup,
    [this](const EventHelper::AudioWakeupEvent& event) {
        on_wakeup();
    }
);
```

## 五、Service 生命周期

### 完整生命周期

```
                    ┌──────────────┐
                    │   创建服务    │
                    └──────┬───────┘
                           │
                           ▼
                    ┌────────────────┐
                    │  ServiceManager│
                    │    init()      │
                    └──────┬─────────┘
                           │
         ┌─────────────────┼─────────────────┐
         ▼                 ▼                 ▼
    ┌──────────┐     ┌──────────┐     ┌──────────┐
    │ Audio    │     │  Event   │     │   Net    │
    │ Service  │     │ Service  │     │ Service  │
    │  init()  │     │  init()  │     │  init()  │
    └────┬─────┘     └────┬─────┘     └────┬─────┘
         │                │                │
         └────────────────┼────────────────┘
                          │
                          ▼
                    ┌────────────────┐
                    │  ServiceManager│
                    │    start()     │
                    └──────┬─────────┘
                           │
         ┌─────────────────┼─────────────────┐
         ▼                 ▼                 ▼
    ┌──────────┐     ┌──────────┐     ┌──────────┐
    │ Audio    │     │  Event   │     │   Net    │
    │ Service  │     │ Service  │     │ Service  │
    │  start() │     │  start() │     │  start() │
    └────┬─────┘     └────┬─────┘     └────┬─────┘
         │                │                │
         └────────────────┼────────────────┘
                          │
                          ▼ (运行中)
                          │
                    ┌────────────────┐
                    │  ServiceManager│
                    │     stop()     │
                    └──────┬─────────┘
                           │
         ┌─────────────────┼─────────────────┐
         ▼                 ▼                 ▼
    ┌──────────┐     ┌──────────┐     ┌──────────┐
    │ Audio    │     │  Event   │     │   Net    │
    │ Service  │     │ Service  │     │ Service  │
    │  stop()  │     │  stop()  │     │  stop()  │
    └────┬─────┘     └────┬─────┘     └────┬─────┘
         │                │                │
         └────────────────┼────────────────┘
                          │
                          ▼
                    ┌──────────────┐
                    │   销毁服务    │
                    └──────────────┘
```

### 生命周期回调

```cpp
class ServiceBase {
public:
    virtual ~ServiceBase() = default;
    
    // 初始化（配置资源）
    virtual std::expected<void, std::string> init() = 0;
    
    // 启动（开始服务）
    virtual std::expected<void, std::string> start() = 0;
    
    // 停止（暂停服务）
    virtual void stop() = 0;
    
    // 获取服务名称
    virtual const char* get_name() const = 0;
    
    // 获取依赖服务列表
    virtual std::vector<std::string> get_dependencies() const { return {}; }
};
```

## 六、Service 设计优势

| 设计特点 | 优势 |
|----------|------|
| **模块化** | 每个服务职责单一，易于维护和测试 |
| **松耦合** | 通过事件和函数调用进行通信，减少直接依赖 |
| **可扩展** | 新增服务只需实现 `ServiceBase` 接口 |
| **生命周期管理** | 统一的初始化/启动/停止流程 |
| **依赖管理** | 自动处理服务间依赖关系 |

## 七、实际调用示例

### 示例1：初始化服务管理器

```cpp
int main() {
    auto& service_manager = ServiceManager::get_instance();
    
    // 初始化所有服务（按依赖顺序）
    auto result = service_manager.init();
    if (!result) {
        ESP_LOGE(TAG, "Service manager init failed: %s", result.error().c_str());
        return -1;
    }
    
    // 启动所有服务
    result = service_manager.start();
    if (!result) {
        ESP_LOGE(TAG, "Service manager start failed: %s", result.error().c_str());
        return -1;
    }
    
    // 运行主循环
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
```

### 示例2：使用 Audio Service

```cpp
// 获取 Audio Service
auto audio_service = ServiceManager::get_instance().get_service<Audio>();

// 配置 AFE
AudioHelper::AFE_Config afe_config{
    .vad = AudioHelper::AFE_VAD_Config{},
    .wakenet = AudioHelper::AFE_WakeNetConfig{
        .model_partition_label = "model",
        .mn_language = "cn",
        .start_timeout_ms = 30000,
        .end_timeout_ms = 10000,
    },
};

// 调用同步函数
auto result = AudioHelper::call_function_sync(
    AudioHelper::FunctionId::SetAFE_Config,
    BROOKESIA_DESCRIBE_TO_JSON(afe_config).as_object()
);
```

## 总结

Service 层是 Brookesia 框架的**核心基础设施层**，通过：

1. **ServiceManager** 统一管理服务生命周期和依赖关系
2. **各 Service** 实现具体业务功能（音频、事件、网络等）
3. **函数调用和事件机制**实现服务间通信

这种设计实现了**高内聚低耦合**，使得系统易于扩展和维护。