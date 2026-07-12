#pragma once

#include <tsc/bytecode/function.hpp>
#include <tsc/frontend/source.hpp>
#include <tsc/runtime/value.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tsc::vm {

struct InterpreterOptions final {
    std::uint64_t instruction_limit = 1'000'000;
    std::size_t maximum_call_depth = 1'024;
    std::size_t heap_allocation_limit = 65'536;
    std::size_t emergency_error_object_limit = 64;
    std::size_t maximum_prototype_depth = 1'024;
};

enum class RuntimeErrorKind : std::uint8_t {
    type_error,
    reference_error,
    uncaught_exception,
    instruction_limit,
    stack_overflow,
    heap_limit,
    invalid_bytecode,
};

struct RuntimeStackFrame final {
    std::string function_name;
    std::string file_name;
    frontend::SourceSpan span{};
    frontend::SourcePosition position{};
};

struct RuntimeError final {
    RuntimeErrorKind kind = RuntimeErrorKind::type_error;
    std::string message;
    std::string file_name;
    frontend::SourceSpan span{};
    frontend::SourcePosition position{};
    std::optional<runtime::Value> thrown_value;
    std::vector<RuntimeStackFrame> stack_trace;

    [[nodiscard]] std::string format() const;
};

struct InterpreterResult final {
    std::optional<runtime::Value> value;
    std::optional<RuntimeError> error;
    std::uint64_t instructions_executed = 0;

    [[nodiscard]] bool succeeded() const noexcept {
        return value.has_value() && !error.has_value();
    }
};

class Interpreter final {
public:
    explicit Interpreter(InterpreterOptions options = {});

    // Verification is mandatory and is repeated here even when an Engine has
    // already verified the module. A corrupted image is never dispatched.
    [[nodiscard]] InterpreterResult execute(
        std::shared_ptr<const bytecode::Module> module) const;

private:
    InterpreterOptions options_;
};

} // namespace tsc::vm
