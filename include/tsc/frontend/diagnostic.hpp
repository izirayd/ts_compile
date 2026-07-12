#pragma once

#include <tsc/frontend/source.hpp>

#include <cstdint>
#include <string>

namespace tsc::frontend {

enum class DiagnosticSeverity : std::uint8_t {
    error,
    warning,
    note,
};

enum class DiagnosticCode : std::uint16_t {
    invalid_utf8 = 1000,
    unexpected_character,
    unterminated_comment,
    unterminated_string,
    unterminated_template,
    unterminated_regular_expression,
    invalid_escape_sequence,
    invalid_numeric_literal,
    invalid_identifier_escape,

    expected_token = 2000,
    unexpected_token,
    expected_expression,
    expected_statement,
    expected_identifier,
    invalid_assignment_target,
    invalid_update_target,
    invalid_binding_pattern,
    invalid_parameter,
    invalid_class_member,
    invalid_type,
    line_break_not_permitted,
    duplicate_default_clause,

    unknown_identifier = 3000,
    duplicate_lexical_declaration,
    assignment_to_const,
    invalid_break_statement,
    invalid_continue_statement,
    duplicate_label,
    duplicate_class_constructor,
    invalid_static_class_prototype,

    unsupported_runtime_syntax = 4000,

    bytecode_generation_failed = 5000,
    bytecode_verification_failed,
};

struct Diagnostic final {
    DiagnosticCode code = DiagnosticCode::unexpected_token;
    DiagnosticSeverity severity = DiagnosticSeverity::error;
    SourceSpan span{};
    std::string message;
};

[[nodiscard]] std::string format_diagnostic(
    const SourceText& source, const Diagnostic& diagnostic);

} // namespace tsc::frontend
