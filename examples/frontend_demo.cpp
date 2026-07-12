#include <tsc/frontend/parser.hpp>

#include <iostream>
#include <string>

int main() {
    const std::string source = R"TS(
interface Point { x: number; y: number }

export function length(point: Point): number {
    return (point.x ** 2 + point.y ** 2) ** 0.5;
}
)TS";

    const auto tree = tsc::frontend::parse(source, "demo.ts");
    for (const auto& diagnostic : tree.diagnostics()) {
        std::cerr << tsc::frontend::format_diagnostic(tree.source(), diagnostic) << '\n';
    }
    std::cout << tree.dump();
    return tree.has_errors() ? 1 : 0;
}
