# 1 brookesia_service_helper 详解

## 1.1  📋 模块概述

**service_helper** 是一个**代码生成工具库**，用于**自动生成服务层的 Schema 定义和宏**，简化服务开发。

### 1.1.1  核心功能

```
┌─────────────────────────────────────────────────────────┐
│              service_helper 核心功能                     │
├─────────────────────────────────────────────────────────┤
│                                                         │
│  1. Schema 定义生成                                      │
│     ├─ 自动生成 FunctionSchema                           │
│     ├─ 自动生成 EventSchema                              │
│     └─ 自动生成 FunctionId / EventId 枚举                 │         
│                                                         │
│  2. 宏生成                                               │
│     ├─ BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0          │
│     ├─ BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1          │
│     └─ BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2          │
│                                                         │
│  3. 类型检查                                             │
│     ├─ 参数类型验证                                       │
│     ├─ 返回值类型验证                                     │
│     └─ 编译期检查                                         │
│                                                         │
└─────────────────────────────────────────────────────────┘
```

## 1.2  🏗️ 架构设计

### 1.2.1  CRTP 模式（Curiously Recurring Template Pattern）

```cpp
// Base 是模板基类，使用 CRTP 模式
template <typename Derived>
class Base {
public:
    static std::string_view get_name() {
        return Derived::get_name();
    }
};

// 具体的 Helper 类
class Audio : public Base<Audio> {
public:
    static std::string_view get_name() {
        return "audio_service";
    }
};
```

### 1.2.2  设计模式图解

```
┌─────────────────────────────────────────────────────────┐
│                     CRTP 模式                            │
├─────────────────────────────────────────────────────────┤
│                                                         │
│  ┌──────────────────────────────────────────────────┐   │
│  │  Base<Derived> (模板基类)                         │   │
│  │  ├─ get_name()  // 调用 Derived::get_name()       │  │
│  │  ├─ get_function_schema()                        │   │
│  │  ├─ get_event_schema()                           │   │
│  │  └─ call_function_async()                        │   │
│  └──────────────────────────────────────────────────┘   │
│                         ↑                               │
│                        继承                              │
│                         ↓                               │
│  ┌──────────────────────────────────────────────────┐   │
│  │  Audio : Base<Audio>                             │   │
│  │  ├─ get_name() → "audio_service"                 │   │
│  │  ├─ FunctionId 枚举                              │   │
│  │  ├─ EventId 枚举                                 │   │
│  │  └─ get_function_schemas()                       │   │
│  └──────────────────────────────────────────────────┘   │
│                                                         │
│  ┌──────────────────────────────────────────────────┐  │
│  │  Device : Base<Device>                          │  │
│  │  ├─ get_name() → "device_service"              │  │
│  │  ├─ FunctionId 枚举                            │  │
│  │  ├─ EventId 枚举                               │  │
│  │  └─ get_function_schemas()                     │  │
│  └──────────────────────────────────────────────────┘  │
│                                                          │
└─────────────────────────────────────────────────────────┘
```

## 1.3  📁 模块结构

```
service_helper/
├── include/brookesia/service_helper/
│   ├── base.hpp          # Base 模板类
│   ├── audio.hpp         # Audio Helper
│   ├── device.hpp        # Device Helper
│   ├── wifi.hpp          # WiFi Helper
│   ├── nvs.hpp           # NVS Helper
│   ├── sntp.hpp          # SNTP Helper
│   ├── video.hpp         # Video Helper
│   ├── expression/
│   │   └── emote.hpp     # Emote Helper
│   └── service_helper.hpp # 统一头文件
```

## 1.4  💡 核心组件详解

### 1.4.1  Base<Derived> 模板类

#### 1.4.1.1 功能

- 提供通用的服务调用接口
- 自动生成 Schema 查找方法
- 提供类型安全的函数调用

#### 1.4.1.2  核心方法

```cpp
template <typename Derived>
class Base {
public:
    // 获取服务名称
    static std::string_view get_name() {
        return Derived::get_name();
    }
    
    // 获取函数 Schema
    template <typename FunctionIdType>
    static const FunctionSchema* get_function_schema(FunctionIdType function_id);
    
    // 获取事件 Schema
    template <typename EventIdType>
    static const EventSchema* get_event_schema(EventIdType event_id);
    
    // 检查服务是否可用
    static bool is_available();
    
    // 检查服务是否运行中
    static bool is_running();
    
    // 调用函数（异步）
    template <typename... Args>
    static void call_function_async(FunctionIdType function_id, Args&&... args);
    
    // 调用函数（同步）
    template <typename... Args>
    static auto call_function_sync(FunctionIdType function_id, Args&&... args);
};
```

### 1.4.2  Audio Helper

#### 1.4.2.1 功能定义

```cpp
class Audio : public Base<Audio> {
public:
    // 函数 ID 枚举
    enum class FunctionId {
        SetPlaybackConfig,      // 设置播放配置
        SetEncoderStaticConfig, // 设置编码器静态配置
        SetDecoderStaticConfig, // 设置解码器静态配置
        SetAFE_Config,         // 设置 AFE 配置
        GetAFE_WakeWords,      // 获取唤醒词
        PauseAFE_WakeupEnd,    // 暂停唤醒
        ResumeAFE_WakeupEnd,   // 恢复唤醒
        PlayUrl,               // 播放 URL
        PlayUrls,              // 播放多个 URL
        PlayControl,           // 播放控制
        SetVolume,             // 设置音量
        GetVolume,             // 获取音量
        SetMute,               // 设置静音
        StartEncoder,          // 启动编码器
        StopEncoder,           // 停止编码器
        PauseEncoder,          // 暂停编码器
        ResumeEncoder,         // 恢复编码器
        StartDecoder,          // 启动解码器
        StopDecoder,           // 停止解码器
        FeedDecoderData,       // 喂数据给解码器
        ResetData,             // 重置数据
        Max,
    };
    
    // 事件 ID 枚举
    enum class EventId {
        PlayStateChanged,      // 播放状态改变
        PlayFinished,          // 播放完成
        EncoderStateChanged,   // 编码器状态改变
        DecoderStateChanged,   // 解码器状态改变
        AFE_WakeWordDetected, // 唤醒词检测到
        AFE_VAD_SpeechStart,   // VAD 检测到语音开始
        AFE_VAD_SpeechEnd,     // VAD 检测到语音结束
        Max,
    };
};
```

#### 1.4.2.2 配置类型

```cpp
// 播放配置
struct PlaybackConfig {
    ThreadConfig player_task;        // 播放任务配置
    MixerGainConfig mixer_gain;      // 混音增益配置
};

// 编码器配置
struct EncoderStaticConfig {
    ThreadConfig recorder_task;      // 录音任务配置
    ThreadConfig fetcher_task;       // 数据获取任务配置
};

struct EncoderDynamicConfig {
    CodecFormat type;                // 编码格式
    CodecGeneralConfig general;      // 通用配置
    EncoderExtraConfigOpus opus;    // Opus 特定配置
    uint32_t fetch_interval_ms;     // 获取间隔
    uint32_t fetch_data_size;        // 获取数据大小
};

// 解码器配置
struct DecoderStaticConfig {
    ThreadConfig feeder_task;        // 数据供给任务配置
    MixerGainConfig mixer_gain;      // 混音增益配置
};

struct DecoderDynamicConfig {
    CodecFormat type;                // 解码格式
    CodecGeneralConfig general;       // 通用配置
};

// AFE 配置
struct AFE_Config {
    AFE_WakeNetConfig wake_net;      // 唤醒网络配置
    AFE_VAD_Config vad;              // VAD 配置
};
```

### 1.4.3  Device Helper

```cpp
class Device : public Base<Device> {
public:
    enum class FunctionId {
        GetCapabilities,                     // 获取设备能力
        GetBoardInfo,                        // 获取板级信息
        SetDisplayBacklightBrightness,        // 设置屏幕亮度
        GetDisplayBacklightBrightness,        // 获取屏幕亮度
        SetDisplayBacklightOnOff,             // 设置屏幕开关
        GetDisplayBacklightOnOff,             // 获取屏幕开关状态
        SetAudioPlayerVolume,                 // 设置音频音量
        GetAudioPlayerVolume,                 // 获取音频音量
        SetAudioPlayerMute,                   // 设置音频静音
        GetAudioPlayerMute,                   // 获取音频静音状态
        GetStorageFileSystems,                // 获取文件系统列表
        GetStorageFileSystemCapacity,         // 获取文件系统容量
        GetPowerBatteryInfo,                  // 获取电池信息
        GetPowerBatteryState,                 // 获取电池状态
        GetPowerBatteryChargeConfig,          // 获取充电配置
        SetPowerBatteryChargeConfig,          // 设置充电配置
        SetPowerBatteryChargingEnabled,       // 设置充电开关
        ResetData,                            // 重置数据
        Max,
    };
    
    enum class EventId {
        DisplayBacklightBrightnessChanged,   // 亮度改变
        DisplayBacklightOnOffChanged,         // 屏幕开关改变
        AudioPlayerVolumeChanged,             // 音量改变
        AudioPlayerMuteChanged,               // 静音状态改变
        PowerBatteryStateChanged,             // 电池状态改变
        Max,
    };
};
```

### 1.4.4  其他 Helper

| Helper | 功能 | 主要函数 |
|--------|------|---------|
| **WiFi** | WiFi 控制 | 连接、断开、扫描、状态 |
| **NVS** | 非易失存储 | 读取、写入、删除 |
| **SNTP** | 网络时间同步 | 同步时间、获取时间 |
| **Video** | 视频编解码 | 编码、解码、配置 |
| **Emote** | 表情动画 | 播放、停止、配置 |

## 1.5  🔧 宏机制详解

### 1.5.1  **函数处理器宏**

```cpp
// 宏定义（简化版本）
#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(Helper, FunctionIdType, Expr) \
    { \
        BROOKESIA_DESCRIBE_ENUM_TO_STR(FunctionIdType), \
        [service](const FunctionParameterMap &params) -> FunctionResult { \
            Helper::FunctionIdType func_id = Helper::FunctionIdType::FunctionIdType; \
            return Helper::call_function_sync(func_id); \
        } \
    }

#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(Helper, FunctionIdType, ParamType, Expr) \
    { \
        BROOKESIA_DESCRIBE_ENUM_TO_STR(FunctionIdType), \
        [service](const FunctionParameterMap &params) -> FunctionResult { \
            Helper::FunctionIdType func_id = Helper::FunctionIdType::FunctionIdType; \
            ParamType PARAM = std::get<ParamType>(params.at(BROOKESIA_DESCRIBE_ENUM_TO_STR(FunctionIdType))); \
            return Helper::call_function_sync(func_id, PARAM); \
        } \
    }
```

### 1.5.2  **使用示例**

```cpp
ServiceBase::FunctionHandlerMap get_function_handlers() override
{
    return {
        // 无参数函数
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper,
            Helper::FunctionId::GetVolume,
            function_get_volume()
        ),
        
        // 单参数函数
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper,
            Helper::FunctionId::SetVolume,
            double,
            function_set_volume(PARAM)
        ),
        
        // 双参数函数
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2(
            Helper,
            Helper::FunctionId::PlayUrl,
            std::string,
            boost::json::object,
            function_play_url(PARAM1, PARAM2)
        ),
    };
}
```

## 1.6  ** 📊 工作流程

### 1.6.1  **完整的调用流程**

```
┌─────────────────────────────────────────────────────────┐
│                  函数调用完整流程                         │
├─────────────────────────────────────────────────────────┤
│                                                          │
│  1. Schema 定义阶段                                      │
│  ┌──────────────────────────────────────────────────┐  │
│  │ Audio::get_function_schemas()                     │  │
│  │ ├→ FunctionSchema{                               │  │
│  │ │   .name = "set_volume",                        │  │
│  │ │   .parameters = {                              │  │
│  │ │       {"volume", Type::Number, true}           │  │
│  │ │   }                                            │  │
│  │ │}                                               │  │
│  │ └──────────────────────────────────────────────────┘  │
│  └──────────────────────────────────────────────────┘  │
│                         ↓                                │
│  2. 服务初始化阶段                                        │
│  ┌──────────────────────────────────────────────────┐  │
│  │ ServiceBase::init_internal()                     │  │
│  │ ├→ function_registry_->add(schema, handler)     │  │
│  │ └→ event_registry_->add(event_schema)           │  │
│  └──────────────────────────────────────────────────┘  │
│                         ↓                                │
│  3. 函数调用阶段                                         │
│  ┌──────────────────────────────────────────────────┐  │
│  │ Audio::call_function_async(FunctionId::SetVolume, │  │
│  │                            80.0,                  │  │
│  │                            callback)              │  │
│  │ ├→ Audio::is_running() 检查                     │  │
│  │ ├→ Audio::get_function_schema() 查找 Schema     │  │
│  │ └→ ServiceBase::call_function_async()           │  │
│  │     ├→ FunctionRegistry::call()                 │  │
│  │     ├→ 参数验证                                 │  │
│  │     ├→ 调用 handler                             │  │
│  │     └─→ 返回 FunctionResult                     │  │
│  └──────────────────────────────────────────────────┘  │
│                         ↓                                │
│  4. 结果处理阶段                                         │
│  ┌──────────────────────────────────────────────────┐  │
│  │ callback(result)                                 │  │
│  │ ├→ if (result.success)                         │  │
│  │ │   └→ 处理返回数据                             │  │
│  │ └─→ else                                        │  │
│  │     └→ 处理错误                                 │  │
│  └──────────────────────────────────────────────────┘  │
│                                                          │
└─────────────────────────────────────────────────────────┘
```

## 1.7  ** 🎯 service_helper vs 直接实现

### 1.7.1  **对比表**

| 特性 | service_helper | 直接实现 |
|------|---------------|---------|
| **代码量** | 少（自动生成） | 多（手写） |
| **一致性** | 高（统一模式） | 低（易出错） |
| **类型安全** | 强（编译期检查） | 中（运行时检查） |
| **可维护性** | 高（集中管理） | 中（分散） |
| **学习曲线** | 陡（需要理解宏） | 缓（直接实现） |

### 1.7.2  **使用 service_helper 的优势**

```cpp
// ✅ 使用 service_helper（简洁、一致）
ServiceBase::FunctionHandlerMap get_function_handlers() override
{
    return {
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper,
            Helper::FunctionId::SetVolume,
            double,
            function_set_volume(PARAM)
        ),
    };
}

// ❌ 直接实现（繁琐、易出错）
ServiceBase::FunctionHandlerMap get_function_handlers() override
{
    return {
        {
            "SetVolume",
            [this](const FunctionParameterMap &params) -> FunctionResult {
                try {
                    double volume = std::get<double>(params.at("volume"));
                    return function_set_volume(volume);
                } catch (const std::exception &e) {
                    return FunctionResult{
                        .success = false,
                        .error_message = e.what()
                    };
                }
            }
        },
    };
}
```

## 1.8  ** ** 💡 实际应用示例

### 1.8.1  **音频服务配置** 

```cpp
// 使用 Audio Helper 配置 AFE
class MyAudioService : public Audio {
protected:
    // 使用 Helper 的函数
    std::expected<void, std::string> function_set_afe_config(const boost::json::object &config) {
        // 解析配置
        AFE_Config afe_config;
        afe_config.wake_net.mode = config["wake_net_mode"].as_int64();
        afe_config.vad.mode = config["vad_mode"].as_int64();
        
        // 调用底层 HAL
        return hal_afe_->configure(afe_config);
    }
    
    // 发布事件
    void handle_wake_word_detected() {
        publish_event("AFE_WakeWordDetected", {
            {"timestamp", current_time()}
        });
    }
};

// 调用音频服务函数
void setup_audio() {
    // 设置 AFE 配置
    Audio::call_function_sync(
        Audio::FunctionId::SetAFE_Config,
        boost::json::object{
            {"wake_net_mode", 4},
            {"vad_mode", 4}
        },
        Timeout{1000}  // 超时 1 秒
    );
    
    // 获取唤醒词列表
    auto result = Audio::call_function_sync(Audio::FunctionId::GetAFE_WakeWords);
    if (result.success) {
        auto wake_words = result.value();
        // 处理唤醒词列表
    }
}
```

### 1.8.2  **设备服务配置** 

```cpp
// 使用 Device Helper 控制设备
class MyDeviceService : public Device {
protected:
    // 设置音量
    std::expected<void, std::string> function_set_audio_player_volume(double volume) {
        if (volume < 0.0 || volume > 100.0) {
            return std::unexpected("Volume out of range");
        }
        return hal_audio_->set_volume(volume);
    }
    
    // 获取电池信息
    std::expected<boost::json::object, std::string> function_get_power_battery_info() {
        auto info = hal_battery_->get_info();
        return boost::json::object{
            {"level", info.level},
            {"voltage", info.voltage},
            {"temperature", info.temperature},
            {"is_charging", info.is_charging}
        };
    }
};

// 调用设备服务函数
void check_device_status() {
    // 获取电池信息
    Device::call_function_async(
        Device::FunctionId::GetPowerBatteryInfo,
        [](const auto &result) {
            if (result.success) {
                auto info = result.value();
                printf("Battery: %d%%, %.2fV\n",
                    info["level"].as_int64(),
                    info["voltage"].as_double());
            }
        }
    );
    
    // 设置音量
    Device::call_function_sync(
        Device::FunctionId::SetAudioPlayerVolume,
        80.0
    );
}
```

## 1.9  ** ** 🔍 底层机制

### 1.9.1  **类型系统** 

```cpp
// FunctionValueType 枚举
enum class FunctionValueType : uint8_t {
    Null,
    Boolean,
    Number,
    String,
    Array,
    Object,
    Max,
};

// FunctionParameterSchema
struct FunctionParameterSchema {
    std::string name;
    std::string description;
    FunctionValueType type;
    bool is_required = true;
    std::optional<FunctionValue> default_value;
    std::optional<std::string> validator;
};
```

### 1.9.2  **参数验证**

```cpp
// 验证参数类型
bool FunctionParameterSchema::is_compatible_value(const FunctionValue &value) {
    switch (type) {
        case FunctionValueType::Boolean:
            return std::holds_alternative<bool>(value);
        case FunctionValueType::Number:
            return std::holds_alternative<double>(value);
        case FunctionValueType::String:
            return std::holds_alternative<std::string>(value);
        case FunctionValueType::Array:
            return std::holds_alternative<boost::json::array>(value);
        case FunctionValueType::Object:
            return std::holds_alternative<boost::json::object>(value);
        default:
            return false;
    }
}
```

## 1.10  ** ** 🎯 最佳实践

### 1.10.1  **1. 使用 Helper 类定义 Schema**

```cpp
class MyService : public Base<MyService> {
public:
    enum class FunctionId {
        DoSomething,
        Max,
    };
    
    static std::string_view get_name() {
        return "my_service";
    }
    
    static std::vector<FunctionSchema> get_function_schemas() {
        return {
            {
                .name = "DoSomething",
                .description = "Do something",
                .parameters = {
                    {.name = "param1", .type = FunctionValueType::String, .is_required = true},
                    {.name = "param2", .type = FunctionValueType::Number, .is_required = false, .default_value = 0.0}
                },
            },
        };
    }
};
```

### 1.10.2  **2. 使用宏注册 Handler**

```cpp
ServiceBase::FunctionHandlerMap get_function_handlers() override {
    return {
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper,
            Helper::FunctionId::DoSomething,
            std::string,
            function_do_something(PARAM)
        ),
    };
}
```

### 1.10.3  **3. 添加类型安全检查**

```cpp
// 使用编译期断言
static_assert(
    std::is_same_v<FunctionIdType, typename Derived::FunctionId>,
    "FunctionIdType must be Derived::FunctionId"
);
```

## 1.11  ** ** 📚 总结

**service_helper** 是一个强大的代码生成工具，通过以下方式简化服务开发：

- **自动化 Schema 生成**：减少手写代码
- **类型安全**：编译期检查参数类型
- **一致性**：统一的服务定义模式
- **可维护性**：集中管理函数和事件定义
- **易用性**：提供简洁的宏接口

它与 **ServiceManager**、**FunctionRegistry** 等组件紧密配合，共同构建了一个**完整的服务框架**！