#pragma once

#include <array>
#include <deque>
#include <list>
#include <map>
#include <set>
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

template<class Tuple, std::size_t... I>
json infer_schema(const std::vector<std::string>& names, std::index_sequence<I...>) {
    auto schema = object_schema();
    ((schema["properties"][names[I]] = type<std::tuple_element_t<I, Tuple>>(),
      schema["required"].push_back(names[I])), ...);
    return schema;
}

} // namespace detail
} // namespace lct
