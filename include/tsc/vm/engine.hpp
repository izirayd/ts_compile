#pragma once

#include <tsc/bytecode/compiler.hpp>
#include <tsc/frontend/parser.hpp>
#include <tsc/vm/interpreter.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tsc::vm {

struct EngineOptions final {
    frontend::ParseOptions parse{};
    bytecode::CompileOptions compile{};
    InterpreterOptions interpreter{};
};

struct ExecuteResult final {
    std::shared_ptr<const frontend::SourceText> source;
    std::vector<frontend::Diagnostic> diagnostics;
    std::optional<runtime::Value> value;
    std::optional<RuntimeError> runtime_error;
    std::shared_ptr<const bytecode::Module> module;

    [[nodiscard]] bool succeeded() const noexcept {
        return diagnostics.empty() && value.has_value() && !runtime_error.has_value();
    }
};

class Engine final {
public:
    explicit Engine(EngineOptions options = {});

    [[nodiscard]] ExecuteResult execute(
        std::string source,
        std::string file_name = "<input>.ts") const;

private:
    EngineOptions options_;
};

} // namespace tsc::vm
