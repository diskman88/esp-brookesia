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