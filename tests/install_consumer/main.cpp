#include <llama_cpp_tools/tool_registry.h>

int main() {
    lct::ToolSpec spec;
    spec.name = "add";
    spec.bind({"left", "right"}, [](int left, int right) {
        return left + right;
    });
    lct::ToolRegistry registry;
    registry.register_tool_spec(spec);
    if (registry.invoke("add", {{"left", 2}, {"right", 3}}) != 5) return 1;
    if (registry.invoke_native<int(int, int)>("add", 4, 5) != 9) return 1;
    if (registry.invoke_serialized("add", {{"left", 3}, {"right", 4}}) != 7) return 1;
    return 0;
}
