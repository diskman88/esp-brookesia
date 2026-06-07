filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_manager/src/function/registry.cpp
          
# FunctionRegistry 详解

## 📋 文件概述

**`function/registry.cpp`** 实现了 `FunctionRegistry` 类，这是服务框架中**函数注册和调用的核心管理器**。它负责：

- 管理服务对外暴露的函数
- 验证函数调用参数
- 执行函数并返回结果
- 支持线程安全的并发访问

## 🏗️ 核心数据结构

```cpp
// 存储函数映射：函数名 -> (函数定义, 处理函数)
std::map<std::string, std::pair<FunctionSchema, FunctionHandler>> functions_;

// FunctionSchema - 函数定义
struct FunctionSchema {
    std::string name;              // 函数名称
    std::vector<FunctionParameter> parameters;  // 参数列表
    std::vector<FunctionResultItem> results;    // 返回值列表
};

// FunctionHandler - 函数处理函数
using FunctionHandler = std::function<FunctionResult(FunctionParameterMap)>;

// FunctionParameterMap - 参数映射
using FunctionParameterMap = std::map<std::string, FunctionValue>;
```

## 🔑 核心函数详解

### 1. **add() - 注册函数**

```cpp
bool FunctionRegistry::add(FunctionSchema func_schema, FunctionHandler func_handler)
{
    // 检查参数有效性
    BROOKESIA_CHECK_FALSE_RETURN(!func_schema.name.empty(), false, "Function name is empty");
    BROOKESIA_CHECK_FALSE_RETURN(func_handler != nullptr, false, "Function handler is null");

    // 获取锁保护函数映射表
    boost::lock_guard lock(functions_mutex_);

    // 检查函数是否已存在
    BROOKESIA_CHECK_FALSE_RETURN(
        functions_.find(func_schema.name) == functions_.end(), false,
        "Function `%1%` already registered", func_schema.name
    );

    // 复制函数名（因为 func_schema 将被移动）
    auto func_name = func_schema.name;
    functions_[func_name] = std::make_pair(std::move(func_schema), std::move(func_handler));

    return true;
}
```

**工作流程**：
1. 验证函数名称和处理函数不为空
2. 获取互斥锁保护共享资源
3. 检查函数是否已注册
4. 存储函数定义和处理函数（使用 move 语义避免复制）

### 2. **call() - 调用函数**

```cpp
FunctionResult FunctionRegistry::call(const std::string &func_name, FunctionParameterMap parameters)
{
    // 获取独占锁
    boost::unique_lock lock(functions_mutex_);

    // 查找函数
    auto func_it = functions_.find(func_name);
    if (func_it == functions_.end()) {
        return FunctionResult{.success = false, .error_message = "Function not found"};
    }

    auto &func_schema = func_it->second.first;
    auto func_handler = func_it->second.second;

    // 验证参数并填充默认值
    FunctionParameterMap validated_parameters = std::move(parameters);
    BROOKESIA_CHECK_FALSE_RETURN(
        validate_parameters(func_schema, validated_parameters, error_message), 
        error_result, "%1%", error_message
    );

    // ⚠️ 关键：调用前释放锁，避免死锁
    lock.unlock();

    // 执行函数
    return func_handler(std::move(validated_parameters));
}
```

**设计亮点**：
- **避免死锁**：在调用函数前释放锁，防止长时间持有锁导致其他操作阻塞
- **参数验证**：自动验证参数类型和必填项
- **默认值填充**：自动为可选参数填充默认值

### 3. **validate_parameters() - 参数验证**

```cpp
bool FunctionRegistry::validate_parameters(
    const FunctionSchema &func_schema, FunctionParameterMap &parameters, std::string &error_msg
)
{
    // 1. 检查必需参数并填充默认值
    for (const auto &param : func_schema.parameters) {
        auto it = parameters.find(param.name);

        if (it == parameters.end()) {
            if (param.is_required()) {
                error_msg = "Missing required parameter: `" + param.name + "`";
                break;
            } else {
                // 为可选参数填充默认值
                if (!param.default_value.has_value()) {
                    error_msg = "Optional parameter `" + param.name + "` has no default value";
                    break;
                }
                parameters[param.name] = *param.default_value;
            }
        } else {
            // 验证参数类型
            if (!param.is_compatible_value(it->second)) {
                // 获取实际类型并生成错误信息
                error_msg = "Invalid type for parameter `" + param.name +
                            "`: expected `" + ... + "`, but got `" + ... + "`";
                break;
            }
        }
    }

    // 2. 检查是否有未知参数
    for (const auto& [arg_name, arg_value] : parameters) {
        bool found = false;
        for (const auto &param : func_schema.parameters) {
            if (param.name == arg_name) {
                found = true;
                break;
            }
        }
        if (!found) {
            error_msg = "Unknown parameter: `" + arg_name + "`";
            break;
        }
    }

    return error_msg.empty();
}
```

**验证逻辑**：
| 检查项 | 说明 |
|--------|------|
| **必需参数** | 检查是否存在，缺失则报错 |
| **可选参数** | 缺失时自动填充默认值 |
| **参数类型** | 检查实际类型是否与定义一致 |
| **未知参数** | 检查是否有未定义的参数传入 |

### 4. **get_schemas() / get_schemas_json() - 获取函数定义**

```cpp
// 获取函数定义列表
std::vector<FunctionSchema> FunctionRegistry::get_schemas() const {
    std::vector<FunctionSchema> definitions;
    boost::lock_guard lock(functions_mutex_);
    for (const auto& [func_name, func_schema_handler] : functions_) {
        definitions.push_back(func_schema_handler.first);
    }
    return definitions;
}

// 获取JSON格式的函数定义（用于RPC通信）
boost::json::array FunctionRegistry::get_schemas_json() {
    boost::lock_guard lock(functions_mutex_);
    for (const auto& [_, func_schema_handler] : functions_) {
        schema.push_back(BROOKESIA_DESCRIBE_TO_JSON(func_schema_handler.first));
    }
    return schema;
}
```

## 📊 函数调用流程

```
┌─────────────────────────────────────────────────────────┐
│                   函数调用流程                           │
├─────────────────────────────────────────────────────────┤
│                                                          │
│  用户代码                                                 │
│    │                                                      │
│    │ service->call_function_sync("play", params)           │
│    ↓                                                      │
│  ┌─────────────────────────────────────────────────────┐ │
│  │           ServiceBase::call_function_sync           │ │
│  │  ├→ 获取 function_registry_                         │ │
│  │  ├→ 调用 registry->call(func_name, params)          │ │
│  └─────────────────────────────────────────────────────┘ │
│    ↓                                                      │
│  ┌─────────────────────────────────────────────────────┐ │
│  │          FunctionRegistry::call()                    │ │
│  │  ├→ 获取锁 (boost::unique_lock)                     │ │
│  │  ├→ 查找函数定义 (functions_.find())                │ │
│  │  ├→ 验证参数 (validate_parameters)                  │ │
│  │  │   ├→ 检查必需参数                               │ │
│  │  │   ├→ 填充默认值                                 │ │
│  │  │   └→ 检查参数类型                               │ │
│  │  ├→ 释放锁 (lock.unlock()) ← 避免死锁               │ │
│  │  └→ 执行函数 (func_handler(parameters))             │ │
│  └─────────────────────────────────────────────────────┘ │
│    ↓                                                      │
│  返回 FunctionResult                                      │
│    ├→ success: true/false                                │
│    ├→ data: 返回值（如果成功）                            │
│    └→ error_message: 错误信息（如果失败）                  │
│                                                          │
└─────────────────────────────────────────────────────────┘
```

## 🎯 与 Service 的集成

### **ServiceBase 中的使用**

```cpp
// ServiceBase::init_internal()
bool ServiceBase::init_internal(...) {
    // 创建函数注册表
    function_registry_ = std::make_shared<FunctionRegistry>();
    
    // 获取服务的函数定义（子类实现）
    auto function_schemas = get_function_schemas();
    
    // 获取函数处理函数（子类实现）
    auto function_handlers = get_function_handlers();
    
    // 注册所有函数
    for (const auto& schema : function_schemas) {
        auto it = function_handlers.find(schema.name);
        if (it != function_handlers.end()) {
            function_registry_->add(schema, it->second);
        }
    }
}

// 子类实现示例
class AudioService : public ServiceBase {
protected:
    std::vector<FunctionSchema> get_function_schemas() override {
        return {
            {
                .name = "play",
                .parameters = {
                    {"file", FunctionValueType::STRING, true},    // 必需参数
                    {"volume", FunctionValueType::INT, false, 80} // 可选参数，默认值80
                },
                .results = {
                    {"status", FunctionValueType::STRING}
                }
            }
        };
    }
    
    FunctionMap get_function_handlers() override {
        return {
            {"play", [this](const FunctionParameterMap& params) {
                std::string file = std::get<std::string>(params.at("file"));
                int volume = std::get<double>(params.at("volume"));
                
                audio_player_->play(file, volume);
                
                return FunctionResult{
                    .success = true,
                    .data = {{"status", "playing"}}
                };
            }}
        };
    }
};
```

## 💡 设计亮点

### 1. **线程安全**
- 使用 `boost::lock_guard` 保护共享资源
- 调用函数前释放锁，避免长时间阻塞

### 2. **参数验证**
- 自动检查必需参数
- 自动填充默认值
- 类型安全检查

### 3. **Move 语义优化**
```cpp
functions_[func_name] = std::make_pair(std::move(func_schema), std::move(func_handler));
```
避免不必要的复制操作，提升性能。

### 4. **错误处理**
- 详细的错误信息
- 支持调试日志输出

### 5. **RPC 支持**
- 提供 JSON 格式的函数定义
- 支持远程调用

## 📖 使用示例

```cpp
// 创建函数注册表
auto registry = std::make_shared<FunctionRegistry>();

// 注册函数
registry->add(
    FunctionSchema{
        .name = "add",
        .parameters = {
            {"a", FunctionValueType::Number, true},
            {"b", FunctionValueType::Number, true}
        },
        .results = {{"result", FunctionValueType::Number}}
    },
    [](const FunctionParameterMap& params) {
        double a = std::get<double>(params.at("a"));
        double b = std::get<double>(params.at("b"));
        return FunctionResult{
            .success = true,
            .data = {{"result", a + b}}
        };
    }
);

// 调用函数
FunctionResult result = registry->call("add", {
    {"a", 10.0},
    {"b", 20.0}
});

if (result.success) {
    std::cout << "Result: " << std::get<double>(result.data["result"]) << std::endl;
}
```

这个设计实现了一个**类型安全、线程安全、易于扩展**的函数注册和调用系统，是服务框架的核心组件！

# 更多使用示例

我来为您查找 FunctionRegistry 的实际使用示例。

        
            
toolName: search_by_regex
            
status: success
          
query: get_function_handlers|FunctionMap
          

        
            
toolName: search_by_regex
            
status: success
          
query: FunctionSchema
          

        
            
toolName: view_files
            
status: success
          
            
filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_audio/include/brookesia/service_audio/service_audio.hpp
          

        
            
toolName: view_files
            
status: success
          
            
filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_manager/test_apps/main/test_apis.cpp
          

        
            
toolName: view_files
            
status: success
          
            
filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_manager/test_apps/main/test_apis.cpp
          

        
            
toolName: view_files
            
status: success
          
            
filePath: /home/jiang/share/esp-brookesia/service/brookesia_service_device/include/brookesia/service_device/service_device.hpp
          
# FunctionRegistry 使用示例

## 📋 示例 1：测试服务（完整示例）

来自 `/home/jiang/share/esp-brookesia/service/brookesia_service_manager/test_apps/main/test_apis.cpp`

### **1. 定义函数模式（FunctionSchema）**

```cpp
// 提供函数模式定义
std::vector<FunctionSchema> get_function_schemas() override
{
    return {
        // 第一个函数：add - 加法运算
        FunctionSchema{
            .name = "add",                           // 函数名称
            .description = "Add two numbers",        // 函数描述
            .parameters = {                          // 参数列表
                FunctionParameterSchema{
                    .name = "a",                    // 参数名
                    .description = "First number",  // 参数描述
                    .type = FunctionValueType::Number  // 参数类型
                },
                FunctionParameterSchema{
                    .name = "b",
                    .description = "Second number",
                    .type = FunctionValueType::Number
                },
            },
        },
        // 第二个函数：echo - 回显消息
        FunctionSchema{
            .name = "echo",
            .description = "Echo a string",
            .parameters = {
                FunctionParameterSchema{
                    .name = "message",
                    .description = "Message to echo",
                    .type = FunctionValueType::String
                },
            },
        },
    };
}
```

### **2. 实现函数处理函数（Handler）**

```cpp
// 提供函数处理器
FunctionHandlerMap get_function_handlers() override
{
    return {
        // add 函数的处理
        {
            "add",
            [this](const FunctionParameterMap &args) -> FunctionResult {
                return handle_add(args);  // 调用内部实现
            }
        },
        // echo 函数的处理
        {
            "echo",
            [this](const FunctionParameterMap &args) -> FunctionResult {
                return handle_echo(args);  // 调用内部实现
            }
        },
    };
}
```

### **3. 实现函数逻辑**

```cpp
private:
    // add 函数的具体实现
    FunctionResult handle_add(const FunctionParameterMap &args)
    {
        try {
            // 从参数映射中获取参数值
            double a = std::get<double>(args.at("a"));  // 获取参数 "a"
            double b = std::get<double>(args.at("b"));  // 获取参数 "b"
            double result = a + b;                      // 执行加法

            // 返回成功结果
            return FunctionResult{
                .success = true,
                .data = FunctionValue(result),  // 返回计算结果
            };
        } catch (const std::exception &e) {
            // 返回失败结果
            return FunctionResult{
                .success = false,
                .error_message = e.what(),
            };
        }
    }

    // echo 函数的具体实现
    FunctionResult handle_echo(const FunctionParameterMap &args)
    {
        try {
            // 获取字符串参数
            std::string message = std::get<std::string>(args.at("message"));

            // 返回原样返回
            return FunctionResult{
                .success = true,
                .data = FunctionValue(message),
            };
        } catch (const std::exception &e) {
            return FunctionResult{
                .success = false,
                .error_message = e.what(),
            };
        }
    }
```

### **4. 注册服务**

```cpp
// 注册服务（单例模式）
BROOKESIA_PLUGIN_REGISTER(ServiceBase, TestService, TestService::SERVICE_NAME);
```

### **5. 调用函数**

```cpp
TEST_CASE("Test function calling", "[brookesia][service][api][call_function]")
{
    // 初始化服务管理器
    service_manager.init();
    service_manager.start();

    // 绑定服务
    auto binding = service_manager.bind("test_service");
    auto service = binding.get_service();

    // 同步调用函数
    FunctionResult result = service->call_function_sync(
        "add",                                    // 函数名
        {{"a", 10.0}, {"b", 20.0}},             // 参数
        1000                                      // 超时时间（毫秒）
    );

    // 检查结果
    if (result.success) {
        double sum = std::get<double>(result.data.value()["result"]);
        printf("10 + 20 = %f\n", sum);  // 输出: 30.0
    }

    // 异步调用函数
    service->call_function_async(
        "echo",
        {{"message", "Hello World"}},
        [](const FunctionResult &result) {
            if (result.success) {
                printf("Echo: %s\n", 
                    std::get<std::string>(result.data.value()["result"]).c_str());
            }
        }
    );

    binding.release();
    service_manager.stop();
    service_manager.deinit();
}
```

## 📋 示例 2：音频服务（真实应用）

来自 `/home/jiang/share/esp-brookesia/service/brookesia_service_audio/include/brookesia/service_audio/service_audio.hpp`

### **1. 定义函数模式（使用 Helper 类）**

```cpp
// 提供函数模式定义
std::vector<FunctionSchema> get_function_schemas() override
{
    // 使用 Helper 类生成函数模式
    auto function_schemas = Helper::get_function_schemas();
    return std::vector<FunctionSchema>(function_schemas.begin(), function_schemas.end());
}
```

### **2. 使用宏注册函数处理器**

```cpp
// 提供函数处理器（使用宏简化注册）
ServiceBase::FunctionHandlerMap get_function_handlers() override
{
    return {
        // 宏：BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0 (无参数)
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper, 
            Helper::FunctionId::GetVolume,           // 函数ID
            function_get_volume()                    // 实现函数
        ),
        
        // 宏：BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1 (1个参数)
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper, 
            Helper::FunctionId::SetVolume, 
            double,                                 // 参数类型
            function_set_volume(PARAM)             // PARAM 自动替换为参数值
        ),
        
        // 宏：BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2 (2个参数)
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2(
            Helper, 
            Helper::FunctionId::PlayUrl, 
            std::string,                           // 第一个参数类型
            boost::json::object,                   // 第二个参数类型
            function_play_url(PARAM1, PARAM2)     // PARAM1, PARAM2 替换为参数值
        ),
        
        // 其他函数...
    };
}
```

### **3. 实现函数**

```cpp
private:
    // 获取音量
    std::expected<double, std::string> function_get_volume()
    {
        // 获取当前音量
        double volume = volume_;
        return volume;  // 自动包装为 expected
    }

    // 设置音量
    std::expected<void, std::string> function_set_volume(double volume)
    {
        // 验证音量范围
        if (volume < 0.0 || volume > 100.0) {
            return std::unexpected("Volume must be between 0 and 100");
        }
        
        // 设置音量
        volume_ = volume;
        audio_hal_->set_volume(volume);
        
        return {};  // 返回成功
    }

    // 播放URL
    std::expected<void, std::string> function_play_url(
        const std::string &url, 
        const boost::json::object &config
    )
    {
        // 解析配置
        std::string format = config.get("format", "mp3").as_string();
        int timeout = config.get("timeout", 30000).as_int64();
        
        // 开始播放
        audio_player_->play(url, format, timeout);
        
        return {};
    }
```

### **4. 调用音频服务函数**

```cpp
// 在其他服务或客户端中调用
void handle_user_command(const std::string& command) {
    // 绑定音频服务
    auto binding = ServiceManager::get_instance().bind("audio_service");
    auto audio = binding.get_service();

    // 播放音乐
    audio->call_function_async(
        "play_url",
        {
            {"url", "https://example.com/music.mp3"},
            {"config", boost::json::object{{"format", "mp3"}, {"timeout", 30000}}}
        },
        [](const FunctionResult& result) {
            if (result.success) {
                printf("Music started playing\n");
            } else {
                printf("Failed to play: %s\n", result.error_message.c_str());
            }
        }
    );

    // 设置音量
    audio->call_function_sync(
        "set_volume",
        {{"volume", 80.0}},
        1000
    );
}
```

## 📋 示例 3：设备服务（真实应用）

来自 `/home/jiang/share/esp-brookesia/service/brookesia_service_device/include/brookesia/service_device/service_device.hpp`

### **1. 函数模式定义**

```cpp
// 设备服务支持的函数
std::vector<FunctionSchema> get_function_schemas() override
{
    auto function_schemas = Helper::get_function_schemas();
    return std::vector<FunctionSchema>(function_schemas.begin(), function_schemas.end());
}
```

### **2. 函数处理器注册**

```cpp
ServiceBase::FunctionHandlerMap get_function_handlers() override
{
    return {
        // 获取设备能力
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper, 
            Helper::FunctionId::GetCapabilities,
            function_get_capabilities()
        ),
        
        // 获取板级信息
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper, 
            Helper::FunctionId::GetBoardInfo,
            function_get_board_info()
        ),
        
        // 设置屏幕亮度
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper, 
            Helper::FunctionId::SetDisplayBacklightBrightness, 
            double,
            function_set_display_backlight_brightness(PARAM)
        ),
        
        // 获取屏幕亮度
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper, 
            Helper::FunctionId::GetDisplayBacklightBrightness,
            function_get_display_backlight_brightness()
        ),
        
        // 设置音频音量
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(
            Helper, 
            Helper::FunctionId::SetAudioPlayerVolume, 
            double,
            function_set_audio_player_volume(PARAM)
        ),
        
        // 获取电池信息
        BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(
            Helper, 
            Helper::FunctionId::GetPowerBatteryInfo,
            function_get_power_battery_info()
        ),
    };
}
```

### **3. 函数实现**

```cpp
private:
    // 获取设备能力
    std::expected<boost::json::object, std::string> function_get_capabilities()
    {
        return boost::json::object{
            {"has_display", true},
            {"has_audio", true},
            {"has_battery", true},
            {"has_storage", true},
            {"max_volume", 100.0},
            {"min_volume", 0.0}
        };
    }

    // 获取板级信息
    std::expected<boost::json::object, std::string> function_get_board_info()
    {
        return boost::json::object{
            {"chip_model", "ESP32-S3"},
            {"chip_revision", 1},
            {"cpu_freq_mhz", 240},
            {"flash_size_mb", 16}
        };
    }

    // 设置屏幕亮度
    std::expected<void, std::string> function_set_display_backlight_brightness(double brightness)
    {
        if (brightness < 0.0 || brightness > 100.0) {
            return std::unexpected("Brightness must be between 0 and 100");
        }
        
        backlight_->set_brightness(brightness);
        return {};
    }

    // 获取电池信息
    std::expected<boost::json::object, std::string> function_get_power_battery_info()
    {
        auto battery_info = battery_->get_info();
        
        return boost::json::object{
            {"level", battery_info.level},
            {"voltage", battery_info.voltage},
            {"is_charging", battery_info.is_charging},
            {"temperature", battery_info.temperature}
        };
    }
```

## 📋 示例 4：带默认值和可选参数的函数

```cpp
// 定义函数模式（带默认值和可选参数）
FunctionSchema{
    .name = "configure",
    .description = "Configure device settings",
    .parameters = {
        // 必需参数（没有默认值）
        FunctionParameterSchema{
            .name = "mode",
            .description = "Operation mode",
            .type = FunctionValueType::String,
            .is_required = true
        },
        // 可选参数（有默认值）
        FunctionParameterSchema{
            .name = "timeout",
            .description = "Operation timeout in seconds",
            .type = FunctionValueType::Number,
            .is_required = false,
            .default_value = FunctionValue(30.0)  // 默认30秒
        },
        // 另一个可选参数
        FunctionParameterSchema{
            .name = "retry",
            .description = "Number of retries",
            .type = FunctionValueType::Number,
            .is_required = false,
            .default_value = FunctionValue(3.0)  // 默认重试3次
        },
    },
}
```

## 📋 示例 5：返回值验证

```cpp
// 函数处理器
FunctionResult handle_configure(const FunctionParameterMap &args)
{
    try {
        // 获取参数（必需参数一定存在）
        std::string mode = std::get<std::string>(args.at("mode"));
        double timeout = std::get<double>(args.at("timeout"));  // 已自动填充默认值
        double retry = std::get<double>(args.at("retry"));     // 已自动填充默认值

        // 执行配置
        bool success = device_->configure(mode, static_cast<int>(timeout), static_cast<int>(retry));

        // 返回结果
        return FunctionResult{
            .success = success,
            .data = boost::json::object{
                {"configured", success},
                {"mode", mode},
                {"timeout", timeout},
                {"retry", retry}
            }
        };
    } catch (const std::out_of_range &e) {
        return FunctionResult{
            .success = false,
            .error_message = "Missing required parameter: " + std::string(e.what())
        };
    } catch (const std::bad_variant_access &e) {
        return FunctionResult{
            .success = false,
            .error_message = "Invalid parameter type: " + std::string(e.what())
        };
    }
}
```

## 📊 调用方式对比

### **同步调用**

```cpp
// 同步调用：阻塞等待结果
FunctionResult result = service->call_function_sync(
    "add",
    {{"a", 10.0}, {"b", 20.0}},
    1000  // 超时时间：1秒
);

if (result.success) {
    double sum = std::get<double>(result.data.value()["result"]);
    printf("Result: %f\n", sum);
} else {
    printf("Error: %s\n", result.error_message.c_str());
}
```

### **异步调用**

```cpp
// 异步调用：立即返回，结果通过回调处理
service->call_function_async(
    "add",
    {{"a", 10.0}, {"b", 20.0}},
    [](const FunctionResult &result) {
        // 在回调中处理结果
        if (result.success) {
            double sum = std::get<double>(result.data.value()["result"]);
            printf("Async Result: %f\n", sum);
        }
    }
);

// 继续执行其他任务...
```

### **批量调用**

```cpp
// 批量调用：按顺序执行多个函数
service->call_functions_async(
    {
        {"function1", {{"param1", "value1"}}},
        {"function2", {{"param2", "value2"}}},
        {"function3", {{"param3", "value3"}}}
    },
    [](const std::vector<FunctionResult> &results) {
        // 所有函数执行完成后处理结果
        for (size_t i = 0; i < results.size(); i++) {
            if (results[i].success) {
                printf("Function %zu succeeded\n", i);
            } else {
                printf("Function %zu failed: %s\n", i, results[i].error_message.c_str());
            }
        }
    }
);
```

## 🎯 参数类型支持

```cpp
// 字符串
FunctionParameterMap params1 = {{"name", std::string("Alice")}};

// 数字
FunctionParameterMap params2 = {
    {"count", 42.0},           // int → double
    {"price", 19.99},          // double
    {"percentage", 0.75}      // 百分比
};

// 布尔值
FunctionParameterMap params3 = {{"enabled", true}};

// JSON对象
FunctionParameterMap params4 = {
    {"config", boost::json::object{
        {"timeout", 30000},
        {"retry", 3},
        {"debug", true}
    }}
};

// JSON数组
FunctionParameterMap params5 = {
    {"items", boost::json::array{
        "item1", "item2", "item3"
    }}
};

// 混合参数
FunctionParameterMap params6 = {
    {"name", std::string("Device1")},
    {"enabled", true},
    {"threshold", 50.0},
    {"metadata", boost::json::object{{"key", "value"}}}
};
```

这个设计提供了**类型安全、灵活、强大**的函数调用机制，非常适合服务间通信和 RPC 远程调用！