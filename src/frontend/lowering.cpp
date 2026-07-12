#include <tsc/frontend/lowering.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tsc::frontend {
namespace {

[[nodiscard]] bool is_error(const Diagnostic& diagnostic) noexcept {
    return diagnostic.severity == DiagnosticSeverity::error;
}

[[nodiscard]] bool is_type_kind(const SyntaxKind kind) noexcept {
    const auto value = static_cast<std::uint16_t>(kind);
    return value >= static_cast<std::uint16_t>(SyntaxKind::type_parameter) &&
           value <= static_cast<std::uint16_t>(SyntaxKind::template_literal_type);
}

[[nodiscard]] bool has_child_role(const SyntaxNode& node,
                                  const ChildRole role) noexcept {
    return std::any_of(node.children.begin(), node.children.end(),
                       [role](const SyntaxChild& child) {
                           return child.role == role;
                       });
}

[[nodiscard]] bool unsupported_function_flags(const SyntaxNode& node) noexcept {
    return node.flags != NodeFlags::none ||
           has_child_role(node, ChildRole::decorator);
}

[[nodiscard]] bool unsupported_variable_flags(const SyntaxNode& node) noexcept {
    return node.flags != NodeFlags::none;
}

[[nodiscard]] bool allowed_unary_operator(const TokenKind kind) noexcept {
    return kind == TokenKind::plus || kind == TokenKind::minus ||
           kind == TokenKind::exclamation || kind == TokenKind::typeof_keyword ||
           kind == TokenKind::void_keyword;
}

[[nodiscard]] bool allowed_binary_operator(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::plus:
    case TokenKind::minus:
    case TokenKind::asterisk:
    case TokenKind::slash:
    case TokenKind::percent:
    case TokenKind::asterisk_asterisk:
    case TokenKind::less_than:
    case TokenKind::less_than_equals:
    case TokenKind::greater_than:
    case TokenKind::greater_than_equals:
    case TokenKind::equals_equals:
    case TokenKind::exclamation_equals:
    case TokenKind::equals_equals_equals:
    case TokenKind::exclamation_equals_equals:
    case TokenKind::instanceof_keyword:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool allowed_logical_operator(const TokenKind kind) noexcept {
    return kind == TokenKind::ampersand_ampersand ||
           kind == TokenKind::bar_bar || kind == TokenKind::question_question;
}

[[nodiscard]] bool allowed_assignment_operator(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::equals:
    case TokenKind::plus_equals:
    case TokenKind::minus_equals:
    case TokenKind::asterisk_equals:
    case TokenKind::asterisk_asterisk_equals:
    case TokenKind::slash_equals:
    case TokenKind::percent_equals:
    case TokenKind::ampersand_ampersand_equals:
    case TokenKind::bar_bar_equals:
    case TokenKind::question_question_equals:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool is_legacy_leading_zero_literal(
    const std::string_view text) noexcept {
    return text.size() > 1U && text[0] == '0' && text[1] >= '0' && text[1] <= '9';
}

[[nodiscard]] bool is_reference_target_kind(const SyntaxKind kind) noexcept {
    return kind == SyntaxKind::identifier ||
           kind == SyntaxKind::member_expression ||
           kind == SyntaxKind::element_access_expression;
}

class Lowerer final {
public:
    explicit Lowerer(std::shared_ptr<const BindingResult> binding) {
        if (!binding || !binding->tree) {
            throw std::invalid_argument("lower requires a non-null binding result");
        }
        result_.binding = std::move(binding);
        result_.node_dispositions.resize(result_.binding->tree->nodes().size(),
                                         NodeDisposition::unvisited);
    }

    [[nodiscard]] LoweringResult run() {
        if (result_.binding->tree->has_errors()) {
            return std::move(result_);
        }
        const auto root = result_.binding->tree->root();
        if (root.valid()) {
            visit(root);
        }
        std::stable_sort(result_.diagnostics.begin(), result_.diagnostics.end(),
                         [](const Diagnostic& left, const Diagnostic& right) {
                             if (left.span.begin != right.span.begin) {
                                 return left.span.begin < right.span.begin;
                             }
                             return static_cast<std::uint16_t>(left.code) <
                                    static_cast<std::uint16_t>(right.code);
                         });
        return std::move(result_);
    }

private:
    LoweringResult result_;

    [[nodiscard]] const SyntaxNode& syntax(const NodeId node) const {
        return result_.binding->tree->node(node);
    }

    [[nodiscard]] std::optional<NodeId> child(const NodeId parent,
                                               const ChildRole role) const noexcept {
        return syntax(parent).child(role);
    }

    [[nodiscard]] bool is_super_expression(const NodeId node) const noexcept {
        return node.valid() && syntax(node).kind == SyntaxKind::super_expression;
    }

    [[nodiscard]] bool is_direct_super_property(
        const NodeId node) const noexcept {
        if (!node.valid()) {
            return false;
        }
        const auto kind = syntax(node).kind;
        if (kind != SyntaxKind::member_expression &&
            kind != SyntaxKind::element_access_expression) {
            return false;
        }
        const auto object = child(node, ChildRole::object);
        return object && is_super_expression(*object);
    }

    [[nodiscard]] bool has_reference_kind(
        const NodeId node, const BoundReferenceKind expected) const noexcept {
        const auto kind = result_.binding->reference_for(node);
        return kind && *kind == expected;
    }

    [[nodiscard]] NodeId syntax_heritage_expression(
        const NodeId class_node) const noexcept {
        NodeId result{};
        for (const auto& edge : syntax(class_node).children) {
            if (edge.role != ChildRole::heritage ||
                syntax(edge.node).kind != SyntaxKind::heritage_clause ||
                syntax(edge.node).operator_token != TokenKind::extends_keyword) {
                continue;
            }
            const auto base = child(edge.node, ChildRole::extends_type);
            if (!base || result.valid()) {
                return {};
            }
            result = *base;
        }
        return result;
    }

    [[nodiscard]] bool is_unbraced_lexical_declaration(
        const NodeId node) const noexcept {
        if (!node.valid()) {
            return false;
        }
        if (syntax(node).kind == SyntaxKind::class_declaration) {
            return true;
        }
        if (syntax(node).kind != SyntaxKind::variable_statement) {
            return false;
        }
        const auto list = child(node, ChildRole::declaration);
        return list &&
               (has_flag(syntax(*list).flags, NodeFlags::let_declaration) ||
                has_flag(syntax(*list).flags, NodeFlags::const_declaration));
    }

    void set(const NodeId node, const NodeDisposition disposition) noexcept {
        if (node.valid() && node.value < result_.node_dispositions.size()) {
            result_.node_dispositions[node.value] = disposition;
        }
    }

    [[nodiscard]] NodeDisposition get(const NodeId node) const noexcept {
        if (!node.valid() || node.value >= result_.node_dispositions.size()) {
            return NodeDisposition::unvisited;
        }
        return result_.node_dispositions[node.value];
    }

    void mark_subtree(const NodeId root, const NodeDisposition disposition) {
        std::vector<NodeId> stack{root};
        while (!stack.empty()) {
            const auto node = stack.back();
            stack.pop_back();
            if (!node.valid() || node.value >= result_.node_dispositions.size()) {
                continue;
            }
            const auto existing = get(node);
            if (existing == NodeDisposition::unvisited) {
                set(node, disposition);
            } else if (node != root || existing != disposition) {
                continue;
            }
            for (const auto& edge : syntax(node).children) {
                if (get(edge.node) == NodeDisposition::unvisited) {
                    stack.push_back(edge.node);
                }
            }
        }
    }

    void erase(const NodeId node) {
        mark_subtree(node, NodeDisposition::erased);
    }

    void unsupported_at(const NodeId node,
                        const SourceSpan diagnostic_span,
                        std::string detail = {}) {
        if (get(node) == NodeDisposition::unsupported) {
            return;
        }
        if (detail.empty()) {
            detail = "runtime execution does not support ";
            detail += syntax_kind_name(syntax(node).kind);
        }
        result_.diagnostics.push_back(Diagnostic{
            DiagnosticCode::unsupported_runtime_syntax, DiagnosticSeverity::error,
            diagnostic_span, std::move(detail)});
        set(node, NodeDisposition::unsupported);
        mark_subtree(node, NodeDisposition::unsupported);
    }

    void unsupported(const NodeId node, std::string detail = {}) {
        unsupported_at(node, syntax(node).span, std::move(detail));
    }

    void erase_role(const NodeId node, const ChildRole role) {
        for (const auto& edge : syntax(node).children) {
            if (edge.role == role) {
                erase(edge.node);
            }
        }
    }

    void visit_role(const NodeId node, const ChildRole role) {
        for (const auto& edge : syntax(node).children) {
            if (edge.role == role) {
                visit(edge.node);
            }
        }
    }

    [[nodiscard]] bool captures_reactivated_lexical(
        const NodeId function_node) const noexcept {
        if (syntax(function_node).kind != SyntaxKind::function_declaration) {
            return false;
        }
        const auto function_id = result_.binding->function_for(function_node);
        if (!function_id) {
            return false;
        }
        const auto& function = result_.binding->functions[function_id->value];
        return std::any_of(
            function.captures.begin(), function.captures.end(),
            [this](const BoundCapture& capture) {
                const auto& symbol =
                    result_.binding->symbols[capture.symbol.value];
                const auto& scope = result_.binding->scopes[symbol.scope.value];
                return scope.activation == ScopeActivation::block_entry ||
                       scope.activation == ScopeActivation::loop_entry ||
                       scope.activation == ScopeActivation::catch_entry;
            });
    }

    void visit_function(const NodeId node) {
        const auto& current = syntax(node);
        if (captures_reactivated_lexical(node)) {
            unsupported(
                node,
                "hoisted block-level function declarations that capture a "
                "reactivated lexical binding are not executable in this "
                "runtime subset");
            return;
        }
        if (unsupported_function_flags(current)) {
            unsupported(node, "async, generator, ambient, exported, or decorated "
                              "functions are not executable in this runtime subset");
            return;
        }
        if (!child(node, ChildRole::body)) {
            unsupported(node, "a runtime function requires an implementation body");
            return;
        }
        std::size_t parameter_index = 0;
        for (const auto& edge : current.children) {
            if (edge.role != ChildRole::parameter) {
                continue;
            }
            const auto binding = child(edge.node, ChildRole::binding);
            if (binding && syntax(*binding).kind == SyntaxKind::identifier &&
                syntax(*binding).text == "this" && parameter_index != 0U) {
                unsupported(node, "a type-only this parameter must be the first "
                                  "function parameter");
                return;
            }
            ++parameter_index;
        }
        set(node, NodeDisposition::executable);
        visit_role(node, ChildRole::name);
        erase_role(node, ChildRole::type_parameter);
        visit_role(node, ChildRole::parameter);
        erase_role(node, ChildRole::return_type);
        visit_role(node, ChildRole::body);
    }

    void visit_parameter(const NodeId node) {
        const auto& current = syntax(node);
        constexpr auto allowed_flags =
            static_cast<std::uint64_t>(NodeFlags::optional);
        const bool unsupported_flags =
            (static_cast<std::uint64_t>(current.flags) & ~allowed_flags) != 0U;
        const auto binding = child(node, ChildRole::binding);
        const bool this_parameter =
            binding && syntax(*binding).kind == SyntaxKind::identifier &&
            syntax(*binding).text == "this";
        if (unsupported_flags || has_child_role(current, ChildRole::decorator)) {
            unsupported(node, "rest, decorated, and modified parameters are "
                              "not executable in this runtime subset");
            return;
        }
        if (this_parameter) {
            if (current.flags != NodeFlags::none ||
                child(node, ChildRole::initializer).has_value()) {
                unsupported(node, "a type-only this parameter cannot be modified or "
                                  "have a runtime initializer");
                return;
            }
            erase(node);
            return;
        }
        set(node, NodeDisposition::executable);
        if (binding) {
            if (syntax(*binding).kind != SyntaxKind::identifier) {
                unsupported(node, "destructuring parameters are not executable in "
                                  "this runtime subset");
                return;
            }
            visit(*binding);
        }
        erase_role(node, ChildRole::type);
        visit_role(node, ChildRole::initializer);
    }

    [[nodiscard]] bool binding_diagnosed_class_element(
        const NodeId node) const noexcept {
        const auto span = syntax(node).span;
        return std::any_of(
            result_.binding->diagnostics.begin(),
            result_.binding->diagnostics.end(),
            [span](const Diagnostic& diagnostic) {
                return (diagnostic.code ==
                            DiagnosticCode::duplicate_class_constructor ||
                        diagnostic.code ==
                            DiagnosticCode::invalid_static_class_prototype) &&
                       diagnostic.span.begin == span.begin &&
                       diagnostic.span.end == span.end;
            });
    }

    [[nodiscard]] std::string unsupported_class_element_message(
        const NodeId node) const {
        const auto& current = syntax(node);
        switch (current.kind) {
        case SyntaxKind::property_declaration:
            return "class fields and parameter properties are not executable in "
                   "this runtime subset";
        case SyntaxKind::get_accessor_declaration:
        case SyntaxKind::set_accessor_declaration:
            return "class accessors are not executable in this runtime subset";
        case SyntaxKind::static_block:
            return "class static blocks are not executable in this runtime subset";
        case SyntaxKind::index_signature:
            return "class index signatures are not executable runtime elements";
        case SyntaxKind::constructor_declaration:
            return "constructor overloads, modifiers, type parameters, and "
                   "unsupported parameter forms are not executable in this "
                   "runtime subset";
        case SyntaxKind::method_declaration: {
            const auto name = child(node, ChildRole::name);
            if (name && (syntax(*name).kind == SyntaxKind::computed_property_name ||
                         syntax(*name).kind == SyntaxKind::private_identifier)) {
                return "computed and private class method names are not executable "
                       "in this runtime subset";
            }
            return "async, generator, decorated, modified, ambient, overload, and "
                   "unsupported-parameter class methods are not executable in "
                   "this runtime subset";
        }
        default:
            return "this class element is not executable in the base-class "
                   "runtime subset";
        }
    }

    void visit_class_function(const NodeId node,
                              const BoundFunction& function) {
        if (function.flavor != FunctionFlavor::class_constructor &&
            function.flavor != FunctionFlavor::method) {
            unsupported(node, "class element has invalid bound function flavor");
            return;
        }
        const bool valid_constructor_kind =
            (function.flavor == FunctionFlavor::class_constructor &&
             (function.constructor_kind == ConstructorKind::base ||
              function.constructor_kind == ConstructorKind::derived)) ||
            (function.flavor == FunctionFlavor::method &&
             function.constructor_kind == ConstructorKind::none);
        if (!valid_constructor_kind) {
            unsupported(node,
                        "class element has incompatible constructor-kind metadata");
            return;
        }
        set(node, NodeDisposition::executable);
        visit_role(node, ChildRole::name);
        erase_role(node, ChildRole::type_parameter);
        visit_role(node, ChildRole::parameter);
        erase_role(node, ChildRole::return_type);
        visit_role(node, ChildRole::body);
    }

    void visit_class_element(const NodeId node) {
        if (syntax(node).kind == SyntaxKind::semicolon_class_element) {
            erase(node);
            return;
        }
        if (const auto function_id = result_.binding->function_for(node)) {
            visit_class_function(node,
                                 result_.binding->functions[function_id->value]);
            return;
        }
        if (binding_diagnosed_class_element(node)) {
            set(node, NodeDisposition::unsupported);
            mark_subtree(node, NodeDisposition::unsupported);
            return;
        }
        unsupported(node, unsupported_class_element_message(node));
    }

    void visit_class(const NodeId node) {
        const auto class_id = result_.binding->class_for(node);
        if (!class_id || class_id->value >= result_.binding->classes.size()) {
            const auto heritage = syntax_heritage_expression(node);
            if (syntax(node).flags == NodeFlags::none &&
                !has_child_role(syntax(node), ChildRole::decorator) &&
                heritage.valid()) {
                unsupported(heritage,
                            "class heritage is not an executable runtime "
                            "expression in this runtime subset");
                set(node, NodeDisposition::unsupported);
                mark_subtree(node, NodeDisposition::unsupported);
                return;
            }
            unsupported(node,
                        "decorated, ambient, exported, abstract, and otherwise "
                        "modified classes are not executable in this "
                        "runtime subset");
            return;
        }
        const auto& bound_class = result_.binding->classes[class_id->value];
        if (bound_class.node != node) {
            unsupported(node, "class binding metadata does not match its syntax node");
            return;
        }
        const auto syntax_heritage = syntax_heritage_expression(node);
        if (bound_class.heritage_expression != syntax_heritage) {
            unsupported(node,
                        "class binding metadata does not match its runtime heritage");
            return;
        }
        const auto expected_constructor_kind = syntax_heritage.valid()
                                                   ? ConstructorKind::derived
                                                   : ConstructorKind::base;
        if (bound_class.constructor_function.valid() &&
            (bound_class.constructor_function.value >=
                 result_.binding->functions.size() ||
             result_.binding
                     ->functions[bound_class.constructor_function.value]
                     .constructor_kind != expected_constructor_kind)) {
            unsupported(node,
                        "class constructor kind does not match its runtime heritage");
            return;
        }
        // A source constructor may itself be an unsupported outermost element;
        // that element visitor owns the exact diagnostic.
        set(node, NodeDisposition::executable);
        visit_role(node, ChildRole::name);
        erase_role(node, ChildRole::type_parameter);
        for (const auto& edge : syntax(node).children) {
            if (edge.role != ChildRole::heritage) {
                continue;
            }
            if (syntax(edge.node).operator_token ==
                TokenKind::implements_keyword) {
                erase(edge.node);
                continue;
            }
            set(edge.node, NodeDisposition::executable);
            visit_role(edge.node, ChildRole::extends_type);
        }

        const auto body = child(node, ChildRole::body);
        if (!body) {
            unsupported(node, "a runtime class requires a class body");
            return;
        }
        set(*body, NodeDisposition::executable);
        for (const auto& edge : syntax(*body).children) {
            if (edge.role == ChildRole::member) {
                visit_class_element(edge.node);
            }
        }
    }

    void visit_variable_list(const NodeId node) {
        const auto& current = syntax(node);
        const bool known_declaration =
            has_flag(current.flags, NodeFlags::var_declaration) ||
            has_flag(current.flags, NodeFlags::let_declaration) ||
            has_flag(current.flags, NodeFlags::const_declaration);
        if (!known_declaration) {
            unsupported(node);
            return;
        }
        set(node, NodeDisposition::executable);
        const bool requires_initializer =
            has_flag(current.flags, NodeFlags::const_declaration);
        for (const auto& edge : current.children) {
            if (edge.role != ChildRole::declaration) {
                continue;
            }
            if (requires_initializer &&
                !child(edge.node, ChildRole::initializer).has_value()) {
                unsupported(edge.node, "a const declaration requires an initializer");
            } else {
                visit(edge.node);
            }
        }
    }

    void visit_variable_declaration(const NodeId node) {
        constexpr auto allowed_flags =
            static_cast<std::uint64_t>(NodeFlags::optional) |
            static_cast<std::uint64_t>(NodeFlags::definite);
        if ((static_cast<std::uint64_t>(syntax(node).flags) & ~allowed_flags) != 0U) {
            unsupported(node, "modified variable declarations are not executable in "
                              "this runtime subset");
            return;
        }
        set(node, NodeDisposition::executable);
        if (const auto binding = child(node, ChildRole::binding)) {
            if (syntax(*binding).kind != SyntaxKind::identifier) {
                unsupported(node, "destructuring declarations are not executable in "
                                  "this runtime subset");
                return;
            }
            visit(*binding);
        }
        erase_role(node, ChildRole::type);
        visit_role(node, ChildRole::initializer);
    }

    void visit_catch_clause(const NodeId node) {
        const auto binding = child(node, ChildRole::binding);
        if (binding && syntax(*binding).kind != SyntaxKind::identifier) {
            result_.diagnostics.push_back(Diagnostic{
                DiagnosticCode::unsupported_runtime_syntax,
                DiagnosticSeverity::error,
                syntax(*binding).span,
                "destructuring catch parameters are not executable in this "
                "runtime subset"});
            set(node, NodeDisposition::executable);
            mark_subtree(*binding, NodeDisposition::unsupported);
            erase_role(node, ChildRole::type);
            if (const auto body = child(node, ChildRole::body)) {
                mark_subtree(*body, NodeDisposition::unsupported);
            }
            return;
        }

        set(node, NodeDisposition::executable);
        if (binding) {
            visit(*binding);
        }
        erase_role(node, ChildRole::type);
        visit_role(node, ChildRole::body);
    }

    void visit_expression_children(const NodeId node) {
        for (const auto& edge : syntax(node).children) {
            if (edge.role == ChildRole::type ||
                edge.role == ChildRole::type_argument ||
                edge.role == ChildRole::type_parameter ||
                edge.role == ChildRole::return_type) {
                erase(edge.node);
            } else {
                visit(edge.node);
            }
        }
    }

    void visit(const NodeId node) {
        if (!node.valid() || get(node) != NodeDisposition::unvisited) {
            return;
        }

        const auto& current = syntax(node);
        if (is_type_kind(current.kind)) {
            erase(node);
            return;
        }

        switch (current.kind) {
        case SyntaxKind::source_file:
        case SyntaxKind::block:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::statement);
            return;

        case SyntaxKind::interface_declaration:
        case SyntaxKind::type_alias_declaration:
            erase(node);
            return;

        case SyntaxKind::identifier:
        case SyntaxKind::string_literal:
        case SyntaxKind::boolean_literal:
        case SyntaxKind::null_literal:
        case SyntaxKind::this_expression:
        case SyntaxKind::omitted_expression:
        case SyntaxKind::empty_statement:
        case SyntaxKind::break_statement:
        case SyntaxKind::continue_statement:
            set(node, NodeDisposition::executable);
            if (current.kind == SyntaxKind::break_statement ||
                current.kind == SyntaxKind::continue_statement) {
                visit_role(node, ChildRole::label);
            }
            return;

        case SyntaxKind::numeric_literal:
            if (is_legacy_leading_zero_literal(current.text)) {
                unsupported(node, "legacy leading-zero numeric literals are not "
                                  "executable in this TypeScript runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            return;

        case SyntaxKind::parenthesized_expression:
            set(node, NodeDisposition::identity);
            visit_role(node, ChildRole::expression);
            return;

        case SyntaxKind::meta_property_expression:
            if (current.operator_token == TokenKind::new_keyword &&
                has_reference_kind(node, BoundReferenceKind::new_target)) {
                set(node, NodeDisposition::executable);
                erase_role(node, ChildRole::property);
            } else if (current.operator_token == TokenKind::new_keyword) {
                unsupported(node,
                            "new.target requires a function, constructor, or "
                            "method frame");
            } else {
                unsupported(node, "meta-properties are not executable in this "
                                  "runtime subset");
            }
            return;

        case SyntaxKind::super_expression:
            unsupported(node, "super is not executable in this runtime subset");
            return;

        case SyntaxKind::class_declaration:
        case SyntaxKind::class_expression:
            visit_class(node);
            return;

        case SyntaxKind::non_null_expression:
        case SyntaxKind::as_expression:
        case SyntaxKind::satisfies_expression:
        case SyntaxKind::type_assertion_expression:
        case SyntaxKind::instantiation_expression:
            set(node, NodeDisposition::identity);
            visit_role(node, ChildRole::expression);
            erase_role(node, ChildRole::type);
            erase_role(node, ChildRole::type_argument);
            return;

        case SyntaxKind::unary_expression:
            if (!allowed_unary_operator(current.operator_token)) {
                unsupported(node, "runtime execution does not support unary operator '" +
                                      std::string{token_kind_name(current.operator_token)} +
                                      "'");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::operand);
            return;

        case SyntaxKind::update_expression:
            if (child(node, ChildRole::operand).has_value() &&
                is_direct_super_property(*child(node, ChildRole::operand)) &&
                !has_reference_kind(*child(node, ChildRole::operand),
                                    BoundReferenceKind::super_property)) {
                unsupported(node,
                            "this super property update has no valid HomeObject "
                            "context");
                return;
            }
            if ((current.operator_token != TokenKind::plus_plus &&
                 current.operator_token != TokenKind::minus_minus) ||
                 !child(node, ChildRole::operand).has_value() ||
                !is_reference_target_kind(
                    syntax(*child(node, ChildRole::operand)).kind)) {
                unsupported(node, "only binding or property ++ and -- targets are "
                                  "executable in this runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::operand);
            return;

        case SyntaxKind::binary_expression:
            if (!allowed_binary_operator(current.operator_token)) {
                unsupported(node, "runtime execution does not support binary operator '" +
                                      std::string{token_kind_name(current.operator_token)} +
                                      "'");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::left);
            visit_role(node, ChildRole::right);
            return;

        case SyntaxKind::logical_expression:
            if (!allowed_logical_operator(current.operator_token)) {
                unsupported(node);
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::left);
            visit_role(node, ChildRole::right);
            return;

        case SyntaxKind::conditional_expression:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::condition);
            visit_role(node, ChildRole::when_true);
            visit_role(node, ChildRole::when_false);
            return;

        case SyntaxKind::assignment_expression:
            if (child(node, ChildRole::left).has_value() &&
                is_direct_super_property(*child(node, ChildRole::left)) &&
                !has_reference_kind(*child(node, ChildRole::left),
                                    BoundReferenceKind::super_property)) {
                unsupported(node,
                            "this super property assignment has no valid "
                            "HomeObject context");
                return;
            }
            if (!allowed_assignment_operator(current.operator_token) ||
                !child(node, ChildRole::left).has_value() ||
                !is_reference_target_kind(
                    syntax(*child(node, ChildRole::left)).kind)) {
                unsupported(node, "only supported operators and binding or property "
                                  "assignment targets are executable in this runtime "
                                  "subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::left);
            visit_role(node, ChildRole::right);
            return;

        case SyntaxKind::sequence_expression:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::left);
            visit_role(node, ChildRole::right);
            return;

        case SyntaxKind::call_expression: {
            const auto callee = child(node, ChildRole::callee);
            if (callee && is_super_expression(*callee)) {
                if (!has_reference_kind(node,
                                        BoundReferenceKind::super_constructor)) {
                    unsupported(node,
                                "super(...) is only executable in a direct "
                                "derived class constructor");
                    return;
                }
                set(node, NodeDisposition::executable);
                set(*callee, NodeDisposition::executable);
                erase_role(node, ChildRole::type_argument);
                visit_role(node, ChildRole::argument);
                return;
            }
            if (callee && is_direct_super_property(*callee) &&
                !has_reference_kind(*callee,
                                    BoundReferenceKind::super_property)) {
                unsupported(node,
                            "this super property call has no valid HomeObject "
                            "context");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::callee);
            erase_role(node, ChildRole::type_argument);
            visit_role(node, ChildRole::argument);
            return;
        }

        case SyntaxKind::new_expression: {
            const auto callee = child(node, ChildRole::callee);
            if (callee && (is_super_expression(*callee) ||
                           is_direct_super_property(*callee))) {
                unsupported(node,
                            "constructing through super syntax is not executable "
                            "in this runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::callee);
            erase_role(node, ChildRole::type_argument);
            visit_role(node, ChildRole::argument);
            return;
        }

        case SyntaxKind::array_literal_expression:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::element);
            return;

        case SyntaxKind::object_literal_expression:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::property);
            return;

        case SyntaxKind::property_assignment: {
            const auto key = child(node, ChildRole::key);
            const auto value = child(node, ChildRole::value);
            if (current.flags != NodeFlags::none || !key || !value) {
                unsupported(node, "malformed or modified object property assignments are "
                                  "not executable in this runtime subset");
                return;
            }
            const auto key_kind = syntax(*key).kind;
            if (key_kind != SyntaxKind::identifier &&
                key_kind != SyntaxKind::string_literal &&
                key_kind != SyntaxKind::numeric_literal &&
                key_kind != SyntaxKind::computed_property_name) {
                unsupported(node, "object property keys must be identifiers, strings, "
                                  "numbers, or computed runtime expressions");
                return;
            }
            if ((key_kind == SyntaxKind::identifier ||
                 key_kind == SyntaxKind::string_literal) &&
                syntax(*key).text == "__proto__") {
                unsupported(node, "prototype-setting __proto__ object literal "
                                  "properties are not executable in this "
                                  "own-property runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit(*key);
            visit(*value);
            return;
        }

        case SyntaxKind::shorthand_property_assignment: {
            const auto name = child(node, ChildRole::name);
            if (current.flags != NodeFlags::shorthand || !name ||
                syntax(*name).kind != SyntaxKind::identifier ||
                child(node, ChildRole::initializer).has_value()) {
                unsupported(node, "only plain identifier shorthand properties are "
                                  "executable in this runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit(*name);
            return;
        }

        case SyntaxKind::computed_property_name:
            if (current.flags != NodeFlags::computed ||
                !child(node, ChildRole::expression).has_value()) {
                unsupported(node, "a computed property requires one runtime key "
                                  "expression");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::expression);
            return;

        case SyntaxKind::member_expression: {
            const auto object = child(node, ChildRole::object);
            const auto property = child(node, ChildRole::property);
            if (!object || !property ||
                syntax(*property).kind != SyntaxKind::identifier) {
                unsupported(node, "private or malformed member access is not executable "
                                  "in this runtime subset");
                return;
            }
            if (is_super_expression(*object)) {
                if (!has_reference_kind(node,
                                        BoundReferenceKind::super_property)) {
                    unsupported(node,
                                "super properties require a class constructor "
                                "or method HomeObject");
                    return;
                }
                set(node, NodeDisposition::executable);
                set(*object, NodeDisposition::executable);
                visit(*property);
                return;
            }
            set(node, NodeDisposition::executable);
            visit(*object);
            visit(*property);
            return;
        }

        case SyntaxKind::element_access_expression:
            if (!child(node, ChildRole::object).has_value() ||
                !child(node, ChildRole::index).has_value()) {
                unsupported(node, "malformed element access is not executable in this "
                                  "runtime subset");
                return;
            }
            if (is_super_expression(*child(node, ChildRole::object))) {
                if (!has_reference_kind(node,
                                        BoundReferenceKind::super_property)) {
                    unsupported(node,
                                "super properties require a class constructor "
                                "or method HomeObject");
                    return;
                }
                set(node, NodeDisposition::executable);
                set(*child(node, ChildRole::object),
                    NodeDisposition::executable);
                visit_role(node, ChildRole::index);
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::object);
            visit_role(node, ChildRole::index);
            return;

        case SyntaxKind::spread_element:
            unsupported(node, "spread and iterator semantics are not executable in this "
                              "runtime subset");
            return;

        case SyntaxKind::method_declaration:
        case SyntaxKind::get_accessor_declaration:
        case SyntaxKind::set_accessor_declaration:
            unsupported(node, "object methods and accessors are not executable in this "
                              "runtime subset; use a function-valued property instead");
            return;

        case SyntaxKind::function_expression:
        case SyntaxKind::function_declaration:
            visit_function(node);
            return;

        case SyntaxKind::parameter:
            visit_parameter(node);
            return;

        case SyntaxKind::expression_statement:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::expression);
            return;

        case SyntaxKind::variable_statement:
            if (unsupported_variable_flags(current)) {
                unsupported(node, "ambient, exported, and await-using variable syntax is "
                                  "not executable in this runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::declaration);
            return;

        case SyntaxKind::variable_declaration_list:
            visit_variable_list(node);
            return;

        case SyntaxKind::variable_declaration:
            visit_variable_declaration(node);
            return;

        case SyntaxKind::if_statement:
            if ((child(node, ChildRole::then_branch).has_value() &&
                 is_unbraced_lexical_declaration(
                     *child(node, ChildRole::then_branch))) ||
                (child(node, ChildRole::else_branch).has_value() &&
                 is_unbraced_lexical_declaration(
                     *child(node, ChildRole::else_branch)))) {
                unsupported(node, "lexical declarations in if branches require an "
                                  "explicit block");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::condition);
            visit_role(node, ChildRole::then_branch);
            visit_role(node, ChildRole::else_branch);
            return;

        case SyntaxKind::while_statement:
        case SyntaxKind::do_while_statement:
            if (child(node, ChildRole::body).has_value() &&
                is_unbraced_lexical_declaration(*child(node, ChildRole::body))) {
                unsupported(node, "lexical declarations in loop bodies require an "
                                  "explicit block");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::condition);
            visit_role(node, ChildRole::body);
            return;

        case SyntaxKind::for_statement:
            if (has_flag(current.flags, NodeFlags::await_modifier)) {
                unsupported(node, "for-await is not executable in this runtime subset");
                return;
            }
            if (child(node, ChildRole::body).has_value() &&
                is_unbraced_lexical_declaration(*child(node, ChildRole::body))) {
                unsupported(node, "lexical declarations in loop bodies require an "
                                  "explicit block");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::initializer);
            visit_role(node, ChildRole::condition);
            visit_role(node, ChildRole::update);
            visit_role(node, ChildRole::body);
            return;

        case SyntaxKind::return_statement:
        case SyntaxKind::throw_statement:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::expression);
            return;

        case SyntaxKind::try_statement:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::body);
            visit_role(node, ChildRole::catch_clause);
            visit_role(node, ChildRole::finally_clause);
            return;

        case SyntaxKind::catch_clause:
            visit_catch_clause(node);
            return;

        case SyntaxKind::finally_clause:
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::body);
            return;

        case SyntaxKind::labeled_statement:
            if (!child(node, ChildRole::body).has_value() ||
                (syntax(*child(node, ChildRole::body)).kind !=
                     SyntaxKind::while_statement &&
                 syntax(*child(node, ChildRole::body)).kind !=
                     SyntaxKind::do_while_statement &&
                 syntax(*child(node, ChildRole::body)).kind !=
                     SyntaxKind::for_statement)) {
                unsupported(node, "only labels attached directly to loops are "
                                  "executable in this runtime subset");
                return;
            }
            set(node, NodeDisposition::executable);
            visit_role(node, ChildRole::label);
            visit_role(node, ChildRole::body);
            return;

        default:
            unsupported(node);
            return;
        }
    }
};

} // namespace

bool LoweringResult::has_errors() const noexcept {
    return std::any_of(diagnostics.begin(), diagnostics.end(), is_error);
}

std::optional<NodeDisposition> LoweringResult::disposition(
    const NodeId node) const noexcept {
    const bool foreign_arena = binding && binding->tree && node.arena != 0U &&
                               binding->tree->root().arena != 0U &&
                               node.arena != binding->tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_dispositions.size()) {
        return std::nullopt;
    }
    return node_dispositions[node.value];
}

LoweringResult lower(std::shared_ptr<const BindingResult> binding) {
    return Lowerer{std::move(binding)}.run();
}

} // namespace tsc::frontend
