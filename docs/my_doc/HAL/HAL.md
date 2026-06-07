让我搜索代码库中 HAL 录音相关的接口定义和上层调用关系。

          
根据代码分析，我来为你解释**上层如何通过 HAL 调用录音 API**：

## 整体架构

```
┌──────────────────────────────────────────────────────────────────────┐
│                        上层业务 / Agent                               │
└──────────────────────────────────┬───────────────────────────────────┘
                                   │ 调用 Audio Service API
                                   ▼
┌──────────────────────────────────────────────────────────────────────┐
│                    Audio Service (service_audio)                     │
│  - 编码器管理 (Opus/PCM)                                              │
│  - AFE 事件处理 (WakeNet/VAD)                                         │
│  - 音频数据转发                                                       │
└──────────────────────────────────┬───────────────────────────────────┘
                                   │ 调用 HAL 抽象接口
                                   ▼
┌──────────────────────────────────────────────────────────────────────┐
│                 HAL Interface (codec_recorder.hpp)                   │
│                 AudioCodecRecorderIface (抽象基类)                    │
│  - open() / close()                                                  │
│  - read_data()                                                       │
│  - get_info() / set_gain()                                           │
└──────────────────────────────────┬───────────────────────────────────┘
                                   │ 由适配层实现
                                   ▼
┌──────────────────────────────────────────────────────────────────────┐
│              HAL Adaptor (codec_recorder_impl.cpp)                   │
│              AudioCodecRecorderImpl (具体实现)                        │
│  - 调用 esp_board_manager / audio_codec 驱动                          │
└──────────────────────────────────┬───────────────────────────────────┘
                                   │ 调用平台驱动
                                   ▼
┌──────────────────────────────────────────────────────────────────────┐
│                    ESP-ADF / Board Manager                            
│                    (Audio ADC/DMA 驱动)                               │
└──────────────────────────────────────────────────────────────────────┘
```

## 关键接口定义

**文件**: [codec_recorder.hpp](file:///home/jiang/share/esp-brookesia/hal/brookesia_hal_interface/include/brookesia/hal_interface/interfaces/audio/codec_recorder.hpp)

```cpp
class AudioCodecRecorderIface: public Interface {
public:
    static constexpr const char *NAME = "AudioCodecRecorder";  // 接口名称

    struct Info {
        uint8_t bits;              // 采样位宽
        uint8_t channels;          // 声道数
        uint32_t sample_rate;      // 采样率
        std::string mic_layout;    // 麦克风布局
        float general_gain;        // 全局增益
        std::map<uint8_t, float> channel_gains;  // 通道增益
    };

    // 打开录音后端
    virtual bool open() = 0;

    // 关闭录音后端
    virtual void close() = 0;

    // 读取录音数据
    virtual bool read_data(uint8_t *data, size_t size) = 0;

    // 设置增益
    virtual bool set_general_gain(float gain) = 0;
    virtual bool set_channel_gains(const std::map<uint8_t, float> &gains) = 0;

    const Info &get_info() const { return info_; }
};
```

## 上层调用流程

### 1. 获取 HAL 接口

**文件**: [service_audio.cpp#L160-166](file:///home/jiang/share/esp-brookesia/service/brookesia_service_audio/src/service_audio.cpp#L160-L166)

```cpp
// 通过全局接口注册表获取第一个 AudioCodecRecorderIface 实例
auto [recorder_name, recorder_iface] = hal::get_first_interface<hal::AudioCodecRecorderIface>();
BROOKESIA_CHECK_NULL_RETURN(recorder_iface, false, "Failed to get audio recorder interface");

// 打开录音接口
BROOKESIA_CHECK_FALSE_RETURN(recorder_iface->open(), false, "Failed to open audio adc");

// 获取录音能力信息
auto &recorder_info = recorder_iface->get_info();
```

### 2. 读取录音数据

**文件**: [service_audio.cpp#L184-186](file:///home/jiang/share/esp-brookesia/service/brookesia_service_audio/src/service_audio.cpp#L184-L186)

```cpp
// 读取回调函数中调用 read_data
auto result = recorder_iface->read_data(data, size);
if (result) {
    Audio::get_instance().on_recorder_input_data(data, size);  // 传递给编码器
}
```

### 3. 设置增益

```cpp
// 设置全局增益
recorder_iface->set_general_gain(recorder_info.general_gain);

// 设置通道增益
recorder_iface->set_channel_gains(recorder_info.channel_gains);
```

### 4. 关闭接口

```cpp
recorder_iface->close();  // 关闭录音后端
```

## 关键函数说明

| 函数 | 说明 |
|------|------|
| `hal::get_first_interface<T>()` | 从全局接口注册表获取指定类型的第一个接口实例 |
| `hal::get_interfaces<T>()` | 获取所有指定类型的接口实例 |
| `iface->open()` | 打开录音硬件 |
| `iface->close()` | 关闭录音硬件 |
| `iface->read_data(buf, size)` | 读取原始音频数据 (PCM) |
| `iface->get_info()` | 获取录音能力信息（采样率、位宽、声道数等） |
| `iface->set_general_gain()` | 设置输入增益 |

## 数据流

```
麦克风 → ADC → DMA → [read_data()] → Audio Service
                                    ↓
                              编码器 (Opus/PCM)
                                    ↓
                              网络传输 (UDP/WebSocket)
                                    ↓
                              服务器
```

设备初始化流程

应用层启动
    │
    ▼
init_all_devices()          ← 全局设备初始化入口（在 service_manager 启动时调用）
    │
    ├── 执行全局预初始化回调
    │
    └── 遍历 DeviceRegistry 中的所有设备
        │
        ▼
    init_device(device_name)     ← 初始化单个设备
        │
        ▼
    device->init()              ← Device 基类的 init 方法
        │
        ├── 执行设备预初始化回调
        │
        ├── on_init()           ← 【派生类实现】实际初始化逻辑
        │
        └── 注册接口到 InterfaceRegistry

# 接口注册

**HAL 接口注册表实现解析**

设备接口注册到 HAL 接口注册表的过程涉及多个层次，让我为你详细解析。

## 整体架构

```
┌─────────────────────────────────────────────────────────────────────────┐
│                        接口注册架构                                      │
└─────────────────────────────────────────────────────────────────────────┘

    ┌──────────────────┐         注册          ┌─────────────────────────┐
    │   AudioDevice    │ ───────────────────▶  │   InterfaceRegistry    │
    │  (派生类)        │                        │   (全局单例)            │
    └────────┬─────────┘                        └───────────┬───────────┘
             │                                             │
             ▼                                             ▼
    ┌──────────────────┐                        ┌─────────────────────────┐
    │   Device         │                        │   get_interfaces<T>()   │
    │  (基类)          │                        │   get_first_interface<T>()│
    └────────┬─────────┘                        └───────────┬───────────┘
             │                                             │
             │ 调用 on_init()                              │ 上层查询
             ▼                                             ▼
    ┌──────────────────┐                        ┌─────────────────────────┐
    │ interfaces_ map  │                        │   Audio Service         │
    │ (设备内部存储)    │                        │   (使用接口)            │
    └──────────────────┘                        └─────────────────────────┘
```

## 1. Device 基类的接口注册机制

**文件**: [device.cpp](file:///home/jiang/share/esp-brookesia/hal/brookesia_hal_interface/src/device.cpp)

### 核心流程

```cpp
bool Device::init()
{
    // ... 前置检查 ...
    
    // 调用派生类的实际初始化
    BROOKESIA_CHECK_FALSE_RETURN(on_init(), false, "[%1%] Initialization failed", name_);

    // 将设备的所有接口注册到全局接口注册表
    for (const auto &[name, iface] : interfaces_) {
        InterfaceRegistry::get_instance().register_interface(iface, name_, name);
    }

    // ... 后续处理 ...
}
```

### 关键数据结构

| 成员变量 | 类型 | 说明 |
|----------|------|------|
| `interfaces_` | `std::map<std::string, std::shared_ptr<Interface>>` | 设备内部存储的接口列表 |
| `name_` | `std::string` | 设备名称（如 "Audio"） |

## 2. InterfaceRegistry 实现

**文件**: [interface_registry.cpp](file:///home/jiang/share/esp-brookesia/hal/brookesia_hal_interface/src/interface_registry.cpp)

### 注册表结构

```cpp
class InterfaceRegistry {
public:
    // 全局单例
    static InterfaceRegistry &get_instance();

    // 注册接口
    void register_interface(
        std::shared_ptr<Interface> iface, 
        const std::string &device_name, 
        const std::string &interface_name
    );

    // 注销接口
    void unregister_interface(
        const std::string &device_name, 
        const std::string &interface_name
    );

    // 获取所有指定类型的接口
    template<typename T>
    std::vector<std::pair<std::string, std::shared_ptr<T>>> get_interfaces();

    // 获取第一个指定类型的接口
    template<typename T>
    std::pair<std::string, std::shared_ptr<T>> get_first_interface();
};
```

### 注册数据结构

```cpp
// 注册表内部存储结构
struct InterfaceRecord {
    std::shared_ptr<Interface> iface;       // 接口实例
    std::string device_name;                // 所属设备名称
    std::string interface_name;             // 接口名称
};

// 按接口类型分组存储
std::map<std::type_index, std::vector<InterfaceRecord>> registry_;
```

## 3. 接口注册流程详解

以 `AudioDevice` 为例：

### 步骤1：派生类初始化接口

```cpp
// AudioDevice::on_init()
bool AudioDevice::on_init()
{
    // 创建并注册接口到设备内部的 interfaces_ map
    init_codec_player();   // 注册 "Audio:CodecPlayer"
    init_codec_recorder(); // 注册 "Audio:CodecRecorder"
    return true;
}
```

### 步骤2：基类自动注册到全局注册表

```cpp
// Device::init() 中的注册逻辑
for (const auto &[name, iface] : interfaces_) {
    // name: "Audio:CodecPlayer" 或 "Audio:CodecRecorder"
    // iface: AudioCodecPlayerImpl 或 AudioCodecRecorderImpl 实例
    
    InterfaceRegistry::get_instance().register_interface(
        iface,           // 接口实例
        name_,           // 设备名称 "Audio"
        name             // 接口名称 "Audio:CodecPlayer"
    );
}
```

### 步骤3：上层查询接口

```cpp
// Audio Service 中获取录音接口
auto [name, recorder_iface] = hal::get_first_interface<hal::AudioCodecRecorderIface>();

// 获取所有录音接口
auto recorders = hal::get_interfaces<hal::AudioCodecRecorderIface>();
```

## 4. 接口名称规范

| 接口类型 | 设备名称 | 接口名称 |
|----------|----------|----------|
| 播放接口 | "Audio" | "Audio:CodecPlayer" |
| 录音接口 | "Audio" | "Audio:CodecRecorder" |

## 5. 接口发现机制

### 类型安全查询

```cpp
template<typename T>
std::vector<std::pair<std::string, std::shared_ptr<T>>> InterfaceRegistry::get_interfaces()
{
    // 使用 type_index 作为键查找
    auto it = registry_.find(std::type_index(typeid(T)));
    if (it == registry_.end()) {
        return {};
    }

    // 动态类型转换并返回
    std::vector<std::pair<std::string, std::shared_ptr<T>>> result;
    for (const auto &record : it->second) {
        auto iface = std::dynamic_pointer_cast<T>(record.iface);
        if (iface) {
            result.emplace_back(record.interface_name, iface);
        }
    }
    return result;
}
```

## 6. 完整调用链

```
应用层启动
    │
    ▼
init_all_devices()           ← 全局设备初始化
    │
    └── 遍历所有设备
        │
        ▼
    device->init()           ← Device::init()
        │
        ├── on_init()        ← AudioDevice::on_init()
        │       │
        │       ├── init_codec_player()   → interfaces_.emplace("Audio:CodecPlayer", ...)
        │       └── init_codec_recorder() → interfaces_.emplace("Audio:CodecRecorder", ...)
        │
        └── for each interface in interfaces_
                │
                ▼
            InterfaceRegistry::register_interface()
                │
                ▼
            registry_[type_index].push_back(InterfaceRecord)
                    │
                    │ 上层查询
                    ▼
            get_first_interface<AudioCodecRecorderIface>()
                    │
                    ▼
            返回接口实例给 Audio Service
```

## 7. 设计优势

| 设计特点 | 优势 |
|----------|------|
| **单例注册表** | 全局唯一，易于访问 |
| **类型安全** | 使用 `dynamic_pointer_cast` 确保类型正确 |
| **解耦性** | 设备实现与接口使用完全分离 |
| **可扩展性** | 新增设备/接口无需修改上层代码 |
| **多设备支持** | 同一类型接口可注册多个实例 |
