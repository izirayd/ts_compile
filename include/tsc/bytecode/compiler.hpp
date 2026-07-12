#pragma once

#include <tsc/bytecode/function.hpp>
#include <tsc/frontend/diagnostic.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace tsc::frontend {
struct LoweringResult;
}

namespace tsc::bytecode {

struct CompileOptions final {
    std::uint32_t maximum_registers = 65'536;
    std::size_t maximum_instructions_per_function = 1'000'000;
    std::uint32_t maximum_object_literal_properties = 65'536;
    std::uint32_t maximum_array_literal_length = 1'000'000;
    std::uint32_t maximum_class_elements = 65'536;
};

struct CompileResult final {
    std::shared_ptr<const frontend::LoweringResult> lowering;
    std::shared_ptr<const Module> module;
    std::vector<frontend::Diagnostic> diagnostics;

    [[nodiscard]] bool has_errors() const noexcept;
};

class Compiler final {
public:
    explicit Compiler(CompileOptions options = {});

    [[nodiscard]] CompileResult compile(
        std::shared_ptr<const frontend::LoweringResult> lowering) const;

private:
    CompileOptions options_;
};

[[nodiscard]] CompileResult compile(
    std::shared_ptr<const frontend::LoweringResult> lowering,
    CompileOptions options = {});

} // namespace tsc::bytecode
