![CI](https://img.shields.io/github/actions/workflow/status/lambroulabs/llama-cpp-tools/ci.yml?branch=main&style=for-the-badge&label=CI)

# llama-cpp-tools

A small C++17 library for registering tools (functions) and exposing their JSON schemas to LLMs, including llama.cpp and OpenAI-compatible servers.

## Install

```sh
yay -S llama-cpp-tools
```

`.deb` files can be found on the `Releases` page.


#### Build from Source

Requires CMake 3.15+, a C++17 compiler and nlohmann/json 3.11+. Tests require Catch2 3 (installed locally, or opt in to fetching the pinned test dependency).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DLCT_FETCH_TEST_DEPS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

For an offline, library-only build, install nlohmann/json first and configure with `-DBUILD_TESTS=OFF`. The default build does not fetch dependencies.

## Registering tools

All examples use `#include <llama_cpp_tools/tool_registry.h>` and `using namespace lct;`.


# ToolSpec

Use `bind` to declare the tool function. 

```cpp
ToolSpec s;
s.name = "introduce";
s.description = "Introduce someone";
s.bind({"name", "age"}, [](const std::string& name, int age) {
    return "Name: " + name + " Age: " + std::to_string(age);
});
tool_registry().register_tool_spec(s);
```

A handler can have no arguments, e.g. 

```cpp
s.bind({}, [] { return "pong"; });
```

#### Explicit shorthand schemas

Specify `parameters` if you want control over the model-facing schema, while still using a typed handler:

```cpp
s.parameters = {
    {"location", type<std::string>()}
};
```

#### Constraints

Integer with a 0 minimum
```cpp
s.parameters = {
    {"age", {{"type", "integer"}, {"minimum", 0}}}
};

s.bind({"age"}, [](int age) {
    return "Your age is " + std::to_string(age);
});
```

Typed parameters

```cpp
s.parameters = {
    {"age", type<int>()}, {"name", type<std::string>()}    
};
```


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

Any type deserializable via `nlohmann::json::get<T>()` can be used by the default serializer, including application-specific types with a JSON serializer. Types default to an unconstrained schema (`{}`). Provide the shape with `s.parameters` or specialize `lct::parameter_schema<T>` for reuse:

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

When you set `parameters` explicitly, `bind` preserves it instead of inferring a schema.

### Native calls: real objects, no serialization

A tool can accept objects that exist only in your process, including non-copyable objects and references. A native invocation bypasses the serializer altogether.

```cpp
#include <mutex>

struct Session {
    std::mutex mutex;
    int count = 0;
};

// Within your application:
Session session;
ToolSpec s;
s.name = "increment";
s.bind({"session", "amount"}, [](Session& session, int amount) {
    std::lock_guard<std::mutex> lock(session.mutex);
    return session.count += amount;
});
tool_registry().register_tool_spec(s);

int count = tool_registry().invoke_native<int(Session&, int)>(
    "increment", session, 5
);
```


If the tool should be callable by the LLM, it cannot receive a C++ object address from the model. Instead, capture the application-owned object and expose only the model-supplied data:

```cpp
s.bind({"amount"}, [&session](int amount) {
    std::lock_guard<std::mutex> lock(session.mutex);
    return session.count += amount;
});
```

### Alternative serializers

The default is `lct::JsonSerializer`. Select another policy as the third argument to `bind`. The policy operates at the serialization boundary, not inside the registered function. It can own state, decode to references, or use different input and output types entirely.

A serializer provides:

- `input_type`: the representation of a complete serialized argument set.
- `output_type`: the serialized result representation.
- `validate(const input_type&)`: validate the argument envelope (can be a no-op).
- `decode<T>(const input_type&, const std::string& name)`: decode a named argument. `T` is the declared signature type, including references; return a compatible owned value or a live reference.
- `encode(value)`: encode a supported return value.
- `encode_void()`: encode a void result, if needed.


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

Choose static registration when the tools are fixed and should register automatically. Choose runtime registration for local registries, dependency injection, capturing state, configurable toolsets and typed handlers. Both end up in the same registry and use the same name lookup and `std::function` invocation.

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