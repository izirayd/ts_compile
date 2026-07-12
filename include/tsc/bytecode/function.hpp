#pragma once

#include <tsc/bytecode/opcode.hpp>
#include <tsc/frontend/source.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace tsc::bytecode {

using RegisterIndex = std::uint32_t;
using ConstantIndex = std::uint32_t;
using FunctionIndex = std::uint32_t;
using LocalIndex = std::uint32_t;
using CaptureIndex = std::uint32_t;
using InstructionIndex = std::uint32_t;

inline constexpr FunctionIndex invalid_function_index =
    std::numeric_limits<FunctionIndex>::max();
inline constexpr InstructionIndex invalid_instruction_index =
    std::numeric_limits<InstructionIndex>::max();
inline constexpr LocalIndex invalid_local_index =
    std::numeric_limits<LocalIndex>::max();

struct Constant final {
    using Storage = std::variant<double, std::string>;

    Storage value = 0.0;

    Constant() = default;
    explicit Constant(double number) noexcept : value(number) {}
    explicit Constant(std::string string) : value(std::move(string)) {}

    [[nodiscard]] static Constant number(double value) noexcept {
        return Constant{value};
    }

    [[nodiscard]] static Constant string(std::string value) {
        return Constant{std::move(value)};
    }

    [[nodiscard]] bool is_number() const noexcept {
        return std::holds_alternative<double>(value);
    }

    [[nodiscard]] bool is_string() const noexcept {
        return std::holds_alternative<std::string>(value);
    }
};

struct Instruction final {
    Opcode opcode = Opcode::invalid;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;
    std::uint32_t d = 0;
    frontend::SourceSpan span{};
};

enum class CaptureSource : std::uint8_t {
    local,
    capture,
};

enum class LocalKind : std::uint8_t {
    var_binding,
    let_binding,
    const_binding,
    function_binding,
    parameter,
    function_self,
    catch_binding,
    class_binding,
    class_self,
};

// This is executable metadata, not a spelling-derived hint.  Every heap-backed
// bytecode function is created through the opcode that matches its flavor.
enum class FunctionFlavor : std::uint8_t {
    ordinary_constructor,
    class_constructor,
    method,
    script,
};

enum class ConstructorKind : std::uint8_t {
    none,
    base,
    derived,
};

struct LocalDescriptor final {
    std::string name;
    LocalKind kind = LocalKind::var_binding;
};

struct CaptureDescriptor final {
    CaptureSource source = CaptureSource::local;
    std::uint32_t index = 0;
    std::string name;
};

// Half-open instruction intervals. The try interval covers only the try body
// (including its normal leave), while the optional catch interval covers the
// catch handler. A finally handler protects both intervals but never itself.
// Nested regions are allowed; crossing regions are rejected by the verifier.
struct ExceptionRegion final {
    InstructionIndex try_start = invalid_instruction_index;
    InstructionIndex try_end = invalid_instruction_index;
    InstructionIndex catch_start = invalid_instruction_index;
    InstructionIndex catch_end = invalid_instruction_index;
    InstructionIndex finally_start = invalid_instruction_index;
    InstructionIndex finally_end = invalid_instruction_index;
    frontend::SourceSpan span{};

    [[nodiscard]] constexpr bool has_catch() const noexcept {
        return catch_start != invalid_instruction_index;
    }

    [[nodiscard]] constexpr bool has_finally() const noexcept {
        return finally_start != invalid_instruction_index;
    }
};

struct Function final {
    std::string name;
    frontend::SourceSpan span{};
    FunctionFlavor flavor = FunctionFlavor::ordinary_constructor;
    ConstructorKind constructor_kind = ConstructorKind::base;
    bool synthetic_default_constructor = false;
    FunctionIndex parent_function = invalid_function_index;
    std::vector<LocalIndex> parameter_slots;
    std::uint32_t local_count = 0;
    std::uint32_t register_count = 0;
    std::vector<LocalDescriptor> locals;
    LocalIndex self_slot = invalid_local_index;
    std::vector<CaptureDescriptor> captures;
    std::vector<Constant> constants;
    std::vector<Instruction> code;
    std::vector<ExceptionRegion> exception_regions;
};

struct Module final {
    std::shared_ptr<const frontend::SourceText> source;
    FunctionIndex entry_function = invalid_function_index;
    std::vector<Function> functions;

    // This representation is intended for golden tests and diagnostics.  It is
    // deterministic, but deliberately not a persistent bytecode ABI.
    [[nodiscard]] std::string dump() const;
};

using Image = Module;

} // namespace tsc::bytecode
