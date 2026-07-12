#pragma once

#include <tsc/bytecode/function.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tsc::bytecode {

enum class VerificationCode : std::uint16_t {
    missing_source = 1,
    invalid_entry_function,
    invalid_function_parent,
    invalid_function_flavor,
    invalid_constructor_kind,
    invalid_constructor_metadata,
    invalid_function_creation,
    invalid_synthetic_default_constructor,
    invalid_function_span,
    invalid_instruction_span,
    invalid_parameter_slot,
    duplicate_parameter_slot,
    invalid_local_metadata,
    invalid_self_slot,
    invalid_capture_source,
    capture_source_out_of_bounds,
    invalid_constant,
    invalid_property_key,
    unnormalized_property_key_register,
    invalid_opcode,
    nonzero_unused_operand,
    register_out_of_bounds,
    constant_out_of_bounds,
    function_out_of_bounds,
    local_out_of_bounds,
    capture_out_of_bounds,
    jump_out_of_bounds,
    invalid_empty_call_argument_base,
    call_arguments_out_of_bounds,
    invalid_receiver_call_layout,
    closure_parent_mismatch,
    invalid_home_object,
    invalid_lexical_operation,
    invalid_exception_region,
    crossing_exception_regions,
    invalid_handler_instruction,
    illegal_handler_jump,
    control_flow_fallthrough,
    no_reachable_terminal,
    uninitialized_register,
    resource_limit_exceeded,
    invalid_empty_construct_argument_base,
    construct_arguments_out_of_bounds,
    invalid_empty_super_construct_argument_base,
    super_construct_arguments_out_of_bounds,
    invalid_super_operation,
    invalid_new_target_operation,
};

struct VerificationError final {
    VerificationCode code = VerificationCode::invalid_opcode;
    FunctionIndex function_index = invalid_function_index;
    InstructionIndex instruction_index = invalid_instruction_index;
    frontend::SourceSpan span{};
    std::string message;
};

struct VerificationResult final {
    std::vector<VerificationError> errors;

    [[nodiscard]] bool ok() const noexcept {
        return errors.empty();
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }
};

[[nodiscard]] std::string_view verification_code_name(
    VerificationCode code) noexcept;

// The verifier never trusts enum values or indices merely because they came
// from typed C++ structures: tests, caches, and future decoders can construct a
// value with arbitrary underlying bits.
[[nodiscard]] VerificationResult verify(const Module& module);

} // namespace tsc::bytecode
