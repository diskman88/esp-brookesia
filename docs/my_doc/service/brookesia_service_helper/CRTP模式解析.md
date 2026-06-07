# CRTP 模式

**CRTP（奇异递归模板模式，Curiously Recurring Template Pattern）** 的典型用法。让我详细解释这个模式及其在 `brookesia_service_helper` 中的应用。

## 📐 CRTP 模式解析

### 基本结构

```cpp
// 基类模板，Derived 是派生类类型
template <typename Derived>
class Base {
public:
    static std::string_view get_name() {
        return Derived::get_name();  // 调用派生类的静态方法
    }
};

// 派生类继承 Base<Derived>
class DerivedClass : public Base<DerivedClass> {
public:
    static std::string_view get_name() {
        return "DerivedClass";
    }
};
```

### 工作原理

1. **编译时多态**：基类通过模板参数知道派生类的类型
2. **静态分发**：`Base::get_name()` 在编译时确定要调用哪个 `Derived::get_name()`
3. **零开销**：没有虚函数表（vtable）和运行时类型识别（RTTI）开销

### 调用流程

```cpp
DerivedClass::get_name();  
// 1. 首先调用 Base<DerivedClass>::get_name()
// 2. 基类方法内部调用 DerivedClass::get_name()
// 3. 返回 "DerivedClass"
```

## 🎯 在 ESP-Brookesia Service Helper 中的应用

`brookesia_service_helper` 大量使用 CRTP 来为不同类型的服务提供统一的接口。

### 典型实现模式

```cpp
// 基类：定义通用接口
template <typename Derived>
class ServiceHelperBase {
public:
    // 获取服务名称（必须由派生类实现）
    static std::string_view get_name() {
        return Derived::get_name();
    }
    
    // 检查服务是否可用
    static bool is_available() {
        return service::ServiceManager::get_instance()
            .is_service_available(get_name());
    }
    
    // 通用的同步调用接口
    template <typename ResultType = boost::json::value>
    static std::expected<ResultType, std::string> call_function_sync(
        typename Derived::FunctionId func_id,
        const boost::json::value &params = boost::json::value()
    ) {
        if (!is_available()) {
            return std::unexpected("Service not available");
        }
        
        // 调用派生类定义的具体函数
        return Derived::do_call_function_sync<ResultType>(func_id, params);
    }
};

// 具体服务：WiFi Helper
class WifiHelper : public ServiceHelperBase<WifiHelper> {
public:
    // 必须实现的静态方法
    static std::string_view get_name() {
        return "wifi";  // 服务注册名称
    }
    
    // 定义服务特有的函数 ID 枚举
    enum class FunctionId {
        ScanStart,
        GetConnectedAps,
        Connect,
        Disconnect
    };
    
private:
    // 实现具体的函数调用逻辑（框架内部使用）
    template <typename ResultType>
    static std::expected<ResultType, std::string> do_call_function_sync(
        FunctionId func_id,
        const boost::json::value &params
    ) {
        // 将枚举转换为字符串 ID
        std::string func_name = function_id_to_string(func_id);
        
        // 通过服务管理器调用
        auto result = service::ServiceManager::get_instance()
            .call_function_sync(get_name(), func_name, params);
        
        if (!result) {
            return std::unexpected(result.error());
        }
        
        // 将 JSON 结果转换为目标类型
        return parse_result<ResultType>(result.value());
    }
};
```

## 🔍 CRTP 在此处的优势

### 1. **零运行时开销**

```cpp
// 使用 CRTP（编译时绑定）
WifiHelper::get_name();  // 直接调用，无间接寻址

// 对比虚函数（运行时绑定）
class Base { virtual std::string get_name() = 0; };
// 需要 vtable 查找，有额外开销
```

### 2. **类型安全的静态多态**

```cpp
// 每个 Helper 有独立的类型，编译期检查
static_assert(std::is_same_v<
    decltype(WifiHelper::get_name()), 
    decltype(NvsHelper::get_name())
>);  // 都是 std::string_view，但类型不同

// 虚函数方式所有派生类类型擦除为 Base*
```

### 3. **便于添加服务特定功能**

```cpp
class WifiHelper : public ServiceHelperBase<WifiHelper> {
public:
    // WiFi 特有的功能，不影响其他 Helper
    static std::vector<ApInfo> scan_sync() {
        auto result = call_function_sync<boost::json::array>(
            FunctionId::ScanStart
        );
        // 解析并返回 WiFi 特有的数据结构
        return parse_ap_infos(result.value());
    }
};

class NvsHelper : public ServiceHelperBase<NvsHelper> {
public:
    // NVS 特有的功能
    static std::optional<std::string> get_string_sync(const std::string &key) {
        // NVS 特有实现
    }
};
```

## 📊 与传统虚函数对比

| 特性       | CRTP（当前实现）        | 虚函数          |
| :------- | :---------------- | :----------- |
| **多态类型** | 编译时静态             | 运行时动态        |
| **性能开销** | 零（内联展开）           | vtable 查找    |
| **代码大小** | 可能较大（模板实例化）       | 较小           |
| **灵活性**  | 编译时绑定             | 运行时绑定（可动态加载） |
| **类型安全** | 强（不同 Helper 类型不同） | 弱（类型擦除）      |
| **适用场景** | 确定的服务类型           | 需要动态替换的服务    |

## 💡 在 ESP-Brookesia 中的完整示例

```cpp
// 实际使用示例
void app_main() {
    // 1. 启动服务管理器
    service::ServiceManager::get_instance().start();
    
    // 2. 绑定 WiFi 服务（RAII 风格）
    auto binding = service::ServiceManager::get_instance()
        .bind(WifiHelper::get_name().data());  // 通过 CRTP 获取名称
    
    // 3. 使用 Helper 接口
    if (WifiHelper::is_available()) {
        // 同步扫描
        auto aps = WifiHelper::scan_sync();
        for (const auto &ap : aps) {
            ESP_LOGI("APP", "Found AP: %s, RSSI: %d", 
                     ap.ssid.c_str(), ap.rssi);
        }
        
        // 连接到指定网络
        WifiHelper::connect_sync("MyWiFi", "password123");
    }
}
```

## 📝 总结

`brookesia_service_helper` 中的 CRTP 模式实现了：

1. **统一的静态接口**：所有 Helper 继承自 `ServiceHelperBase<Derived>`
2. **零开销抽象**：编译时确定调用目标，无运行时性能损失
3. **类型安全**：每个 Helper 有独立的类型，避免误用
4. **代码复用**：通用逻辑在基类实现一次，派生类只需实现服务特定部分
5. **强制实现**：派生类必须实现 `get_name()` 等关键方法（否则编译错误）

这种设计在嵌入式系统中尤为重要，既保证了高性能，又提供了良好的抽象和类型安全性。

# 派生类类型

## “派生类类型”的含义

**派生类类型**是指**继承自某个基类的子类**所对应的数据类型。为了更好地理解，我们先明确两个概念：

### 1. 基类与派生类的基础概念

```cpp
// 基类（父类）
class Animal {
public:
    virtual void speak() { std::cout << "Animal sound" << std::endl; }
};

// 派生类（子类）- Dog 继承自 Animal
class Dog : public Animal {
public:
    void speak() override { std::cout << "Woof!" << std::endl; }
};

// 派生类（子类）- Cat 继承自 Animal
class Cat : public Animal {
public:
    void speak() override { std::cout << "Meow!" << std::endl; }
};
```

- **`Animal`** 是基类
- **`Dog`** 和 **`Cat`** 是派生类
- **`Dog` 类型**和 **`Cat` 类型**就是派生类类型

### 2. 在 CRTP 上下文中的具体含义

回到你问的那段代码：

```cpp
template <typename Derived>
class Base {
public:
    static std::string_view get_name() {
        return Derived::get_name();  // Derived 就是派生类类型
    }
};
```

这里的 **`Derived`** 是一个**模板参数**，它代表**将来会继承 `Base` 的那个派生类的类型**。

### 3. 实际使用时的类型关系

```cpp
// 具体派生类
class WifiHelper : public Base<WifiHelper> {  // WifiHelper 既是派生类，也是模板参数
public:
    static std::string_view get_name() {
        return "wifi";
    }
};

class NvsHelper : public Base<NvsHelper> {    // NvsHelper 是另一个派生类类型
public:
    static std::string_view get_name() {
        return "nvs";
    }
};
```

在这个例子中：

| 派生类类型 | 作为模板参数传入 | 完整继承关系 |
| :--- | :--- | :--- |
| **`WifiHelper`** | `Base<WifiHelper>` | `WifiHelper` 继承自 `Base<WifiHelper>` |
| **`NvsHelper`** | `Base<NvsHelper>` | `NvsHelper` 继承自 `Base<NvsHelper>` |

### 4. 为什么需要“派生类类型”作为模板参数？

CRTP 的核心技巧在于：**基类通过模板参数知道自己被哪个派生类继承**。

```cpp
// 基类中的 this 指针可以转换为派生类类型
template <typename Derived>
class Base {
public:
    void do_something() {
        // 将 this 转换为派生类指针，调用派生类的方法
        Derived* derived_this = static_cast<Derived*>(this);
        derived_this->derived_method();
    }
    
    static std::string_view get_name() {
        return Derived::get_name();  // 调用派生类的静态方法
    }
};
```

### 5. 类型关系图解

```
模板实例化前（编译时）：
┌─────────────────────────────────────────┐
│  template<typename Derived>             │
│  class Base { ... };                    │
│  // Derived 是一个待定的类型参数        │
└─────────────────────────────────────────┘

模板实例化时（编译器生成具体代码）：
┌──────────────────────┐     ┌──────────────────────┐
│  Base<WifiHelper>    │     │  Base<NvsHelper>     │
│  - Derived = WifiHelper│     │  - Derived = NvsHelper │
└──────────────────────┘     └──────────────────────┘
         ↑                              ↑
         │ 继承                          │ 继承
┌──────────────────────┐     ┌──────────────────────┐
│  class WifiHelper    │     │  class NvsHelper     │
│  : Base<WifiHelper>  │     │  : Base<NvsHelper>   │
└──────────────────────┘     └──────────────────────┘
   (派生类类型 WifiHelper)       (派生类类型 NvsHelper)
```

### 6. 为什么不能直接使用基类？

如果不使用 CRTP，直接用虚函数的方式：

```cpp
// 传统的虚函数方式（运行时多态）
class Base {
public:
    virtual std::string_view get_name() = 0;  // 虚函数
};

class WifiHelper : public Base {
public:
    std::string_view get_name() override { return "wifi"; }
};

// 使用
Base* obj = new WifiHelper();
obj->get_name();  // 运行时通过 vtable 查找，有性能开销
```

而 CRTP 的方式：

```cpp
// CRTP 方式（编译时多态）
template<typename Derived>
class Base {
public:
    static std::string_view get_name() {
        return Derived::get_name();  // 编译时确定调用目标
    }
};

class WifiHelper : public Base<WifiHelper> {
public:
    static std::string_view get_name() { return "wifi"; }
};

// 使用
WifiHelper::get_name();  // 编译时直接调用，零开销
```

### 7. 一个完整的可运行示例

```cpp
#include <iostream>
#include <string_view>

// CRTP 基类
template <typename Derived>
class ServiceHelper {
public:
    // 获取服务名称（由派生类提供）
    static std::string_view get_service_name() {
        return Derived::get_service_name();  // 调用派生类的静态方法
    }
    
    // 检查服务是否可用（派生类可以覆盖）
    static bool is_available() {
        return Derived::check_availability();
    }
};

// WiFi 服务派生类
class WifiHelper : public ServiceHelper<WifiHelper> {
public:
    static std::string_view get_service_name() {
        return "WiFi Service";
    }
    
    static bool check_availability() {
        return true;  // WiFi 可用
    }
};

// 蓝牙服务派生类
class BluetoothHelper : public ServiceHelper<BluetoothHelper> {
public:
    static std::string_view get_service_name() {
        return "Bluetooth Service";
    }
    
    static bool check_availability() {
        return false;  // 蓝牙不可用
    }
};

int main() {
    // 直接通过派生类类型调用
    std::cout << "Service: " << WifiHelper::get_service_name() 
              << ", Available: " << WifiHelper::is_available() << std::endl;
    
    std::cout << "Service: " << BluetoothHelper::get_service_name() 
              << ", Available: " << BluetoothHelper::is_available() << std::endl;
    
    return 0;
}
```

**输出**：
```
Service: WiFi Service, Available: 1
Service: Bluetooth Service, Available: 0
```

### 总结

**“派生类类型”** 在 CRTP 中指的就是：
- **具体的子类名称**（如 `WifiHelper`、`NvsHelper`）
- 这个类型作为**模板参数**传递给基类
- 基类通过这个参数**知道**自己正在被哪个派生类继承
- 从而可以在**编译时**调用派生类的静态方法，实现**零开销的静态多态**

这种模式在 ESP-Brookesia 中被广泛使用，既保证了高性能（适合嵌入式系统），又提供了良好的代码组织结构。