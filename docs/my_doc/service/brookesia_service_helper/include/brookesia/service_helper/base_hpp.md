filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_helper/include/brookesia/service_helper/base.hpp
          
# `base.hpp` 详细解析

## 一、文件概述

`base.hpp` 是 `brookesia_service_helper` 的核心基类文件，实现了**CRTP (Curiously Recurring Template Pattern)** 模式，为所有服务助手提供类型安全的函数调用和事件订阅接口。

### 核心特性

| 特性 | 说明 |
|------|------|
| **CRTP 模式** | 编译期静态多态，避免虚函数开销 |
| **类型安全** | 编译期类型检查，运行时类型转换 |
| **零开销抽象** | 模板元编程，无运行时性能损失 |
| **自动参数提取** | 从 EventItemMap 自动提取参数到回调函数 |
| **同步/异步调用** | 支持同步和异步两种函数调用方式 |

---

## 二、设计模式：CRTP

### CRTP 基本结构

```cpp
template <typename Derived>
class Base {
public:
    void interface() {
        // 调用派生类的方法
        static_cast<Derived*>(this)->implementation();
    }
};

class Derived : public Base<Derived> {
public:
    void implementation() {
        // 具体实现
    }
};
```

### 在本文件中的应用

```cpp
template <typename Derived>
class Base {
public:
    static std::string_view get_name() {
        // 调用派生类的静态方法
        return Derived::get_name();
    }
};

class Audio : public Base<Audio> {
public:
    static std::string_view get_name() {
        return "audio";
    }
};
```

### CRTP 的优势

| 优势 | 说明 |
|------|------|
| **编译期多态** | 避免虚函数的运行时开销 |
| **类型安全** | 编译期检查派生类接口 |
| **代码复用** | 基类提供通用实现，派生类只需定义特定方法 |
| **内联优化** | 编译器可以内联所有调用 |

---

## 三、核心概念和类型

### 1. DerivedMeta 概念

```cpp
template <typename T>
concept DerivedMeta = requires {
    typename T::FunctionId;
    std::is_enum_v<typename T::FunctionId>;
    typename T::EventId;
    std::is_enum_v<typename T::EventId>;
    T::get_name();
    T::get_function_schemas();
    T::get_event_schemas();
};
```

**作用**：定义派生类必须满足的约束条件

**约束项**：
- 必须定义 `FunctionId` 枚举类型
- 必须定义 `EventId` 枚举类型
- 必须提供 `get_name()` 静态方法
- 必须提供 `get_function_schemas()` 静态方法
- 必须提供 `get_event_schemas()` 静态方法

### 2. Timeout 类型

```cpp
struct Timeout {
    uint32_t value;
    constexpr explicit Timeout(uint32_t v) : value(v) {}
};
```

**用途**：在参数列表末尾指定超时时间

**使用示例**：
```cpp
// 使用默认超时
call_function_sync(FunctionId::GetValue);

// 自定义超时 500ms
call_function_sync(FunctionId::GetValue, Timeout(500));
```

### 3. IsTimeout 概念

```cpp
template<typename T>
concept IsTimeout = std::is_same_v<std::decay_t<T>, Timeout>;
```

**作用**：编译期检查类型是否为 `Timeout`

**在 `call_function_sync` 中的应用**：
```cpp
constexpr bool has_timeout = IsTimeout<std::tuple_element_t<sizeof...(Args)-1, std::tuple<Args...>>>;
```

### 4. IsFunctionResultHandler 概念

```cpp
template<typename T>
concept IsFunctionResultHandler =
    std::is_constructible_v<ServiceBase::FunctionResultHandler, std::decay_t<T>>;
```

**作用**：检查类型是否可作为函数结果处理器

**支持的类型**：
- `std::function`
- Lambda 表达式
- 函数指针

---

## 四、Base 类公共接口

### 1. 服务查询接口

| 方法 | 功能 | 返回值 |
|------|------|--------|
| `get_name()` | 获取服务名称 | `std::string_view` |
| `is_available()` | 检查服务是否已注册 | `bool` |
| `is_running()` | 检查服务是否正在运行 | `bool` |

**实现示例**：
```cpp
static bool is_available()
{
    static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
    return (ServiceManager::get_instance().get_service(Derived::get_name().data()) != nullptr);
}
```

### 2. Schema 查询接口

| 方法 | 功能 | 返回值 |
|------|------|--------|
| `get_function_schema()` | 根据函数 ID 获取函数 Schema | `const FunctionSchema*` |
| `get_event_schema()` | 根据事件 ID 获取事件 Schema | `const EventSchema*` |

**函数 Schema 查找逻辑**：
```cpp
auto function_schemas = Derived::get_function_schemas();
for (const auto &function_schema : function_schemas) {
    if (function_schema.name == BROOKESIA_DESCRIBE_ENUM_TO_STR(function_id)) {
        return &function_schema;
    }
}
return nullptr;  // 未找到
```

### 3. 同步函数调用接口

```cpp
template <typename ReturnType = void, typename FunctionIdType, typename... Args>
static std::expected<ReturnType, std::string> call_function_sync(
    FunctionIdType function_id, Args && ... args
)
```

**参数说明**：
- `ReturnType`：期望的返回类型（默认为 `void`）
- `FunctionIdType`：函数 ID 类型（枚举）
- `Args...`：函数参数列表，末尾可选 `Timeout`

**返回值**：`std::expected<ReturnType, std::string>` - 成功返回结果，失败返回错误信息

**使用示例**：
```cpp
// 无参数
auto result = AudioHelper::call_function_sync<int>(AudioHelper::FunctionId::GetVolume);

// 带参数
auto result = AudioHelper::call_function_sync(AudioHelper::FunctionId::SetVolume, 50);

// 带超时
auto result = AudioHelper::call_function_sync(AudioHelper::FunctionId::GetVolume, Timeout(1000));
```

**实现流程**：

```mermaid
graph TD
    A[call_function_sync] --> B{参数数量?}
    B -->|0| C[获取服务和Schema]
    B -->|>0| D{最后一个参数是Timeout?}
    D -->|是| E[提取超时时间]
    D -->|否| F[使用默认超时]
    E --> G[打包参数到vector]
    F --> G
    C --> H[调用service->call_function_sync]
    G --> H
    H --> I[process_function_result]
    I --> J[返回std::expected]
```

### 4. 异步函数调用接口

```cpp
template <typename FunctionIdType, typename... Args>
static bool call_function_async(FunctionIdType function_id, Args &&... args)
```

**参数说明**：
- `FunctionIdType`：函数 ID 类型（枚举）
- `Args...`：函数参数列表，末尾可选 `FunctionResultHandler`

**返回值**：`bool` - 调用提交成功返回 `true`，失败返回 `false`

**使用示例**：
```cpp
// 无参数，无回调
AudioHelper::call_function_async(AudioHelper::FunctionId::Stop);

// 带参数，无回调
AudioHelper::call_function_async(AudioHelper::FunctionId::SetVolume, 80);

// 带回调
AudioHelper::call_function_async(AudioHelper::FunctionId::GetVolume, 
    [](FunctionResult &&result) {
        if (result.success) {
            auto volume = std::get_if<int>(&result.data.value());
            printf("Volume: %d\n", *volume);
        }
    });
```

**实现流程**：

```mermaid
graph TD
    A[call_function_async] --> B{参数数量?}
    B -->|0| C[获取服务和Schema]
    B -->|>0| D{最后一个参数是Handler?}
    D -->|是| E[提取Handler]
    D -->|否| F[Handler=nullptr]
    E --> G[打包参数到vector]
    F --> G
    C --> H[调用service->call_function_async]
    G --> H
    H --> I[返回bool]
```

### 5. 事件订阅接口

#### 5.1 原始 SignalSlot 版本

```cpp
template <typename EventIdType>
static EventRegistry::SignalConnection subscribe_event(
    EventIdType event_id, 
    EventRegistry::SignalSlot slot
)
```

**参数说明**：
- `event_id`：事件 ID（枚举）
- `slot`：信号槽函数，签名为 `void(const std::string &event_name, const EventItemMap &event_items)`

**返回值**：`EventRegistry::SignalConnection` - 连接对象（作用域对象，析构时自动取消订阅）

**使用示例**：
```cpp
auto conn = AudioHelper::subscribe_event(AudioHelper::EventId::VolumeChanged,
    [](const std::string &event_name, const EventItemMap &items) {
        auto volume = std::get_if<int>(&items.at("volume"));
        printf("Volume changed to: %d\n", *volume);
    });
```

#### 5.2 自动参数提取版本

```cpp
template <typename EventIdType, typename Callable>
requires (has_event_name_first_param_v<Callable> &&
          !has_event_items_second_param_v<Callable>)
static EventRegistry::SignalConnection subscribe_event(
    EventIdType event_id, 
    Callable &&callback
)
```

**参数说明**：
- `event_id`：事件 ID（枚举）
- `callback`：回调函数，第一个参数为 `event_name`，其余参数按事件 Schema 顺序匹配

**约束条件**：
- 第一个参数必须是 `std::string` 或 `std::string_view`
- 第二个参数不能是 `EventItemMap`

**使用示例**：
```cpp
// 事件有参数：volume (int)
auto conn = AudioHelper::subscribe_event(AudioHelper::EventId::VolumeChanged,
    [](const std::string &event_name, int volume) {
        printf("%s: Volume = %d\n", event_name.c_str(), volume);
    });

// 事件无参数
auto conn = AudioHelper::subscribe_event(AudioHelper::EventId::Ready,
    [](const std::string &event_name) {
        printf("%s triggered!\n", event_name.c_str());
    });
```

**自动参数提取流程**：

```mermaid
graph TD
    A[subscribe_event] --> B[获取事件Schema]
    B --> C[验证参数数量]
    C --> D{参数数量匹配?}
    D -->|否| E[返回空连接]
    D -->|是| F[subscribe_event_impl]
    F --> G[验证参数类型]
    G --> H{参数类型匹配?}
    H -->|否| I[返回空连接]
    H -->|是| J[创建Adapter]
    J --> K[订阅事件]
    K --> L[返回连接对象]
```

---

## 五、类型特征和辅助工具

### 1. 参数类型提取

#### first_param_type

```cpp
template<typename T>
struct first_param_type;

// 函数指针特化
template<typename Ret, typename First, typename... Args>
struct first_param_type<Ret(*)(First, Args...)> {
    using type = First;
};

// const 成员函数特化
template<typename Ret, typename Class, typename First, typename... Args>
struct first_param_type<Ret(Class::*)(First, Args...) const> {
    using type = First;
};
```

**作用**：从可调用对象中提取第一个参数类型

**使用场景**：验证回调函数的第一个参数是否为 `event_name`（字符串类型）

#### second_param_type

```cpp
template<typename T>
struct second_param_type;

// 函数指针特化（至少 2 个参数）
template<typename Ret, typename First, typename Second, typename... Args>
struct second_param_type<Ret(*)(First, Second, Args...)> {
    using type = Second;
};
```

**作用**：从可调用对象中提取第二个参数类型

**使用场景**：验证回调函数的第二个参数是否为 `EventItemMap`

### 2. 参数计数

#### param_count

```cpp
template<typename T>
struct param_count;

// 函数指针特化
template<typename Ret, typename... Args>
struct param_count<Ret(*)(Args...)> {
    static constexpr size_t value = sizeof...(Args);
};
```

**作用**：获取可调用对象的参数数量

**使用场景**：验证回调函数参数数量是否与事件 Schema 匹配

#### callable_param_count_v

```cpp
template<typename Callable>
static constexpr size_t callable_param_count_v = callable_param_count_impl<std::decay_t<Callable>>::value;
```

**作用**：统一接口获取可调用对象的参数数量（支持 lambda、functor、function）

### 3. 类型兼容性检查

#### get_event_item_type_for_cpp_type

```cpp
template<typename T>
static constexpr EventItemType get_event_item_type_for_cpp_type()
{
    using DecayedT = std::decay_t<T>;
    if constexpr (std::is_same_v<DecayedT, bool>) {
        return EventItemType::Boolean;
    } else if constexpr (std::is_arithmetic_v<DecayedT>) {
        return EventItemType::Number;
    } else if constexpr (std::is_same_v<DecayedT, std::string> ||
                         std::is_same_v<DecayedT, std::string_view> ||
                         std::is_convertible_v<DecayedT, std::string>) {
        return EventItemType::String;
    }
    // ...
}
```

**作用**：从 C++ 类型获取对应的 `EventItemType`

**类型映射**：

| C++ 类型 | EventItemType |
|----------|---------------|
| `bool` | `Boolean` |
| `int`, `float`, `double` 等 | `Number` |
| `std::string`, `std::string_view` | `String` |
| `boost::json::object` | `Object` |
| `boost::json::array` | `Array` |
| `RawBuffer` | `RawBuffer` |

#### is_compatible_with_event_item_type

```cpp
template<typename T>
static bool is_compatible_with_event_item_type(EventItemType schema_type)
{
    using DecayedT = std::decay_t<T>;

    if constexpr (std::is_same_v<DecayedT, EventItem>) {
        return true;  // EventItem 可以接受任何类型
    }

    switch (schema_type) {
    case EventItemType::Boolean:
        return std::is_same_v<DecayedT, bool>;
    case EventItemType::Number:
        return std::is_arithmetic_v<DecayedT> && !std::is_same_v<DecayedT, bool>;
    // ...
    }
}
```

**作用**：检查 C++ 类型是否可以从 `EventItemType` 转换

**使用场景**：验证回调函数参数类型是否与事件 Schema 兼容

### 4. 参数提取和转换

#### extract_event_item

```cpp
template<typename T>
static T extract_event_item(const EventItem &item)
{
    using DecayedT = std::decay_t<T>;

    if constexpr (std::is_same_v<DecayedT, EventItem>) {
        return item;  // 直接返回 EventItem
    } else if (auto *val = std::get_if<DecayedT>(&item)) {
        return *val;  // 类型直接匹配
    } else {
        throw std::runtime_error("Event item type mismatch");  // 类型不匹配
    }
}
```

**作用**：从 `EventItem` 中提取值并进行类型转换

**异常处理**：类型不匹配时抛出 `std::runtime_error`

#### extract_parameters

```cpp
template<typename... Args>
static std::tuple<std::decay_t<Args>...> extract_parameters(
    const EventSchema *schema,
    const EventItemMap &items
)
{
    return extract_parameters_impl<Args...>(schema, items, std::index_sequence_for<Args...>{});
}
```

**作用**：从 `EventItemMap` 中按 Schema 顺序提取参数

**内部实现**：使用 `std::index_sequence` 在编译期生成索引序列

#### extract_parameters_with_event_name

```cpp
template<typename FirstArg, typename... RestArgs>
static auto extract_parameters_with_event_name(
    const std::string &event_name,
    const EventSchema *schema,
    const EventItemMap &items
)
{
    if constexpr (sizeof...(RestArgs) == 0) {
        return std::make_tuple(event_name);  // 只有 event_name
    } else {
        auto rest_params = extract_parameters<RestArgs...>(schema, items);
        return std::tuple_cat(std::make_tuple(event_name), rest_params);  // event_name + 其余参数
    }
}
```

**作用**：提取参数，将 `event_name` 作为第一个参数

**使用场景**：在事件回调适配器中，将 `event_name` 和从 `EventItemMap` 提取的参数组合成元组

---

## 六、EventMonitor 事件监视器

### 类定义

```cpp
template<auto EventIdValue>
requires (std::is_same_v<decltype(EventIdValue), typename Derived::EventId>)
class EventMonitor {
public:
    using ReceivedItmes = std::vector<EventItem>;

    // 禁止拷贝，允许移动
    EventMonitor(const EventMonitor &) = delete;
    EventMonitor &operator=(const EventMonitor &) = delete;
    EventMonitor(EventMonitor &&) = default;
    EventMonitor &operator=(EventMonitor &&) = default;
};
```

### 核心方法

| 方法 | 功能 | 返回值 |
|------|------|--------|
| `start()` | 开始监控事件 | `bool` |
| `stop()` | 停止监控事件 | `void` |
| `clear()` | 清除所有已接收的事件 | `void` |
| `wait_for()` | 等待包含特定项的事件 | `bool` |
| `wait_for_any()` | 等待任何事件 | `bool` |
| `get_count()` | 获取已接收事件的数量 | `size_t` |
| `has()` | 检查是否收到特定的项 | `bool` |
| `get_all()` | 获取所有已接收的事件 | `const std::vector<ReceivedItmes>&` |
| `get_last()` | 获取最后一个接收的事件 | `std::optional<ReceivedItmes>` |

### 使用示例

```cpp
// 创建 WiFi 事件监视器
WifiHelper::EventMonitor<WifiHelper::EventId::GeneralEventHappened> monitor;

// 开始监控
monitor.start();

// 触发某些操作...

// 等待特定事件（超时 5 秒）
bool got_event = monitor.wait_for(std::vector<service::EventItem>{"Connected", false}, 5000);

if (got_event) {
    printf("WiFi connected!\n");
} else {
    printf("Timeout waiting for WiFi connection\n");
}

// 停止监控
monitor.stop();
```

### 内部实现

```cpp
bool start()
{
    if (is_running()) {
        return true;  // 已在运行
    }

    std::lock_guard<std::mutex> lock(mutex_);
    connection_ = subscribe_event(EventIdValue,
        [this](const std::string &event_name, const EventItemMap &items) {
            std::lock_guard<std::mutex> lock(mutex_);
            ReceivedItmes event;
            event.reserve(items.size());
            for (const auto &[name, item] : items) {
                event.push_back(item);
            }
            received_items_.push_back(std::move(event));
            cv_.notify_all();  // 通知等待线程
        });

    return connection_.connected();
}
```

**线程安全**：
- 使用 `std::mutex` 保护共享资源
- 使用 `std::condition_variable` 实现等待/通知机制

---

## 七、完整使用流程示例

### 1. 定义派生类

```cpp
class Audio : public Base<Audio> {
public:
    enum class FunctionId {
        SetVolume,
        GetVolume,
        PlayUrl,
    };

    enum class EventId {
        VolumeChanged,
        PlaybackStarted,
        PlaybackStopped,
    };

    static std::string_view get_name() {
        return "audio";
    }

    static std::span<const FunctionSchema> get_function_schemas() {
        static const FunctionSchema schemas[] = {
            {.name = "SetVolume", .parameters = {...}},
            {.name = "GetVolume", .parameters = {}},
            {.name = "PlayUrl", .parameters = {...}},
        };
        return schemas;
    }

    static std::span<const EventSchema> get_event_schemas() {
        static const EventSchema schemas[] = {
            {.name = "VolumeChanged", .items = {{.name = "volume", .type = EventItemType::Number}}},
            {.name = "PlaybackStarted", .items = {}},
            {.name = "PlaybackStopped", .items = {}},
        };
        return schemas;
    }
};
```

### 2. 同步调用函数

```cpp
// 设置音量
auto result = Audio::call_function_sync(Audio::FunctionId::SetVolume, 80);
if (!result) {
    printf("Error: %s\n", result.error().c_str());
}

// 获取音量
auto volume_result = Audio::call_function_sync<int>(Audio::FunctionId::GetVolume);
if (volume_result) {
    printf("Volume: %d\n", volume_result.value());
}

// 带超时的调用
auto volume_result = Audio::call_function_sync<int>(Audio::FunctionId::GetVolume, Timeout(1000));
```

### 3. 异步调用函数

```cpp
// 异步设置音量
Audio::call_function_async(Audio::FunctionId::SetVolume, 80);

// 异步获取音量并处理结果
Audio::call_function_async(Audio::FunctionId::GetVolume,
    [](FunctionResult &&result) {
        if (result.success) {
            auto volume = std::get_if<int>(&result.data.value());
            printf("Volume: %d\n", *volume);
        } else {
            printf("Error: %s\n", result.error_message.c_str());
        }
    });
```

### 4. 订阅事件

```cpp
// 订阅音量变化事件（自动参数提取）
auto conn1 = Audio::subscribe_event(Audio::EventId::VolumeChanged,
    [](const std::string &event_name, int volume) {
        printf("%s: Volume changed to %d\n", event_name.c_str(), volume);
    });

// 订阅播放开始事件（无参数）
auto conn2 = Audio::subscribe_event(Audio::EventId::PlaybackStarted,
    [](const std::string &event_name) {
        printf("%s: Playback started\n", event_name.c_str());
    });

// 订阅事件（原始 SignalSlot）
auto conn3 = Audio::subscribe_event(Audio::EventId::PlaybackStopped,
    [](const std::string &event_name, const EventItemMap &items) {
        printf("%s: Playback stopped\n", event_name.c_str());
    });
```

### 5. 使用 EventMonitor

```cpp
// 创建音量变化事件监视器
Audio::EventMonitor<Audio::EventId::VolumeChanged> monitor;

// 开始监控
monitor.start();

// 触发音量变化...

// 等待音量变为 50
bool got_event = monitor.wait_for(std::vector<service::EventItem>{50}, 5000);

if (got_event) {
    printf("Volume changed to 50!\n");
}

// 获取所有已接收的事件
auto all_events = monitor.get_all();
printf("Received %zu events\n", all_events.size());

// 停止监控
monitor.stop();
```

---

## 八、设计亮点

### 1. 编译期类型安全

```cpp
// 编译期检查派生类接口
static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");

// 编译期检查函数 ID 类型
static_assert(
    std::is_same_v<FunctionIdType, typename Derived::FunctionId>,
    "FunctionIdType must be Derived::FunctionId"
);
```

### 2. 零开销抽象

```cpp
// 使用 if constexpr 避免运行时分支
if constexpr (std::is_same_v<ReturnType, void>) {
    return {};
} else {
    // ...
}

// 使用 std::index_sequence 在编译期生成索引
return extract_parameters_impl<Args...>(schema, items, std::index_sequence_for<Args...>{});
```

### 3. 自动参数提取

```cpp
// 从 EventItemMap 自动提取参数到回调函数
auto params = extract_parameters_with_event_name<Args...>(event_name, schema, items);
std::apply(callback, params);
```

### 4. 线程安全的事件监视器

```cpp
// 使用 mutex 和 condition_variable 实现线程安全
std::lock_guard<std::mutex> lock(mutex_);
cv_.notify_all();
```

### 5. RAII 资源管理

```cpp
// EventRegistry::SignalConnection 是作用域对象
// 析构时自动取消订阅
{
    auto conn = Audio::subscribe_event(Audio::EventId::VolumeChanged, callback);
    // conn 在作用域结束时自动取消订阅
}
```

---

## 九、总结

`base.hpp` 文件实现了一个功能强大、类型安全的服务助手基类，具有以下特点：

| 特性 | 说明 |
|------|------|
| **CRTP 模式** | 编译期静态多态，避免虚函数开销 |
| **类型安全** | 编译期类型检查，运行时类型转换 |
| **自动参数提取** | 从 EventItemMap 自动提取参数到回调函数 |
| **同步/异步调用** | 支持两种函数调用方式 |
| **事件订阅** | 支持原始 SignalSlot 和自动参数提取两种方式 |
| **事件监视器** | 提供事件监控和等待功能 |
| **线程安全** | 使用 mutex 和 condition_variable 保护共享资源 |
| **RAII 资源管理** | 连接对象析构时自动取消订阅 |

这个基类为所有服务助手提供了统一的接口，大大简化了服务调用和事件订阅的代码，同时保证了类型安全和性能。