#pragma once

#include <tsc/frontend/diagnostic.hpp>
#include <tsc/frontend/token.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tsc::frontend {

enum class SyntaxKind : std::uint16_t {
    missing,
    error_expression,
    error_statement,
    error_type,
    source_file,

    identifier,
    private_identifier,
    numeric_literal,
    bigint_literal,
    string_literal,
    boolean_literal,
    null_literal,
    regular_expression_literal,
    this_expression,
    super_expression,
    array_literal_expression,
    object_literal_expression,
    property_assignment,
    shorthand_property_assignment,
    spread_element,
    computed_property_name,
    template_expression,
    template_span,
    tagged_template_expression,
    parenthesized_expression,
    function_expression,
    class_expression,
    arrow_function,
    unary_expression,
    update_expression,
    binary_expression,
    logical_expression,
    conditional_expression,
    assignment_expression,
    sequence_expression,
    member_expression,
    element_access_expression,
    optional_chain_expression,
    optional_member_segment,
    optional_element_segment,
    optional_call_segment,
    call_expression,
    instantiation_expression,
    new_expression,
    await_expression,
    yield_expression,
    non_null_expression,
    as_expression,
    satisfies_expression,
    type_assertion_expression,
    meta_property_expression,

    empty_statement,
    block,
    expression_statement,
    variable_statement,
    variable_declaration_list,
    variable_declaration,
    using_declaration,
    function_declaration,
    parameter,
    if_statement,
    switch_statement,
    case_clause,
    default_clause,
    while_statement,
    do_while_statement,
    for_statement,
    for_in_statement,
    for_of_statement,
    break_statement,
    continue_statement,
    return_statement,
    throw_statement,
    try_statement,
    catch_clause,
    finally_clause,
    labeled_statement,
    debugger_statement,
    with_statement,

    binding_element,
    object_binding_pattern,
    array_binding_pattern,
    omitted_expression,

    decorator,
    class_declaration,
    class_body,
    constructor_declaration,
    method_declaration,
    get_accessor_declaration,
    set_accessor_declaration,
    property_declaration,
    static_block,
    semicolon_class_element,
    heritage_clause,

    interface_declaration,
    type_alias_declaration,
    enum_declaration,
    enum_member,
    namespace_declaration,
    module_block,

    import_declaration,
    import_clause,
    namespace_import,
    named_imports,
    import_specifier,
    import_equals_declaration,
    external_module_reference,
    export_declaration,
    named_exports,
    export_specifier,
    export_assignment,
    namespace_export,

    type_parameter,
    type_parameter_list,
    type_argument_list,
    primitive_type,
    type_reference,
    qualified_name,
    union_type,
    intersection_type,
    function_type,
    constructor_type,
    array_type,
    tuple_type,
    named_tuple_member,
    type_literal,
    property_signature,
    method_signature,
    call_signature,
    construct_signature,
    index_signature,
    literal_type,
    conditional_type,
    infer_type,
    type_operator,
    indexed_access_type,
    mapped_type,
    parenthesized_type,
    type_query,
    type_predicate,
    import_type,
    this_type,
    optional_type,
    rest_type,
    template_literal_type,
};

// Roles make the generic arena AST self-describing. Repeated roles preserve
// exact source/evaluation order (for example Argument or Statement).
enum class ChildRole : std::uint8_t {
    statement,
    declaration,
    name,
    body,
    parameter,
    type_parameter,
    type,
    return_type,
    initializer,
    condition,
    then_branch,
    else_branch,
    expression,
    left,
    right,
    operand,
    when_true,
    when_false,
    callee,
    argument,
    object,
    property,
    element,
    index,
    member,
    key,
    value,
    template_part,
    tag,
    constraint,
    default_type,
    heritage,
    clause,
    catch_clause,
    finally_clause,
    binding,
    module_specifier,
    import_clause,
    export_clause,
    local_name,
    imported_name,
    exported_name,
    qualifier,
    check_type,
    extends_type,
    true_type,
    false_type,
    type_argument,
    label,
    update,
    iterator,
    decorator,
};

enum class NodeFlags : std::uint64_t {
    none = 0,
    export_modifier = 1ULL << 0U,
    default_modifier = 1ULL << 1U,
    declare_modifier = 1ULL << 2U,
    async_modifier = 1ULL << 3U,
    generator = 1ULL << 4U,
    const_declaration = 1ULL << 5U,
    let_declaration = 1ULL << 6U,
    var_declaration = 1ULL << 7U,
    abstract_modifier = 1ULL << 8U,
    static_modifier = 1ULL << 9U,
    readonly_modifier = 1ULL << 10U,
    optional = 1ULL << 11U,
    definite = 1ULL << 12U,
    public_modifier = 1ULL << 13U,
    protected_modifier = 1ULL << 14U,
    private_modifier = 1ULL << 15U,
    override_modifier = 1ULL << 16U,
    accessor_modifier = 1ULL << 17U,
    in_modifier = 1ULL << 18U,
    out_modifier = 1ULL << 19U,
    rest = 1ULL << 20U,
    type_only = 1ULL << 21U,
    await_modifier = 1ULL << 22U,
    computed = 1ULL << 23U,
    shorthand = 1ULL << 24U,
    ambient = 1ULL << 25U,
    cooked_missing = 1ULL << 26U,
};

[[nodiscard]] constexpr NodeFlags operator|(NodeFlags left, NodeFlags right) noexcept {
    return static_cast<NodeFlags>(static_cast<std::uint64_t>(left) |
                                  static_cast<std::uint64_t>(right));
}

constexpr NodeFlags& operator|=(NodeFlags& left, NodeFlags right) noexcept {
    left = left | right;
    return left;
}

[[nodiscard]] constexpr bool has_flag(NodeFlags value, NodeFlags flag) noexcept {
    return (static_cast<std::uint64_t>(value) & static_cast<std::uint64_t>(flag)) != 0;
}

struct NodeId final {
    static constexpr std::uint32_t invalid_value =
        std::numeric_limits<std::uint32_t>::max();

    std::uint32_t value = invalid_value;
    // Zero denotes an explicitly unbound index (useful for tooling/tests).
    // Parser-produced ids carry a non-zero arena cookie so mixing trees is
    // detected by SyntaxTree::node().
    std::uint32_t arena = 0;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return value != invalid_value;
    }

    friend constexpr bool operator==(NodeId, NodeId) noexcept = default;
};

struct SyntaxChild final {
    ChildRole role = ChildRole::expression;
    NodeId node{};
};

struct SyntaxNode final {
    SyntaxKind kind = SyntaxKind::missing;
    SourceSpan span{};
    std::vector<SyntaxChild> children;
    NodeFlags flags = NodeFlags::none;
    TokenKind operator_token = TokenKind::unknown;

    // Identifier/private name: decoded name. String/template: cooked value.
    // Numeric/BigInt/RegExp: raw spelling. Other nodes normally leave it empty.
    std::string text;

    [[nodiscard]] std::optional<NodeId> child(ChildRole role) const noexcept;
};

class Parser;

class SyntaxTree final {
public:
    SyntaxTree() = default;

    [[nodiscard]] const SourceText& source() const & noexcept;
    [[nodiscard]] const SourceText& source() const && = delete;
    [[nodiscard]] std::shared_ptr<const SourceText> source_ptr() const noexcept;
    [[nodiscard]] NodeId root() const & noexcept;
    [[nodiscard]] NodeId root() const && = delete;
    [[nodiscard]] const SyntaxNode& node(NodeId id) const &;
    [[nodiscard]] const SyntaxNode& node(NodeId id) const && = delete;
    [[nodiscard]] std::span<const SyntaxNode> nodes() const & noexcept;
    [[nodiscard]] std::span<const SyntaxNode> nodes() const && = delete;
    [[nodiscard]] std::span<const Token> tokens() const & noexcept;
    [[nodiscard]] std::span<const Token> tokens() const && = delete;
    [[nodiscard]] std::span<const Diagnostic> diagnostics() const & noexcept;
    [[nodiscard]] std::span<const Diagnostic> diagnostics() const && = delete;
    [[nodiscard]] bool has_errors() const noexcept;

    // Stable structural representation useful for golden tests and for
    // inspecting the parser before binder/lowering exist.
    [[nodiscard]] std::string dump() const;

private:
    friend class Parser;

    SyntaxTree(std::shared_ptr<const SourceText> source,
               std::vector<Token> tokens,
               std::vector<Diagnostic> diagnostics,
               std::vector<SyntaxNode> nodes,
               NodeId root);

    std::shared_ptr<const SourceText> source_;
    std::vector<Token> tokens_;
    std::vector<Diagnostic> diagnostics_;
    std::vector<SyntaxNode> nodes_;
    NodeId root_{};
};

[[nodiscard]] std::string_view syntax_kind_name(SyntaxKind kind) noexcept;
[[nodiscard]] std::string_view child_role_name(ChildRole role) noexcept;

} // namespace tsc::frontend
