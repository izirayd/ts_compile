#pragma once

#include <tsc/frontend/source.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace tsc::frontend {

enum class TokenKind : std::uint16_t {
    unknown,
    end_of_file,

    identifier,
    private_identifier,
    numeric_literal,
    bigint_literal,
    string_literal,
    regular_expression_literal,
    no_substitution_template_literal,
    template_head,
    template_middle,
    template_tail,

    open_brace,
    close_brace,
    open_paren,
    close_paren,
    open_bracket,
    close_bracket,
    dot,
    dot_dot_dot,
    semicolon,
    comma,
    less_than,
    greater_than,
    less_than_equals,
    greater_than_equals,
    equals_equals,
    exclamation_equals,
    equals_equals_equals,
    exclamation_equals_equals,
    equals_greater_than,
    plus,
    minus,
    asterisk,
    asterisk_asterisk,
    slash,
    percent,
    plus_plus,
    minus_minus,
    less_than_less_than,
    greater_than_greater_than,
    greater_than_greater_than_greater_than,
    ampersand,
    bar,
    caret,
    exclamation,
    tilde,
    ampersand_ampersand,
    bar_bar,
    question,
    question_dot,
    question_question,
    colon,
    at,
    equals,
    plus_equals,
    minus_equals,
    asterisk_equals,
    asterisk_asterisk_equals,
    slash_equals,
    percent_equals,
    less_than_less_than_equals,
    greater_than_greater_than_equals,
    greater_than_greater_than_greater_than_equals,
    ampersand_equals,
    bar_equals,
    caret_equals,
    ampersand_ampersand_equals,
    bar_bar_equals,
    question_question_equals,

    // ECMAScript reserved words.
    break_keyword,
    case_keyword,
    catch_keyword,
    class_keyword,
    const_keyword,
    continue_keyword,
    debugger_keyword,
    default_keyword,
    delete_keyword,
    do_keyword,
    else_keyword,
    export_keyword,
    extends_keyword,
    false_keyword,
    finally_keyword,
    for_keyword,
    function_keyword,
    if_keyword,
    import_keyword,
    in_keyword,
    instanceof_keyword,
    new_keyword,
    null_keyword,
    return_keyword,
    super_keyword,
    switch_keyword,
    this_keyword,
    throw_keyword,
    true_keyword,
    try_keyword,
    typeof_keyword,
    var_keyword,
    void_keyword,
    while_keyword,
    with_keyword,
    yield_keyword,

    // TypeScript and contextual words. Keeping them as tokens makes the
    // parser deterministic; it still accepts contextual words as property names.
    abstract_keyword,
    accessor_keyword,
    any_keyword,
    as_keyword,
    asserts_keyword,
    async_keyword,
    await_keyword,
    bigint_keyword,
    boolean_keyword,
    constructor_keyword,
    declare_keyword,
    enum_keyword,
    from_keyword,
    get_keyword,
    global_keyword,
    implements_keyword,
    infer_keyword,
    interface_keyword,
    intrinsic_keyword,
    is_keyword,
    keyof_keyword,
    let_keyword,
    module_keyword,
    namespace_keyword,
    never_keyword,
    number_keyword,
    object_keyword,
    of_keyword,
    out_keyword,
    override_keyword,
    package_keyword,
    private_keyword,
    protected_keyword,
    public_keyword,
    readonly_keyword,
    require_keyword,
    satisfies_keyword,
    set_keyword,
    static_keyword,
    string_keyword,
    symbol_keyword,
    type_keyword,
    undefined_keyword,
    unique_keyword,
    unknown_keyword,
    using_keyword,
};

enum class TokenFlags : std::uint16_t {
    none = 0,
    leading_line_break = 1U << 0U,
    contains_escape = 1U << 1U,
    unterminated = 1U << 2U,
    numeric_separator = 1U << 3U,
    legacy_octal = 1U << 4U,
    invalid_template_escape = 1U << 5U,
};

[[nodiscard]] constexpr TokenFlags operator|(TokenFlags left, TokenFlags right) noexcept {
    return static_cast<TokenFlags>(static_cast<std::uint16_t>(left) |
                                   static_cast<std::uint16_t>(right));
}

constexpr TokenFlags& operator|=(TokenFlags& left, TokenFlags right) noexcept {
    left = left | right;
    return left;
}

[[nodiscard]] constexpr bool has_flag(TokenFlags value, TokenFlags flag) noexcept {
    return (static_cast<std::uint16_t>(value) & static_cast<std::uint16_t>(flag)) != 0;
}

struct Token final {
    TokenKind kind = TokenKind::unknown;
    SourceSpan span{};
    TokenFlags flags = TokenFlags::none;

    // Decoded identifier/string/template text. Fixed-width string escapes that
    // contain lone UTF-16 surrogates use WTF-8 so their code units are not lost.
    // Empty for punctuation and for literals whose raw spelling is sufficient.
    std::string value;

    [[nodiscard]] bool has_leading_line_break() const noexcept {
        return has_flag(flags, TokenFlags::leading_line_break);
    }
};

[[nodiscard]] std::string_view token_kind_name(TokenKind kind) noexcept;
[[nodiscard]] bool is_keyword(TokenKind kind) noexcept;
[[nodiscard]] bool is_contextual_keyword(TokenKind kind) noexcept;
[[nodiscard]] bool is_assignment_operator(TokenKind kind) noexcept;

} // namespace tsc::frontend
