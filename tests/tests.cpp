#include <catch2/catch_all.hpp>
#include <nlohmann/json.hpp>
#include "llama_cpp_tools/tool_registry.h"

#include <thread>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <mutex>
#include <limits>

using json = nlohmann::json;
using namespace lct;

TEST_CASE("Basic types: int, number, string, bool") {
    ToolRegistry reg;

    ToolSpec t_int;
    t_int.name = "t_int";
    t_int.description = "int test";
    t_int.parameters = { {"type","object"}, {"properties", {{"x", {{"type","integer"}}}}}, {"required", {"x"}} };
    t_int.handler = [](const json& args){ return json{{"ok", args.at("x").get<int>() * 2}}; };
    reg.register_tool_spec(t_int);

    ToolSpec t_num;
    t_num.name = "t_num";
    t_num.description = "number test";
    t_num.parameters = { {"type","object"}, {"properties", {{"v", {{"type","number"}}}}}, {"required", {"v"}} };
    t_num.handler = [](const json& args){ return json{{"ok", args.at("v").get<double>() * 1.5}}; };
    reg.register_tool_spec(t_num);

    ToolSpec t_str;
    t_str.name = "t_str";
    t_str.description = "string test";
    t_str.parameters = { {"type","object"}, {"properties", {{"s", {{"type","string"}}}}}, {"required", {"s"}} };
    t_str.handler = [](const json& args){ return json{{"ok", args.at("s").get<std::string>() + "!"}}; };
    reg.register_tool_spec(t_str);

    ToolSpec t_bool;
    t_bool.name = "t_bool";
    t_bool.description = "bool test";
    t_bool.parameters = { {"type","object"}, {"properties", {{"b", {{"type","boolean"}}}}}, {"required", {"b"}} };
    t_bool.handler = [](const json& args){ return json{{"ok", !args.at("b").get<bool>()}}; };
    reg.register_tool_spec(t_bool);

    REQUIRE(reg.invoke("t_int", json{{"x", 5}}).at("ok").get<int>() == 10);
    REQUIRE(reg.invoke("t_num", json{{"v", 2.0}}).at("ok").get<double>() == Catch::Approx(3.0));
    REQUIRE(reg.invoke("t_str", json{{"s", "hi"}}).at("ok").get<std::string>() == "hi!");
    REQUIRE(reg.invoke("t_bool", json{{"b", true}}).at("ok").get<bool>() == false);

    REQUIRE_THROWS_AS(reg.invoke("t_int", json{{"x", "notint"}}), std::exception);

    // large string input
    std::string large(10*1024*1024, 'a');
    auto out = reg.invoke("t_str", json{{"s", large}});
    REQUIRE(out.at("ok").get<std::string>().size() == large.size() + 1);
}

// ------------------ New tests for the added APIs ------------------

TEST_CASE("process_remote_response_and_execute executes tool calls") {
    ToolRegistry reg;

    ToolSpec echo;
    echo.name = "echo";
    echo.description = "echo args";
    echo.parameters = {{"type","object"}, {"properties", {{"msg", {{"type","string"}}}}}, {"required", {"msg"}}};
    echo.handler = [](const json& args){ return json{{"echoed", args.at("msg")}}; };
    reg.register_tool_spec(echo);

    json api_resp = {
        {"choices", {{
            {"message", {
                {"tool_calls", {{
                    {"function", {
                        {"name", "echo"},
                        {"arguments", R"({"msg":"hi"})"}
                    }}
                }}}
            }}
        }}}
    };

    auto results = reg.process_remote_response_and_execute(api_resp);
    REQUIRE(results.size() == 1);
    REQUIRE(results[0].tool_name == "echo");
    REQUIRE(results[0].result.at("echoed") == "hi");
    REQUIRE(results[0].error.empty());
}

TEST_CASE("process_remote_response_and_execute handles errors") {
    ToolRegistry reg;

    ToolSpec bad;
    bad.name = "bad";
    bad.description = "always throws";
    bad.parameters = {{"type","object"}, {"properties", {}}, {"required", json::array() }};
    // <--- Explicit return type so the lambda is convertible to ToolHandler
    bad.handler = [](const json& args) -> json { throw std::runtime_error("fail"); };
    reg.register_tool_spec(bad);

    json api_resp = {
        {"choices", {{
            {"message", {
                {"tool_calls", {{
                    {"function", {
                        {"name", "bad"},
                        {"arguments", "{}"}
                    }}
                }}}
            }}
        }}}
    };

    auto results = reg.process_remote_response_and_execute(api_resp);
    REQUIRE(results.size() == 1);
    REQUIRE(results[0].tool_name == "bad");
    REQUIRE(!results[0].error.empty());
}

TEST_CASE("process_remote_response_and_execute concurrent execution") {
    ToolRegistry reg;

    ToolSpec slow;
    slow.name = "slow";
    slow.description = "sleep then return";
    slow.parameters = {{"type","object"}, {"properties", {{"v", {{"type","integer"}}}}}, {"required", {"v"}}};
    // Both invocations must rendezvous. This proves actual overlap without
    // assuming a particular CI runner's scheduling speed.
    std::mutex mutex;
    std::condition_variable ready;
    int arrived = 0;
    slow.handler = [&](const json& args){
        std::unique_lock<std::mutex> lock(mutex);
        ++arrived;
        ready.notify_all();
        if (!ready.wait_for(lock, std::chrono::seconds(5), [&] { return arrived == 2; })) {
            throw std::runtime_error("Handlers did not execute concurrently");
        }
        return json{{"ok", args.at("v").get<int>()}};
    };
    reg.register_tool_spec(slow);

    json api_resp = {
        {"choices", {{
            {"message", {
                {"tool_calls", {
                    {{"function", {{"name", "slow"}, {"arguments", R"({"v":1})"}}}},
                    {{"function", {{"name", "slow"}, {"arguments", R"({"v":2})"}}}}
                }}
            }}
        }}}
    };

    auto results = reg.process_remote_response_and_execute(api_resp, true);

    REQUIRE(results.size() == 2);
    REQUIRE(results[0].result.at("ok") == 1);
    REQUIRE(results[1].result.at("ok") == 2);
    REQUIRE(results[0].error.empty());
    REQUIRE(results[1].error.empty());
}

TEST_CASE("process_streaming_response_and_execute processes JSON chunks") {
    ToolRegistry reg;

    ToolSpec upper;
    upper.name = "upper";
    upper.description = "uppercase";
    upper.parameters = {{"type","object"}, {"properties", {{"s", {{"type","string"}}}}}, {"required", {"s"}}};
    upper.handler = [](const json& args){
        std::string s = args.at("s");
        for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return json{{"out", s}};
    };
    reg.register_tool_spec(upper);

    // Simulate streaming JSON delivered in chunks
    std::string full_json = R"({
        "choices":[{"message":{"tool_calls":[{"function":{"name":"upper","arguments":"{\"s\":\"hey\"}"}}]}}]
    })";

    size_t pos = 0;
    auto get_chunk = [&](std::string& out) -> bool {
        if (pos >= full_json.size()) return false;
        size_t n = std::min<size_t>(5, full_json.size() - pos);
        out = full_json.substr(pos, n);
        pos += n;
        return true;
    };

    std::vector<ToolRegistry::ExecutionResult> got;
    reg.process_streaming_response_and_execute(get_chunk, [&](const ToolRegistry::ExecutionResult& r){
        got.push_back(r);
    });

    REQUIRE(got.size() == 1);
    REQUIRE(got[0].tool_name == "upper");
    REQUIRE(got[0].result.at("out") == "HEY");
}

TEST_CASE("Typed binding infers schema and passes named values in signature order") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "introduce";
    s.description = "Introduce someone";
    s.bind({"name", "age"}, [](const std::string& name, int age) {
        return json{{"name", name}, {"age", age}};
    });
    reg.register_tool_spec(s);

    REQUIRE(reg.invoke("introduce", {{"age", 42}, {"name", "Ada"}}) ==
            json{{"age", 42}, {"name", "Ada"}});
    const auto schema = reg.schemas().at(0).at("parameters");
    REQUIRE(schema == json{
        {"type", "object"},
        {"properties", {{"age", {{"type", "integer"}}}, {"name", {{"type", "string"}}}}},
        {"required", {"name", "age"}}
    });

    REQUIRE_THROWS_WITH(reg.invoke("introduce", {{"name", "Ada"}}),
                        "Missing required argument 'age'");
    REQUIRE_THROWS_WITH(reg.invoke("introduce", json::array()),
                        "Tool arguments must be a JSON object");
    REQUIRE_THROWS_WITH(reg.invoke("introduce", {{"age", 42.5}, {"name", "Ada"}}),
                        "Invalid argument 'age': expected an integer");
    REQUIRE_THROWS_WITH(reg.invoke("introduce", {{"age", std::numeric_limits<unsigned long long>::max()}, {"name", "Ada"}}),
                        "Invalid argument 'age': integer out of range");
    REQUIRE_THROWS_AS(reg.invoke("introduce", {{"age", 42}, {"name", 1}}), std::invalid_argument);

    REQUIRE(reg.invoke_concurrent("introduce", {{"name", "Grace"}, {"age", 35}}) ==
            json{{"name", "Grace"}, {"age", 35}});
}

TEST_CASE("Explicit shorthand generates a schema and works with typed or JSON handlers") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "echo";
    s.parameters = {{"age", type<int>()}, {"name", type<std::string>()}};
    s.bind({"age", "name"}, [](int age, std::string name) {
        return json{{"age", age}, {"name", name}};
    });
    reg.register_tool_spec(s);
    auto parameters = reg.schemas().at(0).at("parameters");
    REQUIRE(parameters.at("type") == "object");
    REQUIRE(parameters.at("properties") == s.parameters);
    REQUIRE(parameters.at("required") == json::array({"age", "name"}));
    REQUIRE(reg.invoke("echo", {{"name", "Ada"}, {"age", 5}}).at("name") == "Ada");

    ToolSpec raw;
    raw.name = "raw";
    raw.parameters = {{"type", type<std::string>()}, {"data", type<json>()}};
    raw.handler = [](const json& args) { return args.at("data"); };
    reg.register_tool_spec(raw);
    const auto schemas = reg.schemas();
    REQUIRE(schemas.at(1).at("parameters").at("properties").at("type") == type<std::string>());
    REQUIRE(reg.invoke("raw", {{"type", "any"}, {"data", json::array({1, 2})}}) == json::array({1, 2}));
}

TEST_CASE("Binding handles containers, JSON, no arguments, and unnamed errors") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "collections";
    s.bind({"ids", "weights", "enabled", "anything"}, [](
        const std::vector<int>& ids, const std::map<std::string, double>& weights,
        bool enabled, const json& anything) {
        return json{{"first", ids.at(0)}, {"score", weights.at("x")},
                    {"enabled", enabled}, {"data", anything}};
    });
    reg.register_tool_spec(s);
    auto params = reg.schemas().at(0).at("parameters").at("properties");
    REQUIRE(params.at("ids") == json{{"type", "array"}, {"items", {{"type", "integer"}}}});
    REQUIRE(params.at("weights") == json{{"type", "object"}, {"additionalProperties", {{"type", "number"}}}});
    REQUIRE(params.at("enabled") == type<bool>());
    REQUIRE(params.at("anything") == json::object());
    REQUIRE(reg.invoke("collections", {{"ids", {9, 10}}, {"weights", {{"x", 1.25}}},
                {"enabled", true}, {"anything", nullptr}}) ==
            json{{"first", 9}, {"score", 1.25}, {"enabled", true}, {"data", nullptr}});

    ToolSpec no_args;
    no_args.name = "version";
    no_args.bind({}, [] { return 2; });
    reg.register_tool_spec(no_args);
    REQUIRE(reg.invoke("version", json::object()) == 2);
    REQUIRE(reg.schemas().at(1).at("parameters") ==
            json{{"type", "object"}, {"properties", json::object()}, {"required", json::array()}});

    ToolSpec bad;
    REQUIRE_THROWS_AS(bad.bind({"x"}, [](int, int) { return 0; }), std::invalid_argument);
    REQUIRE_THROWS_AS(bad.bind({"x", "x"}, [](int, int) { return 0; }), std::invalid_argument);
    REQUIRE_THROWS_AS(bad.bind({""}, [](int) { return 0; }), std::invalid_argument);
}

struct Person {
    std::string name;
    int age;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Person, name, age)

template<>
struct lct::parameter_schema<Person> {
    static json get() {
        return {
            {"type", "object"},
            {"properties", {{"name", lct::type<std::string>()}, {"age", lct::type<int>()}}},
            {"required", {"name", "age"}}
        };
    }
};

TEST_CASE("Custom nlohmann conversions can have explicit or specialized schemas") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "person";
    s.bind({"person"}, [](const Person& person) { return person; });
    reg.register_tool_spec(s);
    REQUIRE(reg.schemas().at(0).at("parameters").at("properties").at("person") == type<Person>());
    REQUIRE(reg.invoke("person", {{"person", {{"name", "Ada"}, {"age", 42}}}}) ==
            json{{"name", "Ada"}, {"age", 42}});

    ToolSpec custom;
    custom.name = "custom";
    custom.parameters = {{"person", {{"type", "object"}, {"description", "A custom object"}}}};
    custom.bind({"person"}, [](Person person) { return person.name; });
    reg.register_tool_spec(custom);
    REQUIRE(reg.schemas().at(0).at("parameters").at("properties") == custom.parameters);
    REQUIRE(reg.invoke("custom", {{"person", {{"name", "Ada"}, {"age", 42}}}}) == "Ada");
}

LCT_TOOL(static_test_tool, R"({"name":"static_test_tool","description":"A static test","parameters":{"type":"object","properties":{"x":{"type":"integer"}},"required":["x"]}})") {
    return json{{"value", args.at("x")}};
}

TEST_CASE("Legacy raw parameters and static registrations remain compatible") {
    ToolSpec s;
    s.name = "legacy";
    s.parameters = {
        {"type", "object"},
        {"properties", {{"x", {{"type", "integer"}, {"minimum", 1}}}}},
        {"required", {"x"}},
        {"additionalProperties", false}
    };
    s.handler = [](const json& args) { return args.at("x"); };
    ToolRegistry reg;
    reg.register_tool_spec(s);
    REQUIRE(reg.schemas().at(0).at("parameters") == s.parameters);
    REQUIRE(reg.invoke("legacy", {{"x", 5}}) == 5);
    ToolSpec properties_only;
    properties_only.name = "properties_only";
    properties_only.parameters = {{"properties", {{"x", {{"type", "integer"}}}}}};
    properties_only.handler = [](const json& args) { return args; };
    reg.register_tool_spec(properties_only);
    REQUIRE(reg.schemas().at(1).at("parameters") == properties_only.parameters);
    REQUIRE(tool_registry().invoke("static_test_tool", {{"x", 6}}) == json{{"value", 6}});
}

TEST_CASE("Typed callback is used for remote tool calls and reports invalid arguments") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "twice";
    s.bind({"x"}, [](int x) { return x * 2; });
    reg.register_tool_spec(s);
    json response = {{"choices", {{{"message", {{"tool_calls", {{
        {"function", {{"name", "twice"}, {"arguments", R"({"x":3})"}}}
    }, {
        {"function", {{"name", "twice"}, {"arguments", R"({"x":"bad"})"}}}
    }}}}}}}}};
    auto results = reg.process_remote_response_and_execute(response, true);
    REQUIRE(results.size() == 2);
    REQUIRE(results[0].result == 6);
    REQUIRE(results[0].error.empty());
    REQUIRE(results[1].error.find("Invalid argument 'x'") != std::string::npos);
}

TEST_CASE("Default serialization accepts ordinary return values and void") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "introduce";
    s.bind({"name", "age"}, [](std::string name, int age) {
        return "Name: " + name + " Age: " + std::to_string(age);
    });
    reg.register_tool_spec(s);
    const json args = {{"name", "Ada"}, {"age", 42}};
    REQUIRE(reg.invoke("introduce", args) == "Name: Ada Age: 42");
    REQUIRE(reg.invoke_serialized("introduce", args) == "Name: Ada Age: 42");
    REQUIRE(reg.invoke_native<std::string(std::string, int)>("introduce", "Ada", 42)
            == "Name: Ada Age: 42");
    REQUIRE_THROWS_WITH(reg.invoke_native<int(std::string, int)>("introduce", "Ada", 42),
                        "Native tool signature does not match the bound function");

    int actions = 0;
    ToolSpec action;
    action.name = "action";
    action.bind({}, [&] { ++actions; });
    reg.register_tool_spec(action);
    REQUIRE(reg.invoke("action", json::object()).is_null());
    reg.invoke_native<void()>("action");
    REQUIRE(actions == 2);
}

namespace {
// Not copyable or movable and deliberately has no JSON serializer.
struct LiveSession {
    std::mutex lock;
    int count = 0;
};

// A genuinely different wire representation, not an alternate JSON converter.
struct ByteSerializer {
    using input_type = std::vector<unsigned char>;
    using output_type = std::vector<unsigned char>;
    void validate(const input_type& input) const {
        if (input.size() != 2) throw std::invalid_argument("expected two bytes");
    }
    template<class T, std::enable_if_t<std::is_same_v<T, int>, int> = 0>
    T decode(const input_type& input, const std::string& name) const {
        return input.at(name == "a" ? 0 : 1);
    }
    output_type encode(int value) const {
        return {static_cast<unsigned char>(value >> 8), static_cast<unsigned char>(value & 255)};
    }
};

// Resolve a model-supplied handle to an existing in-process C++ object using
// the same JSON transport. The return type of the decoder preserves references.
struct SessionSerializer : JsonSerializer {
    LiveSession& session;
    explicit SessionSerializer(LiveSession& value) : session(value) {}

    template<class T>
    decltype(auto) decode(const json& input, const std::string& name) const {
        if constexpr (std::is_same_v<T, LiveSession&>) {
            if (input.at(name) != "session-1") throw std::invalid_argument("unknown session");
            return (session);
        } else {
            return JsonSerializer::decode<T>(input, name);
        }
    }
};
} // namespace

TEST_CASE("Native tools can receive non-serializable live objects and return references") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "native_session";
    s.bind({"session", "delta"}, [](LiveSession& session, int delta) -> LiveSession& {
        std::lock_guard<std::mutex> guard(session.lock);
        session.count += delta;
        return session;
    });
    reg.register_tool_spec(s);
    LiveSession session;
    auto& result = reg.invoke_native<LiveSession&(LiveSession&, int)>("native_session", session, 3);
    REQUIRE(&result == &session);
    REQUIRE(session.count == 3);
    REQUIRE(reg.schemas().size() == 1);
    REQUIRE(reg.tools_for_openai().empty());
    REQUIRE_THROWS_WITH(reg.invoke("native_session", {{"session", "session-1"}, {"delta", 1}}),
        "Tool has arguments unsupported by its serializer; use invoke_native or a custom serializer");
    REQUIRE(session.count == 3);

    ToolSpec move_only;
    move_only.name = "move_only";
    move_only.bind({}, [value = std::make_unique<int>(7)]() mutable {
        return std::move(value);
    });
    reg.register_tool_spec(move_only);
    REQUIRE(reg.tools_for_openai().empty());
    REQUIRE_THROWS_WITH(reg.invoke("move_only", json::object()),
        "Tool return type is unsupported by its serializer; use invoke_native or a custom serializer");
    auto ptr = reg.invoke_native<std::unique_ptr<int>()>("move_only");
    REQUIRE(ptr);
    REQUIRE(*ptr == 7);

    ToolSpec move_input;
    move_input.name = "consume";
    move_input.bind({"value"}, [](std::unique_ptr<int> value) { return *value; });
    reg.register_tool_spec(move_input);
    auto data = std::make_unique<int>(8);
    REQUIRE(reg.invoke_native<int(std::unique_ptr<int>)>("consume", std::move(data)) == 8);
    REQUIRE_FALSE(data);
}

TEST_CASE("Alternative serializer can use a non-JSON wire representation") {
    ToolRegistry reg;
    ToolSpec s;
    s.name = "byte_add";
    s.bind({"a", "b"}, [](int a, int b) { return a + b; }, ByteSerializer{});
    reg.register_tool_spec(s);
    REQUIRE(reg.invoke_serialized<ByteSerializer>("byte_add", {200, 100}) ==
            ByteSerializer::output_type{1, 44});
    REQUIRE(reg.invoke_native<int(int, int)>("byte_add", 200, 100) == 300);
    REQUIRE_THROWS_AS(reg.invoke_serialized<ByteSerializer>("byte_add", {1}), std::invalid_argument);
    REQUIRE_THROWS_WITH(reg.invoke_serialized<JsonSerializer>("byte_add", {{"a", 1}, {"b", 2}}),
                        "Serializer does not match the tool binding");
    REQUIRE_THROWS_WITH(reg.invoke("byte_add", {{"a", 1}, {"b", 2}}),
                        "Tool uses a non-JSON serializer; use invoke_serialized or invoke_native");
    REQUIRE(reg.tools_for_openai().empty());
}

TEST_CASE("A JSON serializer can resolve model-supplied handles to live objects") {
    LiveSession session;
    ToolRegistry reg;
    ToolSpec s;
    s.name = "increment_session";
    s.parameters = {{"session", type<std::string>()}, {"delta", type<int>()}};
    s.bind({"session", "delta"}, [](LiveSession& live, int delta) {
        std::lock_guard<std::mutex> guard(live.lock);
        return live.count += delta;
    }, SessionSerializer{session});
    reg.register_tool_spec(s);
    REQUIRE(reg.tools_for_openai().size() == 1);
    REQUIRE(reg.tools_for_openai().at(0).at("parameters").at("properties") == s.parameters);
    REQUIRE(reg.invoke("increment_session", {{"session", "session-1"}, {"delta", 3}}) == 3);
    REQUIRE(reg.invoke_serialized<SessionSerializer>("increment_session",
            {{"session", "session-1"}, {"delta", 2}}) == 5);
    REQUIRE(reg.invoke_native<int(LiveSession&, int)>("increment_session", session, 4) == 9);
    REQUIRE(session.count == 9);
    REQUIRE_THROWS_AS(reg.invoke("increment_session", {{"session", "wrong"}, {"delta", 1}}),
                      std::invalid_argument);
}
