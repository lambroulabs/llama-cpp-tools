#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <limits>
#include <list>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

namespace lct {
using json = nlohmann::json;

// Specialize this trait to describe a custom nlohmann::json-decodable type.
// An unconstrained schema is the fallback when its JSON shape is unknown.
template<class T, class Enable = void>
struct parameter_schema {
    static json get() { return json::object(); }
};

template<class T>
struct parameter_schema<T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>>> {
    static json get() { return {{"type", "integer"}}; }
};

template<class T>
struct parameter_schema<T, std::enable_if_t<std::is_floating_point_v<T>>> {
    static json get() { return {{"type", "number"}}; }
};

template<> struct parameter_schema<bool> {
    static json get() { return {{"type", "boolean"}}; }
};

template<> struct parameter_schema<std::string> {
    static json get() { return {{"type", "string"}}; }
};

template<> struct parameter_schema<std::nullptr_t> {
    static json get() { return {{"type", "null"}}; }
};

template<class T>
json type() { return parameter_schema<std::decay_t<T>>::get(); }

namespace detail {
template<class T>
struct array_schema {
    static json get() { return {{"type", "array"}, {"items", type<T>()}}; }
};

template<class T>
struct dictionary_schema {
    static json get() { return {{"type", "object"}, {"additionalProperties", type<T>()}}; }
};
} // namespace detail

template<class T, class A>
struct parameter_schema<std::vector<T, A>> : detail::array_schema<T> {};
template<class T, class A>
struct parameter_schema<std::list<T, A>> : detail::array_schema<T> {};
template<class T, class A>
struct parameter_schema<std::deque<T, A>> : detail::array_schema<T> {};
template<class T, class C, class A>
struct parameter_schema<std::set<T, C, A>> : detail::array_schema<T> {};
template<class T, class H, class E, class A>
struct parameter_schema<std::unordered_set<T, H, E, A>> : detail::array_schema<T> {};
template<class T, std::size_t N>
struct parameter_schema<std::array<T, N>> {
    static json get() {
        auto schema = detail::array_schema<T>::get();
        schema["minItems"] = N;
        schema["maxItems"] = N;
        return schema;
    }
};
template<class T, class C, class A>
struct parameter_schema<std::map<std::string, T, C, A>> : detail::dictionary_schema<T> {};
template<class T, class H, class E, class A>
struct parameter_schema<std::unordered_map<std::string, T, H, E, A>> : detail::dictionary_schema<T> {};

namespace detail {

inline json object_schema() {
    return {{"type", "object"}, {"properties", json::object()}, {"required", json::array()}};
}

// Raw schemas with the usual JSON Schema markers pass through unchanged.
// Otherwise interpret the object as a shorthand map from names to schemas.
inline json normalize_parameters(const json& parameters) {
    if (parameters.is_null()) return object_schema();
    if (!parameters.is_object()) return parameters;
    if ((parameters.contains("type") &&
            (parameters["type"].is_string() || parameters["type"].is_array())) ||
        (parameters.contains("required") && parameters["required"].is_array()) ||
        (parameters.contains("$ref") && parameters["$ref"].is_string()) ||
        (parameters.contains("$schema") && parameters["$schema"].is_string()) ||
        (parameters.contains("allOf") && parameters["allOf"].is_array()) ||
        (parameters.contains("anyOf") && parameters["anyOf"].is_array()) ||
        (parameters.contains("oneOf") && parameters["oneOf"].is_array())) {
        return parameters;
    }

    // A properties-only schema is also common. A shorthand field literally
    // called "properties" can still use a normal type descriptor.
    if (parameters.contains("properties") && parameters["properties"].is_object()) {
        bool property_map = true;
        for (const auto& value : parameters["properties"]) {
            if (!value.is_object() && !value.is_boolean()) property_map = false;
        }
        if (property_map) return parameters;
    }
    // Legacy schemas with scalar/array keyword values are not shorthand
    // (descriptors are objects or boolean JSON Schemas).
    for (const auto& value : parameters) {
        if (!value.is_object() && !value.is_boolean()) return parameters;
    }

    auto schema = object_schema();
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        schema["properties"][it.key()] = it.value();
        schema["required"].push_back(it.key());
    }
    return schema;
}

template<class T>
T read_argument(const json& args, const std::string& name) {
    if (!args.contains(name)) {
        throw std::invalid_argument("Missing required argument '" + name + "'");
    }

    try {
        const auto& value = args.at(name);
        // nlohmann::json permits numeric narrowing. Reject obvious scalar
        // integer mismatches instead of silently truncating or wrapping them.
        if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
            if (!value.is_number_integer()) {
                throw std::invalid_argument("expected an integer");
            }
            if (value.is_number_unsigned()) {
                if (value.get<std::uintmax_t>() >
                    static_cast<std::uintmax_t>(std::numeric_limits<T>::max())) {
                    throw std::out_of_range("integer out of range");
                }
            } else {
                const auto n = value.get<std::intmax_t>();
                if constexpr (std::is_unsigned_v<T>) {
                    if (n < 0 || static_cast<std::uintmax_t>(n) >
                        static_cast<std::uintmax_t>(std::numeric_limits<T>::max())) {
                        throw std::out_of_range("integer out of range");
                    }
                } else if (n < std::numeric_limits<T>::lowest() ||
                           n > std::numeric_limits<T>::max()) {
                    throw std::out_of_range("integer out of range");
                }
            }
        } else if constexpr (std::is_floating_point_v<T>) {
            if (!value.is_number()) throw std::invalid_argument("expected a number");
        }
        return value.template get<T>();
    } catch (const std::exception& e) {
        throw std::invalid_argument("Invalid argument '" + name + "': " + e.what());
    }
}

// Infer the signature of a non-generic callable (including function pointers).
template<class F> struct callable_traits : callable_traits<decltype(&F::operator())> {};
template<class R, class... A>
struct callable_traits<R(A...)> { using arguments = std::tuple<std::decay_t<A>...>; };
template<class R, class... A>
struct callable_traits<R(*)(A...)> : callable_traits<R(A...)> {};
template<class R, class... A>
struct callable_traits<R(*)(A...) noexcept> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...)> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) const> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) noexcept> : callable_traits<R(A...)> {};
template<class C, class R, class... A>
struct callable_traits<R(C::*)(A...) const noexcept> : callable_traits<R(A...)> {};

template<class Tuple, std::size_t... I>
json infer_schema(const std::vector<std::string>& names, std::index_sequence<I...>) {
    auto schema = object_schema();
    ((schema["properties"][names[I]] = type<std::tuple_element_t<I, Tuple>>(),
      schema["required"].push_back(names[I])), ...);
    return schema;
}

template<class Tuple, class F, std::size_t... I>
json invoke_typed(F& fn, const json& args, const std::vector<std::string>& names,
                  std::index_sequence<I...>) {
    if (!args.is_object()) throw std::invalid_argument("Tool arguments must be a JSON object");
    Tuple decoded{read_argument<std::tuple_element_t<I, Tuple>>(args, names[I])...};
    return json(std::apply(fn, std::move(decoded)));
}

} // namespace detail
} // namespace lct
