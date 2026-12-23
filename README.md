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

### Runtime ToolSpec — recommended

Use `bind` to declare the parameter names and an ordinary typed C++ handler. The registry stores the C++ function independently of its serializer. The default JSON serializer looks up and decodes arguments, calls the function, and encodes the result. Your handler does not need to create or inspect JSON.

```cpp
ToolSpec s;
s.name = "introduce";
s.description = "Introduce someone";
s.bind({"name", "age"}, [](const std::string& name, int age) {
    return "Name: " + name + " Age: " + std::to_string(age);
});
tool_registry().register_tool_spec(s);
```

The list of names corresponds to the lambda signature, **not** to the order of keys in the input JSON. All names are required and must be unique. The default serializer reports missing arguments, non-object input and invalid conversions with useful argument context. A handler can return a regular value, a JSON-serializable application object, JSON itself, or `void` (encoded as JSON null).

A handler can have no arguments, e.g. `s.bind({}, [] { return "pong"; });`. Use explicitly typed, non-overloaded callables (including functions, lambdas and `std::function`); generic lambdas cannot provide enough information for schema inference. The default serializer passes owned decoded values with the function's declared value/reference types. Native calls preserve actual C++ references and support move-only inputs/results. Move-only lambda captures are supported too. The native and serialized paths share the same underlying function instance, so concurrently invoked handlers and stateful serializers must synchronize access to shared mutable state.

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

Any type deserializable via `nlohmann::json::get<T>()` can be used by the default serializer, including application-specific types with a JSON serializer. Native binding itself has no JSON-serializability requirement. C++17 cannot infer the shape of arbitrary user-defined serializers, so those types default to an unconstrained schema (`{}`). Provide the shape with `s.parameters` or specialize `lct::parameter_schema<T>` for reuse:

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

The template argument is the original function signature, including reference qualifiers. This checks the erased function type before calling it. The input object and any returned reference must remain alive while used; no object is copied or reconstructed for a reference argument.

A bound function whose arguments or result cannot be handled by its serializer remains usable via `invoke_native`. It is omitted from `tools_for_openai()` because the model cannot call it through JSON; `schemas()` still lists all registered tools. Attempting a serialized invocation of an unsupported signature reports an error before running the function.

If the tool should be callable by the LLM, it cannot receive a C++ object address from the model. Instead, capture the application-owned object and expose only the model-supplied data:

```cpp
s.bind({"amount"}, [&session](int amount) {
    std::lock_guard<std::mutex> lock(session.mutex);
    return session.count += amount;
});
```

For this example use a new ToolSpec (or clear the previous inferred parameters first). Keep the captured object alive for as long as the tool is registered. If the model must choose among multiple live objects, use a checked object ID and a serializer/resolver, not a raw pointer address.

### Alternative serializers

The default is `lct::JsonSerializer`. Select another policy as the third argument to `bind`. The policy operates at the serialization boundary, not inside the registered function. It can own state, decode to references, or use different input and output types entirely.

A serializer provides:

- `input_type`: the representation of a complete serialized argument set.
- `output_type`: the serialized result representation.
- `validate(const input_type&)`: validate the argument envelope (can be a no-op).
- `decode<T>(const input_type&, const std::string& name)`: decode a named argument. `T` is the declared signature type, including references; return a compatible owned value or a live reference.
- `encode(value)`: encode a supported return value.
- `encode_void()`: encode a void result, if needed.

Use constraints/SFINAE on decoder and encoder overloads to express which types the serializer supports. Exceptions from the codec propagate through the usual invocation error handling. Codec and callable are retained with shared ownership and must be safe to call simultaneously if used concurrently.

For example, an illustrative two-byte input format and two-byte result:

```cpp
struct ByteSerializer {
    using input_type = std::vector<unsigned char>;
    using output_type = std::vector<unsigned char>;

    void validate(const input_type& bytes) const {
        if (bytes.size() != 2)
            throw std::invalid_argument("expected two bytes");
    }

    template<class T, std::enable_if_t<std::is_same_v<T, int>, int> = 0>
    T decode(const input_type& bytes, const std::string& name) const {
        return bytes.at(name == "a" ? 0 : 1);
    }

    output_type encode(int value) const {
        return {
            static_cast<unsigned char>(value >> 8),
            static_cast<unsigned char>(value & 255)
        };
    }
};

ToolSpec s;
s.name = "add";
s.bind({"a", "b"}, [](int a, int b) {
    return a + b;
}, ByteSerializer{});
tool_registry().register_tool_spec(s);

auto bytes = tool_registry().invoke_serialized<ByteSerializer>(
    "add", {200, 100}
); // {1, 44}: 300 in two-byte big-endian format

int number = tool_registry().invoke_native<int(int, int)>("add", 200, 100);
```

The same function can now serve both paths. If a policy uses JSON input and output types, it also works with the existing `invoke`, remote response, and streaming APIs. A policy with other input/output types is called with `invoke_serialized<YourSerializer>` and is not advertised to a JSON-speaking model.

#### Resolve a model-supplied ID to a live object

You can build a JSON-compatible policy on top of the default serializer that resolves a string handle to an object in memory:

```cpp
struct SessionSerializer : JsonSerializer {
    Session& session;
    explicit SessionSerializer(Session& value) : session(value) {}

    template<class T>
    decltype(auto) decode(const json& args, const std::string& name) const {
        if constexpr (std::is_same_v<T, Session&>) {
            if (args.at(name) != "session-1")
                throw std::invalid_argument("unknown session");
            return (session);
        } else {
            return JsonSerializer::decode<T>(args, name);
        }
    }
};

ToolSpec s;
s.name = "increment_session";
s.parameters = {
    {"session", type<std::string>()}, // wire type: a validated handle
    {"amount", type<int>()}
};
s.bind({"session", "amount"}, [](Session& session, int amount) {
    std::lock_guard<std::mutex> lock(session.mutex);
    return session.count += amount;
}, SessionSerializer{session});
tool_registry().register_tool_spec(s);
```

Inferred JSON Schema describes native parameter types; if a codec represents them differently (such as a handle), explicitly set `s.parameters` to the model-facing wire schema. The application is responsible for validating/authorizing object handles and ensuring referenced objects outlive the binding and calls.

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

Choose static registration when the tools are fixed and should register automatically. Choose runtime registration for local registries, dependency injection, capturing state, configurable toolsets and typed handlers. Both end up in the same registry and use the same name lookup and `std::function` invocation. The static macro parses its schema once at startup; runtime registration constructs/normalizes the schema once at registration. Typed bindings add a serializer-dispatch wrapper and argument conversion per wire call (native calls bypass serialization). Raw handlers otherwise perform the conversions themselves. No throughput or latency benchmark is claimed.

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

See [RELEASING.md](RELEASING.md) for version policy, release gates and the steps for publishing a new source release. Releases include Debian and Arch binary packages as well as the source archive.
