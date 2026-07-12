#include <tsc/frontend/lexer.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tsc::frontend {
namespace {

struct DecodedCodePoint final {
    char32_t value = U'\uFFFD';
    std::size_t width = 1;
    bool valid = false;
};

[[nodiscard]] constexpr bool is_ascii_digit(const char value) noexcept {
    return value >= '0' && value <= '9';
}

[[nodiscard]] constexpr bool is_ascii_hex_digit(const char value) noexcept {
    return is_ascii_digit(value) || (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

[[nodiscard]] constexpr unsigned hex_value(const char value) noexcept {
    if (value >= '0' && value <= '9') {
        return static_cast<unsigned>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<unsigned>(value - 'a') + 10U;
    }
    return static_cast<unsigned>(value - 'A') + 10U;
}

[[nodiscard]] constexpr bool is_ascii_identifier_start(const char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
           value == '_' || value == '$';
}

[[nodiscard]] constexpr bool is_ascii_identifier_part(const char value) noexcept {
    return is_ascii_identifier_start(value) || is_ascii_digit(value);
}

[[nodiscard]] constexpr bool is_utf8_continuation(const unsigned char value) noexcept {
    return (value & 0xC0U) == 0x80U;
}

[[nodiscard]] DecodedCodePoint decode_utf8(const std::string_view text,
                                           const std::size_t offset) noexcept {
    if (offset >= text.size()) {
        return {};
    }

    const auto first = static_cast<unsigned char>(text[offset]);
    if (first < 0x80U) {
        return {static_cast<char32_t>(first), 1, true};
    }

    if (first >= 0xC2U && first <= 0xDFU && offset + 1 < text.size()) {
        const auto second = static_cast<unsigned char>(text[offset + 1]);
        if (is_utf8_continuation(second)) {
            const auto value = static_cast<char32_t>(((first & 0x1FU) << 6U) |
                                                     (second & 0x3FU));
            return {value, 2, true};
        }
    }

    if (first >= 0xE0U && first <= 0xEFU && offset + 2 < text.size()) {
        const auto second = static_cast<unsigned char>(text[offset + 1]);
        const auto third = static_cast<unsigned char>(text[offset + 2]);
        const bool valid_second = is_utf8_continuation(second) &&
                                  (first != 0xE0U || second >= 0xA0U) &&
                                  (first != 0xEDU || second <= 0x9FU);
        if (valid_second && is_utf8_continuation(third)) {
            const auto value = static_cast<char32_t>(((first & 0x0FU) << 12U) |
                                                     ((second & 0x3FU) << 6U) |
                                                     (third & 0x3FU));
            return {value, 3, true};
        }
    }

    if (first >= 0xF0U && first <= 0xF4U && offset + 3 < text.size()) {
        const auto second = static_cast<unsigned char>(text[offset + 1]);
        const auto third = static_cast<unsigned char>(text[offset + 2]);
        const auto fourth = static_cast<unsigned char>(text[offset + 3]);
        const bool valid_second = is_utf8_continuation(second) &&
                                  (first != 0xF0U || second >= 0x90U) &&
                                  (first != 0xF4U || second <= 0x8FU);
        if (valid_second && is_utf8_continuation(third) &&
            is_utf8_continuation(fourth)) {
            const auto value = static_cast<char32_t>(((first & 0x07U) << 18U) |
                                                     ((second & 0x3FU) << 12U) |
                                                     ((third & 0x3FU) << 6U) |
                                                     (fourth & 0x3FU));
            return {value, 4, true};
        }
    }

    return {};
}

void append_utf8(std::string& output, const char32_t value) {
    char32_t scalar = value;
    if (scalar > U'\U0010FFFF') {
        scalar = U'\uFFFD';
    }

    if (scalar <= U'\u007F') {
        output.push_back(static_cast<char>(scalar));
    } else if (scalar <= U'\u07FF') {
        output.push_back(static_cast<char>(0xC0U | (static_cast<std::uint32_t>(scalar) >> 6U)));
        output.push_back(static_cast<char>(0x80U | (static_cast<std::uint32_t>(scalar) & 0x3FU)));
    } else if (scalar <= U'\uFFFF') {
        // Fixed-width \uXXXX escapes may denote a lone UTF-16 surrogate.
        // Preserve it with WTF-8 so a later UTF-16 runtime string builder can
        // recover the exact code unit instead of collapsing distinct values.
        output.push_back(static_cast<char>(0xE0U | (static_cast<std::uint32_t>(scalar) >> 12U)));
        output.push_back(static_cast<char>(0x80U |
                                           ((static_cast<std::uint32_t>(scalar) >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (static_cast<std::uint32_t>(scalar) & 0x3FU)));
    } else {
        output.push_back(static_cast<char>(0xF0U | (static_cast<std::uint32_t>(scalar) >> 18U)));
        output.push_back(static_cast<char>(0x80U |
                                           ((static_cast<std::uint32_t>(scalar) >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U |
                                           ((static_cast<std::uint32_t>(scalar) >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (static_cast<std::uint32_t>(scalar) & 0x3FU)));
    }
}

[[nodiscard]] constexpr bool is_line_terminator(const char32_t value) noexcept {
    return value == U'\n' || value == U'\r' || value == U'\u2028' || value == U'\u2029';
}

[[nodiscard]] constexpr bool is_unicode_space(const char32_t value) noexcept {
    return value == U'\t' || value == U'\v' || value == U'\f' || value == U' ' ||
           value == U'\u00A0' || value == U'\u1680' ||
           (value >= U'\u2000' && value <= U'\u200A') || value == U'\u202F' ||
           value == U'\u205F' || value == U'\u3000' || value == U'\uFEFF';
}

[[nodiscard]] constexpr bool is_identifier_start(const char32_t value) noexcept {
    if (value <= U'\u007F') {
        return is_ascii_identifier_start(static_cast<char>(value));
    }
    if (value >= static_cast<char32_t>(0xD800U) &&
        value <= static_cast<char32_t>(0xDFFFU)) {
        return false;
    }
    // Full Unicode ID_Start tables would make this frontend unnecessarily tied
    // to a particular Unicode release. Valid non-ASCII scalars are accepted
    // permissively, except ECMAScript whitespace and line terminators.
    return !is_unicode_space(value) && !is_line_terminator(value);
}

[[nodiscard]] constexpr bool is_identifier_part(const char32_t value) noexcept {
    if (value <= U'\u007F') {
        return is_ascii_identifier_part(static_cast<char>(value));
    }
    return is_identifier_start(value);
}

void report(std::vector<Diagnostic>& diagnostics,
            const DiagnosticCode code,
            const SourceSpan span,
            std::string message) {
    diagnostics.push_back(Diagnostic{code, DiagnosticSeverity::error, span, std::move(message)});
}

void defer_template_escape_diagnostics(std::vector<Diagnostic>& diagnostics,
                                       const std::size_t first_new_diagnostic,
                                       TokenFlags& flags) {
    std::size_t write = first_new_diagnostic;
    bool deferred = false;
    for (std::size_t read = first_new_diagnostic; read < diagnostics.size(); ++read) {
        if (diagnostics[read].code == DiagnosticCode::invalid_escape_sequence) {
            deferred = true;
            continue;
        }
        if (write != read) {
            diagnostics[write] = std::move(diagnostics[read]);
        }
        ++write;
    }
    diagnostics.resize(write);
    if (deferred) {
        flags |= TokenFlags::invalid_template_escape;
    }
}

struct UnicodeEscape final {
    char32_t value = U'\uFFFD';
    std::size_t end = 0;
    bool recognized = false;
    bool valid = false;
};

[[nodiscard]] constexpr bool is_escape_recovery_boundary(const char value) noexcept {
    if (static_cast<unsigned char>(value) <= 0x20U) {
        return true;
    }
    switch (value) {
    case ';': case ',': case '=': case '(': case ')': case '[': case ']':
    case '{': case ':': case '.': case '?': case '+': case '-': case '*':
    case '/': case '%': case '&': case '|': case '^': case '!': case '~':
    case '<': case '>': case '@': case '#':
        return true;
    default:
        return false;
    }
}

[[nodiscard]] UnicodeEscape parse_unicode_escape(const std::string_view text,
                                                 const std::size_t slash) noexcept {
    if (slash + 1 >= text.size() || text[slash] != '\\' || text[slash + 1] != 'u') {
        return {};
    }

    UnicodeEscape result;
    result.recognized = true;
    result.end = std::min(slash + 2, text.size());
    std::size_t cursor = slash + 2;
    std::uint32_t value = 0;

    if (cursor < text.size() && text[cursor] == '{') {
        ++cursor;
        const std::size_t digits_begin = cursor;
        std::size_t digit_count = 0;
        while (cursor < text.size() && is_ascii_hex_digit(text[cursor])) {
            if (digit_count < 7) {
                value = (value << 4U) | hex_value(text[cursor]);
            }
            ++digit_count;
            ++cursor;
        }
        if (cursor < text.size() && text[cursor] == '}') {
            ++cursor;
            result.end = cursor;
            result.valid = digit_count != 0 && digit_count <= 6 && value <= 0x10FFFFU;
            result.value = result.valid ? static_cast<char32_t>(value) : U'\uFFFD';
            return result;
        }

        // Consume a malformed braced escape through its closing brace when it
        // is nearby, which avoids turning its tail into unrelated tokens.
        cursor = digits_begin;
        while (cursor < text.size() && text[cursor] != '}' &&
               text[cursor] != '\n' && text[cursor] != '\r' &&
               text[cursor] != '\'' && text[cursor] != '"' &&
               text[cursor] != '`' &&
               !is_escape_recovery_boundary(text[cursor])) {
            ++cursor;
        }
        if (cursor < text.size() && text[cursor] == '}') {
            ++cursor;
        }
        result.end = cursor;
        return result;
    }

    std::size_t digit_count = 0;
    while (digit_count < 4 && cursor < text.size() && is_ascii_hex_digit(text[cursor])) {
        value = (value << 4U) | hex_value(text[cursor]);
        ++cursor;
        ++digit_count;
    }
    result.end = cursor;
    result.valid = digit_count == 4;
    result.value = result.valid ? static_cast<char32_t>(value) : U'\uFFFD';
    return result;
}

struct KeywordEntry final {
    std::string_view spelling;
    TokenKind kind;
};

constexpr KeywordEntry keywords[] = {
    {"break", TokenKind::break_keyword},
    {"case", TokenKind::case_keyword},
    {"catch", TokenKind::catch_keyword},
    {"class", TokenKind::class_keyword},
    {"const", TokenKind::const_keyword},
    {"continue", TokenKind::continue_keyword},
    {"debugger", TokenKind::debugger_keyword},
    {"default", TokenKind::default_keyword},
    {"delete", TokenKind::delete_keyword},
    {"do", TokenKind::do_keyword},
    {"else", TokenKind::else_keyword},
    {"export", TokenKind::export_keyword},
    {"extends", TokenKind::extends_keyword},
    {"false", TokenKind::false_keyword},
    {"finally", TokenKind::finally_keyword},
    {"for", TokenKind::for_keyword},
    {"function", TokenKind::function_keyword},
    {"if", TokenKind::if_keyword},
    {"import", TokenKind::import_keyword},
    {"in", TokenKind::in_keyword},
    {"instanceof", TokenKind::instanceof_keyword},
    {"new", TokenKind::new_keyword},
    {"null", TokenKind::null_keyword},
    {"return", TokenKind::return_keyword},
    {"super", TokenKind::super_keyword},
    {"switch", TokenKind::switch_keyword},
    {"this", TokenKind::this_keyword},
    {"throw", TokenKind::throw_keyword},
    {"true", TokenKind::true_keyword},
    {"try", TokenKind::try_keyword},
    {"typeof", TokenKind::typeof_keyword},
    {"var", TokenKind::var_keyword},
    {"void", TokenKind::void_keyword},
    {"while", TokenKind::while_keyword},
    {"with", TokenKind::with_keyword},
    {"yield", TokenKind::yield_keyword},
    {"abstract", TokenKind::abstract_keyword},
    {"accessor", TokenKind::accessor_keyword},
    {"any", TokenKind::any_keyword},
    {"as", TokenKind::as_keyword},
    {"asserts", TokenKind::asserts_keyword},
    {"async", TokenKind::async_keyword},
    {"await", TokenKind::await_keyword},
    {"bigint", TokenKind::bigint_keyword},
    {"boolean", TokenKind::boolean_keyword},
    {"constructor", TokenKind::constructor_keyword},
    {"declare", TokenKind::declare_keyword},
    {"enum", TokenKind::enum_keyword},
    {"from", TokenKind::from_keyword},
    {"get", TokenKind::get_keyword},
    {"global", TokenKind::global_keyword},
    {"implements", TokenKind::implements_keyword},
    {"infer", TokenKind::infer_keyword},
    {"interface", TokenKind::interface_keyword},
    {"intrinsic", TokenKind::intrinsic_keyword},
    {"is", TokenKind::is_keyword},
    {"keyof", TokenKind::keyof_keyword},
    {"let", TokenKind::let_keyword},
    {"module", TokenKind::module_keyword},
    {"namespace", TokenKind::namespace_keyword},
    {"never", TokenKind::never_keyword},
    {"number", TokenKind::number_keyword},
    {"object", TokenKind::object_keyword},
    {"of", TokenKind::of_keyword},
    {"out", TokenKind::out_keyword},
    {"override", TokenKind::override_keyword},
    {"package", TokenKind::package_keyword},
    {"private", TokenKind::private_keyword},
    {"protected", TokenKind::protected_keyword},
    {"public", TokenKind::public_keyword},
    {"readonly", TokenKind::readonly_keyword},
    {"require", TokenKind::require_keyword},
    {"satisfies", TokenKind::satisfies_keyword},
    {"set", TokenKind::set_keyword},
    {"static", TokenKind::static_keyword},
    {"string", TokenKind::string_keyword},
    {"symbol", TokenKind::symbol_keyword},
    {"type", TokenKind::type_keyword},
    {"undefined", TokenKind::undefined_keyword},
    {"unique", TokenKind::unique_keyword},
    {"unknown", TokenKind::unknown_keyword},
    {"using", TokenKind::using_keyword},
};

[[nodiscard]] TokenKind identifier_kind(const std::string_view value) noexcept {
    for (const auto& entry : keywords) {
        if (entry.spelling == value) {
            return entry.kind;
        }
    }
    return TokenKind::identifier;
}

[[nodiscard]] constexpr bool is_digit_for_base(const char value, const unsigned base) noexcept {
    if (value >= '0' && value <= '9') {
        return static_cast<unsigned>(value - '0') < base;
    }
    if (base == 16U && value >= 'a' && value <= 'f') {
        return true;
    }
    return base == 16U && value >= 'A' && value <= 'F';
}

struct DigitRun final {
    bool has_digit = false;
    bool has_separator = false;
    bool invalid_separator = false;
};

[[nodiscard]] DigitRun consume_digits(const std::string_view text,
                                      std::size_t& cursor,
                                      const unsigned base) noexcept {
    DigitRun result;
    bool previous_separator = false;
    while (cursor < text.size()) {
        const char current = text[cursor];
        if (is_digit_for_base(current, base)) {
            result.has_digit = true;
            previous_separator = false;
            ++cursor;
            continue;
        }
        if (current == '_') {
            result.has_separator = true;
            if (!result.has_digit || previous_separator) {
                result.invalid_separator = true;
            }
            previous_separator = true;
            ++cursor;
            continue;
        }
        break;
    }
    if (previous_separator) {
        result.invalid_separator = true;
    }
    return result;
}

[[nodiscard]] bool starts_identifier_at(const std::string_view text,
                                        const std::size_t cursor) noexcept {
    if (cursor >= text.size()) {
        return false;
    }
    const auto byte = static_cast<unsigned char>(text[cursor]);
    if (byte < 0x80U) {
        return is_ascii_identifier_start(text[cursor]) ||
               (text[cursor] == '\\' && cursor + 1 < text.size() && text[cursor + 1] == 'u');
    }
    const auto decoded = decode_utf8(text, cursor);
    return decoded.valid && is_identifier_start(decoded.value);
}

[[nodiscard]] bool token_ends_expression(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::identifier:
    case TokenKind::private_identifier:
    case TokenKind::numeric_literal:
    case TokenKind::bigint_literal:
    case TokenKind::string_literal:
    case TokenKind::regular_expression_literal:
    case TokenKind::no_substitution_template_literal:
    case TokenKind::template_tail:
    case TokenKind::true_keyword:
    case TokenKind::false_keyword:
    case TokenKind::null_keyword:
    case TokenKind::undefined_keyword:
    case TokenKind::this_keyword:
    case TokenKind::super_keyword:
    case TokenKind::close_paren:
    case TokenKind::close_bracket:
    case TokenKind::plus_plus:
    case TokenKind::minus_minus:
        return true;
    default:
        return static_cast<std::uint16_t>(kind) >=
                   static_cast<std::uint16_t>(TokenKind::abstract_keyword) &&
               static_cast<std::uint16_t>(kind) <=
                   static_cast<std::uint16_t>(TokenKind::using_keyword);
    }
}

[[nodiscard]] constexpr bool is_control_header_keyword(const TokenKind kind) noexcept {
    return kind == TokenKind::if_keyword || kind == TokenKind::while_keyword ||
           kind == TokenKind::for_keyword || kind == TokenKind::with_keyword ||
           kind == TokenKind::switch_keyword || kind == TokenKind::catch_keyword;
}

} // namespace

std::string_view token_kind_name(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::unknown: return "unknown";
    case TokenKind::end_of_file: return "end_of_file";
    case TokenKind::identifier: return "identifier";
    case TokenKind::private_identifier: return "private_identifier";
    case TokenKind::numeric_literal: return "numeric_literal";
    case TokenKind::bigint_literal: return "bigint_literal";
    case TokenKind::string_literal: return "string_literal";
    case TokenKind::regular_expression_literal: return "regular_expression_literal";
    case TokenKind::no_substitution_template_literal:
        return "no_substitution_template_literal";
    case TokenKind::template_head: return "template_head";
    case TokenKind::template_middle: return "template_middle";
    case TokenKind::template_tail: return "template_tail";
    case TokenKind::open_brace: return "{";
    case TokenKind::close_brace: return "}";
    case TokenKind::open_paren: return "(";
    case TokenKind::close_paren: return ")";
    case TokenKind::open_bracket: return "[";
    case TokenKind::close_bracket: return "]";
    case TokenKind::dot: return ".";
    case TokenKind::dot_dot_dot: return "...";
    case TokenKind::semicolon: return ";";
    case TokenKind::comma: return ",";
    case TokenKind::less_than: return "<";
    case TokenKind::greater_than: return ">";
    case TokenKind::less_than_equals: return "<=";
    case TokenKind::greater_than_equals: return ">=";
    case TokenKind::equals_equals: return "==";
    case TokenKind::exclamation_equals: return "!=";
    case TokenKind::equals_equals_equals: return "===";
    case TokenKind::exclamation_equals_equals: return "!==";
    case TokenKind::equals_greater_than: return "=>";
    case TokenKind::plus: return "+";
    case TokenKind::minus: return "-";
    case TokenKind::asterisk: return "*";
    case TokenKind::asterisk_asterisk: return "**";
    case TokenKind::slash: return "/";
    case TokenKind::percent: return "%";
    case TokenKind::plus_plus: return "++";
    case TokenKind::minus_minus: return "--";
    case TokenKind::less_than_less_than: return "<<";
    case TokenKind::greater_than_greater_than: return ">>";
    case TokenKind::greater_than_greater_than_greater_than: return ">>>";
    case TokenKind::ampersand: return "&";
    case TokenKind::bar: return "|";
    case TokenKind::caret: return "^";
    case TokenKind::exclamation: return "!";
    case TokenKind::tilde: return "~";
    case TokenKind::ampersand_ampersand: return "&&";
    case TokenKind::bar_bar: return "||";
    case TokenKind::question: return "?";
    case TokenKind::question_dot: return "?.";
    case TokenKind::question_question: return "??";
    case TokenKind::colon: return ":";
    case TokenKind::at: return "@";
    case TokenKind::equals: return "=";
    case TokenKind::plus_equals: return "+=";
    case TokenKind::minus_equals: return "-=";
    case TokenKind::asterisk_equals: return "*=";
    case TokenKind::asterisk_asterisk_equals: return "**=";
    case TokenKind::slash_equals: return "/=";
    case TokenKind::percent_equals: return "%=";
    case TokenKind::less_than_less_than_equals: return "<<=";
    case TokenKind::greater_than_greater_than_equals: return ">>=";
    case TokenKind::greater_than_greater_than_greater_than_equals: return ">>>=";
    case TokenKind::ampersand_equals: return "&=";
    case TokenKind::bar_equals: return "|=";
    case TokenKind::caret_equals: return "^=";
    case TokenKind::ampersand_ampersand_equals: return "&&=";
    case TokenKind::bar_bar_equals: return "||=";
    case TokenKind::question_question_equals: return "??=";
    case TokenKind::break_keyword: return "break";
    case TokenKind::case_keyword: return "case";
    case TokenKind::catch_keyword: return "catch";
    case TokenKind::class_keyword: return "class";
    case TokenKind::const_keyword: return "const";
    case TokenKind::continue_keyword: return "continue";
    case TokenKind::debugger_keyword: return "debugger";
    case TokenKind::default_keyword: return "default";
    case TokenKind::delete_keyword: return "delete";
    case TokenKind::do_keyword: return "do";
    case TokenKind::else_keyword: return "else";
    case TokenKind::export_keyword: return "export";
    case TokenKind::extends_keyword: return "extends";
    case TokenKind::false_keyword: return "false";
    case TokenKind::finally_keyword: return "finally";
    case TokenKind::for_keyword: return "for";
    case TokenKind::function_keyword: return "function";
    case TokenKind::if_keyword: return "if";
    case TokenKind::import_keyword: return "import";
    case TokenKind::in_keyword: return "in";
    case TokenKind::instanceof_keyword: return "instanceof";
    case TokenKind::new_keyword: return "new";
    case TokenKind::null_keyword: return "null";
    case TokenKind::return_keyword: return "return";
    case TokenKind::super_keyword: return "super";
    case TokenKind::switch_keyword: return "switch";
    case TokenKind::this_keyword: return "this";
    case TokenKind::throw_keyword: return "throw";
    case TokenKind::true_keyword: return "true";
    case TokenKind::try_keyword: return "try";
    case TokenKind::typeof_keyword: return "typeof";
    case TokenKind::var_keyword: return "var";
    case TokenKind::void_keyword: return "void";
    case TokenKind::while_keyword: return "while";
    case TokenKind::with_keyword: return "with";
    case TokenKind::yield_keyword: return "yield";
    case TokenKind::abstract_keyword: return "abstract";
    case TokenKind::accessor_keyword: return "accessor";
    case TokenKind::any_keyword: return "any";
    case TokenKind::as_keyword: return "as";
    case TokenKind::asserts_keyword: return "asserts";
    case TokenKind::async_keyword: return "async";
    case TokenKind::await_keyword: return "await";
    case TokenKind::bigint_keyword: return "bigint";
    case TokenKind::boolean_keyword: return "boolean";
    case TokenKind::constructor_keyword: return "constructor";
    case TokenKind::declare_keyword: return "declare";
    case TokenKind::enum_keyword: return "enum";
    case TokenKind::from_keyword: return "from";
    case TokenKind::get_keyword: return "get";
    case TokenKind::global_keyword: return "global";
    case TokenKind::implements_keyword: return "implements";
    case TokenKind::infer_keyword: return "infer";
    case TokenKind::interface_keyword: return "interface";
    case TokenKind::intrinsic_keyword: return "intrinsic";
    case TokenKind::is_keyword: return "is";
    case TokenKind::keyof_keyword: return "keyof";
    case TokenKind::let_keyword: return "let";
    case TokenKind::module_keyword: return "module";
    case TokenKind::namespace_keyword: return "namespace";
    case TokenKind::never_keyword: return "never";
    case TokenKind::number_keyword: return "number";
    case TokenKind::object_keyword: return "object";
    case TokenKind::of_keyword: return "of";
    case TokenKind::out_keyword: return "out";
    case TokenKind::override_keyword: return "override";
    case TokenKind::package_keyword: return "package";
    case TokenKind::private_keyword: return "private";
    case TokenKind::protected_keyword: return "protected";
    case TokenKind::public_keyword: return "public";
    case TokenKind::readonly_keyword: return "readonly";
    case TokenKind::require_keyword: return "require";
    case TokenKind::satisfies_keyword: return "satisfies";
    case TokenKind::set_keyword: return "set";
    case TokenKind::static_keyword: return "static";
    case TokenKind::string_keyword: return "string";
    case TokenKind::symbol_keyword: return "symbol";
    case TokenKind::type_keyword: return "type";
    case TokenKind::undefined_keyword: return "undefined";
    case TokenKind::unique_keyword: return "unique";
    case TokenKind::unknown_keyword: return "unknown";
    case TokenKind::using_keyword: return "using";
    }
    return "unknown";
}

bool is_keyword(const TokenKind kind) noexcept {
    const auto value = static_cast<std::uint16_t>(kind);
    return value >= static_cast<std::uint16_t>(TokenKind::break_keyword) &&
           value <= static_cast<std::uint16_t>(TokenKind::using_keyword);
}

bool is_contextual_keyword(const TokenKind kind) noexcept {
    const auto value = static_cast<std::uint16_t>(kind);
    return value >= static_cast<std::uint16_t>(TokenKind::abstract_keyword) &&
           value <= static_cast<std::uint16_t>(TokenKind::using_keyword);
}

bool is_assignment_operator(const TokenKind kind) noexcept {
    const auto value = static_cast<std::uint16_t>(kind);
    return value >= static_cast<std::uint16_t>(TokenKind::equals) &&
           value <= static_cast<std::uint16_t>(TokenKind::question_question_equals);
}

bool LexResult::has_errors() const noexcept {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& diagnostic) {
        return diagnostic.severity == DiagnosticSeverity::error;
    });
}

Lexer::Lexer(std::shared_ptr<const SourceText> source)
    : source_(std::move(source)) {
    if (!source_) {
        throw std::invalid_argument("Lexer requires a non-null SourceText");
    }
}

Token Lexer::scan() {
    return scan_token();
}

Token Lexer::scan_token() {
    const std::string_view text = source_->text();

    if (beginning_of_file_) {
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEFU &&
            static_cast<unsigned char>(text[1]) == 0xBBU &&
            static_cast<unsigned char>(text[2]) == 0xBFU) {
            position_ = 3;
        }
        if (position_ + 1 < text.size() && text[position_] == '#' &&
            text[position_ + 1] == '!') {
            position_ += 2;
            while (position_ < text.size()) {
                const auto decoded = decode_utf8(text, position_);
                if (decoded.valid && is_line_terminator(decoded.value)) {
                    break;
                }
                if (!decoded.valid) {
                    report(diagnostics_, DiagnosticCode::invalid_utf8,
                           SourceSpan{position_, position_ + 1},
                           "Invalid UTF-8 sequence in hashbang");
                    ++position_;
                } else {
                    position_ += decoded.width;
                }
            }
        }
        beginning_of_file_ = false;
    }

    // Trivia is deliberately not materialized. Its only syntactic effect is
    // whether a line terminator precedes the next token (ASI/restricted forms).
    for (;;) {
        bool consumed = false;
        while (position_ < text.size()) {
            const auto decoded = decode_utf8(text, position_);
            if (!decoded.valid) {
                break;
            }
            if (decoded.value == U'\r') {
                ++position_;
                if (position_ < text.size() && text[position_] == '\n') {
                    ++position_;
                }
                line_break_before_ = true;
                consumed = true;
                continue;
            }
            if (decoded.value == U'\n' || decoded.value == U'\u2028' ||
                decoded.value == U'\u2029') {
                position_ += decoded.width;
                line_break_before_ = true;
                consumed = true;
                continue;
            }
            if (is_unicode_space(decoded.value)) {
                position_ += decoded.width;
                consumed = true;
                continue;
            }
            break;
        }

        if (position_ + 1 < text.size() && text[position_] == '/' &&
            text[position_ + 1] == '/') {
            position_ += 2;
            while (position_ < text.size()) {
                const auto decoded = decode_utf8(text, position_);
                if (decoded.valid && is_line_terminator(decoded.value)) {
                    break;
                }
                if (!decoded.valid) {
                    report(diagnostics_, DiagnosticCode::invalid_utf8,
                           SourceSpan{position_, position_ + 1},
                           "Invalid UTF-8 sequence in line comment");
                    ++position_;
                } else {
                    position_ += decoded.width;
                }
            }
            consumed = true;
            continue;
        }

        if (position_ + 1 < text.size() && text[position_] == '/' &&
            text[position_ + 1] == '*') {
            const std::size_t comment_begin = position_;
            position_ += 2;
            bool terminated = false;
            while (position_ < text.size()) {
                if (position_ + 1 < text.size() && text[position_] == '*' &&
                    text[position_ + 1] == '/') {
                    position_ += 2;
                    terminated = true;
                    break;
                }
                const auto decoded = decode_utf8(text, position_);
                if (decoded.valid && decoded.value == U'\r') {
                    ++position_;
                    if (position_ < text.size() && text[position_] == '\n') {
                        ++position_;
                    }
                    line_break_before_ = true;
                } else if (decoded.valid && is_line_terminator(decoded.value)) {
                    position_ += decoded.width;
                    line_break_before_ = true;
                } else if (!decoded.valid) {
                    report(diagnostics_, DiagnosticCode::invalid_utf8,
                           SourceSpan{position_, position_ + 1},
                           "Invalid UTF-8 sequence in block comment");
                    ++position_;
                } else {
                    position_ += decoded.width;
                }
            }
            if (!terminated) {
                report(diagnostics_, DiagnosticCode::unterminated_comment,
                       SourceSpan{comment_begin, position_}, "Unterminated block comment");
            }
            consumed = true;
            continue;
        }

        if (!consumed) {
            break;
        }
    }

    const std::size_t start = position_;
    TokenFlags initial_flags = TokenFlags::none;
    if (line_break_before_) {
        initial_flags |= TokenFlags::leading_line_break;
    }
    line_break_before_ = false;

    const auto make_token = [&](const TokenKind kind,
                                TokenFlags flags = TokenFlags::none,
                                std::string value = {}) {
        flags |= initial_flags;
        return Token{kind, SourceSpan{start, position_}, flags, std::move(value)};
    };

    if (position_ >= text.size()) {
        return make_token(TokenKind::end_of_file);
    }

    const auto scan_identifier_body = [&](std::size_t& cursor,
                                          const bool first_is_private,
                                          TokenFlags& flags,
                                          std::string& value) {
        bool first = true;
        while (cursor < text.size()) {
            if (text[cursor] == '\\' && cursor + 1 < text.size() &&
                text[cursor + 1] == 'u') {
                const std::size_t escape_begin = cursor;
                const auto escape = parse_unicode_escape(text, cursor);
                flags |= TokenFlags::contains_escape;
                cursor = escape.end > cursor ? escape.end : cursor + 1;
                const bool allowed = escape.valid &&
                                     (first ? is_identifier_start(escape.value)
                                            : is_identifier_part(escape.value));
                if (!allowed) {
                    report(diagnostics_, DiagnosticCode::invalid_identifier_escape,
                           SourceSpan{escape_begin, cursor},
                           "Invalid Unicode escape in identifier");
                }
                append_utf8(value, escape.valid ? escape.value : U'\uFFFD');
                first = false;
                continue;
            }

            const auto byte = static_cast<unsigned char>(text[cursor]);
            if (byte < 0x80U) {
                const bool allowed = first ? is_ascii_identifier_start(text[cursor])
                                           : is_ascii_identifier_part(text[cursor]);
                if (!allowed) {
                    break;
                }
                value.push_back(text[cursor]);
                ++cursor;
                first = false;
                continue;
            }

            const auto decoded = decode_utf8(text, cursor);
            const bool allowed = decoded.valid &&
                                 (first ? is_identifier_start(decoded.value)
                                        : is_identifier_part(decoded.value));
            if (!allowed) {
                break;
            }
            value.append(text.substr(cursor, decoded.width));
            cursor += decoded.width;
            first = false;
        }

        // A private identifier's leading '#' is outside its decoded name, so
        // the first character scanned after it still follows ID_Start rules.
        static_cast<void>(first_is_private);
    };

    if (text[position_] == '#' && position_ + 1 < text.size() &&
        starts_identifier_at(text, position_ + 1)) {
        ++position_;
        TokenFlags flags = TokenFlags::none;
        std::string value;
        scan_identifier_body(position_, true, flags, value);
        return make_token(TokenKind::private_identifier, flags, std::move(value));
    }

    if (starts_identifier_at(text, position_)) {
        TokenFlags flags = TokenFlags::none;
        std::string value;
        scan_identifier_body(position_, false, flags, value);
        const TokenKind kind = identifier_kind(value);
        return make_token(kind, flags, std::move(value));
    }

    const auto scan_number = [&](const bool starts_with_dot) {
        TokenFlags flags = TokenFlags::none;
        bool invalid = false;
        bool has_fraction = starts_with_dot;
        bool has_exponent = false;
        bool bigint = false;
        bool leading_zero_sequence = false;

        if (starts_with_dot) {
            ++position_;
            const auto fraction = consume_digits(text, position_, 10U);
            if (fraction.has_separator) {
                flags |= TokenFlags::numeric_separator;
            }
            invalid = fraction.invalid_separator || !fraction.has_digit;
        } else if (text[position_] == '0' && position_ + 1 < text.size() &&
                   (text[position_ + 1] == 'x' || text[position_ + 1] == 'X' ||
                    text[position_ + 1] == 'b' || text[position_ + 1] == 'B' ||
                    text[position_ + 1] == 'o' || text[position_ + 1] == 'O')) {
            const char prefix = text[position_ + 1];
            const unsigned base = prefix == 'x' || prefix == 'X'
                                      ? 16U
                                      : (prefix == 'b' || prefix == 'B' ? 2U : 8U);
            position_ += 2;
            const auto digits = consume_digits(text, position_, base);
            if (digits.has_separator) {
                flags |= TokenFlags::numeric_separator;
            }
            invalid = !digits.has_digit || digits.invalid_separator;

            if (position_ < text.size() && text[position_] == 'n') {
                bigint = true;
                ++position_;
            } else if (position_ < text.size() &&
                       is_ascii_identifier_part(text[position_])) {
                invalid = true;
                while (position_ < text.size() &&
                       is_ascii_identifier_part(text[position_])) {
                    ++position_;
                }
            }

            if (invalid) {
                report(diagnostics_, DiagnosticCode::invalid_numeric_literal,
                       SourceSpan{start, position_}, "Invalid base-prefixed numeric literal");
            }
            return make_token(bigint ? TokenKind::bigint_literal : TokenKind::numeric_literal,
                              flags, std::string(text.substr(start, position_ - start)));
        } else {
            const auto integer = consume_digits(text, position_, 10U);
            if (integer.has_separator) {
                flags |= TokenFlags::numeric_separator;
            }
            invalid = integer.invalid_separator;
            leading_zero_sequence = position_ > start + 1U && text[start] == '0';
            if (position_ > start + 1U && text[start] == '0' &&
                text[start + 1U] == '_') {
                invalid = true;
            }
        }

        if (!starts_with_dot && position_ < text.size() && text[position_] == '.') {
            has_fraction = true;
            ++position_;
            const auto fraction = consume_digits(text, position_, 10U);
            if (fraction.has_separator) {
                flags |= TokenFlags::numeric_separator;
            }
            invalid = invalid || fraction.invalid_separator;
        }

        if (position_ < text.size() && (text[position_] == 'e' || text[position_] == 'E')) {
            has_exponent = true;
            ++position_;
            if (position_ < text.size() &&
                (text[position_] == '+' || text[position_] == '-')) {
                ++position_;
            }
            const auto exponent = consume_digits(text, position_, 10U);
            if (exponent.has_separator) {
                flags |= TokenFlags::numeric_separator;
            }
            invalid = invalid || !exponent.has_digit || exponent.invalid_separator;
        }

        if (leading_zero_sequence && (has_fraction || has_exponent)) {
            invalid = true;
        }

        if (!has_fraction && !has_exponent && position_ < text.size() &&
            text[position_] == 'n') {
            bigint = true;
            ++position_;
            if (start + 1 < position_ && text[start] == '0' &&
                is_ascii_digit(text[start + 1])) {
                invalid = true;
            }
        }

        if (!has_fraction && !has_exponent && !bigint && start + 1 < position_ &&
            text[start] == '0') {
            bool legacy = true;
            for (std::size_t index = start + 1; index < position_; ++index) {
                if (text[index] < '0' || text[index] > '7') {
                    legacy = false;
                    break;
                }
            }
            if (legacy) {
                flags |= TokenFlags::legacy_octal;
            }
        }

        if (position_ < text.size() && starts_identifier_at(text, position_)) {
            invalid = true;
        }
        if (invalid) {
            report(diagnostics_, DiagnosticCode::invalid_numeric_literal,
                   SourceSpan{start, position_}, "Invalid numeric literal");
        }
        return make_token(bigint ? TokenKind::bigint_literal : TokenKind::numeric_literal,
                          flags, std::string(text.substr(start, position_ - start)));
    };

    if (is_ascii_digit(text[position_])) {
        return scan_number(false);
    }

    const auto decode_escape = [&](std::size_t& cursor, std::string& value,
                                   TokenFlags& flags) {
        const std::size_t escape_begin = cursor;
        flags |= TokenFlags::contains_escape;
        ++cursor;
        if (cursor >= text.size()) {
            report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                   SourceSpan{escape_begin, cursor}, "Incomplete escape sequence");
            return;
        }

        const char escaped = text[cursor];
        switch (escaped) {
        case '\n':
            ++cursor;
            return;
        case '\r':
            ++cursor;
            if (cursor < text.size() && text[cursor] == '\n') {
                ++cursor;
            }
            return;
        case 'b': value.push_back('\b'); ++cursor; return;
        case 'f': value.push_back('\f'); ++cursor; return;
        case 'n': value.push_back('\n'); ++cursor; return;
        case 'r': value.push_back('\r'); ++cursor; return;
        case 't': value.push_back('\t'); ++cursor; return;
        case 'v': value.push_back('\v'); ++cursor; return;
        case '\\': value.push_back('\\'); ++cursor; return;
        case '\'': value.push_back('\''); ++cursor; return;
        case '"': value.push_back('"'); ++cursor; return;
        case '0':
            value.push_back('\0');
            ++cursor;
            if (cursor < text.size() && is_ascii_digit(text[cursor])) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Legacy octal escape sequence");
            }
            return;
        case 'x': {
            ++cursor;
            unsigned decoded_value = 0;
            std::size_t count = 0;
            while (count < 2 && cursor < text.size() && is_ascii_hex_digit(text[cursor])) {
                decoded_value = (decoded_value << 4U) | hex_value(text[cursor]);
                ++cursor;
                ++count;
            }
            if (count != 2) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Invalid hexadecimal escape sequence");
                append_utf8(value, U'\uFFFD');
            } else {
                append_utf8(value, static_cast<char32_t>(decoded_value));
            }
            return;
        }
        case 'u': {
            const auto escape = parse_unicode_escape(text, escape_begin);
            cursor = escape.end > escape_begin ? escape.end : escape_begin + 1;
            if (!escape.valid) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Invalid Unicode escape sequence");
            }
            append_utf8(value, escape.valid ? escape.value : U'\uFFFD');
            return;
        }
        default:
            break;
        }

        const auto decoded = decode_utf8(text, cursor);
        if (decoded.valid && (decoded.value == U'\u2028' || decoded.value == U'\u2029')) {
            cursor += decoded.width;
            return;
        }
        if (escaped >= '1' && escaped <= '9') {
            report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                   SourceSpan{escape_begin, cursor + 1}, "Legacy octal escape sequence");
        }
        if (decoded.valid) {
            value.append(text.substr(cursor, decoded.width));
            cursor += decoded.width;
        } else {
            report(diagnostics_, DiagnosticCode::invalid_utf8, SourceSpan{cursor, cursor + 1},
                   "Invalid UTF-8 sequence");
            append_utf8(value, U'\uFFFD');
            ++cursor;
        }
    };

    const auto scan_quoted = [&](const char quote) {
        TokenFlags flags = TokenFlags::none;
        std::string value;
        ++position_;
        bool terminated = false;
        while (position_ < text.size()) {
            if (text[position_] == quote) {
                ++position_;
                terminated = true;
                break;
            }
            if (text[position_] == '\\') {
                decode_escape(position_, value, flags);
                continue;
            }
            const auto decoded = decode_utf8(text, position_);
            if (!decoded.valid) {
                report(diagnostics_, DiagnosticCode::invalid_utf8,
                       SourceSpan{position_, position_ + 1}, "Invalid UTF-8 sequence");
                append_utf8(value, U'\uFFFD');
                ++position_;
                continue;
            }
            if (is_line_terminator(decoded.value)) {
                break;
            }
            value.append(text.substr(position_, decoded.width));
            position_ += decoded.width;
        }
        if (!terminated) {
            flags |= TokenFlags::unterminated;
            report(diagnostics_, DiagnosticCode::unterminated_string,
                   SourceSpan{start, position_}, "Unterminated string literal");
        }
        return make_token(TokenKind::string_literal, flags, std::move(value));
    };

    if (text[position_] == '\'' || text[position_] == '"') {
        return scan_quoted(text[position_]);
    }

    const auto scan_template_piece = [&](const bool continuation, TokenFlags flags) {
        std::string value;
        if (continuation) {
            ++position_; // Include and skip the substitution's closing brace.
        } else {
            ++position_; // Opening backtick.
        }

        while (position_ < text.size()) {
            if (text[position_] == '`') {
                ++position_;
                return make_token(continuation ? TokenKind::template_tail
                                                : TokenKind::no_substitution_template_literal,
                                  flags, std::move(value));
            }
            if (position_ + 1 < text.size() && text[position_] == '$' &&
                text[position_ + 1] == '{') {
                position_ += 2;
                return make_token(continuation ? TokenKind::template_middle
                                                : TokenKind::template_head,
                                  flags, std::move(value));
            }
            if (text[position_] == '\\') {
                const auto diagnostic_start = diagnostics_.size();
                decode_escape(position_, value, flags);
                defer_template_escape_diagnostics(diagnostics_, diagnostic_start, flags);
                continue;
            }
            const auto decoded = decode_utf8(text, position_);
            if (!decoded.valid) {
                report(diagnostics_, DiagnosticCode::invalid_utf8,
                       SourceSpan{position_, position_ + 1}, "Invalid UTF-8 sequence");
                append_utf8(value, U'\uFFFD');
                ++position_;
                continue;
            }
            if (decoded.value == U'\r') {
                ++position_;
                if (position_ < text.size() && text[position_] == '\n') {
                    ++position_;
                }
                value.push_back('\n');
                continue;
            }
            value.append(text.substr(position_, decoded.width));
            position_ += decoded.width;
        }

        flags |= TokenFlags::unterminated;
        report(diagnostics_, DiagnosticCode::unterminated_template,
               SourceSpan{start, position_}, "Unterminated template literal");
        return make_token(continuation ? TokenKind::template_tail
                                       : TokenKind::no_substitution_template_literal,
                          flags, std::move(value));
    };

    if (text[position_] == '`') {
        return scan_template_piece(false, TokenFlags::none);
    }

    const char current = text[position_];
    switch (current) {
    case '{': ++position_; return make_token(TokenKind::open_brace);
    case '}': ++position_; return make_token(TokenKind::close_brace);
    case '(': ++position_; return make_token(TokenKind::open_paren);
    case ')': ++position_; return make_token(TokenKind::close_paren);
    case '[': ++position_; return make_token(TokenKind::open_bracket);
    case ']': ++position_; return make_token(TokenKind::close_bracket);
    case ';': ++position_; return make_token(TokenKind::semicolon);
    case ',': ++position_; return make_token(TokenKind::comma);
    case ':': ++position_; return make_token(TokenKind::colon);
    case '@': ++position_; return make_token(TokenKind::at);
    case '~': ++position_; return make_token(TokenKind::tilde);
    case '.':
        if (position_ + 2 < text.size() && text[position_ + 1] == '.' &&
            text[position_ + 2] == '.') {
            position_ += 3;
            return make_token(TokenKind::dot_dot_dot);
        }
        if (position_ + 1 < text.size() && is_ascii_digit(text[position_ + 1])) {
            return scan_number(true);
        }
        ++position_;
        return make_token(TokenKind::dot);
    case '<':
        ++position_;
        if (position_ < text.size() && text[position_] == '<') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::less_than_less_than_equals);
            }
            return make_token(TokenKind::less_than_less_than);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::less_than_equals);
        }
        return make_token(TokenKind::less_than);
    case '>':
        // A single token is intentional: nested generic argument lists consume
        // one '>' at a time, while expression parsing calls rescan_greater_than.
        ++position_;
        return make_token(TokenKind::greater_than);
    case '=':
        ++position_;
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::equals_equals_equals);
            }
            return make_token(TokenKind::equals_equals);
        }
        if (position_ < text.size() && text[position_] == '>') {
            ++position_;
            return make_token(TokenKind::equals_greater_than);
        }
        return make_token(TokenKind::equals);
    case '!':
        ++position_;
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::exclamation_equals_equals);
            }
            return make_token(TokenKind::exclamation_equals);
        }
        return make_token(TokenKind::exclamation);
    case '+':
        ++position_;
        if (position_ < text.size() && text[position_] == '+') {
            ++position_;
            return make_token(TokenKind::plus_plus);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::plus_equals);
        }
        return make_token(TokenKind::plus);
    case '-':
        ++position_;
        if (position_ < text.size() && text[position_] == '-') {
            ++position_;
            return make_token(TokenKind::minus_minus);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::minus_equals);
        }
        return make_token(TokenKind::minus);
    case '*':
        ++position_;
        if (position_ < text.size() && text[position_] == '*') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::asterisk_asterisk_equals);
            }
            return make_token(TokenKind::asterisk_asterisk);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::asterisk_equals);
        }
        return make_token(TokenKind::asterisk);
    case '/':
        ++position_;
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::slash_equals);
        }
        return make_token(TokenKind::slash);
    case '%':
        ++position_;
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::percent_equals);
        }
        return make_token(TokenKind::percent);
    case '&':
        ++position_;
        if (position_ < text.size() && text[position_] == '&') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::ampersand_ampersand_equals);
            }
            return make_token(TokenKind::ampersand_ampersand);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::ampersand_equals);
        }
        return make_token(TokenKind::ampersand);
    case '|':
        ++position_;
        if (position_ < text.size() && text[position_] == '|') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::bar_bar_equals);
            }
            return make_token(TokenKind::bar_bar);
        }
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::bar_equals);
        }
        return make_token(TokenKind::bar);
    case '^':
        ++position_;
        if (position_ < text.size() && text[position_] == '=') {
            ++position_;
            return make_token(TokenKind::caret_equals);
        }
        return make_token(TokenKind::caret);
    case '?':
        ++position_;
        if (position_ < text.size() && text[position_] == '?') {
            ++position_;
            if (position_ < text.size() && text[position_] == '=') {
                ++position_;
                return make_token(TokenKind::question_question_equals);
            }
            return make_token(TokenKind::question_question);
        }
        if (position_ < text.size() && text[position_] == '.' &&
            (position_ + 1 >= text.size() || !is_ascii_digit(text[position_ + 1]))) {
            ++position_;
            return make_token(TokenKind::question_dot);
        }
        return make_token(TokenKind::question);
    default:
        break;
    }

    const auto decoded = decode_utf8(text, position_);
    if (!decoded.valid) {
        ++position_;
        report(diagnostics_, DiagnosticCode::invalid_utf8, SourceSpan{start, position_},
               "Invalid UTF-8 sequence");
    } else {
        position_ += decoded.width;
        report(diagnostics_, DiagnosticCode::unexpected_character, SourceSpan{start, position_},
               "Unexpected character");
    }
    return make_token(TokenKind::unknown);
}

Token Lexer::rescan_regular_expression(const Token& slash_token) {
    if (slash_token.kind != TokenKind::slash && slash_token.kind != TokenKind::slash_equals) {
        return slash_token;
    }

    const std::string_view text = source_->text();
    if (slash_token.span.begin >= text.size() ||
        slash_token.span.end <= slash_token.span.begin ||
        slash_token.span.end > text.size() ||
        slash_token.span.end != position_ ||
        text[slash_token.span.begin] != '/') {
        return slash_token;
    }

    std::size_t cursor = slash_token.span.begin + 1;
    bool in_character_class = false;
    bool escaped = false;
    bool terminated = false;
    while (cursor < text.size()) {
        const auto decoded = decode_utf8(text, cursor);
        if (!decoded.valid) {
            report(diagnostics_, DiagnosticCode::invalid_utf8, SourceSpan{cursor, cursor + 1},
                   "Invalid UTF-8 sequence");
            ++cursor;
            escaped = false;
            continue;
        }
        if (is_line_terminator(decoded.value)) {
            break;
        }
        if (escaped) {
            escaped = false;
            cursor += decoded.width;
            continue;
        }
        if (decoded.value == U'\\') {
            escaped = true;
            cursor += decoded.width;
            continue;
        }
        if (decoded.value == U'[') {
            in_character_class = true;
            cursor += decoded.width;
            continue;
        }
        if (decoded.value == U']' && in_character_class) {
            in_character_class = false;
            cursor += decoded.width;
            continue;
        }
        if (decoded.value == U'/' && !in_character_class) {
            cursor += decoded.width;
            terminated = true;
            break;
        }
        cursor += decoded.width;
    }

    if (terminated) {
        while (cursor < text.size()) {
            if (text[cursor] == '\\' && cursor + 1 < text.size() && text[cursor + 1] == 'u') {
                const auto escape = parse_unicode_escape(text, cursor);
                if (!escape.valid) {
                    break;
                }
                cursor = escape.end;
                continue;
            }
            const auto decoded = decode_utf8(text, cursor);
            if (!decoded.valid || !is_identifier_part(decoded.value)) {
                break;
            }
            cursor += decoded.width;
        }
    }

    position_ = cursor;
    TokenFlags flags = slash_token.flags;
    if (!terminated) {
        flags |= TokenFlags::unterminated;
        report(diagnostics_, DiagnosticCode::unterminated_regular_expression,
               SourceSpan{slash_token.span.begin, cursor},
               "Unterminated regular expression literal");
    }
    return Token{TokenKind::regular_expression_literal,
                 SourceSpan{slash_token.span.begin, cursor}, flags,
                 std::string(text.substr(slash_token.span.begin,
                                         cursor - slash_token.span.begin))};
}

Token Lexer::rescan_template_continuation(const Token& close_brace) {
    if (close_brace.kind != TokenKind::close_brace) {
        return close_brace;
    }

    const std::string_view text = source_->text();
    if (close_brace.span.begin >= text.size() ||
        close_brace.span.end != close_brace.span.begin + 1U ||
        close_brace.span.end > text.size() ||
        close_brace.span.end != position_ ||
        text[close_brace.span.begin] != '}') {
        return close_brace;
    }

    position_ = close_brace.span.begin;
    const std::size_t start = position_;
    TokenFlags flags = close_brace.flags;
    std::string value;
    ++position_;

    const auto decode_escape = [&](std::size_t& cursor) {
        const std::size_t escape_begin = cursor;
        flags |= TokenFlags::contains_escape;
        ++cursor;
        if (cursor >= text.size()) {
            report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                   SourceSpan{escape_begin, cursor}, "Incomplete escape sequence");
            return;
        }
        if (text[cursor] == '\n') {
            ++cursor;
            return;
        }
        if (text[cursor] == '\r') {
            ++cursor;
            if (cursor < text.size() && text[cursor] == '\n') {
                ++cursor;
            }
            return;
        }
        if (text[cursor] == 'u') {
            const auto escape = parse_unicode_escape(text, escape_begin);
            cursor = escape.end > escape_begin ? escape.end : escape_begin + 1;
            if (!escape.valid) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Invalid Unicode escape sequence");
            }
            append_utf8(value, escape.valid ? escape.value : U'\uFFFD');
            return;
        }
        if (text[cursor] == 'x') {
            ++cursor;
            unsigned decoded_value = 0;
            std::size_t count = 0;
            while (count < 2 && cursor < text.size() && is_ascii_hex_digit(text[cursor])) {
                decoded_value = (decoded_value << 4U) | hex_value(text[cursor]);
                ++cursor;
                ++count;
            }
            if (count == 2) {
                append_utf8(value, static_cast<char32_t>(decoded_value));
            } else {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Invalid hexadecimal escape sequence");
                append_utf8(value, U'\uFFFD');
            }
            return;
        }
        const char escaped = text[cursor];
        switch (escaped) {
        case 'b': value.push_back('\b'); ++cursor; return;
        case 'f': value.push_back('\f'); ++cursor; return;
        case 'n': value.push_back('\n'); ++cursor; return;
        case 'r': value.push_back('\r'); ++cursor; return;
        case 't': value.push_back('\t'); ++cursor; return;
        case 'v': value.push_back('\v'); ++cursor; return;
        case '\\': value.push_back('\\'); ++cursor; return;
        case '\'': value.push_back('\''); ++cursor; return;
        case '"': value.push_back('"'); ++cursor; return;
        case '0':
            value.push_back('\0');
            ++cursor;
            if (cursor < text.size() && is_ascii_digit(text[cursor])) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       SourceSpan{escape_begin, cursor}, "Legacy octal escape sequence");
            }
            return;
        default:
            break;
        }

        const auto decoded = decode_utf8(text, cursor);
        if (decoded.valid && (decoded.value == U'\u2028' || decoded.value == U'\u2029')) {
            cursor += decoded.width;
            return;
        }
        if (escaped >= '1' && escaped <= '9') {
            report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                   SourceSpan{escape_begin, cursor + 1}, "Legacy octal escape sequence");
        }
        if (decoded.valid) {
            value.append(text.substr(cursor, decoded.width));
            cursor += decoded.width;
        } else {
            report(diagnostics_, DiagnosticCode::invalid_utf8,
                   SourceSpan{cursor, cursor + 1}, "Invalid UTF-8 sequence");
            append_utf8(value, U'\uFFFD');
            ++cursor;
        }
    };

    while (position_ < text.size()) {
        if (text[position_] == '`') {
            ++position_;
            return Token{TokenKind::template_tail, SourceSpan{start, position_}, flags,
                         std::move(value)};
        }
        if (position_ + 1 < text.size() && text[position_] == '$' &&
            text[position_ + 1] == '{') {
            position_ += 2;
            return Token{TokenKind::template_middle, SourceSpan{start, position_}, flags,
                         std::move(value)};
        }
        if (text[position_] == '\\') {
            const auto diagnostic_start = diagnostics_.size();
            decode_escape(position_);
            defer_template_escape_diagnostics(diagnostics_, diagnostic_start, flags);
            continue;
        }
        const auto decoded = decode_utf8(text, position_);
        if (!decoded.valid) {
            report(diagnostics_, DiagnosticCode::invalid_utf8,
                   SourceSpan{position_, position_ + 1}, "Invalid UTF-8 sequence");
            append_utf8(value, U'\uFFFD');
            ++position_;
            continue;
        }
        if (decoded.value == U'\r') {
            ++position_;
            if (position_ < text.size() && text[position_] == '\n') {
                ++position_;
            }
            value.push_back('\n');
            continue;
        }
        value.append(text.substr(position_, decoded.width));
        position_ += decoded.width;
    }

    flags |= TokenFlags::unterminated;
    report(diagnostics_, DiagnosticCode::unterminated_template, SourceSpan{start, position_},
           "Unterminated template literal");
    return Token{TokenKind::template_tail, SourceSpan{start, position_}, flags,
                 std::move(value)};
}

Token Lexer::rescan_greater_than(const Token& greater_token) {
    if (greater_token.kind != TokenKind::greater_than) {
        return greater_token;
    }

    const std::string_view text = source_->text();
    if (greater_token.span.begin >= text.size() ||
        greater_token.span.end != greater_token.span.begin + 1U ||
        greater_token.span.end > text.size() ||
        greater_token.span.end != position_ ||
        text[greater_token.span.begin] != '>') {
        return greater_token;
    }

    std::size_t cursor = greater_token.span.end;
    TokenKind kind = TokenKind::greater_than;
    if (cursor < text.size() && text[cursor] == '=') {
        ++cursor;
        kind = TokenKind::greater_than_equals;
    } else if (cursor < text.size() && text[cursor] == '>') {
        ++cursor;
        kind = TokenKind::greater_than_greater_than;
        if (cursor < text.size() && text[cursor] == '>') {
            ++cursor;
            kind = TokenKind::greater_than_greater_than_greater_than;
            if (cursor < text.size() && text[cursor] == '=') {
                ++cursor;
                kind = TokenKind::greater_than_greater_than_greater_than_equals;
            }
        } else if (cursor < text.size() && text[cursor] == '=') {
            ++cursor;
            kind = TokenKind::greater_than_greater_than_equals;
        }
    }

    position_ = cursor;
    return Token{kind, SourceSpan{greater_token.span.begin, cursor}, greater_token.flags, {}};
}

Lexer::Checkpoint Lexer::checkpoint() const noexcept {
    return Checkpoint{position_, line_break_before_, beginning_of_file_, diagnostics_.size()};
}

void Lexer::restore(const Checkpoint checkpoint_value) {
    if (checkpoint_value.position > source_->size() ||
        checkpoint_value.diagnostic_count > diagnostics_.size()) {
        throw std::out_of_range("Invalid lexer checkpoint");
    }
    position_ = checkpoint_value.position;
    line_break_before_ = checkpoint_value.line_break_before;
    beginning_of_file_ = checkpoint_value.beginning_of_file;
    diagnostics_.resize(checkpoint_value.diagnostic_count);
}

std::shared_ptr<const SourceText> Lexer::source() const noexcept {
    return source_;
}

std::span<const Diagnostic> Lexer::diagnostics() const & noexcept {
    return diagnostics_;
}

LexResult Lexer::scan_all() {
    position_ = 0;
    line_break_before_ = false;
    beginning_of_file_ = true;
    diagnostics_.clear();

    std::vector<Token> tokens;
    std::vector<std::size_t> template_brace_depth;
    std::vector<bool> template_is_tagged;
    std::vector<bool> control_parentheses;
    TokenKind previous_kind = TokenKind::unknown;
    bool expression_expected = true;

    for (;;) {
        Token token = scan();

        if (token.kind == TokenKind::greater_than) {
            token = rescan_greater_than(token);
        } else if ((token.kind == TokenKind::slash || token.kind == TokenKind::slash_equals) &&
                   expression_expected) {
            token = rescan_regular_expression(token);
        }

        if (token.kind == TokenKind::no_substitution_template_literal) {
            const bool tagged = token_ends_expression(previous_kind);
            if (has_flag(token.flags, TokenFlags::invalid_template_escape) && !tagged) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       token.span, "Invalid escape sequence in template literal");
            }
        } else if (token.kind == TokenKind::template_head) {
            const bool tagged = token_ends_expression(previous_kind);
            template_brace_depth.push_back(0);
            template_is_tagged.push_back(tagged);
            if (has_flag(token.flags, TokenFlags::invalid_template_escape) && !tagged) {
                report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                       token.span, "Invalid escape sequence in template literal");
            }
        } else if (token.kind == TokenKind::open_brace && !template_brace_depth.empty()) {
            ++template_brace_depth.back();
        } else if (token.kind == TokenKind::close_brace && !template_brace_depth.empty()) {
            if (template_brace_depth.back() == 0) {
                const bool tagged = template_is_tagged.back();
                token = rescan_template_continuation(token);
                if (has_flag(token.flags, TokenFlags::invalid_template_escape) && !tagged) {
                    report(diagnostics_, DiagnosticCode::invalid_escape_sequence,
                           token.span, "Invalid escape sequence in template literal");
                }
                if (token.kind == TokenKind::template_tail) {
                    template_brace_depth.pop_back();
                    template_is_tagged.pop_back();
                }
            } else {
                --template_brace_depth.back();
            }
        }

        bool closed_control_header = false;
        if (token.kind == TokenKind::open_paren) {
            control_parentheses.push_back(is_control_header_keyword(previous_kind));
        } else if (token.kind == TokenKind::close_paren && !control_parentheses.empty()) {
            closed_control_header = control_parentheses.back();
            control_parentheses.pop_back();
        }

        tokens.push_back(token);
        if (token.kind == TokenKind::end_of_file) {
            break;
        }

        if (token.kind == TokenKind::template_head || token.kind == TokenKind::template_middle) {
            expression_expected = true;
        } else if (closed_control_header) {
            expression_expected = true;
        } else if (token.kind == TokenKind::close_brace || token.kind == TokenKind::semicolon ||
                   token.kind == TokenKind::else_keyword || token.kind == TokenKind::do_keyword ||
                   token.kind == TokenKind::try_keyword || token.kind == TokenKind::finally_keyword) {
            expression_expected = true;
        } else {
            expression_expected = !token_ends_expression(token.kind);
        }
        previous_kind = token.kind;
    }

    return LexResult{source_, std::move(tokens), diagnostics_};
}

LexResult lex(std::string source, std::string file_name) {
    return lex(SourceText::from(std::move(source), std::move(file_name)));
}

LexResult lex(std::shared_ptr<const SourceText> source) {
    Lexer lexer(std::move(source));
    return lexer.scan_all();
}

} // namespace tsc::frontend
