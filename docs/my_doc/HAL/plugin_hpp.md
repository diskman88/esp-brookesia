filePath: /home/jiang/share/esp-brookesia/utils/brookesia_lib_utils/include/brookesia/lib_utils/plugin.hpp
          
**`PluginRegistry` 类详细解释**

这是一个**线程安全的通用插件注册表模板类**，用于管理命名插件工厂和缓存实例。

## 一、类结构

### 核心数据结构

```cpp
template <typename T>
struct PluginInfo {
    std::function<std::shared_ptr<T>()> factory;  // 工厂函数，用于延迟创建实例
    std::shared_ptr<T> instance = nullptr;        // 缓存的实例（按需创建）
};
```

### 私有成员

| 成员 | 类型 | 说明 |
|------|------|------|
| `get_plugins()` | 静态函数 | 返回 `std::map<std::string, PluginInfoType>` 静态变量，存储所有插件 |
| `get_mutex()` | 静态函数 | 返回 `std::recursive_mutex`，保证线程安全 |

### 设计特点

1. **静态存储**：插件信息存储在静态变量中，生命周期贯穿整个程序
2. **递归互斥锁**：允许同一线程多次获取锁（用于嵌套调用）
3. **延迟实例化**：只有在调用 `get_instance()` 时才创建实例

## 二、核心方法详解

### 1. `get_instance(name)` - 获取插件实例

```cpp
static std::shared_ptr<T> get_instance(const std::string &name)
{
    std::lock_guard<std::recursive_mutex> lock(get_mutex());
    auto it = get_plugins().find(name);
    if (it == get_plugins().end()) {
        return nullptr;
    }
    auto &plugin = it->second;
    // 返回缓存的实例（如果存在）
    if (plugin.instance) {
        return plugin.instance;
    }
    // 通过工厂函数创建新实例并缓存
    if (plugin.factory) {
        plugin.instance = plugin.factory();
        return plugin.instance;
    }
    return nullptr;
}
```

**逻辑流程**：
1. 获取互斥锁
2. 查找插件名称
3. 如果缓存实例存在，直接返回
4. 如果工厂函数存在，调用工厂创建实例并缓存
5. 返回实例或 nullptr

### 2. `get_all_instances()` - 获取所有插件实例

```cpp
static std::map<std::string, std::shared_ptr<T>> get_all_instances()
{
    std::lock_guard<std::recursive_mutex> lock(get_mutex());
    std::map<std::string, std::shared_ptr<T>> instances;
    for (auto &[name, plugin] : get_plugins()) {
        instances[name] = get_instance(name);  // 按需创建
    }
    return instances;
}
```

### 3. `register_plugin<PluginType>(name, factory)` - 注册插件

```cpp
template <typename PluginType>
static void register_plugin(const std::string &name, FactoryFunc factory)
{
    static_assert(std::is_base_of_v<T, PluginType>, "PluginType must inherit from base type T");
    
    std::lock_guard<std::recursive_mutex> lock(get_mutex());
    get_plugins().try_emplace(name, std::move(factory));  // 已存在则跳过
}
```

**特点**：
- 使用 `try_emplace`，如果名称已存在则保持原有注册不变
- 编译期检查类型继承关系

### 4. `release_instance(name)` - 释放缓存实例

```cpp
static void release_instance(const std::string &name)
{
    std::lock_guard<std::recursive_mutex> lock(get_mutex());
    auto it = get_plugins().find(name);
    if (it != get_plugins().end() && it->second.instance) {
        it->second.instance.reset();  // 仅释放实例，保留工厂
    }
}
```

**注意**：只释放缓存实例，工厂函数仍保留，可重新创建实例。

### 5. `remove_plugin(name)` - 移除插件注册

```cpp
static void remove_plugin(const std::string &name)
{
    std::lock_guard<std::recursive_mutex> lock(get_mutex());
    get_plugins().erase(name);  // 完全移除，包括工厂和实例
}
```

## 三、注册宏详解

### 1. `BROOKESIA_PLUGIN_REGISTER_PRE_MAIN_FUNCTION`

在 `main()` 之前自动执行注册函数：

```cpp
#define BROOKESIA_PLUGIN_REGISTER_PRE_MAIN_FUNCTION(symbol_name, function) \
    namespace { \
        struct _plugin_pre_main_helper_XXX { \
            _plugin_pre_main_helper_XXX() { (function)(); } \
        }; \
        static _plugin_pre_main_helper_XXX _plugin_pre_main_instance_XXX; \
    } \
    BROOKESIA_PLUGIN_CREATE_SYMBOL(symbol_name, _plugin_pre_main_instance_XXX)
```

**原理**：利用 C++ 静态初始化机制，在程序启动时自动调用构造函数。

### 2. `BROOKESIA_PLUGIN_REGISTER`

使用 `std::make_shared` 注册插件：

```cpp
#define BROOKESIA_PLUGIN_REGISTER(BaseType, PluginType, name, ...) \
    BROOKESIA_PLUGIN_REGISTER_WITH_CONSTRUCTOR(BaseType, PluginType, name, []() {  \
        return std::make_shared<PluginType>(__VA_ARGS__); \
    }, _PluginType##_symbol_XXX)
```

**使用示例**：
```cpp
BROOKESIA_PLUGIN_REGISTER(Device, AudioDevice, "Audio");
BROOKESIA_PLUGIN_REGISTER(Device, AudioDevice, "Audio", arg1, arg2);
```

### 3. `BROOKESIA_PLUGIN_REGISTER_SINGLETON`

注册单例对象：

```cpp
#define BROOKESIA_PLUGIN_REGISTER_SINGLETON(BaseType, PluginType, name, instance_expr) \
    BROOKESIA_PLUGIN_REGISTER_WITH_CONSTRUCTOR(BaseType, PluginType, name, ([]() -> std::shared_ptr<BaseType> { \
        auto& instance = (instance_expr); \
        return std::shared_ptr<BaseType>( \
            static_cast<BaseType*>(std::addressof(instance)), \
            [](BaseType*) { /* no-op deleter */ }  // 不删除单例
        ); \
    }), _PluginType##_symbol_XXX)
```

**关键设计**：使用空删除器，防止 `shared_ptr` 销毁单例对象。

## 四、在 HAL 中的应用

### 设备注册

```cpp
// audio/device.cpp
BROOKESIA_PLUGIN_REGISTER_SINGLETON_WITH_SYMBOL(
    Device, AudioDevice, AudioDevice::DEVICE_NAME, 
    AudioDevice::get_instance(),
    BROOKESIA_HAL_ADAPTOR_AUDIO_DEVICE_PLUGIN_SYMBOL
);
```

### 接口注册

```cpp
// device.cpp
InterfaceRegistry::get_instance().register_plugin(iface, name);
```

### 获取设备/接口

```cpp
// 获取设备
auto audio_device = DeviceRegistry::get_instance("Audio");

// 获取接口
auto recorder = InterfaceRegistry::get_instance("Audio:CodecRecorder");
```

## 五、设计优势

| 设计特点 | 优势 |
|----------|------|
| **线程安全** | 使用 `recursive_mutex` 保证多线程环境下的安全访问 |
| **延迟实例化** | 只有在真正需要时才创建实例，节省资源 |
| **实例缓存** | 避免重复创建，提升性能 |
| **工厂模式** | 支持灵活的实例创建逻辑 |
| **类型安全** | 编译期检查继承关系 |
| **静态初始化** | 通过宏自动在 `main()` 前注册，无需手动调用 |
| **符号导出** | 通过 `-u` 链接选项确保静态库中的注册代码不被优化掉 |

# 工厂函数（Factory Function）
**工厂函数（Factory Function）** 是一种设计模式，用于创建和返回对象的函数。

## 核心概念

### 定义
工厂函数是一个**专门负责创建对象的函数**，它封装了对象创建的复杂逻辑，返回创建好的对象实例。

### 与普通构造函数的区别

| 特性 | 普通构造函数 | 工厂函数 |
|------|-------------|----------|
| 调用方式 | `new ClassName()` | `factoryFunction()` |
| 返回值 | 隐式返回新对象 | 显式返回对象 |
| 灵活性 | 只能创建固定类型 | 可根据条件创建不同类型 |
| 封装性 | 较弱 | 强（可隐藏创建细节） |

## 在代码库中的应用

### 1. PluginInfo 中的工厂函数

```cpp
struct PluginInfo {
    std::function<std::shared_ptr<T>()> factory;  // 工厂函数类型
    std::shared_ptr<T> instance = nullptr;
};
```

这里 `factory` 是一个函数对象，签名为 `std::function<std::shared_ptr<T>()>`。

### 2. 注册插件时传入工厂函数

```cpp
// 使用 lambda 作为工厂函数
BROOKESIA_PLUGIN_REGISTER(BaseType, PluginType, "my_plugin", []() {
    return std::make_shared<PluginType>();
});
```

### 3. 延迟实例化

```cpp
std::shared_ptr<T> get_instance(const std::string &name) {
    auto &plugin = get_plugins()[name];
    // 只有在需要时才调用工厂函数创建实例
    if (!plugin.instance && plugin.factory) {
        plugin.instance = plugin.factory();  // 调用工厂函数
    }
    return plugin.instance;
}
```

## 工厂函数的优势

### 1. 延迟创建（Lazy Initialization）

```cpp
// 注册时不创建实例
registry.register_plugin("audio", []() { return std::make_shared<AudioDevice>(); });

// 只有在 get_instance 时才真正创建
auto audio = registry.get_instance("audio");  // 此时才调用工厂函数
```

### 2. 隐藏创建细节

```cpp
// 复杂的初始化逻辑被封装在工厂函数中
registry.register_plugin("network", []() {
    auto net = std::make_shared<NetworkManager>();
    net->init();
    net->connect();
    return net;
});
```

### 3. 动态选择类型

```cpp
// 根据条件返回不同类型的对象
std::function<std::shared_ptr<Logger>()> createLogger() {
    if (config.useFileLogger) {
        return []() { return std::make_shared<FileLogger>(); };
    } else {
        return []() { return std::make_shared<ConsoleLogger>(); };
    }
}
```

## 实际示例

### 示例1：注册单例

```cpp
BROOKESIA_PLUGIN_REGISTER_SINGLETON(Device, AudioDevice, "Audio", 
    AudioDevice::get_instance()
);
// 工厂函数返回单例引用，使用空删除器防止销毁
```

### 示例2：带参数的工厂

```cpp
BROOKESIA_PLUGIN_REGISTER(BaseService, MyService, "my_service", arg1, arg2);
// 展开后相当于
[]() { return std::make_shared<MyService>(arg1, arg2); }
```

## 总结

**工厂函数的核心价值**：
- **解耦**：对象创建与使用分离
- **灵活**：支持延迟创建、条件创建、复杂初始化
- **封装**：隐藏对象创建的复杂性
- **可扩展**：轻松替换或扩展创建逻辑

在 `PluginRegistry` 中，工厂函数是实现**插件化架构**的关键，允许在运行时动态注册和创建组件。

# PluginInfo 模板结构体

## 设计目的

这个 `PluginInfo` 模板结构体用于管理**可延迟实例化的插件对象**。它解决了一个关键问题：如何在不立即创建对象的情况下，保存"将来如何创建这个对象"的配方。

## 成员变量详解

### 1. `factory` - 工厂函数
```cpp
std::function<std::shared_ptr<T>()> factory;
```

- **作用**：存储一个**创建对象的方法**，而不是对象本身
- **类型**：一个可调用对象，调用后返回 `std::shared_ptr<T>`
- **延迟创建**：只有在真正需要时才调用这个函数创建实例
- **灵活性**：可以是普通函数、Lambda表达式、bind表达式等

**典型使用场景**：
```cpp
// 注册时只保存工厂函数，不创建对象
PluginInfo<StatusLedIface> info;
info.factory = []() -> std::shared_ptr<StatusLedIface> {
    // 这里才真正创建硬件对象
    return std::make_shared<MyLedDriver>();
};
```

### 2. `instance` - 缓存的实例
```cpp
std::shared_ptr<T> instance = nullptr;
```

- **作用**：缓存已创建的实例，实现**单例模式**
- **初始值**：`nullptr`，表示尚未创建
- **按需创建**：第一次调用时通过 `factory` 创建，后续直接返回缓存的实例

## 工作流程

典型的"获取插件"流程如下：

```cpp
template<typename T>
std::shared_ptr<T> get_plugin() {
    // 1. 从全局注册表中查找对应类型的PluginInfo
    auto& plugin_info = registry.get<T>();
    
    // 2. 检查是否已有缓存的实例
    if (!plugin_info.instance) {
        // 3. 没有实例，调用factory工厂函数创建
        plugin_info.instance = plugin_info.factory();
    }
    
    // 4. 返回缓存的实例
    return plugin_info.instance;
}
```

## 实际应用示例

### 注册阶段（通常在系统启动时）
```cpp
// 某个硬件适配器初始化时注册
void register_status_led_plugin() {
    PluginInfo<StatusLedIface> info;
    
    // 保存lambda工厂函数，但此时不创建实例
    info.factory = []() -> std::shared_ptr<StatusLedIface> {
        ESP_LOGI("HAL", "Actually creating StatusLed instance now");
        auto led = std::make_shared<BoardLEDDriver>();
        led->init();  // 真实硬件初始化
        return led;
    };
    
    // 注册到全局管理器
    plugin_manager.register_plugin<StatusLedIface>(info);
}
```

### 使用阶段（上层业务代码）
```cpp
void app_main() {
    // 第一次调用get_interface，触发实例创建
    auto led = get_interface<StatusLedIface>();  
    // 输出：Actually creating StatusLed instance now
    
    led->start_blink();  // 使用实例
    
    // 第二次调用，直接返回缓存的实例，不再创建
    auto led2 = get_interface<StatusLedIface>();
    // 没有日志输出，直接返回同一个实例
    
    // led和led2指向同一个对象
    assert(led == led2);
}
```

## 关键优势

### 1. **延迟加载 (Lazy Loading)**
- 注册时只是"登记"了创建方法，不消耗资源
- 只有在业务代码真正需要时才创建硬件对象
- 避免启动时创建所有可能用不到的硬件驱动

### 2. **单例保证**
- 确保每种插件类型只存在一个实例
- 避免了重复初始化和资源浪费

### 3. **类型安全**
- 模板参数 `T` 保证了工厂函数返回的类型与插件类型一致
- 编译期类型检查

### 4. **生命周期管理**
- 使用 `std::shared_ptr` 自动管理内存
- 多个模块可以共享同一个插件实例

## 与HAL框架的配合

在 `brookesia_hal_interface` 的完整上下文中：

```cpp
// 全局插件注册表
class PluginRegistry {
    std::unordered_map<std::type_index, PluginInfoBase> plugins;
    
    template<typename T>
    void register_plugin(PluginInfo<T> info) {
        plugins[typeid(T)] = std::move(info);
    }
    
    template<typename T>
    std::shared_ptr<T> get() {
        auto& info = dynamic_cast<PluginInfo<T>&>(plugins[typeid(T)]);
        if (!info.instance) {
            info.instance = info.factory();  // 延迟创建
        }
        return info.instance;
    }
};
```

**宏简化注册**：
```cpp
// 框架提供的便捷宏
#define BROOKESIA_PLUGIN_REGISTER(iface, impl_class, name) \
    static PluginInfo<iface> plugin_info_##name = { \
        .factory = []() { return std::make_shared<impl_class>(); } \
    }; \
    __attribute__((constructor)) void register_plugin_##name() { \
        PluginRegistry::instance().register_plugin<iface>(plugin_info_##name); \
    }
```

## 总结

`PluginInfo` 结构体实现了**注册-解析-延迟创建**的设计模式：
- **注册时**：只保存"如何创建"的工厂函数
- **首次获取时**：调用工厂函数创建实例并缓存
- **后续获取**：直接返回缓存的单例实例

这种设计在嵌入式系统中特别有价值，因为它允许系统：
1. 声明所有支持的硬件能力（注册阶段）
2. 只在需要时初始化实际硬件（延迟阶段）
3. 避免重复初始化和资源浪费（单例阶段）

这种机制是ESP-Brookesia实现"硬件抽象"和"运行时可配置"的关键技术之一。