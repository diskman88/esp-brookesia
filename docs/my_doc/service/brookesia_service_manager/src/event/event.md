
# 事件系统详解及与 Service 的集成

## 📐 事件系统架构

```
┌─────────────────────────────────────────────────────────────────┐
│                        事件系统架构                               │
├─────────────────────────────────────────────────────────────────┤
│                                                                  │
│  ┌──────────────────────────────────────────────────────────┐  │
│  │                    ServiceBase                             │  │
│  ├──────────────────────────────────────────────────────────┤  │
│  │  核心组件                                                  │  │
│  │  ├─ event_registry_ (EventRegistry)                       │  │
│  │  ├─ task_scheduler_ (TaskScheduler)                       │  │
│  │  ├─ server_connection_ (RPC ServerConnection)             │  │
│  └──────────────────────────────────────────────────────────┘  │
│                              ↓                                   │
│  ┌──────────────────────────────────────────────────────────┐  │
│  │                   EventRegistry                            │  │
│  ├──────────────────────────────────────────────────────────┤  │
│  │  event_infos_ : std::map<string, EventInfo>               │  │
│  │  EventInfo = tuple<                                        │  │
│  │      Subscriptions,      // 订阅列表                       │  │
│  │      EventSchema,        // 事件定义                       │  │
│  │      Signal              // 事件信号                       │  │
│  │  >                                                        │  │
│  └──────────────────────────────────────────────────────────┘  │
│                              ↓                                   │
│  ┌──────────────────────────────────────────────────────────┐  │
│  │                  EventDispatcher                           │  │
│  ├──────────────────────────────────────────────────────────┤  │
│  │  callbacks_ : std::map<string, NotifyCallback>            │  │
│  │  ├─ subscribe(subscription_id, callback)                  │  │
│  │  ├─ unsubscribe(subscription_id)                          │  │
│  │  └─ on_notify(subscription_ids, event_items)              │  │
│  └──────────────────────────────────────────────────────────┘  │
│                                                                  │
└─────────────────────────────────────────────────────────────────┘
```

## 🔑 核心概念

### 1. **EventSchema - 事件定义**

```cpp
struct EventSchema {
    std::string name;              // 事件名称
    std::vector<EventItemSchema> items;  // 数据项定义
    
    // 示例：
    // {
    //   name: "audio_state_changed",
    //   items: [
    //     {name: "state", type: STRING},
    //     {name: "volume", type: INT}
    //   ]
    // }
};
```

### 2. **Signal - 事件信号**

```cpp
// Signal 是一个信号对象，用于通知订阅者事件发生
// 当事件发布时，Signal 会调用所有订阅者的回调函数
class Signal {
public:
    void operator()(const std::string& event_name, const EventItemMap& event_items) {
        // 通知所有订阅者
        for (auto& subscriber : subscribers_) {
            subscriber(event_name, event_items);
        }
    }
};
```

### 3. **Subscriptions - 订阅列表**

```cpp
// 使用 std::set 存储订阅ID
using Subscriptions = std::set<std::string>;

// 每个订阅ID对应一个订阅者（可能是本地订阅者或RPC客户端）
// subscription_id = "550e8400-e29b-41d4-a716-446655440000" (UUID格式)
```

## 📊 事件系统工作流程

### **完整的事件流程**

```
┌─────────────────────────────────────────────────────────────────┐
│                     事件完整生命周期                               │
├─────────────────────────────────────────────────────────────────┤
│                                                                  │
│  1. 事件定义阶段                                                  │
│  ┌────────────────────────────────────────────────────────────┐│
│  │ ServiceBase::init_internal()                               ││
│  │ ├→ get_event_schemas()  // 获取事件定义                     ││
│  │ ├→ register_events(event_schemas)                          ││
│  │ │   └→ event_registry_->add(event_schema)                  ││
│  │ │       ├→ 创建 Signal 对象                                 ││
│  │ │       ├→ 存储 EventSchema                                ││
│  │ │       └→ 初始化空的 Subscriptions                        ││
│  │ └────────────────────────────────────────────────────────────┘│
│  └────────────────────────────────────────────────────────────┘│
│                                                                  │
│  2. 事件订阅阶段                                                  │
│  ┌────────────────────────────────────────────────────────────┐│
│  │ 本地订阅：                                                  ││
│  │ ├→ service->subscribe_event(event_name, callback)          ││
│  │ │   └→ event_registry_->get_signal(event_name)             ││
│  │ │   └→ signal->connect(callback)                           ││
│  │                                                            ││
│  │ RPC订阅：                                                   ││
│  │ ├→ RPC客户端发送订阅请求                                    ││
│  │ ├→ event_registry_->on_rpc_subscribe(event_name)           ││
│  │ │   ├→ 生成 subscription_id (UUID)                         ││
│  │ │   └→ subscriptions.insert(subscription_id)               ││
│  │ └────────────────────────────────────────────────────────────┘│
│  └────────────────────────────────────────────────────────────┘│
│                                                                  │
│  3. 事件发布阶段                                                  │
│  ┌────────────────────────────────────────────────────────────┐│
│  │ ServiceBase::publish_event(event_name, event_items)        ││
│  │ ├→ 验证事件数据 (validate_items)                            ││
│  │ ├→ 发送到RPC服务器 (如果已连接)                             ││
│  │ │   server_connection_->publish_event(event_name, items)   ││
│  │ ├→ 通过TaskScheduler调度信号发射                            ││
│  │ │   task_scheduler_->post(emit_signal_task)                ││
│  │ │       └→ signal->operator()(event_name, event_items)     ││
│  │ │           └→ 调用所有订阅者的回调函数                     ││
│  │ └────────────────────────────────────────────────────────────┘│
│  └────────────────────────────────────────────────────────────┘│
│                                                                  │
│  4. 事件接收阶段                                                  │
│  ┌────────────────────────────────────────────────────────────┐│
│  │ 本地订阅者：                                                ││
│  │ ├→ callback(event_items)  // 直接调用回调                  ││
│  │                                                            ││
│  │ RPC订阅者：                                                 ││
│  │ ├→ RPC服务器推送事件到客户端                                ││
│  │ ├→ EventDispatcher::on_notify(subscription_ids, items)     ││
│  │ │   └→ 查找 subscription_id 对应的 callback                ││
│  │ │   └→ callback(event_items)                               ││
│  │ └────────────────────────────────────────────────────────────┘│
│  └────────────────────────────────────────────────────────────┘│
│                                                                  │
│  5. 事件取消订阅阶段                                              │
│  ┌────────────────────────────────────────────────────────────┐│
│  │ 本地取消：                                                  ││
│  │ ├→ service->unsubscribe_event(event_name)                  ││
│  │ │   └→ signal->disconnect(callback)                        ││
│  │                                                            ││
│  │ RPC取消：                                                   ││
│  │ ├→ event_registry_->on_rpc_unsubscribe_by_name(name)       ││
│  │ │   └→ event_infos_.erase(event_name)                      ││
│  │ ├→ event_registry_->on_rpc_unsubscribe_by_subscriptions() ││
│  │ │   └→ subscriptions.erase(subscription_id)                ││
│  │ └────────────────────────────────────────────────────────────┘│
│  └────────────────────────────────────────────────────────────┘│
│                                                                  │
└─────────────────────────────────────────────────────────────────┘
```

## 💡 Service 如何使用事件系统

### **ServiceBase 中的事件集成**

#### 1. **初始化时注册事件**

```cpp
// ServiceBase::init_internal()
bool ServiceBase::init_internal(std::shared_ptr<TaskScheduler> task_scheduler) {
    // 创建事件注册表
    event_registry_ = std::make_shared<EventRegistry>();
    
    // 获取服务的事件定义（子类实现）
    auto event_schemas = get_event_schemas();
    
    // 注册所有事件
    if (!event_schemas.empty()) {
        register_events(std::move(event_schemas));
    }
    
    return true;
}

// 子类实现：定义事件
std::vector<EventSchema> AudioService::get_event_schemas() override {
    return {
        {
            .name = "audio_state_changed",
            .items = {
                {.name = "state", .type = EventValueType::STRING},
                {.name = "volume", .type = EventValueType::INT}
            }
        },
        {
            .name = "audio_error",
            .items = {
                {.name = "error_code", .type = EventValueType::INT},
                {.name = "error_message", .type = EventValueType::STRING}
            }
        }
    };
}
```

#### 2. **发布事件**

```cpp
// ServiceBase 提供三种发布方式
bool ServiceBase::publish_event(const std::string &event_name, EventItemMap event_items, bool use_dispatch);
bool ServiceBase::publish_event(const std::string &event_name, std::vector<EventItem> data_values, bool use_dispatch);
bool ServiceBase::publish_event(const std::string &event_name, boost::json::object data_json, bool use_dispatch);

// 实际使用示例
void AudioService::play_audio(const std::string& file) {
    // 播放音频
    audio_player_->play(file);
    
    // 发布事件：音频状态改变
    publish_event("audio_state_changed", {
        {"state", "playing"},
        {"volume", current_volume_}
    }, true);  // use_dispatch=true，通过TaskScheduler调度
}

void AudioService::handle_error(int error_code, const std::string& message) {
    // 发布事件：音频错误
    publish_event("audio_error", {
        {"error_code", error_code},
        {"error_message", message}
    }, false);  // use_dispatch=false，直接调用
}
```

#### 3. **订阅事件**

```cpp
// 本地订阅（通过Signal）
void AudioService::init() {
    // 订阅自己的事件（用于内部逻辑）
    auto signal = event_registry_->get_signal("audio_state_changed");
    signal->connect([this](const std::string& name, const EventItemMap& items) {
        handle_state_change(items["state"].as_string());
    });
}

// 跨服务订阅（通过ServiceManager）
void NetworkService::init() {
    // 绑定音频服务
    auto audio_binding = ServiceManager::get_instance().bind("audio_service");
    auto audio_service = audio_binding.get_service();
    
    // 订阅音频服务的事件
    auto signal = audio_service->get_event_registry()->get_signal("audio_state_changed");
    signal->connect([this](const std::string& name, const EventItemMap& items) {
        // 网络服务根据音频状态调整网络策略
        if (items["state"].as_string() == "playing") {
            increase_network_priority();
        }
    });
}
```

#### 4. **RPC订阅**

```cpp
// RPC客户端订阅事件
class RemoteClient {
public:
    void subscribe_audio_events() {
        // 发送RPC订阅请求
        rpc_client_->call_function_sync("subscribe_event", {
            {"event_name", "audio_state_changed"}
        }, [this](const FunctionResult& result) {
            if (result.success) {
                subscription_id_ = result.data["subscription_id"].as_string();
                
                // 注册回调
                event_dispatcher_->subscribe(subscription_id_, [this](const EventItemMap& items) {
                    handle_audio_state(items["state"].as_string());
                });
            }
        });
    }
    
    void handle_audio_state(const std::string& state) {
        // 处理远程音频状态变化
        std::cout << "Audio state changed: " << state << std::endl;
    }
};
```

## 🎯 事件系统的核心特性

### 1. **数据验证机制**

```cpp
bool EventRegistry::validate_items(const std::string &event_name, const EventItemMap &event_items) {
    // 获取事件定义
    EventSchema event_schema = get_schema(event_name);
    
    // 检查必需的数据项是否存在
    for (const auto &item_schema : event_schema.items) {
        auto item_it = event_items.find(item_schema.name);
        if (item_it == event_items.end()) {
            BROOKESIA_LOGE("Missing event item: `%1%`", item_schema.name);
            return false;
        }
        
        // 检查数据项类型是否正确
        if (!item_schema.is_compatible_item(item_it->second)) {
            BROOKESIA_LOGE("Invalid value for event item: `%1%`", item_schema.name);
            return false;
        }
    }
    
    // 检查未知的数据项（仅警告）
    for (const auto& [item_name, item_value] : event_items) {
        bool found = false;
        for (const auto &item_schema : event_schema.items) {
            if (item_schema.name == item_name) {
                found = true;
                break;
            }
        }
        if (!found) {
            BROOKESIA_LOGW("Unknown event item: '%1%', ignored", item_name);
        }
    }
    
    return true;
}
```

### 2. **线程安全设计**

```cpp
bool ServiceBase::publish_event(const std::string &event_name, EventItemMap event_items, bool use_dispatch) {
    // 线程安全地获取资源副本
    std::shared_ptr<EventRegistry> registry;
    std::shared_ptr<TaskScheduler> scheduler;
    {
        boost::shared_lock lock(resources_mutex_);
        registry = event_registry_;
        scheduler = task_scheduler_;
    }
    
    // 在锁外使用副本，避免长时间持有锁
    if (use_dispatch) {
        scheduler->post([registry, event_name, event_items]() {
            auto signal = registry->get_signal(event_name);
            (*signal)(event_name, event_items);
        });
    } else {
        auto signal = registry->get_signal(event_name);
        (*signal)(event_name, event_items);
    }
}
```

### 3. **RPC支持**

```cpp
// RPC订阅流程
bool EventRegistry::on_rpc_subscribe(const std::string &event_name, std::string &subscription_id) {
    // 生成订阅ID（UUID）
    subscription_id = utils_generate_uuid();
    
    // 添加到订阅列表
    auto &subscriptions = std::get<0>(event_infos_[event_name]);
    subscriptions.insert(subscription_id);
    
    return true;
}

// RPC取消订阅流程
void EventRegistry::on_rpc_unsubscribe_by_subscriptions(const Subscriptions &subscriptions) {
    for (const auto &subscription_id : subscriptions) {
        for (auto& [name, event_info] : event_infos_) {
            auto &[subs, schema, signal] = event_info;
            subs.erase(subscription_id);
        }
    }
}
```

## 📖 实际应用示例

### **示例 1：音频服务状态通知**

```cpp
class AudioService : public ServiceBase {
public:
    AudioService() : ServiceBase({
        .name = "audio_service",
        .dependencies = {}
    }) {}
    
protected:
    // 定义事件
    std::vector<EventSchema> get_event_schemas() override {
        return {
            {
                .name = "audio_state_changed",
                .items = {
                    {.name = "state", .type = EventValueType::STRING},
                    {.name = "volume", .type = EventValueType::INT},
                    {.name = "file", .type = EventValueType::STRING}
                }
            }
        };
    }
    
private:
    void play(const std::string& file) {
        audio_player_->play(file);
        current_state_ = "playing";
        
        // 发布事件
        publish_event("audio_state_changed", {
            {"state", "playing"},
            {"volume", current_volume_},
            {"file", file}
        }, true);
    }
    
    void pause() {
        audio_player_->pause();
        current_state_ = "paused";
        
        publish_event("audio_state_changed", {
            {"state", "paused"},
            {"volume", current_volume_}
        }, true);
    }
};
```

### **示例 2：UI服务订阅音频事件**

```cpp
class UIService : public ServiceBase {
public:
    UIService() : ServiceBase({
        .name = "ui_service",
        .dependencies = {"audio_service"}
    }) {}
    
protected:
    bool on_init() override {
        // 绑定音频服务
        audio_binding_ = ServiceManager::get_instance().bind("audio_service");
        auto audio_service = audio_binding_.get_service();
        
        // 订阅音频状态变化事件
        auto signal = audio_service->get_event_registry()->get_signal("audio_state_changed");
        signal->connect([this](const std::string& name, const EventItemMap& items) {
            update_ui(items["state"].as_string());
        });
        
        return true;
    }
    
private:
    void update_ui(const std::string& state) {
        if (state == "playing") {
            show_play_icon();
        } else if (state == "paused") {
            show_pause_icon();
        }
    }
};
```

### **示例 3：远程客户端订阅事件**

```cpp
// RPC客户端代码
class RemoteController {
public:
    void connect() {
        rpc_client_ = std::make_shared<RpcClient>("192.168.1.100", 8080);
        
        // 订阅音频状态事件
        rpc_client_->call_function_async("subscribe_event", {
            {"service_name", "audio_service"},
            {"event_name", "audio_state_changed"}
        }, [this](const FunctionResult& result) {
            if (result.success) {
                subscription_id_ = result.data["subscription_id"].as_string();
                std::cout << "Subscribed to audio events: " << subscription_id_ << std::endl;
            }
        });
    }
    
    void handle_event(const EventItemMap& items) {
        std::string state = items["state"].as_string();
        std::cout << "Audio state: " << state << std::endl;
        
        // 更新远程UI
        update_remote_ui(state);
    }
};
```

## 🎯 事件系统的优势

### 1. **解耦设计**
- 服务间通过事件通信，无需直接调用
- 支持一对多通知（多个订阅者）
- 支持跨服务订阅

### 2. **数据验证**
- 自动验证事件数据是否符合定义
- 防止数据类型错误
- 提供详细的错误信息

### 3. **线程安全**
- 使用读写锁保护共享资源
- 支持多线程并发发布/订阅
- 避免数据竞争

### 4. **RPC支持**
- 支持远程订阅事件
- 自动生成订阅ID
- 支持远程取消订阅

### 5. **灵活调度**
- 支持直接调用或通过TaskScheduler调度
- 避免阻塞主线程
- 支持异步事件处理

这个事件系统设计非常适合复杂的服务架构，特别是需要跨服务通信和远程通知的场景！