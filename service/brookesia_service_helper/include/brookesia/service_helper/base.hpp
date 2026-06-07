/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <string>
#include <string_view>
#include <expected>
#include <optional>
#include <type_traits>
#include <future>
#include <memory>
#include <tuple>
#include <utility>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include "boost/format.hpp"
#include "brookesia/service_manager/function/definition.hpp"
#include "brookesia/service_manager/event/definition.hpp"
#include "brookesia/service_manager/service/manager.hpp"

namespace esp_brookesia::service::helper {

/**
 * @brief CRTP 模式的前置声明辅助概念
 * 
 * 定义了派生类必须满足的约束条件：
 * - 必须定义 FunctionId 枚举类型
 * - 必须定义 EventId 枚举类型
 * - 必须提供 get_name() 静态方法（返回服务名称）
 * - 必须提供 get_function_schemas() 静态方法（返回函数 Schema 列表）
 * - 必须提供 get_event_schemas() 静态方法（返回事件 Schema 列表）
 */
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

/**
 * @brief 超时标记类型，用于在参数列表末尾指定超时时间
 * 
 * 使用方式：`Timeout(500)` 表示 500 毫秒超时
 */
struct Timeout {
    uint32_t value;
    constexpr explicit Timeout(uint32_t v) : value(v) {}
};

/**
 * @brief 类型概念：检查类型是否为 Timeout
 */
template<typename T>
concept IsTimeout = std::is_same_v<std::decay_t<T>, Timeout>;

/**
 * @brief 类型概念：检查类型是否可作为函数结果处理器
 * 
 * 支持 std::function 或 lambda 表达式
 */
template<typename T>
concept IsFunctionResultHandler =
    std::is_constructible_v<ServiceBase::FunctionResultHandler, std::decay_t<T>>;

/**
 * @brief 固定字符串辅助结构
 * 
 * 在编译期创建固定大小的字符串数组，避免运行时内存分配
 */
template <size_t N>
struct FixedString {
    char data[N];

    constexpr FixedString(const char (&str)[N])
    {
        std::copy_n(str, N, data);
    }
};

/**
 * @brief 所有服务助手的基类（使用 CRTP 模式）
 *
 * @tparam Derived 派生类类型（必须是 Base 的子类）
 *
 * @note CRTP (Curiously Recurring Template Pattern) 模式允许在编译期实现静态多态，
 *       避免虚函数开销，同时提供类型安全的接口。
 * @note 概念检查从模板参数中移除，以允许 Derived 类型不完整时的 CRTP 模式。
 *       类型和方法检查通过 static_assert 或编译器错误在实际使用时执行。
 */
template <typename Derived>
class Base {
public:
    /**
     * @brief 获取服务名称
     * 
     * @return std::string_view 服务名称
     */
    static std::string_view get_name()
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        return Derived::get_name();
    }

    /**
     * @brief 根据函数 ID 获取函数 Schema
     * 
     * @tparam FunctionIdType 函数 ID 类型（必须是 Derived::FunctionId）
     * @param function_id 函数 ID
     * @return const FunctionSchema* 函数 Schema 指针，未找到返回 nullptr
     */
    template <typename FunctionIdType>
    static const FunctionSchema *get_function_schema(FunctionIdType function_id)
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        static_assert(
            std::is_same_v<FunctionIdType, typename Derived::FunctionId>, "FunctionIdType must be Derived::FunctionId"
        );

        auto function_schemas = Derived::get_function_schemas();
        for (const auto &function_schema : function_schemas) {
            if (function_schema.name == BROOKESIA_DESCRIBE_ENUM_TO_STR(function_id)) {
                return &function_schema;
            }
        }
        auto error_msg = (boost::format("Service [%1%] function schema not found for function_id: %2%") %
                          Derived::get_name() % BROOKESIA_DESCRIBE_ENUM_TO_STR(function_id)).str();
        printf("%s\n", error_msg.c_str());
        return nullptr;
    }

    /**
     * @brief 根据事件 ID 获取事件 Schema
     * 
     * @tparam EventIdType 事件 ID 类型（必须是 Derived::EventId）
     * @param event_id 事件 ID
     * @return const EventSchema* 事件 Schema 指针，未找到返回 nullptr
     */
    template <typename EventIdType>
    static const EventSchema *get_event_schema(EventIdType event_id)
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        static_assert(
            std::is_same_v<EventIdType, typename Derived::EventId>, "EventIdType must be Derived::EventId"
        );

        auto event_schemas = Derived::get_event_schemas();
        if (BROOKESIA_DESCRIBE_ENUM_TO_NUM(event_id) >= event_schemas.size()) {
            auto error_msg = (boost::format("Service [%1%] event schema index out of range: %2%") %
                              Derived::get_name() % BROOKESIA_DESCRIBE_ENUM_TO_NUM(event_id)).str();
            printf("%s\n", error_msg.c_str());
            return nullptr;
        }
        for (const auto &event_schema : event_schemas) {
            if (event_schema.name == BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id)) {
                return &event_schema;
            }
        }
        auto error_msg = (boost::format("Service [%1%] event schema not found for event_id: %2%") %
                          Derived::get_name() % BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id)).str();
        printf("%s\n", error_msg.c_str());
        return nullptr;
    }

    /**
     * @brief 检查服务是否可用（已注册到 ServiceManager）
     * 
     * @return true 服务已注册，false 服务未注册
     */
    static bool is_available()
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        return (ServiceManager::get_instance().get_service(Derived::get_name().data()) != nullptr);
    }

    /**
     * @brief 检查服务是否正在运行
     * 
     * @return true 服务已启动且运行中，false 服务未启动或未注册
     */
    static bool is_running()
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        return is_available() && ServiceManager::get_instance().get_service(Derived::get_name().data())->is_running();
    }

private:
    /**
     * @brief 服务和函数 Schema 的配对类型
     */
    using ServiceAndSchema = std::pair<std::shared_ptr<ServiceBase>, const FunctionSchema *>;

    /**
     * @brief 验证并获取服务和函数 Schema
     *
     * @tparam FunctionIdType 函数 ID 类型
     * @param[in] function_id 函数 ID
     * @return std::expected 包含 (service, function_schema) 配对或错误信息
     */
    template <typename FunctionIdType>
    static std::expected<ServiceAndSchema, std::string> get_service_and_schema(
        FunctionIdType function_id
    )
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        static_assert(
            std::is_same_v<FunctionIdType, typename Derived::FunctionId>,
            "FunctionIdType must be Derived::FunctionId"
        );

        auto service = ServiceManager::get_instance().get_service(Derived::get_name().data());
        if (!service) {
            return std::unexpected("Service not found");
        }
        auto function_schema = get_function_schema(function_id);
        if (!function_schema) {
            return std::unexpected("Function schema not found");
        }
        return ServiceAndSchema{service, function_schema};
    }

    /**
     * @brief 类型特征：检查类型是否为字符串类型（用于 event_name 参数）
     */
    template<typename T>
    static constexpr bool is_string_type_v =
        std::is_same_v<std::decay_t<T>, std::string> ||
        std::is_same_v<std::decay_t<T>, std::string_view> ||
        std::is_convertible_v<T, std::string>;

    /**
     * @brief 从可调用对象中提取第一个参数类型
     */
    template<typename T>
    struct first_param_type;

    /**
     * @brief 函数指针特化
     */
    template<typename Ret, typename First, typename... Args>
    struct first_param_type<Ret(*)(First, Args...)> {
        using type = First;
    };

    /**
     * @brief const 成员函数特化
     */
    template<typename Ret, typename Class, typename First, typename... Args>
    struct first_param_type<Ret(Class::*)(First, Args...) const> {
        using type = First;
    };

    /**
     * @brief 非 const 成员函数特化
     */
    template<typename Ret, typename Class, typename First, typename... Args>
    struct first_param_type<Ret(Class::*)(First, Args...)> {
        using type = First;
    };

    /**
     * @brief 检查可调用对象的第一个参数是否为 event_name（字符串类型）
     */
    template<typename Callable, typename = void>
    struct has_event_name_first_param_impl : std::false_type {};

    /**
     * @brief 支持 operator() 或函数类型的特化
     */
    template<typename Callable>
    struct has_event_name_first_param_impl<Callable,
           std::void_t<typename first_param_type<decltype(&std::decay_t<Callable>::operator())>::type>>
       : std::bool_constant<is_string_type_v<typename first_param_type<decltype(&std::decay_t<Callable>::operator())>::type>> {};

    /**
     * @brief 函数指针特化
     */
    template<typename Ret, typename First, typename... Args>
    struct has_event_name_first_param_impl<Ret(*)(First, Args...), void>
: std::bool_constant<is_string_type_v<First>> {};

    template<typename Callable>
    static constexpr bool has_event_name_first_param_v = has_event_name_first_param_impl<std::decay_t<Callable>>::value;

    /**
     * @brief 从可调用对象中提取第二个参数类型
     */
    template<typename T>
    struct second_param_type;

    /**
     * @brief 函数指针特化（至少 2 个参数）
     */
    template<typename Ret, typename First, typename Second, typename... Args>
    struct second_param_type<Ret(*)(First, Second, Args...)> {
        using type = Second;
    };

    /**
     * @brief const 成员函数特化（至少 2 个参数）
     */
    template<typename Ret, typename Class, typename First, typename Second, typename... Args>
    struct second_param_type<Ret(Class::*)(First, Second, Args...) const> {
        using type = Second;
    };

    /**
     * @brief 非 const 成员函数特化（至少 2 个参数）
     */
    template<typename Ret, typename Class, typename First, typename Second, typename... Args>
    struct second_param_type<Ret(Class::*)(First, Second, Args...)> {
        using type = Second;
    };

    /**
     * @brief 检查可调用对象的第二个参数是否为 EventItemMap
     */
    template<typename Callable, typename = void>
    struct has_event_items_second_param_impl : std::false_type {};

    /**
     * @brief 支持 operator() 或函数类型（至少 2 个参数）的特化
     */
    template<typename Callable>
    struct has_event_items_second_param_impl<Callable,
           std::void_t<typename second_param_type<decltype(&std::decay_t<Callable>::operator())>::type>>
       : std::bool_constant<std::is_same_v<std::decay_t<typename second_param_type<decltype(&std::decay_t<Callable>::operator())>::type>, EventItemMap>> {};

    /**
     * @brief 函数指针特化（至少 2 个参数）
     */
    template<typename Ret, typename First, typename Second, typename... Args>
    struct has_event_items_second_param_impl<Ret(*)(First, Second, Args...), void>
: std::bool_constant<std::is_same_v<std::decay_t<Second>, EventItemMap>> {};

    template<typename Callable>
    static constexpr bool has_event_items_second_param_v = has_event_items_second_param_impl<std::decay_t<Callable>>::value;

    /**
     * @brief 获取可调用对象的参数数量
     */
    template<typename T>
    struct param_count;

    /**
     * @brief 函数指针特化
     */
    template<typename Ret, typename... Args>
    struct param_count<Ret(*)(Args...)> {
        static constexpr size_t value = sizeof...(Args);
    };

    /**
     * @brief const 成员函数特化
     */
    template<typename Ret, typename Class, typename... Args>
    struct param_count<Ret(Class::*)(Args...) const> {
        static constexpr size_t value = sizeof...(Args);
    };

    /**
     * @brief 非 const 成员函数特化
     */
    template<typename Ret, typename Class, typename... Args>
    struct param_count<Ret(Class::*)(Args...)> {
        static constexpr size_t value = sizeof...(Args);
    };

    /**
     * @brief 获取可调用对象的参数数量（lambda、functor、function）
     */
    template<typename Callable, typename = void>
    struct callable_param_count_impl {
        static constexpr size_t value = 0;
    };

    /**
     * @brief 支持 operator() 的类型特化
     */
    template<typename Callable>
    struct callable_param_count_impl<Callable,
           std::void_t<decltype(&std::decay_t<Callable>::operator())>> {
               static constexpr size_t value = param_count<decltype(&std::decay_t<Callable>::operator())>::value;
           };

    /**
     * @brief 函数指针特化
     */
    template<typename Ret, typename... Args>
    struct callable_param_count_impl<Ret(*)(Args...), void> {
        static constexpr size_t value = sizeof...(Args);
    };

    template<typename Callable>
    static constexpr size_t callable_param_count_v = callable_param_count_impl<std::decay_t<Callable>>::value;

    /**
     * @brief 从 C++ 类型获取对应的 EventItemType
     * 
     * @tparam T C++ 类型
     * @return EventItemType 对应的事件项类型
     */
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
        } else if constexpr (std::is_same_v<DecayedT, boost::json::object>) {
            return EventItemType::Object;
        } else if constexpr (std::is_same_v<DecayedT, boost::json::array>) {
            return EventItemType::Array;
        } else if constexpr (std::is_same_v<DecayedT, RawBuffer>) {
            return EventItemType::RawBuffer;
        } else if constexpr (std::is_same_v<DecayedT, EventItem>) {
            // EventItem 可以匹配任何类型，特殊处理
            return EventItemType::String;  // 占位符，将单独检查
        } else {
            // 未知类型 - 运行时会失败
            return EventItemType::String;
        }
    }

    /**
     * @brief 检查 C++ 类型是否可以从 EventItemType 转换
     * 
     * @tparam T C++ 类型
     * @param schema_type 事件项类型
     * @return true 类型兼容，false 类型不兼容
     */
    template<typename T>
    static bool is_compatible_with_event_item_type(EventItemType schema_type)
    {
        using DecayedT = std::decay_t<T>;

        // EventItem 可以接受任何类型
        if constexpr (std::is_same_v<DecayedT, EventItem>) {
            return true;
        }

        switch (schema_type) {
        case EventItemType::Boolean:
            return std::is_same_v<DecayedT, bool>;
        case EventItemType::Number:
            return std::is_arithmetic_v<DecayedT> &&
                   !std::is_same_v<DecayedT, bool>;
        case EventItemType::String:
            return std::is_same_v<DecayedT, std::string> ||
                   std::is_same_v<DecayedT, std::string_view> ||
                   std::is_convertible_v<DecayedT, std::string>;
        case EventItemType::Object:
            return std::is_same_v<DecayedT, boost::json::object>;
        case EventItemType::Array:
            return std::is_same_v<DecayedT, boost::json::array>;
        case EventItemType::RawBuffer:
            return std::is_same_v<DecayedT, RawBuffer>;
        default:
            return false;
        }
    }

    /**
     * @brief 验证可调用对象参数是否与事件 Schema 匹配
     * 
     * @tparam Args 参数类型列表
     * @param schema 事件 Schema
     * @param error_msg 错误信息输出
     * @return true 参数验证通过，false 参数验证失败
     */
    template<typename... Args>
    static bool validate_params_against_schema(const EventSchema *schema, std::string &error_msg)
    {
        if (!schema) {
            error_msg = "Invalid event schema";
            return false;
        }

        constexpr size_t param_count = sizeof...(Args);
        const size_t schema_items_count = schema->items.size();

        if (param_count != schema_items_count) {
            error_msg = (boost::format(
                             "Parameter count mismatch: callback has %1% parameters (excluding event_name), "
                             "but event schema defines %2% items"
                         ) % param_count % schema_items_count).str();
            return false;
        }

        // 检查每个参数类型
        bool all_compatible = true;
        size_t param_index = 0;

        // 使用折叠表达式检查每个参数类型
        ([&]<typename T>() {
            if (param_index < schema_items_count) {
                const auto &item_schema = schema->items[param_index];
                if (!is_compatible_with_event_item_type<T>(item_schema.type)) {
                    error_msg = (boost::format(
                                     "Parameter type mismatch at index %1% ('%2%'): expected type %3%, "
                                     "but callback parameter type is not compatible"
                                 ) % param_index % item_schema.name % BROOKESIA_DESCRIBE_ENUM_TO_STR(item_schema.type)).str();
                    all_compatible = false;
                }
                param_index++;
            }
        } .template operator()<Args>(), ...);

        return all_compatible;
    }

    /**
     * @brief 提取 EventItem 值并进行类型转换
     * 
     * @tparam T 目标类型
     * @param item 事件项
     * @return T 转换后的目标类型值
     * @throw std::runtime_error 类型不匹配时抛出异常
     */
    template<typename T>
    static T extract_event_item(const EventItem &item)
    {
        using DecayedT = std::decay_t<T>;

        if constexpr (std::is_same_v<DecayedT, EventItem>) {
            // 直接返回 EventItem
            return item;
        } else if (auto *val = std::get_if<DecayedT>(&item)) {
            // 类型直接匹配
            return *val;
        } else {
            // 类型不匹配 - 抛出异常
            throw std::runtime_error("Event item type mismatch");
        }
    }

    /**
     * @brief 从 EventItemMap 中按 Schema 顺序提取参数（内部实现）
     * 
     * @tparam Args 参数类型列表
     * @tparam Is 索引序列
     * @param schema 事件 Schema
     * @param items 事件项映射
     * @return std::tuple<std::decay_t<Args>...> 参数元组
     */
    template<typename... Args, std::size_t... Is>
    static std::tuple<std::decay_t<Args>...> extract_parameters_impl(
        const EventSchema *schema,
        const EventItemMap &items,
        std::index_sequence<Is...>
    )
    {
        if (!schema || schema->items.size() < sizeof...(Args)) {
            throw std::runtime_error("Event schema mismatch");
        }

        return std::make_tuple(
                   extract_event_item<std::decay_t<Args>>(items.at(schema->items[Is].name))...
               );
    }

    /**
     * @brief 从 EventItemMap 中按 Schema 顺序提取参数
     * 
     * @tparam Args 参数类型列表
     * @param schema 事件 Schema
     * @param items 事件项映射
     * @return std::tuple<std::decay_t<Args>...> 参数元组
     */
    template<typename... Args>
    static std::tuple<std::decay_t<Args>...> extract_parameters(
        const EventSchema *schema,
        const EventItemMap &items
    )
    {
        return extract_parameters_impl<Args...>(schema, items, std::index_sequence_for<Args...> {});
    }

    /**
     * @brief 提取参数，将 event_name 作为第一个参数
     * 
     * FirstArg 应为字符串类型（event_name），RestArgs 来自 Schema
     * 
     * @tparam FirstArg 第一个参数类型（event_name）
     * @tparam RestArgs 剩余参数类型
     * @param event_name 事件名称
     * @param schema 事件 Schema
     * @param items 事件项映射
     * @return 包含 event_name 和其余参数的元组
     */
    template<typename FirstArg, typename... RestArgs>
    static auto extract_parameters_with_event_name(
        const std::string &event_name,
        const EventSchema *schema,
        const EventItemMap &items
    )
    {
        // 第一个参数始终是 event_name
        if constexpr (sizeof...(RestArgs) == 0) {
            // 只有 event_name 参数
            return std::make_tuple(event_name);
        } else {
            // event_name + 从 items 提取的其他参数
            auto rest_params = extract_parameters<RestArgs...>(schema, items);
            return std::tuple_cat(std::make_tuple(event_name), rest_params);
        }
    }

    /**
     * @brief 跳过参数包中的第一个类型进行验证
     * 
     * @tparam First 第一个类型（跳过）
     * @tparam Rest 剩余类型
     * @param schema 事件 Schema
     * @param error_msg 错误信息输出
     * @return true 参数验证通过，false 参数验证失败
     */
    template<typename First, typename... Rest>
    static bool validate_params_skip_first(const EventSchema *schema, std::string &error_msg)
    {
        return validate_params_against_schema<Rest...>(schema, error_msg);
    }

    /**
     * @brief 函数指针版本的事件订阅实现
     * 
     * 第一个参数 (Args[0]) 始终是 event_name（字符串类型）
     * 其余参数 (Args[1]...) 来自事件 Schema
     * 
     * @tparam EventIdType 事件 ID 类型
     * @tparam ReturnType 返回类型
     * @tparam Args 参数类型列表
     * @param event_id 事件 ID
     * @param schema 事件 Schema
     * @param callback 回调函数指针
     * @return EventRegistry::SignalConnection 信号连接对象
     */
    template <typename EventIdType, typename ReturnType, typename... Args>
    static EventRegistry::SignalConnection subscribe_event_impl(
        EventIdType event_id, const EventSchema *schema, ReturnType(*callback)(Args...)
    )
    {
        static_assert(sizeof...(Args) >= 1, "Callback must have at least event_name parameter");
        static_assert((ConvertibleToEventItem<Args> &&...),
                      "All callback parameter types must be convertible to/from EventItem");

        // 验证参数类型（跳过第一个参数 event_name）
        std::string error_msg;
        if (!validate_params_skip_first<Args...>(schema, error_msg)) {
            error_msg = (boost::format("Event [%1%] parameter type validation failed: %2%") %
                         BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id) % error_msg).str();
            printf("%s\n", error_msg.c_str());
            return EventRegistry::SignalConnection();
        }

        auto adapter = [schema, callback](const std::string & event_name, const EventItemMap & items) {
            try {
                // 第一个参数始终是 event_name，其余来自 items
                auto params = extract_parameters_with_event_name<Args...>(event_name, schema, items);
                std::apply(callback, params);
            } catch (const std::exception &e) {
                // 处理参数提取错误
                auto error_msg = (boost::format("Event [%1%] exception: %2%") % event_name % e.what()).str();
                printf("%s\n", error_msg.c_str());
            }
        };

        auto service = ServiceManager::get_instance().get_service(Derived::get_name().data());
        if (!service) {
            return EventRegistry::SignalConnection();
        }
        return service->subscribe_event(BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id), adapter);
    }

    /**
     * @brief Lambda 和 functor 版本的事件订阅实现
     * 
     * @tparam EventIdType 事件 ID 类型
     * @tparam Callable 可调用对象类型
     * @param event_id 事件 ID
     * @param schema 事件 Schema
     * @param callback 回调函数
     * @return EventRegistry::SignalConnection 信号连接对象
     */
    template <typename EventIdType, typename Callable>
    static EventRegistry::SignalConnection subscribe_event_impl(
        EventIdType event_id, const EventSchema *schema, Callable &&callback
    )
    {
        using CallableType = std::decay_t<Callable>;

        // 检查是否是 lambda 或具有 operator() 的 functor
        if constexpr (requires { &CallableType::operator(); }) {
            return subscribe_event_lambda_impl(event_id, schema, std::forward<Callable>(callback),
                                               &CallableType::operator());
        } else {
            // 回退：假设是函数指针或 std::function
            return subscribe_event_impl(event_id, schema, +callback);
        }
    }

    /**
     * @brief const lambda 的事件订阅辅助方法
     * 
     * 第一个参数 (Args[0]) 始终是 event_name（字符串类型）
     * 其余参数 (Args[1]...) 来自事件 Schema
     * 
     * @tparam EventIdType 事件 ID 类型
     * @tparam Callable 可调用对象类型
     * @tparam ReturnType 返回类型
     * @tparam Class 类类型
     * @tparam Args 参数类型列表
     * @param event_id 事件 ID
     * @param schema 事件 Schema
     * @param callback 回调函数
     * @param op operator() 指针
     * @return EventRegistry::SignalConnection 信号连接对象
     */
    template <typename EventIdType, typename Callable, typename ReturnType, typename Class, typename... Args>
    static EventRegistry::SignalConnection subscribe_event_lambda_impl(
        EventIdType event_id, const EventSchema *schema, Callable &&callback,
        ReturnType(Class::*)(Args...) const
    )
    {
        static_assert(sizeof...(Args) >= 1, "Callback must have at least event_name parameter");
        static_assert((ConvertibleToEventItem<Args> &&...),
                      "All callback parameter types must be convertible to/from EventItem");

        // 验证参数类型（跳过第一个参数 event_name）
        std::string error_msg;
        if (!validate_params_skip_first<Args...>(schema, error_msg)) {
            error_msg = (boost::format("Event [%1%] parameter type validation failed: %2%") %
                         BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id) % error_msg).str();
            printf("%s\n", error_msg.c_str());
            return EventRegistry::SignalConnection();
        }

        auto adapter = [schema, cb = std::forward<Callable>(callback)](
        const std::string & event_name, const EventItemMap & items) mutable {
            try
            {
                // 第一个参数始终是 event_name，其余来自 items
                auto params = extract_parameters_with_event_name<Args...>(event_name, schema, items);
                std::apply(cb, params);
            } catch (const std::exception &e)
            {
                // 处理参数提取错误
                auto error_msg = (boost::format("Event [%1%] exception: %2%") % event_name % e.what()).str();
                printf("%s\n", error_msg.c_str());
            }
        };

        auto service = ServiceManager::get_instance().get_service(Derived::get_name().data());
        if (!service) {
            return EventRegistry::SignalConnection();
        }
        return service->subscribe_event(BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id), adapter);
    }

    /**
     * @brief 非 const lambda 的事件订阅辅助方法
     * 
     * 第一个参数 (Args[0]) 始终是 event_name（字符串类型）
     * 其余参数 (Args[1]...) 来自事件 Schema
     * 
     * @tparam EventIdType 事件 ID 类型
     * @tparam Callable 可调用对象类型
     * @tparam ReturnType 返回类型
     * @tparam Class 类类型
     * @tparam Args 参数类型列表
     * @param event_id 事件 ID
     * @param schema 事件 Schema
     * @param callback 回调函数
     * @param op operator() 指针
     * @return EventRegistry::SignalConnection 信号连接对象
     */
    template <typename EventIdType, typename Callable, typename ReturnType, typename Class, typename... Args>
    static EventRegistry::SignalConnection subscribe_event_lambda_impl(
        EventIdType event_id, const EventSchema *schema, Callable &&callback,
        ReturnType(Class::*)(Args...)
    )
    {
        static_assert(sizeof...(Args) >= 1, "Callback must have at least event_name parameter");
        static_assert((ConvertibleToEventItem<Args> &&...),
                      "All callback parameter types must be convertible to/from EventItem");

        // 验证参数类型（跳过第一个参数 event_name）
        std::string error_msg;
        if (!validate_params_skip_first<Args...>(schema, error_msg)) {
            error_msg = (boost::format("Event [%1%] parameter type validation failed: %2%") %
                         BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id) % error_msg).str();
            printf("%s\n", error_msg.c_str());
            return EventRegistry::SignalConnection();
        }

        auto adapter = [schema, cb = std::forward<Callable>(callback)](
        const std::string & event_name, const EventItemMap & items) mutable {
            try
            {
                // 第一个参数始终是 event_name，其余来自 items
                auto params = extract_parameters_with_event_name<Args...>(event_name, schema, items);
                std::apply(cb, params);
            } catch (const std::exception &e)
            {
                // 处理参数提取错误
                auto error_msg = (boost::format("Event [%1%] exception: %2%") % event_name % e.what()).str();
                printf("%s\n", error_msg.c_str());
            }
        };

        auto service = ServiceManager::get_instance().get_service(Derived::get_name().data());
        if (!service) {
            return EventRegistry::SignalConnection();
        }
        return service->subscribe_event(BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id), adapter);
    }

public:
    /**
     * @brief 处理函数结果并转换为期望的返回类型
     *
     * @tparam ReturnType 期望的返回类型
     * @param[in] result 服务调用的函数结果
     * @return std::expected 包含 ReturnType 或错误信息
     */
    template <typename ReturnType>
    static std::expected<ReturnType, std::string> process_function_result(const FunctionResult &result)
    {
        if (!result.success) {
            return std::unexpected(result.error_message);
        }
        if constexpr (std::is_same_v<ReturnType, void>) {
            return {};
        } else {
            if (!result.has_data()) {
                return std::unexpected("Function result has no data");
            }
            auto data = std::get_if<ReturnType>(&result.data.value());
            if (!data) {
                return std::unexpected("Invalid function result type");
            }
            return *data;
        }
    }

    /**
     * @brief 同步调用函数，支持可变参数（超时时间放在末尾）
     *
     * @tparam ReturnType 期望的返回类型（默认为 void）
     * @tparam FunctionIdType 函数标识符类型（枚举）
     * @tparam Args 函数参数类型（必须可转换为 FunctionValue）
     * @param function_id 函数标识符
     * @param args 函数参数列表，最后一个参数可以是 Timeout(ms)
     * @return std::expected<ReturnType, std::string> 函数结果或错误
     *
     * @note 参数按顺序打包到 std::vector<FunctionValue> 中
     * @note 最后一个参数可以是 Timeout(毫秒) 来指定自定义超时时间
     * @note 所有非 Timeout 参数必须满足 `ConvertibleToFunctionValue` 概念
     *
     * @code{.cpp}
     * // 无参数，使用默认超时
     * auto result = call_function_sync<int>(FunctionId::GetValue);
     *
     * // 带参数，使用默认超时
     * auto result = call_function_sync<int>(FunctionId::Add, 1.0, 2.0);
     *
     * // 带自定义超时时间（放在末尾）
     * auto result = call_function_sync<int>(FunctionId::Add, 1.0, 2.0, Timeout(500));
     * @endcode
     */
    template <typename ReturnType = void, typename FunctionIdType, typename... Args>
    static std::expected<ReturnType, std::string> call_function_sync(
        FunctionIdType function_id, Args && ... args
    )
    {
        if constexpr (sizeof...(Args) == 0) {
            // 无参数，使用默认超时和空参数列表
            auto service_and_schema = get_service_and_schema(function_id);
            if (!service_and_schema) {
                return std::unexpected(service_and_schema.error());
            }
            auto &[service, function_schema] = *service_and_schema;

            auto result = service->call_function_sync(function_schema->name, FunctionParameterMap{});
            return process_function_result<ReturnType>(result);
        } else {
            // 检查最后一个参数是否为 Timeout
            constexpr bool has_timeout = IsTimeout < std::tuple_element_t < sizeof...(Args) - 1, std::tuple<Args... >>>;

            if constexpr (has_timeout) {
                // 从最后一个参数提取超时时间，转发其余参数
                return [&]<std::size_t... Is>(std::index_sequence<Is...>) -> std::expected<ReturnType, std::string> {
                    auto args_tuple = std::forward_as_tuple(std::forward<Args>(args)...);
                    uint32_t timeout_ms = std::get < sizeof...(Args) - 1 > (args_tuple).value;

                    auto service_and_schema = get_service_and_schema(function_id);
                    if (!service_and_schema)
                    {
                        return std::unexpected(service_and_schema.error());
                    }
                    auto &[service, function_schema] = *service_and_schema;

                    // 将参数打包到 std::vector<FunctionValue>（排除最后一个 Timeout）
                    std::vector<FunctionValue> parameters_values;
                    parameters_values.reserve(sizeof...(Is));
                    (parameters_values.emplace_back(std::get<Is>(std::move(args_tuple))), ...);

                    auto result = service->call_function_sync(function_schema->name, std::move(parameters_values), timeout_ms);
                    return process_function_result<ReturnType>(result);
                }(std::make_index_sequence < sizeof...(Args) - 1 > {});
            } else {
                // 未指定超时，使用默认超时
                static_assert(
                    (ConvertibleToFunctionValue<Args> &&...), "All arguments must be convertible to FunctionValue"
                );

                auto service_and_schema = get_service_and_schema(function_id);
                if (!service_and_schema) {
                    return std::unexpected(service_and_schema.error());
                }
                auto &[service, function_schema] = *service_and_schema;

                // 将参数打包到 std::vector<FunctionValue>
                std::vector<FunctionValue> parameters_values;
                parameters_values.reserve(sizeof...(Args));
                (parameters_values.emplace_back(std::forward<Args>(args)), ...);

                auto result = service->call_function_sync(function_schema->name, std::move(parameters_values));
                return process_function_result<ReturnType>(result);
            }
        }
    }

    /**
     * @brief 异步调用函数，支持可变参数
     *
     * @tparam FunctionIdType 函数标识符类型（枚举）
     * @tparam Args 函数参数类型（必须可转换为 FunctionValue，末尾可选 FunctionResultHandler）
     * @param function_id 函数标识符
     * @param args 函数参数列表，末尾可选 FunctionResultHandler
     * @return true 调用提交成功，false 调用提交失败
     *
     * @note 参数按顺序打包到 std::vector<FunctionValue> 中
     * @note 所有参数（除可选的 FunctionResultHandler 外）必须满足 ConvertibleToFunctionValue 概念
     * @note 当第一个参数是 FunctionParameterMap 或 boost::json::object 时不使用此重载
     *
     * @code{.cpp}
     * // 无参数
     * call_function_async(FunctionId::GetValue);
     *
     * // 带参数
     * call_function_async(FunctionId::Add, 1.0, 2.0);
     *
     * // 带回调处理器
     * call_function_async(FunctionId::Add, 1.0, 2.0, [](FunctionResult &&result) {
     *     // 处理结果
     * });
     * @endcode
     */
    template <typename FunctionIdType, typename... Args>
    static bool call_function_async(FunctionIdType function_id, Args &&... args)
    {
        if constexpr (sizeof...(Args) == 0) {
            // 无参数，使用空参数列表
            auto service_and_schema = get_service_and_schema(function_id);
            if (!service_and_schema) {
                return false;
            }
            auto &[service, function_schema] = *service_and_schema;

            return service->call_function_async(function_schema->name, FunctionParameterMap{});
        } else {
            // 检查最后一个参数是否为 FunctionResultHandler
            constexpr bool has_handler = IsFunctionResultHandler < std::tuple_element_t < sizeof...(Args) - 1, std::tuple<Args... >>>;

            if constexpr (has_handler) {
                // 从最后一个参数提取处理器，转发其余参数
                return [&]<std::size_t... Is>(std::index_sequence<Is...>) -> bool {
                    auto args_tuple = std::forward_as_tuple(std::forward<Args>(args)...);
                    auto handler = std::get < sizeof...(Args) - 1 > (args_tuple);

                    auto service_and_schema = get_service_and_schema(function_id);
                    if (!service_and_schema)
                    {
                        return false;
                    }
                    auto &[service, function_schema] = *service_and_schema;

                    if constexpr (sizeof...(Is) == 0)
                    {
                        // 只有处理器，无参数
                        return service->call_function_async(function_schema->name, FunctionParameterMap{}, handler);
                    } else
                    {
                        // 将参数打包到 std::vector<FunctionValue>（排除最后一个 handler）
                        std::vector<FunctionValue> parameters_values;
                        parameters_values.reserve(sizeof...(Is));
                        (parameters_values.emplace_back(std::get<Is>(std::move(args_tuple))), ...);

                        return service->call_function_async(function_schema->name, std::move(parameters_values), handler);
                    }
                }(std::make_index_sequence < sizeof...(Args) - 1 > {});
            } else {
                // 未指定处理器
                static_assert(
                    (ConvertibleToFunctionValue<Args> &&...), "All arguments must be convertible to FunctionValue"
                );

                auto service_and_schema = get_service_and_schema(function_id);
                if (!service_and_schema) {
                    return false;
                }
                auto &[service, function_schema] = *service_and_schema;

                // 将参数打包到 std::vector<FunctionValue>
                std::vector<FunctionValue> parameters_values;
                parameters_values.reserve(sizeof...(Args));
                (parameters_values.emplace_back(std::forward<Args>(args)), ...);

                return service->call_function_async(function_schema->name, std::move(parameters_values), nullptr);
            }
        }
    }

    /**
     * @brief 使用原始 SignalSlot 订阅事件
     *
     * @tparam EventIdType 事件标识符类型（枚举）
     * @param event_id 事件标识符
     * @param slot 信号槽函数，签名为: void(const std::string &event_name, const EventItemMap &event_items)
     * @return EventRegistry::SignalConnection 连接对象（作用域对象，析构时自动取消订阅）
     *
     * @code{.cpp}
     * auto conn = subscribe_event(EventId::ValueChanged,
     *     [](const std::string &event_name, const EventItemMap &items) {
     *         // 直接处理原始 items
     *     });
     * @endcode
     */
    template <typename EventIdType>
    static EventRegistry::SignalConnection subscribe_event(EventIdType event_id, EventRegistry::SignalSlot slot)
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        static_assert(
            std::is_same_v<EventIdType, typename Derived::EventId>, "EventIdType must be Derived::EventId"
        );

        auto service = ServiceManager::get_instance().get_service(Derived::get_name().data());
        if (!service) {
            return EventRegistry::SignalConnection();
        }
        return service->subscribe_event(BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id), slot);
    }

    /**
     * @brief 使用自动参数提取订阅事件
     *
     * @tparam EventIdType 事件标识符类型（枚举）
     * @tparam Callable 可调用对象类型（lambda、函数、std::function 等）
     * @param event_id 事件标识符
     * @param callback 回调函数，第一个参数为 event_name，其余参数按事件 Schema 顺序匹配
     * @return EventRegistry::SignalConnection 连接对象（作用域对象，析构时自动取消订阅）
     *
     * @note REQUIRED: 第一个参数必须是 `std::string` 或 `std::string_view` 用于接收 `event_name`
     * @note 第二个参数不能是 `EventItemMap`；如需直接访问原始 items，请使用另一个重载
     * @note 剩余参数从 `EventItemMap` 中按事件 Schema 顺序提取
     * @note 所有非 `event_name` 参数类型必须满足 `ConvertibleToEventItem` 概念
     * @note 参数类型必须与 map 中的实际 `EventItem` 类型匹配
     *
     * @code{.cpp}
     * // 事件有两个 Schema 参数: (string name, double value)
     * auto conn = subscribe_event(EventId::ValueChanged,
     *     [](const std::string &event_name, const std::string &name, double value) {
     *         std::cout << event_name << ": " << name << " = " << value << std::endl;
     *     });
     *
     * // 事件没有 Schema 参数，只有 event_name
     * auto conn = subscribe_event(EventId::Ready,
     *     [](const std::string &event_name) {
     *         std::cout << event_name << " triggered!" << std::endl;
     *     });
     *
     * // 使用 string_view 作为 event_name
     * auto conn = subscribe_event(EventId::StatusChanged,
     *     [](std::string_view event_name, bool status) {
     *         std::cout << event_name << ": " << (status ? "ON" : "OFF") << std::endl;
     *     });
     * @endcode
     */
    template <typename EventIdType, typename Callable>
    requires (has_event_name_first_param_v<Callable> &&
              !has_event_items_second_param_v<Callable>)
    static EventRegistry::SignalConnection subscribe_event(
        EventIdType event_id, Callable &&callback
    )
    {
        static_assert(DerivedMeta<Derived>, "Derived must satisfy DerivedMeta concept");
        static_assert(
            std::is_same_v<EventIdType, typename Derived::EventId>, "EventIdType must be Derived::EventId"
        );

        // 获取事件 Schema 以了解参数顺序
        auto event_schema = Derived::get_event_schema(event_id);
        if (!event_schema) {
            return EventRegistry::SignalConnection();
        }

        // 验证参数数量：可调用对象的参数（减去 event_name）应与 schema items 匹配
        constexpr size_t callable_params = callable_param_count_v<Callable>;
        constexpr size_t expected_params_with_event_name = 1;  // event_name 是必需的

        // 检查参数数量是否匹配（callable_params 应该是 schema_items + 1（event_name））
        const size_t schema_items_count = event_schema->items.size();
        const size_t expected_callable_params = schema_items_count + expected_params_with_event_name;

        if (callable_params != expected_callable_params) {
            auto error_msg = (boost::format(
                                  "Event [%1%] parameter count mismatch: callback has %2% parameters "
                                  "(including event_name), but event schema defines %3% items. Expected %4% total parameters."
                              ) % BROOKESIA_DESCRIBE_ENUM_TO_STR(event_id) % callable_params % schema_items_count %
                              expected_callable_params).str();
            printf("%s\n", error_msg.c_str());
            return EventRegistry::SignalConnection();
        }

        // 创建适配器，提取参数并调用用户回调
        return subscribe_event_impl(event_id, event_schema, std::forward<Callable>(callback));
    }

    /**
     * @brief 将 std::expected 转换为 FunctionResult
     *
     * @tparam T 返回值类型，可以是 void 或任何可转换为 FunctionValue 的类型
     * @param[in] result std::expected 对象
     * @return FunctionResult 转换后的结果
     */
    template<typename T>
    static FunctionResult to_function_result(std::expected<T, std::string> &&result)
    {
        if (result) {
            if constexpr (std::is_void_v<T>) {
                return FunctionResult{.success = true};
            } else {
                return FunctionResult{
                    .success = true,
                    .data = FunctionValue(std::move(result.value()))
                };
            }
        } else {
            return FunctionResult{
                .success = false,
                .error_message = result.error()
            };
        }
    }

    /**
     * @brief 事件监视器，用于监控和等待特定事件
     *
     * @tparam EventIdValue 要监控的特定 EventId 枚举值
     *
     * @code{.cpp}
     * // 创建 WiFi GeneralEventHappened 事件的监视器
     * WifiHelper::EventMonitor<WifiHelper::EventId::GeneralEventHappened> monitor;
     * monitor.start();
     * // ... 触发某些操作 ...
     * bool got_event = monitor.wait_for(std::vector<service::EventItem>{"Connected", false}, 5000);
     * monitor.stop();
     * @endcode
     */
    template<auto EventIdValue>
    requires (std::is_same_v<decltype(EventIdValue), typename Derived::EventId>)
    class EventMonitor {
    public:
        using ReceivedItmes = std::vector<EventItem>;

        EventMonitor() = default;
        ~EventMonitor() = default;

        EventMonitor(const EventMonitor &) = delete;
        EventMonitor &operator=(const EventMonitor &) = delete;
        EventMonitor(EventMonitor &&) = default;
        EventMonitor &operator=(EventMonitor &&) = default;

        /**
         * @brief 开始监控事件
         * @return true 成功开始监控，false 已在监控或失败
         */
        bool start()
        {
            if (is_running()) {
                return true;
            }

            std::lock_guard<std::mutex> lock(mutex_);
            connection_ = subscribe_event(EventIdValue,
            [this](const std::string & event_name, const EventItemMap & items) {
                std::lock_guard<std::mutex> lock(mutex_);
                ReceivedItmes event;
                event.reserve(items.size());
                for (const auto &[name, item] : items) {
                    event.push_back(item);
                }
                received_items_.push_back(std::move(event));
                cv_.notify_all();
            });

            return connection_.connected();
        }

        /**
         * @brief 停止监控事件
         */
        void stop()
        {
            if (!is_running()) {
                return;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                connection_.disconnect();
            }

            clear();
        }

        /**
         * @brief 清除所有已接收的事件
         */
        void clear()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            received_items_.clear();
        }

        /**
         * @brief 等待包含特定项的事件
         *
         * @param expected_items 期望找到的项
         * @param timeout_ms 最大等待时间（毫秒）
         * @return true 收到匹配的项，false 超时
         */
        bool wait_for(const ReceivedItmes &expected_items, uint32_t timeout_ms)
        {
            if (!is_running()) {
                return false;
            }

            std::unique_lock<std::mutex> lock(mutex_);

            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

            while (true) {
                for (const auto &items : received_items_) {
                    if (items == expected_items) {
                        return true;
                    }
                }

                if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
                    return false;
                }
            }
        }

        /**
         * @brief 在超时时间内等待任何事件
         *
         * @param timeout_ms 最大等待时间（毫秒）
         * @return true 收到任何事件，false 超时
         */
        bool wait_for_any(uint32_t timeout_ms)
        {
            std::unique_lock<std::mutex> lock(mutex_);

            if (!received_items_.empty()) {
                return true;
            }

            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            return cv_.wait_until(lock, deadline, [this]() {
                return !received_items_.empty();
            });
        }

        /**
         * @brief 获取已接收事件的数量
         * @return 自 start() 或上次 clear() 以来接收的事件数量
         */
        size_t get_count() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return received_items_.size();
        }

        /**
         * @brief 检查是否收到特定的项
         *
         * @param expected_items 期望找到的项
         * @return true 在已接收项中找到匹配的项，false 未找到
         */
        bool has(const ReceivedItmes &expected_items) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &items : received_items_) {
                if (items == expected_items) {
                    return true;
                }
            }
            return false;
        }

        /**
         * @brief 获取所有已接收的事件（未过滤）
         * @return 所有已接收事件的副本
         */
        const std::vector<ReceivedItmes> &get_all() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return received_items_;
        }

        /**
         * @brief 获取最后一个接收的事件
         * @return std::optional 包含最后接收的项，若未收到任何项则为 std::nullopt
         */
        std::optional<ReceivedItmes> get_last() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (received_items_.empty()) {
                return std::nullopt;
            }
            return received_items_.back();
        }

    private:
        template<typename... Args, size_t... Is>
        static std::optional<std::tuple<Args...>> try_extract_items(
                const ReceivedItmes &items, std::index_sequence<Is...>)
        {
            if (((std::holds_alternative<Args>(items[Is])) && ...)) {
                return std::make_tuple(std::get<Args>(items[Is])...);
            }
            return std::nullopt;
        }

    public:
        /**
         * @brief Get received events filtered by item types and extracted as tuples
         *
         * @tparam Args Expected types for each position in the event (bool, double, std::string,
         *              boost::json::object, boost::json::array, RawBuffer)
         * @return Vector of tuples containing extracted values from matching events
         *
         * @code{.cpp}
         * // Get events where first item is string and second is bool
         * auto events = monitor.get_all<std::string, bool>();
         * for (const auto& [str_val, bool_val] : events) {
         *     // use str_val and bool_val
         * }
         * @endcode
         */
        template<typename... Args>
        std::vector<std::tuple<Args...>> get_all() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::vector<std::tuple<Args...>> result;

            for (const auto &items : received_items_) {
                if (items.size() >= sizeof...(Args)) {
                    auto extracted = try_extract_items<Args...>(items, std::index_sequence_for<Args...> {});
                    if (extracted) {
                        result.push_back(std::move(*extracted));
                    }
                }
            }

            return result;
        }

        /**
         * @brief Get the last received event filtered by item types and extracted as tuple
         *
         * @tparam Args Expected types for each position in the event (bool, double, std::string,
         *              boost::json::object, boost::json::array, RawBuffer)
         * @return std::optional containing tuple of extracted values if the last event matches,
         *         std::nullopt if no events or type mismatch
         *
         * @code{.cpp}
         * // Get last event where first item is string and second is bool
         * auto last_event = monitor.get_last<std::string, bool>();
         * if (last_event.has_value()) {
         *     const auto &[event_str, is_unexpected] = last_event.value();
         *     // Or use std::get<0>/std::get<1>
         *     const auto &event_str = std::get<0>(last_event.value());
         *     bool is_unexpected = std::get<1>(last_event.value());
         * }
         *
         * // Get last event with single boost::json::array item
         * auto last_scan = monitor.get_last<boost::json::array>();
         * if (last_scan.has_value()) {
         *     const auto &ap_infos_array = std::get<0>(last_scan.value());
         * }
         * @endcode
         */
        template<typename... Args>
        std::optional<std::tuple<Args...>> get_last() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (received_items_.empty()) {
                return std::nullopt;
            }
            return try_extract_items<Args...>(received_items_.back(), std::index_sequence_for<Args...> {});
        }

        /**
         * @brief Check if currently running
         * @return true if actively running
         */
        bool is_running() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return connection_.connected();
        }

    private:
        mutable std::mutex mutex_;
        std::condition_variable cv_;
        EventRegistry::SignalConnection connection_;
        std::vector<ReceivedItmes> received_items_;
    };
};

} // namespace esp_brookesia::service::helper

// ============================================================================
// Helper macros: Simplify FunctionHandlerMap writing
// ============================================================================

/**
 * @brief Create a zero-parameter function handler based on Derived and FunctionId
 *
 * @param Derived The derived class type
 * @param function_id FunctionId enum value
 * @param func_call Actual function call (e.g., function_get_volume())
 *
 * Example:
 * BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(MyService, MyService::FunctionId::GetVolume, function_get_volume())
 */
#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_0(Derived, function_id, func_call) \
    [&]() { \
        auto schema = esp_brookesia::service::helper::Base<Derived>::get_function_schema(function_id); \
        std::string func_name = (schema && !schema->name.empty()) ? schema->name : ""; \
        return std::make_pair( \
            std::move(func_name), \
            [this](esp_brookesia::service::FunctionParameterMap &&) -> esp_brookesia::service::FunctionResult { \
                return esp_brookesia::service::helper::Base<Derived>::to_function_result(func_call); \
            } \
        ); \
    }()

/**
 * @brief Create a single-parameter function handler based on Derived and FunctionId
 *
 * @param Derived The derived class type
 * @param function_id FunctionId enum value
 * @param param_type Parameter C++ type (e.g., std::string, double)
 * @param func_call Function call, use PARAM as parameter placeholder
 *
 * Example:
 * BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(MyService, MyService::FunctionId::PlayUrl, std::string, function_play_url(PARAM))
 */
#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_1(Derived, function_id, param_type, func_call) \
    [&]() { \
        auto schema = esp_brookesia::service::helper::Base<Derived>::get_function_schema(function_id); \
        std::string func_name = (schema && !schema->name.empty()) ? schema->name : ""; \
        std::string param_name = (schema && !schema->parameters.empty() && !schema->parameters[0].name.empty()) ? schema->parameters[0].name : ""; \
        return std::make_pair( \
            std::move(func_name), \
            [this, param_name = std::move(param_name)](esp_brookesia::service::FunctionParameterMap &&args) -> esp_brookesia::service::FunctionResult { \
                if (param_name.empty()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter name is empty" \
                    }; \
                } \
                auto it = args.find(param_name); \
                if (it == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param_name \
                    }; \
                } \
                auto *param_ptr = std::get_if<param_type>(&it->second); \
                if (!param_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param_name \
                    }; \
                } \
                auto &PARAM = *param_ptr; \
                return esp_brookesia::service::helper::Base<Derived>::to_function_result(func_call); \
            } \
        ); \
    }()

/**
 * @brief Create a two-parameter function handler based on Derived and FunctionId
 *
 * @param Derived The derived class type
 * @param function_id FunctionId enum value
 * @param param1_type First parameter C++ type
 * @param param2_type Second parameter C++ type
 * @param func_call Function call, use PARAM1, PARAM2 as parameter placeholders
 *
 * Example:
 * BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2(MyService, MyService::FunctionId::Add, double, double,
 *                     function_add(PARAM1, PARAM2))
 */
#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_2(Derived, function_id, param1_type, param2_type, func_call) \
    [&]() { \
        auto schema = esp_brookesia::service::helper::Base<Derived>::get_function_schema(function_id); \
        std::string func_name = (schema && !schema->name.empty()) ? schema->name : ""; \
        std::string param1_name = (schema && schema->parameters.size() >= 1 && !schema->parameters[0].name.empty()) ? schema->parameters[0].name : ""; \
        std::string param2_name = (schema && schema->parameters.size() >= 2 && !schema->parameters[1].name.empty()) ? schema->parameters[1].name : ""; \
        return std::make_pair( \
            std::move(func_name), \
            [this, param1_name = std::move(param1_name), param2_name = std::move(param2_name)](esp_brookesia::service::FunctionParameterMap &&args) -> esp_brookesia::service::FunctionResult { \
                if (param1_name.empty() || param2_name.empty()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter name is empty" \
                    }; \
                } \
                auto it1 = args.find(param1_name); \
                if (it1 == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param1_name \
                    }; \
                } \
                auto it2 = args.find(param2_name); \
                if (it2 == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param2_name \
                    }; \
                } \
                auto *param1_ptr = std::get_if<param1_type>(&it1->second); \
                if (!param1_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param1_name \
                    }; \
                } \
                auto *param2_ptr = std::get_if<param2_type>(&it2->second); \
                if (!param2_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param2_name \
                    }; \
                } \
                auto &PARAM1 = *param1_ptr; \
                auto &PARAM2 = *param2_ptr; \
                return esp_brookesia::service::helper::Base<Derived>::to_function_result(func_call); \
            } \
        ); \
    }()

/**
 * @brief Create a three-parameter function handler based on Derived and FunctionId
 *
 * @param Derived The derived class type
 * @param function_id FunctionId enum value
 * @param param1_type First parameter C++ type
 * @param param2_type Second parameter C++ type
 * @param param3_type Third parameter C++ type
 * @param func_call Function call, use PARAM1, PARAM2, PARAM3 as parameter placeholders
 *
 * Example:
 * BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_3(MyService, MyService::FunctionId::SetConfig, std::string, int, bool,
 *                     function_set_config(PARAM1, PARAM2, PARAM3))
 */
#define BROOKESIA_SERVICE_HELPER_FUNC_HANDLER_3(Derived, function_id, param1_type, param2_type, param3_type, func_call) \
    [&]() { \
        auto schema = esp_brookesia::service::helper::Base<Derived>::get_function_schema(function_id); \
        std::string func_name = (schema && !schema->name.empty()) ? schema->name : ""; \
        std::string param1_name = (schema && schema->parameters.size() >= 1 && !schema->parameters[0].name.empty()) ? schema->parameters[0].name : ""; \
        std::string param2_name = (schema && schema->parameters.size() >= 2 && !schema->parameters[1].name.empty()) ? schema->parameters[1].name : ""; \
        std::string param3_name = (schema && schema->parameters.size() >= 3 && !schema->parameters[2].name.empty()) ? schema->parameters[2].name : ""; \
        return std::make_pair( \
            std::move(func_name), \
            [this, param1_name = std::move(param1_name), param2_name = std::move(param2_name), param3_name = std::move(param3_name)](esp_brookesia::service::FunctionParameterMap &&args) -> esp_brookesia::service::FunctionResult { \
                if (param1_name.empty() || param2_name.empty() || param3_name.empty()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter name is empty" \
                    }; \
                } \
                auto it1 = args.find(param1_name); \
                if (it1 == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param1_name \
                    }; \
                } \
                auto it2 = args.find(param2_name); \
                if (it2 == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param2_name \
                    }; \
                } \
                auto it3 = args.find(param3_name); \
                if (it3 == args.end()) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter not found: " + param3_name \
                    }; \
                } \
                auto *param1_ptr = std::get_if<param1_type>(&it1->second); \
                if (!param1_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param1_name \
                    }; \
                } \
                auto *param2_ptr = std::get_if<param2_type>(&it2->second); \
                if (!param2_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param2_name \
                    }; \
                } \
                auto *param3_ptr = std::get_if<param3_type>(&it3->second); \
                if (!param3_ptr) { \
                    return esp_brookesia::service::FunctionResult{ \
                        .success = false, \
                        .error_message = "Parameter type mismatch for: " + param3_name \
                    }; \
                } \
                auto &PARAM1 = *param1_ptr; \
                auto &PARAM2 = *param2_ptr; \
                auto &PARAM3 = *param3_ptr; \
                return esp_brookesia::service::helper::Base<Derived>::to_function_result(func_call); \
            } \
        ); \
    }()
