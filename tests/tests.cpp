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
