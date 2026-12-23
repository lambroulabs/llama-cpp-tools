![CI](https://img.shields.io/github/actions/workflow/status/lambroulabs/llama-cpp-tools/ci.yml?branch=main&style=for-the-badge&label=CI)

# llama-cpp-tools

A small C++17 library for registering tools (functions) and exposing their JSON schemas to LLMs, including llama.cpp and OpenAI-compatible servers. It supports direct invocation, response parsing, concurrent execution and streaming complete JSON responses.

## Build

Requires CMake 3.15+, a C++17 compiler and nlohmann/json 3.11+. Tests require Catch2 3 (installed locally, or opt in to fetching the pinned test dependency).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DLCT_FETCH_TEST_DEPS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

For an offline, library-only build, install nlohmann/json first and configure with `-DBUILD_TESTS=OFF`. The default build does not fetch dependencies.

## Registering tools

All examples use `#include <llama_cpp_tools/tool_registry.h>` and `using namespace lct;`.

### Runtime ToolSpec — recommended

Use `bind` to declare the parameter names and an ordinary typed C++ handler. The library generates the JSON Schema, looks up and deserializes arguments before calling your function, and serializes its result.

```cpp
ToolSpec s;
s.name = "introduce";
s.description = "Introduce someone";
s.bind({"name", "age"}, [](const std::string& name, int age) {
    return json{{"name", name}, {"age", age}};
});
tool_registry().register_tool_spec(s);
```

The list of names corresponds to the lambda signature, **not** to the order of keys in the input JSON. All names are required and must be unique. Missing arguments, non-object input and invalid conversions throw exceptions containing useful argument context. The typed callback may return JSON or a value that nlohmann/json can serialize.

A handler can have no arguments, e.g. `s.bind({}, [] { return "pong"; });`. Use explicitly typed, non-overloaded callables (including functions, lambdas and `std::function`); generic lambdas cannot provide enough information for schema inference. Parameters are decoded into owned values and passed as values, const references or rvalue references. Captures must be copyable because the registry stores a `std::function`. As before, concurrent handlers must synchronize access to shared mutable state.

#### Explicit shorthand schemas

Specify `parameters` if you want control over the model-facing schema, while still using a typed handler:

```cpp
ToolSpec s;
s.name = "get_current_weather";
s.description = "Get current weather for a location";
s.parameters = {
    {"location", type<std::string>()}
};
s.bind({"location"}, [](const std::string& location) {
    // Look up the weather for location.
    return json{{"location", location}, {"temp_c", -63}};
});
tool_registry().register_tool_spec(s);
```

The shorthand is a map of parameter names to JSON Schema fragments. The library wraps it in an object schema and marks each name as required. You may also write `{"age", {{"type", "integer"}, {"minimum", 0}}}` for constraints or include a description. For example:

```cpp
s.parameters = {{"age", type<int>()}, {"name", type<std::string>()}};
```

C++17 has no way to use a type keyword as a value (e.g. `{"age", int}`) or synthesize arbitrary object members based on runtime parameter names. Passing typed variables to the lambda provides the same convenience without macros or dynamic member access.

Common inferred schemas:

| C++ type | JSON Schema |
|---|---|
| `int`, other integral types | integer |
| `float`, `double` | number |
| `bool` | boolean |
| `std::string` | string |
| `std::vector<T>`, `std::array<T, N>`, standard sequence/set containers | array of T |
| `std::map<std::string, T>`, `std::unordered_map<std::string, T>` | object with T-valued properties |
| `std::nullptr_t` | null |
| `json`, other types without a schema trait | unconstrained schema |

Any type deserializable via `nlohmann::json::get<T>()` can be used by the typed handler, including application-specific types with a JSON serializer. C++17 cannot infer the shape of arbitrary user-defined serializers, so those types default to an unconstrained schema (`{}`). Provide the shape with `s.parameters` or specialize `lct::parameter_schema<T>` for reuse:

```cpp
struct Person {
    std::string name;
    int age;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Person, name, age)

template<>
struct lct::parameter_schema<Person> {
    static lct::json get() {
        return {
            {"type", "object"},
            {"properties", {
                {"name", lct::type<std::string>()},
                {"age", lct::type<int>()}
            }},
            {"required", {"name", "age"}}
        };
    }
};

// Inside an application function:
ToolSpec s;
s.name = "introduce_person";
s.bind({"person"}, [](const Person& person) {
    return person.name;
});
```

When you set `parameters` explicitly, `bind` preserves it instead of inferring a schema. Make sure the schema and named arguments match. The JSON Schema is model-facing metadata; `bind` checks argument presence and conversion, not arbitrary JSON Schema constraints such as ranges, patterns, or nested numeric narrowing. Validate those business rules in the handler when needed.

#### Legacy/raw JSON registration

The original handler syntax is still supported:

```cpp
ToolSpec s;
s.name = "get_current_weather";
s.description = "Get current weather for a location";
s.parameters = {
    {"type", "object"},
    {"properties", {{"location", {{"type", "string"}}}}},
    {"required", {"location"}}
};
s.handler = [](const json& args) {
    auto location = args.at("location").get<std::string>();
    return json{{"location", location}, {"temp_c", -63}};
};
tool_registry().register_tool_spec(s);
```

Use a full JSON Schema with the explicit top-level `"type": "object"` (or standard schema markers) to distinguish it from shorthand. Raw schemas support optional properties and other schema features; raw handlers retain responsibility for decoding and validation.

### Static LCT_TOOL

The macro registers a function with the global registry during static initialization, before `main()`. It uses the existing raw JSON handler signature.

```cpp
LCT_TOOL(get_current_weather, R"({
    "name":"get_current_weather",
    "description":"Get current weather for a location",
    "parameters":{
        "type":"object",
        "properties":{"location":{"type":"string"}},
        "required":["location"]
    }
})") {
    return json{{"location", args.at("location")}, {"temp_c", -63}};
}
```

Choose static registration when the tools are fixed and should register automatically. Choose runtime registration for local registries, dependency injection, capturing state, configurable toolsets and typed handlers. Both end up in the same registry and use the same name lookup and `std::function` invocation. The static macro parses its schema once at startup; runtime registration constructs/normalizes the schema once at registration. Typed bindings add argument conversion per call, which raw handlers would otherwise perform manually. Neither route is inherently faster at tool dispatch, and the typed wrapper does add some per-call checks. No throughput or latency benchmark is claimed.

Register tools before invoking them concurrently. The registry does not synchronize mutation with lookup.

## Using with llama.cpp

The library returns a list of function metadata entries (name, description and parameters). For an OpenAI-compatible chat completions API, wrap each in the function-tool envelope:

```cpp
json tools = json::array();
for (const auto& schema : tool_registry().tools_for_openai()) {
    tools.push_back({{"type", "function"}, {"function", schema}});
}
json payload = {
    {"model", "your-model"},
    {"tools", tools},
    {"messages", {{{"role", "user"}, {"content", "What is the weather on Mars?"}}}}
};
// Send payload.dump() to /v1/chat/completions.
```

The helpers retain the original unwrapped schema format for compatibility.

Parse the HTTP response as JSON. `handle_tool_call_response(response)` executes the first modern tool call. `process_remote_response_and_execute(response, true)` executes all discovered calls concurrently and returns their results/errors in discovery order. Send the tool result back to the model as a follow-up message.

## Installing and consuming the library

```sh
cmake --install build
```

CMake consumer:

```cmake
find_package(llama-cpp-tools CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE llama_cpp_tools::llama_cpp_tools)
```

Or compile manually using `pkg-config`:

```sh
c++ -std=c++17 main.cpp $(pkg-config --cflags --libs llama-cpp-tools)
```

## Versioning and releases

See [RELEASING.md](RELEASING.md) for version policy, release gates and the steps for publishing a new source release. Distro package recipes are intentionally unchanged.
