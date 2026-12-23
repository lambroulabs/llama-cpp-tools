#include <llama_cpp_tools/tool_registry.h>

int main() {
    lct::ToolSpec spec;
    spec.name = "add";
    spec.bind({"left", "right"}, [](int left, int right) {
        return lct::json{{"sum", left + right}};
    });
    lct::ToolRegistry registry;
    registry.register_tool_spec(spec);
    return registry.invoke("add", {{"left", 2}, {"right", 3}}).at("sum") == 5 ? 0 : 1;
}
