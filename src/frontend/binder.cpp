#include <tsc/frontend/binder.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tsc::frontend {
namespace {

[[nodiscard]] bool is_error(const Diagnostic& diagnostic) noexcept {
    return diagnostic.severity == DiagnosticSeverity::error;
}

[[nodiscard]] bool is_function_modifier_unsupported(const SyntaxNode& node) noexcept {
    const bool has_decorator = std::any_of(
        node.children.begin(), node.children.end(), [](const SyntaxChild& child) {
            return child.role == ChildRole::decorator;
        });
    return has_flag(node.flags, NodeFlags::async_modifier) ||
           has_flag(node.flags, NodeFlags::generator) ||
           has_flag(node.flags, NodeFlags::declare_modifier) ||
           has_flag(node.flags, NodeFlags::export_modifier) ||
           has_flag(node.flags, NodeFlags::default_modifier) ||
           has_decorator;
}

[[nodiscard]] bool is_variable_statement_unsupported(
    const SyntaxNode& node) noexcept {
    return has_flag(node.flags, NodeFlags::export_modifier) ||
           has_flag(node.flags, NodeFlags::declare_modifier) ||
           has_flag(node.flags, NodeFlags::await_modifier);
}

[[nodiscard]] bool is_iteration_kind(const SyntaxKind kind) noexcept {
    return kind == SyntaxKind::while_statement ||
           kind == SyntaxKind::do_while_statement ||
           kind == SyntaxKind::for_statement;
}

[[nodiscard]] bool binder_unary_operator(const TokenKind kind) noexcept {
    return kind == TokenKind::plus || kind == TokenKind::minus ||
           kind == TokenKind::exclamation || kind == TokenKind::typeof_keyword ||
           kind == TokenKind::void_keyword;
}

[[nodiscard]] bool binder_binary_operator(const TokenKind kind) noexcept {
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

[[nodiscard]] bool binder_assignment_operator(const TokenKind kind) noexcept {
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

class Binder final {
public:
    explicit Binder(std::shared_ptr<const SyntaxTree> tree) {
        if (!tree) {
            throw std::invalid_argument("bind requires a non-null syntax tree");
        }
        result_.tree = std::move(tree);
        const auto node_count = result_.tree->nodes().size();
        result_.node_symbols.resize(node_count);
        result_.node_functions.resize(node_count);
        result_.node_owners.resize(node_count);
        result_.node_scopes.resize(node_count);
        result_.node_references.resize(node_count, BoundReferenceKind::none);
        result_.node_classes.resize(node_count);
    }

    [[nodiscard]] BindingResult run() {
        const auto root = result_.tree->root();
        if (!root.valid()) {
            return std::move(result_);
        }

        const auto builtin_scope =
            add_scope(ScopeKind::builtin, {}, {}, {}, {},
                      ScopeActivation::static_scope);
        declare_builtin(builtin_scope, "undefined");
        declare_builtin(builtin_scope, "NaN");
        declare_builtin(builtin_scope, "Infinity");

        const FunctionId root_function{0U};
        result_.functions.push_back(BoundFunction{
            root_function, root, {}, {}, {}, 0U, {}, {}, {}});
        result_.functions[root_function.value].flavor = FunctionFlavor::script;
        result_.functions[root_function.value].constructor_kind =
            ConstructorKind::none;
        const auto source_scope =
            add_scope(ScopeKind::source, builtin_scope, root_function,
                      syntax(root).span, root, ScopeActivation::frame_entry);
        result_.functions[root_function.value].scope = source_scope;
        set_function(root, root_function);

        current_function_ = root_function;
        current_scope_ = source_scope;
        mark_owner(root);

        // Parser diagnostics are authoritative. Avoid secondary semantic noise
        // for a recovered tree, while still returning a structurally useful
        // root function and the builtin symbols.
        if (result_.tree->has_errors()) {
            return std::move(result_);
        }

        scan_hoisted(root, source_scope, root_function);
        predeclare_direct_lexicals(root, source_scope, root_function);
        bind_statement_container(root);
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
    struct ActiveLabel final {
        std::string name;
        bool iteration = false;
        SourceSpan span{};
    };

    enum class ClassElementKind : std::uint8_t {
        empty,
        constructor,
        instance_method,
        static_method,
        unsupported,
    };

    struct ClassElementClassification final {
        ClassElementKind kind = ClassElementKind::unsupported;
        std::string property_name;
    };

    BindingResult result_;
    std::vector<std::unordered_map<std::string, SymbolId>> scope_names_;
    ScopeId current_scope_{};
    FunctionId current_function_{};
    std::size_t loop_depth_ = 0;
    std::vector<ActiveLabel> labels_;
    std::unordered_set<std::uint64_t> reported_nodes_;

    [[nodiscard]] const SyntaxNode& syntax(const NodeId id) const {
        return result_.tree->node(id);
    }

    [[nodiscard]] std::optional<NodeId> child(const NodeId parent,
                                               const ChildRole role) const noexcept {
        return syntax(parent).child(role);
    }

    [[nodiscard]] ScopeId add_scope(const ScopeKind kind,
                                    const ScopeId parent,
                                    const FunctionId function,
                                    const SourceSpan span,
                                    const NodeId owner,
                                    const ScopeActivation activation) {
        if (result_.scopes.size() >= ScopeId::invalid_value) {
            throw std::length_error("binding contains too many scopes");
        }
        const ScopeId id{static_cast<std::uint32_t>(result_.scopes.size())};
        result_.scopes.push_back(BoundScope{id, kind, parent, function, span, {},
                                            owner, activation, false, {}});
        scope_names_.emplace_back();
        set_scope(owner, id);
        return id;
    }

    void declare_builtin(const ScopeId scope, std::string name) {
        if (result_.symbols.size() >= SymbolId::invalid_value) {
            throw std::length_error("binding contains too many symbols");
        }
        const SymbolId id{static_cast<std::uint32_t>(result_.symbols.size())};
        result_.symbols.push_back(BoundSymbol{
            id, std::move(name), SymbolKind::builtin, DeclarationKind::builtin,
            scope, {}, {}, {}, true, true, BindingInitialization::builtin});
        const auto& symbol = result_.symbols[id.value];
        scope_names_[scope.value].emplace(symbol.name, id);
        result_.scopes[scope.value].symbols.push_back(id);
    }

    void mark_owner(const NodeId node) noexcept {
        if (node.valid() && node.value < result_.node_owners.size()) {
            result_.node_owners[node.value] = current_function_;
        }
    }

    void set_symbol(const NodeId node, const SymbolId symbol) noexcept {
        if (node.valid() && node.value < result_.node_symbols.size()) {
            result_.node_symbols[node.value] = symbol;
        }
    }

    void set_function(const NodeId node, const FunctionId function) noexcept {
        if (node.valid() && node.value < result_.node_functions.size()) {
            result_.node_functions[node.value] = function;
        }
    }

    void set_scope(const NodeId node, const ScopeId scope) noexcept {
        if (node.valid() && node.value < result_.node_scopes.size()) {
            result_.node_scopes[node.value] = scope;
        }
    }

    void set_class(const NodeId node, const ClassId class_id) noexcept {
        if (node.valid() && node.value < result_.node_classes.size()) {
            result_.node_classes[node.value] = class_id;
        }
    }

    void set_reference(const NodeId node,
                       const BoundReferenceKind kind) noexcept {
        if (node.valid() && node.value < result_.node_references.size()) {
            result_.node_references[node.value] = kind;
        }
    }

    void report_once(const DiagnosticCode code,
                     const NodeId node,
                     std::string message) {
        const auto node_value = node.valid() ? node.value : NodeId::invalid_value;
        const auto key = (static_cast<std::uint64_t>(code) << 32U) | node_value;
        if (!reported_nodes_.insert(key).second) {
            return;
        }
        const auto span = node.valid() ? syntax(node).span : SourceSpan{};
        result_.diagnostics.push_back(
            Diagnostic{code, DiagnosticSeverity::error, span, std::move(message)});
    }

    [[nodiscard]] static bool var_like(const DeclarationKind kind) noexcept {
        return kind == DeclarationKind::var || kind == DeclarationKind::function ||
               kind == DeclarationKind::parameter;
    }

    [[nodiscard]] static BindingInitialization initialization_for(
        const DeclarationKind kind) noexcept {
        switch (kind) {
        case DeclarationKind::builtin:
            return BindingInitialization::builtin;
        case DeclarationKind::var:
            return BindingInitialization::var_undefined;
        case DeclarationKind::let:
            return BindingInitialization::let_uninitialized;
        case DeclarationKind::const_declaration:
            return BindingInitialization::const_uninitialized;
        case DeclarationKind::function:
            return BindingInitialization::hoisted_function;
        case DeclarationKind::parameter:
            return BindingInitialization::parameter;
        case DeclarationKind::named_function_expression:
            return BindingInitialization::named_function_self;
        case DeclarationKind::catch_parameter:
            return BindingInitialization::catch_parameter;
        case DeclarationKind::class_declaration:
            return BindingInitialization::class_uninitialized;
        case DeclarationKind::class_self:
            return BindingInitialization::class_self_uninitialized;
        }
        return BindingInitialization::var_undefined;
    }

    [[nodiscard]] SymbolId declare_symbol(const ScopeId scope,
                                          const FunctionId function,
                                          const NodeId declaration,
                                          const NodeId binding,
                                          const std::string_view name,
                                          const SymbolKind kind,
                                          const DeclarationKind declaration_kind,
                                          const bool is_const,
                                          const bool hoisted,
                                          const bool map_syntax = true) {
        auto& names = scope_names_[scope.value];
        if (const auto found = names.find(std::string{name}); found != names.end()) {
            const auto existing = found->second;
            const auto existing_kind = result_.symbols[existing.value].declaration_kind;
            if (!(var_like(existing_kind) && var_like(declaration_kind))) {
                report_once(DiagnosticCode::duplicate_lexical_declaration, binding,
                            "duplicate lexical declaration of '" +
                                std::string{name} + "'");
            }
            if (map_syntax) {
                set_symbol(binding, existing);
                set_symbol(declaration, existing);
                mark_owner(binding);
            }
            return existing;
        }

        if (result_.symbols.size() >= SymbolId::invalid_value) {
            throw std::length_error("binding contains too many symbols");
        }
        SlotId slot{};
        if (function.valid()) {
            auto& local_count = result_.functions[function.value].local_count;
            if (local_count >= SlotId::invalid_value) {
                throw std::length_error("function contains too many locals");
            }
            slot = SlotId{local_count++};
        }
        const SymbolId id{static_cast<std::uint32_t>(result_.symbols.size())};
        result_.symbols.push_back(BoundSymbol{
            id, std::string{name}, kind, declaration_kind, scope, function, slot,
            declaration, is_const, hoisted,
            initialization_for(declaration_kind)});
        names.emplace(result_.symbols[id.value].name, id);
        result_.scopes[scope.value].symbols.push_back(id);
        if (map_syntax) {
            set_symbol(binding, id);
            set_symbol(declaration, id);
            mark_owner(binding);
        }
        return id;
    }

    [[nodiscard]] std::optional<NodeId> identifier_binding(const NodeId declaration,
                                                            const ChildRole role) const {
        const auto binding = child(declaration, role);
        if (!binding || syntax(*binding).kind != SyntaxKind::identifier ||
            syntax(*binding).text.empty()) {
            return std::nullopt;
        }
        return binding;
    }

    [[nodiscard]] SymbolId declare_function(const NodeId declaration,
                                            const ScopeId function_scope,
                                            const FunctionId function) {
        if (const auto existing = result_.symbol_for(declaration)) {
            return *existing;
        }
        const auto name = identifier_binding(declaration, ChildRole::name);
        if (!name) {
            return {};
        }
        return declare_symbol(function_scope, function, declaration, *name,
                              syntax(*name).text, SymbolKind::function,
                              DeclarationKind::function, false, true);
    }

    void declare_var_list(const NodeId list,
                          const ScopeId function_scope,
                          const FunctionId function) {
        if (!has_flag(syntax(list).flags, NodeFlags::var_declaration)) {
            return;
        }
        for (const auto& edge : syntax(list).children) {
            if (edge.role != ChildRole::declaration ||
                syntax(edge.node).kind != SyntaxKind::variable_declaration) {
                continue;
            }
            const auto binding = identifier_binding(edge.node, ChildRole::binding);
            if (!binding) {
                continue;
            }
            static_cast<void>(declare_symbol(
                function_scope, function, edge.node, *binding, syntax(*binding).text,
                SymbolKind::variable, DeclarationKind::var, false, true));
        }
    }

    void scan_hoisted(const NodeId node,
                      const ScopeId function_scope,
                      const FunctionId function) {
        const auto& current = syntax(node);
        switch (current.kind) {
        case SyntaxKind::source_file:
        case SyntaxKind::block:
            for (const auto& edge : current.children) {
                if (edge.role == ChildRole::statement) {
                    scan_hoisted(edge.node, function_scope, function);
                }
            }
            return;
        case SyntaxKind::function_declaration:
            static_cast<void>(declare_function(node, function_scope, function));
            return;
        case SyntaxKind::variable_statement:
            if (const auto list = child(node, ChildRole::declaration)) {
                declare_var_list(*list, function_scope, function);
            }
            return;
        case SyntaxKind::if_statement:
            if (const auto then_branch = child(node, ChildRole::then_branch)) {
                scan_hoisted(*then_branch, function_scope, function);
            }
            if (const auto else_branch = child(node, ChildRole::else_branch)) {
                scan_hoisted(*else_branch, function_scope, function);
            }
            return;
        case SyntaxKind::while_statement:
        case SyntaxKind::do_while_statement:
        case SyntaxKind::labeled_statement:
            if (const auto body = child(node, ChildRole::body)) {
                scan_hoisted(*body, function_scope, function);
            }
            return;
        case SyntaxKind::for_statement:
            if (const auto initializer = child(node, ChildRole::initializer);
                initializer &&
                syntax(*initializer).kind == SyntaxKind::variable_declaration_list) {
                declare_var_list(*initializer, function_scope, function);
            }
            if (const auto body = child(node, ChildRole::body)) {
                scan_hoisted(*body, function_scope, function);
            }
            return;
        case SyntaxKind::try_statement:
            if (const auto body = child(node, ChildRole::body)) {
                scan_hoisted(*body, function_scope, function);
            }
            if (const auto clause = child(node, ChildRole::catch_clause)) {
                scan_hoisted(*clause, function_scope, function);
            }
            if (const auto clause = child(node, ChildRole::finally_clause)) {
                scan_hoisted(*clause, function_scope, function);
            }
            return;
        case SyntaxKind::catch_clause:
        case SyntaxKind::finally_clause:
            if (const auto body = child(node, ChildRole::body)) {
                scan_hoisted(*body, function_scope, function);
            }
            return;
        default:
            return;
        }
    }

    [[nodiscard]] bool var_list_declares(const NodeId list,
                                         const std::string_view name) const {
        const auto& list_node = syntax(list);
        if (!has_flag(list_node.flags, NodeFlags::var_declaration)) {
            return false;
        }
        for (const auto& edge : list_node.children) {
            if (edge.role != ChildRole::declaration) {
                continue;
            }
            const auto binding = identifier_binding(edge.node, ChildRole::binding);
            if (binding && syntax(*binding).text == name) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool subtree_declares_var(const NodeId node,
                                            const std::string_view name) const {
        const auto& current = syntax(node);
        switch (current.kind) {
        case SyntaxKind::source_file:
        case SyntaxKind::block:
            for (const auto& edge : current.children) {
                if (edge.role == ChildRole::statement &&
                    subtree_declares_var(edge.node, name)) {
                    return true;
                }
            }
            return false;
        case SyntaxKind::function_declaration:
        case SyntaxKind::function_expression:
            return false;
        case SyntaxKind::variable_statement:
            if (const auto list = child(node, ChildRole::declaration)) {
                return var_list_declares(*list, name);
            }
            return false;
        case SyntaxKind::if_statement:
            if (const auto branch = child(node, ChildRole::then_branch);
                branch && subtree_declares_var(*branch, name)) {
                return true;
            }
            if (const auto branch = child(node, ChildRole::else_branch)) {
                return subtree_declares_var(*branch, name);
            }
            return false;
        case SyntaxKind::while_statement:
        case SyntaxKind::do_while_statement:
        case SyntaxKind::labeled_statement:
            if (const auto body = child(node, ChildRole::body)) {
                return subtree_declares_var(*body, name);
            }
            return false;
        case SyntaxKind::for_statement:
            if (const auto initializer = child(node, ChildRole::initializer);
                initializer &&
                syntax(*initializer).kind == SyntaxKind::variable_declaration_list &&
                var_list_declares(*initializer, name)) {
                return true;
            }
            if (const auto body = child(node, ChildRole::body)) {
                return subtree_declares_var(*body, name);
            }
            return false;
        case SyntaxKind::try_statement:
            if (const auto body = child(node, ChildRole::body);
                body && subtree_declares_var(*body, name)) {
                return true;
            }
            if (const auto clause = child(node, ChildRole::catch_clause);
                clause && subtree_declares_var(*clause, name)) {
                return true;
            }
            if (const auto clause = child(node, ChildRole::finally_clause)) {
                return subtree_declares_var(*clause, name);
            }
            return false;
        case SyntaxKind::catch_clause:
        case SyntaxKind::finally_clause:
            if (const auto body = child(node, ChildRole::body)) {
                return subtree_declares_var(*body, name);
            }
            return false;
        default:
            return false;
        }
    }

    [[nodiscard]] bool directly_declares_function(
        const NodeId container, const std::string_view name) const {
        for (const auto& edge : syntax(container).children) {
            if (edge.role != ChildRole::statement ||
                syntax(edge.node).kind != SyntaxKind::function_declaration) {
                continue;
            }
            const auto binding = identifier_binding(edge.node, ChildRole::name);
            if (binding && syntax(*binding).text == name) {
                return true;
            }
        }
        return false;
    }

    void declare_lexical_list(const NodeId list,
                              const ScopeId scope,
                              const FunctionId function,
                              const NodeId conflict_container = {}) {
        const auto& list_node = syntax(list);
        const bool is_const = has_flag(list_node.flags, NodeFlags::const_declaration);
        const bool is_let = has_flag(list_node.flags, NodeFlags::let_declaration);
        if (!is_const && !is_let) {
            return;
        }
        const auto declaration_kind = is_const ? DeclarationKind::const_declaration
                                               : DeclarationKind::let;
        for (const auto& edge : list_node.children) {
            if (edge.role != ChildRole::declaration ||
                syntax(edge.node).kind != SyntaxKind::variable_declaration ||
                result_.symbol_for(edge.node).has_value()) {
                continue;
            }
            const auto binding = identifier_binding(edge.node, ChildRole::binding);
            if (!binding) {
                continue;
            }
            if (conflict_container.valid() &&
                (subtree_declares_var(conflict_container, syntax(*binding).text) ||
                 directly_declares_function(conflict_container,
                                            syntax(*binding).text))) {
                report_once(DiagnosticCode::duplicate_lexical_declaration, *binding,
                            "lexical declaration of '" + syntax(*binding).text +
                                "' conflicts with a hoisted declaration");
            }
            static_cast<void>(declare_symbol(
                scope, function, edge.node, *binding, syntax(*binding).text,
                SymbolKind::variable, declaration_kind, is_const, false));
        }
    }

    [[nodiscard]] SymbolId declare_class_declaration(
        const NodeId declaration,
        const ScopeId scope,
        const FunctionId function,
        const NodeId conflict_container = {}) {
        if (const auto existing = result_.symbol_for(declaration)) {
            return *existing;
        }
        const auto binding = identifier_binding(declaration, ChildRole::name);
        if (!binding) {
            return {};
        }
        if (conflict_container.valid() &&
            (subtree_declares_var(conflict_container, syntax(*binding).text) ||
             directly_declares_function(conflict_container,
                                        syntax(*binding).text))) {
            report_once(DiagnosticCode::duplicate_lexical_declaration, *binding,
                        "lexical declaration of '" + syntax(*binding).text +
                            "' conflicts with a hoisted declaration");
        }
        return declare_symbol(scope, function, declaration, *binding,
                              syntax(*binding).text, SymbolKind::class_name,
                              DeclarationKind::class_declaration, false, false);
    }

    void predeclare_direct_lexicals(const NodeId container,
                                    const ScopeId scope,
                                    const FunctionId function) {
        for (const auto& edge : syntax(container).children) {
            if (edge.role != ChildRole::statement) {
                continue;
            }
            if (syntax(edge.node).kind == SyntaxKind::variable_statement) {
                if (const auto list = child(edge.node, ChildRole::declaration)) {
                    declare_lexical_list(*list, scope, function, container);
                }
            } else if (syntax(edge.node).kind == SyntaxKind::class_declaration) {
                static_cast<void>(declare_class_declaration(
                    edge.node, scope, function, container));
            }
        }
    }

    [[nodiscard]] std::optional<NodeId> direct_lexical_binding(
        const NodeId container, const std::string_view name) const {
        for (const auto& edge : syntax(container).children) {
            if (edge.role != ChildRole::statement) {
                continue;
            }
            if (syntax(edge.node).kind == SyntaxKind::class_declaration) {
                const auto binding =
                    identifier_binding(edge.node, ChildRole::name);
                if (binding && syntax(*binding).text == name) {
                    return binding;
                }
                continue;
            }
            if (syntax(edge.node).kind != SyntaxKind::variable_statement) {
                continue;
            }
            const auto list = child(edge.node, ChildRole::declaration);
            if (!list ||
                (!has_flag(syntax(*list).flags, NodeFlags::let_declaration) &&
                 !has_flag(syntax(*list).flags, NodeFlags::const_declaration))) {
                continue;
            }
            for (const auto& declaration : syntax(*list).children) {
                if (declaration.role != ChildRole::declaration) {
                    continue;
                }
                const auto binding =
                    identifier_binding(declaration.node, ChildRole::binding);
                if (binding && syntax(*binding).text == name) {
                    return binding;
                }
            }
        }
        return std::nullopt;
    }

    void bind_statement_container(const NodeId container) {
        mark_owner(container);
        for (const auto& edge : syntax(container).children) {
            if (edge.role == ChildRole::statement) {
                bind_statement(edge.node);
            }
        }
    }

    void bind_block(const NodeId block) {
        mark_owner(block);
        const auto scope =
            add_scope(ScopeKind::block, current_scope_, current_function_,
                      syntax(block).span, block, ScopeActivation::block_entry);
        predeclare_direct_lexicals(block, scope, current_function_);
        const auto saved_scope = current_scope_;
        current_scope_ = scope;
        bind_statement_container(block);
        current_scope_ = saved_scope;
    }

    void ensure_variable_list_declared(const NodeId list) {
        const auto& list_node = syntax(list);
        if (has_flag(list_node.flags, NodeFlags::var_declaration)) {
            declare_var_list(list, result_.functions[current_function_.value].scope,
                             current_function_);
        } else {
            declare_lexical_list(list, current_scope_, current_function_);
        }
    }

    void bind_variable_list(const NodeId list) {
        mark_owner(list);
        ensure_variable_list_declared(list);
        for (const auto& edge : syntax(list).children) {
            if (edge.role != ChildRole::declaration ||
                syntax(edge.node).kind != SyntaxKind::variable_declaration) {
                continue;
            }
            mark_owner(edge.node);
            const auto binding = child(edge.node, ChildRole::binding);
            if (binding) {
                mark_owner(*binding);
                if (syntax(*binding).kind != SyntaxKind::identifier) {
                    continue;
                }
            }
            if (const auto initializer = child(edge.node, ChildRole::initializer)) {
                bind_expression(*initializer);
            }
        }
    }

    [[nodiscard]] FunctionId add_function(const NodeId node,
                                          const FunctionId parent,
                                          const ScopeId lexical_parent,
                                          const FunctionFlavor flavor =
                                              FunctionFlavor::ordinary_constructor,
                                          const ConstructorKind constructor_kind =
                                              ConstructorKind::base,
                                          const FunctionOrigin origin =
                                              FunctionOrigin::syntax,
                                          const ClassId class_owner = {},
                                          const ClassMethodTarget method_target =
                                              ClassMethodTarget::none) {
        if (result_.functions.size() >= FunctionId::invalid_value) {
            throw std::length_error("binding contains too many functions");
        }
        const FunctionId id{static_cast<std::uint32_t>(result_.functions.size())};
        result_.functions.push_back(BoundFunction{
            id, node, parent, {}, {}, 0U, {}, {}, {}});
        auto& bound_function = result_.functions[id.value];
        bound_function.flavor = flavor;
        bound_function.constructor_kind = constructor_kind;
        bound_function.origin = origin;
        bound_function.class_owner = class_owner;
        bound_function.method_target = method_target;

        auto function_parent = lexical_parent;
        if (origin == FunctionOrigin::syntax &&
            syntax(node).kind == SyntaxKind::function_expression) {
            if (const auto name = identifier_binding(node, ChildRole::name)) {
                const auto name_scope =
                    add_scope(ScopeKind::function_name, lexical_parent, id,
                              syntax(node).span, *name,
                              ScopeActivation::frame_entry);
                result_.functions[id.value].name_scope = name_scope;
                function_parent = name_scope;
            }
        }

        const auto scope =
            add_scope(ScopeKind::function, function_parent, id, syntax(node).span,
                      origin == FunctionOrigin::syntax ? node : NodeId{},
                      ScopeActivation::frame_entry);
        result_.functions[id.value].scope = scope;
        if (origin == FunctionOrigin::syntax) {
            set_function(node, id);
        }
        return id;
    }

    void declare_parameters(const NodeId function_node, const FunctionId function) {
        const auto scope = result_.functions[function.value].scope;
        for (const auto& edge : syntax(function_node).children) {
            if (edge.role != ChildRole::parameter ||
                syntax(edge.node).kind != SyntaxKind::parameter) {
                continue;
            }
            mark_owner(edge.node);
            const auto binding = identifier_binding(edge.node, ChildRole::binding);
            if (!binding) {
                continue;
            }
            // TypeScript's leading `this` parameter is a type-only receiver
            // annotation. It does not occupy an argument or runtime slot.
            if (syntax(*binding).text == "this") {
                mark_owner(*binding);
                continue;
            }
            const auto symbol = declare_symbol(
                scope, function, edge.node, *binding, syntax(*binding).text,
                SymbolKind::parameter, DeclarationKind::parameter, false, false);
            result_.functions[function.value].parameters.push_back(symbol);
        }
    }

    void bind_parameter_initializers(const NodeId function_node) {
        for (const auto& edge : syntax(function_node).children) {
            if (edge.role == ChildRole::parameter) {
                if (const auto initializer = child(edge.node, ChildRole::initializer)) {
                    bind_expression(*initializer);
                }
            }
        }
    }

    [[nodiscard]] bool runtime_parameters_supported(
        const NodeId function_node) const {
        constexpr auto allowed_flags =
            static_cast<std::uint64_t>(NodeFlags::optional);
        std::size_t parameter_index = 0;
        for (const auto& edge : syntax(function_node).children) {
            if (edge.role != ChildRole::parameter ||
                syntax(edge.node).kind != SyntaxKind::parameter) {
                continue;
            }
            const auto& parameter = syntax(edge.node);
            const bool decorated = std::any_of(
                parameter.children.begin(), parameter.children.end(),
                [](const SyntaxChild& child) {
                    return child.role == ChildRole::decorator;
                });
            const auto binding = child(edge.node, ChildRole::binding);
            if (!binding || syntax(*binding).kind != SyntaxKind::identifier) {
                return false;
            }
            const bool this_parameter = syntax(*binding).text == "this";
            if (this_parameter) {
                if (parameter_index != 0U ||
                    parameter.flags != NodeFlags::none || decorated ||
                    child(edge.node, ChildRole::initializer).has_value()) {
                    return false;
                }
            } else if ((static_cast<std::uint64_t>(parameter.flags) &
                        ~allowed_flags) != 0U || decorated) {
                return false;
            }
            ++parameter_index;
        }
        return true;
    }

    [[nodiscard]] FunctionId bind_function_node(const NodeId node,
                                                const SymbolId outer_symbol,
                                                const FunctionFlavor flavor =
                                                    FunctionFlavor::ordinary_constructor,
                                                const ConstructorKind constructor_kind =
                                                    ConstructorKind::base,
                                                const ClassId class_owner = {},
                                                const ClassMethodTarget method_target =
                                                    ClassMethodTarget::none,
                                                const std::optional<ScopeId>
                                                    lexical_parent = std::nullopt) {
        const auto parent_function = current_function_;
        const auto parent_scope = lexical_parent.value_or(current_scope_);
        mark_owner(node);
        const auto function = add_function(node, parent_function, parent_scope,
                                           flavor, constructor_kind,
                                           FunctionOrigin::syntax,
                                           class_owner, method_target);

        const auto saved_scope = current_scope_;
        const auto saved_function = current_function_;
        const auto saved_loop_depth = loop_depth_;
        auto saved_labels = std::move(labels_);
        current_function_ = function;
        current_scope_ = result_.functions[function.value].scope;
        loop_depth_ = 0U;
        labels_.clear();

        if (syntax(node).kind == SyntaxKind::function_expression) {
            if (const auto name = identifier_binding(node, ChildRole::name)) {
                const auto name_scope = result_.functions[function.value].name_scope;
                const auto self = declare_symbol(
                    name_scope, current_function_, node, *name, syntax(*name).text,
                    SymbolKind::function, DeclarationKind::named_function_expression,
                    true, false);
                result_.functions[function.value].self_symbol = self;
            }
        } else if (outer_symbol.valid()) {
            set_symbol(node, outer_symbol);
        }

        declare_parameters(node, function);
        if ((flavor != FunctionFlavor::ordinary_constructor ||
             !is_function_modifier_unsupported(syntax(node))) &&
            runtime_parameters_supported(node)) {
            bind_parameter_initializers(node);
            if (const auto body = child(node, ChildRole::body)) {
                scan_hoisted(*body, current_scope_, current_function_);
                predeclare_direct_lexicals(*body, current_scope_, current_function_);
                bind_statement_container(*body);
            }
        }

        current_scope_ = saved_scope;
        current_function_ = saved_function;
        loop_depth_ = saved_loop_depth;
        labels_ = std::move(saved_labels);
        return function;
    }

    void bind_function_declaration(const NodeId node) {
        auto symbol = result_.symbol_for(node).value_or(SymbolId{});
        if (!symbol.valid()) {
            symbol = declare_function(node,
                                      result_.functions[current_function_.value].scope,
                                      current_function_);
        }
        const auto parent = current_function_;
        const auto function = bind_function_node(node, symbol);
        result_.functions[parent.value].hoisted_function_declarations.push_back(
            HoistedFunction{node, symbol, function});
    }

    [[nodiscard]] bool has_child_role(const SyntaxNode& node,
                                      const ChildRole role) const noexcept {
        return std::any_of(node.children.begin(), node.children.end(),
                           [role](const SyntaxChild& edge) {
                               return edge.role == role;
                           });
    }

    [[nodiscard]] bool class_outer_supported(const NodeId node) const noexcept {
        const auto& current = syntax(node);
        if (current.flags != NodeFlags::none ||
            has_child_role(current, ChildRole::decorator)) {
            return false;
        }
        return std::all_of(
            current.children.begin(), current.children.end(),
            [this](const SyntaxChild& edge) {
                if (edge.role != ChildRole::heritage) {
                    return true;
                }
                const auto& clause = syntax(edge.node);
                if (clause.kind != SyntaxKind::heritage_clause) {
                    return false;
                }
                if (clause.operator_token == TokenKind::implements_keyword) {
                    return true;
                }
                if (clause.operator_token != TokenKind::extends_keyword) {
                    return false;
                }
                const auto base = child(edge.node, ChildRole::extends_type);
                return base && expression_shape_supported(*base);
            });
    }

    [[nodiscard]] NodeId class_heritage_expression(
        const NodeId node) const noexcept {
        NodeId result{};
        for (const auto& edge : syntax(node).children) {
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

    [[nodiscard]] static bool legacy_leading_zero_name(
        const SyntaxNode& name) noexcept {
        return name.kind == SyntaxKind::numeric_literal && name.text.size() > 1U &&
               name.text[0] == '0' && name.text[1] >= '0' && name.text[1] <= '9';
    }

    [[nodiscard]] std::optional<std::string> class_property_name(
        const NodeId member) const {
        const auto name = child(member, ChildRole::name);
        if (!name) {
            return std::nullopt;
        }
        const auto& name_node = syntax(*name);
        if ((name_node.kind != SyntaxKind::identifier &&
             name_node.kind != SyntaxKind::string_literal &&
             name_node.kind != SyntaxKind::numeric_literal) ||
            legacy_leading_zero_name(name_node)) {
            return std::nullopt;
        }
        return name_node.text;
    }

    [[nodiscard]] bool semantic_constructor_syntax(const NodeId member) const {
        const auto& current = syntax(member);
        if (has_flag(current.flags, NodeFlags::static_modifier)) {
            return false;
        }
        if (current.kind == SyntaxKind::constructor_declaration) {
            return true;
        }
        if (current.kind != SyntaxKind::method_declaration) {
            return false;
        }
        const auto name = class_property_name(member);
        return name && *name == "constructor";
    }

    [[nodiscard]] ClassElementClassification classify_class_element(
        const NodeId member) const {
        const auto& current = syntax(member);
        if (current.kind == SyntaxKind::semicolon_class_element) {
            return {ClassElementKind::empty, {}};
        }

        const bool constructor = semantic_constructor_syntax(member);
        const bool static_constructor_method =
            current.kind == SyntaxKind::constructor_declaration &&
            has_flag(current.flags, NodeFlags::static_modifier);
        if (!constructor && current.kind != SyntaxKind::method_declaration &&
            !static_constructor_method) {
            return {};
        }

        const auto property_name = class_property_name(member);
        if (!property_name || !child(member, ChildRole::body) ||
            has_child_role(current, ChildRole::decorator) ||
            !runtime_parameters_supported(member)) {
            return {};
        }

        if (constructor) {
            if (current.flags != NodeFlags::none ||
                has_child_role(current, ChildRole::type_parameter) ||
                has_child_role(current, ChildRole::return_type)) {
                return {};
            }
            return {ClassElementKind::constructor, *property_name};
        }

        const auto allowed_flags = has_flag(current.flags, NodeFlags::static_modifier)
                                       ? NodeFlags::static_modifier
                                       : NodeFlags::none;
        if (current.flags != allowed_flags) {
            return {};
        }
        return {has_flag(current.flags, NodeFlags::static_modifier)
                    ? ClassElementKind::static_method
                    : ClassElementKind::instance_method,
                *property_name};
    }

    [[nodiscard]] SymbolId declare_class_self(const NodeId class_node,
                                              const NodeId name,
                                              const ScopeId name_scope,
                                              const bool map_syntax) {
        const auto self = declare_symbol(
            name_scope, current_function_, class_node, name, syntax(name).text,
            SymbolKind::class_name, DeclarationKind::class_self, false, false,
            map_syntax);
        if (!map_syntax) {
            mark_owner(name);
        }
        return self;
    }

    void bind_class_node(const NodeId node) {
        mark_owner(node);
        const auto declaration = syntax(node).kind == SyntaxKind::class_declaration;
        SymbolId outer_symbol{};
        if (declaration) {
            outer_symbol = result_.symbol_for(node).value_or(SymbolId{});
            if (!outer_symbol.valid()) {
                outer_symbol = declare_class_declaration(
                    node, current_scope_, current_function_);
            }
        }

        // An unsupported outer form is entirely opaque. Its declaration cell
        // still exists so surrounding references retain TDZ and duplicate-
        // declaration metadata without diagnostics from the runtime subtree.
        if (!class_outer_supported(node)) {
            if (const auto name = child(node, ChildRole::name)) {
                mark_owner(*name);
            }
            return;
        }

        ScopeId lexical_parent = current_scope_;
        ScopeId name_scope{};
        SymbolId self_symbol{};
        if (const auto name = child(node, ChildRole::name)) {
            name_scope = add_scope(ScopeKind::class_name, current_scope_,
                                   current_function_, syntax(node).span, node,
                                   ScopeActivation::class_evaluation);
            lexical_parent = name_scope;
            self_symbol = declare_class_self(node, *name, name_scope,
                                             !declaration);
        }

        if (result_.classes.size() >= ClassId::invalid_value) {
            throw std::length_error("binding contains too many classes");
        }
        const ClassId class_id{
            static_cast<std::uint32_t>(result_.classes.size())};
        result_.classes.push_back(BoundClass{class_id, node, outer_symbol,
                                             self_symbol, name_scope,
                                             class_heritage_expression(node)});
        set_class(node, class_id);

        const auto heritage_expression =
            result_.classes[class_id.value].heritage_expression;
        const auto constructor_kind = heritage_expression.valid()
                                          ? ConstructorKind::derived
                                          : ConstructorKind::base;

        // The heritage expression executes in the private class-name scope.
        // Its self binding is deliberately still in TDZ; the compiler activates
        // and initializes that cell around the complete class evaluation.
        for (const auto& edge : syntax(node).children) {
            if (edge.role == ChildRole::heritage) {
                mark_owner(edge.node);
            }
        }
        if (heritage_expression.valid()) {
            const auto saved_scope = current_scope_;
            current_scope_ = lexical_parent;
            bind_expression(heritage_expression);
            current_scope_ = saved_scope;
        }

        const auto body = child(node, ChildRole::body);
        if (!body) {
            return;
        }
        mark_owner(*body);

        bool saw_constructor_syntax = false;
        bool saw_constructor_implementation = false;
        for (const auto& edge : syntax(*body).children) {
            if (edge.role != ChildRole::member) {
                continue;
            }
            const auto member = edge.node;
            mark_owner(member);
            const bool constructor_syntax =
                semantic_constructor_syntax(member);
            saw_constructor_syntax = saw_constructor_syntax || constructor_syntax;
            if (constructor_syntax && child(member, ChildRole::body)) {
                if (saw_constructor_implementation) {
                    report_once(
                        DiagnosticCode::duplicate_class_constructor, member,
                        "a class may only have one constructor implementation");
                    continue;
                }
                saw_constructor_implementation = true;
            }
            const auto classification = classify_class_element(member);
            if (classification.kind == ClassElementKind::empty ||
                classification.kind == ClassElementKind::unsupported) {
                continue;
            }

            if (classification.kind == ClassElementKind::constructor) {
                if (const auto name = child(member, ChildRole::name)) {
                    mark_owner(*name);
                }
                const auto function = bind_function_node(
                    member, {}, FunctionFlavor::class_constructor,
                    constructor_kind, class_id,
                    ClassMethodTarget::none, lexical_parent);
                result_.classes[class_id.value].constructor_function = function;
                continue;
            }

            const auto target =
                classification.kind == ClassElementKind::static_method
                    ? ClassMethodTarget::static_method
                    : ClassMethodTarget::instance;
            if (target == ClassMethodTarget::static_method &&
                classification.property_name == "prototype") {
                report_once(
                    DiagnosticCode::invalid_static_class_prototype, member,
                    "a static class method cannot replace the reserved "
                    "'prototype' property");
                continue;
            }
            if (const auto name = child(member, ChildRole::name)) {
                mark_owner(*name);
            }
            const auto function = bind_function_node(
                member, {}, FunctionFlavor::method, ConstructorKind::none,
                class_id, target,
                lexical_parent);
            result_.classes[class_id.value].methods.push_back(BoundClassMethod{
                member, function, target, classification.property_name});
        }

        if (!saw_constructor_syntax) {
            const auto function = add_function(
                node, current_function_, lexical_parent,
                FunctionFlavor::class_constructor,
                constructor_kind,
                FunctionOrigin::synthetic_default_constructor, class_id);
            auto& bound_class = result_.classes[class_id.value];
            bound_class.constructor_function = function;
            bound_class.has_default_constructor = true;
        }
    }

    [[nodiscard]] bool label_targets_iteration(const NodeId body) const {
        auto current = body;
        while (syntax(current).kind == SyntaxKind::labeled_statement) {
            const auto nested = child(current, ChildRole::body);
            if (!nested) {
                return false;
            }
            current = *nested;
        }
        return is_iteration_kind(syntax(current).kind);
    }

    void bind_labeled_statement(const NodeId node) {
        const auto label = child(node, ChildRole::label);
        const auto body = child(node, ChildRole::body);
        if (!label || !body) {
            return;
        }
        mark_owner(*label);
        const auto name = syntax(*label).text;
        if (std::any_of(labels_.begin(), labels_.end(),
                        [&name](const ActiveLabel& active) {
                            return active.name == name;
                        })) {
            report_once(DiagnosticCode::duplicate_label, *label,
                        "duplicate active label '" + name + "'");
        }
        labels_.push_back(ActiveLabel{name, label_targets_iteration(*body),
                                      syntax(*label).span});
        bind_statement(*body);
        labels_.pop_back();
    }

    void bind_jump(const NodeId node, const bool is_continue) {
        const auto label = child(node, ChildRole::label);
        if (!label) {
            if (loop_depth_ == 0U) {
                report_once(is_continue ? DiagnosticCode::invalid_continue_statement
                                        : DiagnosticCode::invalid_break_statement,
                            node, is_continue
                                      ? "continue is only valid inside a loop"
                                      : "break is only valid inside a loop");
            }
            return;
        }

        mark_owner(*label);
        const auto name = syntax(*label).text;
        const auto target = std::find_if(
            labels_.rbegin(), labels_.rend(), [&name](const ActiveLabel& active) {
                return active.name == name;
            });
        if (target == labels_.rend() || (is_continue && !target->iteration)) {
            report_once(is_continue ? DiagnosticCode::invalid_continue_statement
                                    : DiagnosticCode::invalid_break_statement,
                        *label,
                        is_continue ? "continue label does not name an enclosing loop"
                                    : "break label does not name an enclosing statement");
        }
    }

    void bind_for_statement(const NodeId node) {
        const auto scope =
            add_scope(ScopeKind::loop, current_scope_, current_function_,
                      syntax(node).span, node, ScopeActivation::loop_entry);
        const auto saved_scope = current_scope_;
        current_scope_ = scope;
        if (const auto initializer = child(node, ChildRole::initializer)) {
            if (syntax(*initializer).kind == SyntaxKind::variable_declaration_list) {
                const auto& list = syntax(*initializer);
                if (has_flag(list.flags, NodeFlags::let_declaration) ||
                    has_flag(list.flags, NodeFlags::const_declaration)) {
                    declare_lexical_list(*initializer, current_scope_,
                                         current_function_, node);
                    auto& bound_scope = result_.scopes[current_scope_.value];
                    bound_scope.per_iteration = true;
                    bound_scope.per_iteration_symbols = bound_scope.symbols;
                } else {
                    ensure_variable_list_declared(*initializer);
                }
                bind_variable_list(*initializer);
            } else {
                bind_expression(*initializer);
            }
        }
        if (const auto condition = child(node, ChildRole::condition)) {
            bind_expression(*condition);
        }
        ++loop_depth_;
        if (const auto body = child(node, ChildRole::body)) {
            bind_statement(*body);
        }
        --loop_depth_;
        if (const auto update = child(node, ChildRole::update)) {
            bind_expression(*update);
        }
        current_scope_ = saved_scope;
    }

    void bind_catch_clause(const NodeId node) {
        mark_owner(node);
        const auto scope =
            add_scope(ScopeKind::catch_clause, current_scope_, current_function_,
                      syntax(node).span, node, ScopeActivation::catch_entry);
        const auto saved_scope = current_scope_;
        current_scope_ = scope;

        const auto binding = child(node, ChildRole::binding);
        if (binding && syntax(*binding).kind != SyntaxKind::identifier) {
            // Lowering reports one stable unsupported-pattern diagnostic for
            // the entire clause. Keeping its body opaque here avoids unknown-
            // identifier cascades for names introduced by that pattern.
            mark_owner(*binding);
            current_scope_ = saved_scope;
            return;
        }

        if (binding) {
            static_cast<void>(declare_symbol(
                current_scope_, current_function_, node, *binding,
                syntax(*binding).text, SymbolKind::catch_parameter,
                DeclarationKind::catch_parameter, false, false));
            if (const auto body = child(node, ChildRole::body)) {
                if (const auto duplicate =
                        direct_lexical_binding(*body, syntax(*binding).text)) {
                    report_once(
                        DiagnosticCode::duplicate_lexical_declaration, *duplicate,
                        "lexical declaration of '" + syntax(*binding).text +
                            "' conflicts with the catch parameter");
                }
            }
        }

        if (const auto body = child(node, ChildRole::body)) {
            bind_statement(*body);
        }
        current_scope_ = saved_scope;
    }

    void bind_try_statement(const NodeId node) {
        if (const auto body = child(node, ChildRole::body)) {
            bind_statement(*body);
        }
        if (const auto clause = child(node, ChildRole::catch_clause)) {
            bind_catch_clause(*clause);
        }
        if (const auto clause = child(node, ChildRole::finally_clause)) {
            mark_owner(*clause);
            if (const auto body = child(*clause, ChildRole::body)) {
                bind_statement(*body);
            }
        }
    }

    void bind_statement(const NodeId node) {
        mark_owner(node);
        switch (syntax(node).kind) {
        case SyntaxKind::empty_statement:
            return;
        case SyntaxKind::block:
            bind_block(node);
            return;
        case SyntaxKind::expression_statement:
            if (const auto expression = child(node, ChildRole::expression)) {
                bind_expression(*expression);
            }
            return;
        case SyntaxKind::variable_statement:
            if (const auto list = child(node, ChildRole::declaration)) {
                if (is_variable_statement_unsupported(syntax(node)) ||
                    syntax(*list).kind != SyntaxKind::variable_declaration_list) {
                    return;
                }
                bind_variable_list(*list);
            }
            return;
        case SyntaxKind::function_declaration:
            bind_function_declaration(node);
            return;
        case SyntaxKind::class_declaration:
            bind_class_node(node);
            return;
        case SyntaxKind::if_statement:
            if (const auto condition = child(node, ChildRole::condition)) {
                bind_expression(*condition);
            }
            if (const auto then_branch = child(node, ChildRole::then_branch)) {
                bind_statement(*then_branch);
            }
            if (const auto else_branch = child(node, ChildRole::else_branch)) {
                bind_statement(*else_branch);
            }
            return;
        case SyntaxKind::while_statement:
            if (const auto condition = child(node, ChildRole::condition)) {
                bind_expression(*condition);
            }
            ++loop_depth_;
            if (const auto body = child(node, ChildRole::body)) {
                bind_statement(*body);
            }
            --loop_depth_;
            return;
        case SyntaxKind::do_while_statement:
            ++loop_depth_;
            if (const auto body = child(node, ChildRole::body)) {
                bind_statement(*body);
            }
            --loop_depth_;
            if (const auto condition = child(node, ChildRole::condition)) {
                bind_expression(*condition);
            }
            return;
        case SyntaxKind::for_statement:
            bind_for_statement(node);
            return;
        case SyntaxKind::break_statement:
            bind_jump(node, false);
            return;
        case SyntaxKind::continue_statement:
            bind_jump(node, true);
            return;
        case SyntaxKind::return_statement:
        case SyntaxKind::throw_statement:
            if (const auto expression = child(node, ChildRole::expression)) {
                bind_expression(*expression);
            }
            return;
        case SyntaxKind::try_statement:
            bind_try_statement(node);
            return;
        case SyntaxKind::labeled_statement:
            bind_labeled_statement(node);
            return;
        case SyntaxKind::interface_declaration:
        case SyntaxKind::type_alias_declaration:
            return;
        default:
            // Unsupported runtime constructs are intentionally opaque here.
            // Lowering emits one stable diagnostic at their outermost node.
            return;
        }
    }

    [[nodiscard]] std::optional<SymbolId> lookup(const std::string_view name) const {
        auto scope = current_scope_;
        while (scope.valid()) {
            const auto& names = scope_names_[scope.value];
            if (const auto found = names.find(std::string{name}); found != names.end()) {
                return found->second;
            }
            scope = result_.scopes[scope.value].parent;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::uint32_t ensure_capture(const FunctionId function,
                                               const SymbolId symbol) {
        const auto existing = result_.functions[function.value].capture_index(symbol);
        if (existing) {
            return *existing;
        }

        const auto parent = result_.functions[function.value].parent;
        const auto owner = result_.symbols[symbol.value].function;
        if (!parent.valid() || !owner.valid()) {
            return std::numeric_limits<std::uint32_t>::max();
        }

        BoundCapture capture;
        capture.symbol = symbol;
        if (parent == owner) {
            capture.from_local = true;
            capture.index = result_.symbols[symbol.value].slot.value;
        } else {
            const auto parent_capture = ensure_capture(parent, symbol);
            if (parent_capture == std::numeric_limits<std::uint32_t>::max()) {
                return parent_capture;
            }
            capture.from_local = false;
            capture.index = parent_capture;
        }

        auto& captures = result_.functions[function.value].captures;
        if (captures.size() >= std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("function contains too many captures");
        }
        const auto index = static_cast<std::uint32_t>(captures.size());
        captures.push_back(capture);
        return index;
    }

    void bind_identifier(const NodeId node,
                         const bool allow_unresolved_typeof = false) {
        const auto& name = syntax(node).text;
        const auto symbol = lookup(name);
        if (!symbol) {
            if (allow_unresolved_typeof) {
                set_reference(node, BoundReferenceKind::unresolved_typeof);
                return;
            }
            report_once(DiagnosticCode::unknown_identifier, node,
                        "unknown identifier '" + name + "'");
            return;
        }
        set_symbol(node, *symbol);
        set_reference(node, BoundReferenceKind::binding);
        const auto& declaration = result_.symbols[symbol->value];
        if (declaration.kind != SymbolKind::builtin &&
            declaration.function.valid() &&
            declaration.function != current_function_) {
            static_cast<void>(ensure_capture(current_function_, *symbol));
        }
    }

    void bind_assignment_target(const NodeId node, const bool writes) {
        if (syntax(node).kind != SyntaxKind::identifier) {
            bind_expression(node);
            return;
        }
        bind_identifier(node);
        if (!writes) {
            return;
        }
        const auto symbol = result_.symbol_for(node);
        if (symbol && result_.symbols[symbol->value].is_const &&
            result_.symbols[symbol->value].declaration_kind !=
                DeclarationKind::class_self) {
            report_once(DiagnosticCode::assignment_to_const, node,
                        "cannot assign to const binding '" + syntax(node).text + "'");
        }
    }

    [[nodiscard]] bool owns_new_target() const noexcept {
        return current_function_.valid() &&
               current_function_.value < result_.functions.size() &&
               result_.functions[current_function_.value].flavor !=
                   FunctionFlavor::script;
    }

    [[nodiscard]] bool owns_home_object() const noexcept {
        if (!current_function_.valid() ||
            current_function_.value >= result_.functions.size()) {
            return false;
        }
        const auto& function = result_.functions[current_function_.value];
        if (!function.class_owner.valid()) {
            return false;
        }
        if (function.flavor == FunctionFlavor::class_constructor) {
            return function.constructor_kind == ConstructorKind::base ||
                   function.constructor_kind == ConstructorKind::derived;
        }
        return function.flavor == FunctionFlavor::method &&
               function.constructor_kind == ConstructorKind::none &&
               (function.method_target == ClassMethodTarget::instance ||
                function.method_target == ClassMethodTarget::static_method);
    }

    [[nodiscard]] bool owns_derived_constructor() const noexcept {
        if (!current_function_.valid() ||
            current_function_.value >= result_.functions.size()) {
            return false;
        }
        const auto& function = result_.functions[current_function_.value];
        return function.flavor == FunctionFlavor::class_constructor &&
               function.constructor_kind == ConstructorKind::derived &&
               function.class_owner.valid();
    }

    [[nodiscard]] bool is_super_expression(const NodeId node) const noexcept {
        return node.valid() &&
               syntax(node).kind == SyntaxKind::super_expression;
    }

    [[nodiscard]] bool is_new_target(const NodeId node) const noexcept {
        if (!node.valid()) {
            return false;
        }
        const auto& current = syntax(node);
        const auto property = child(node, ChildRole::property);
        return current.kind == SyntaxKind::meta_property_expression &&
               current.operator_token == TokenKind::new_keyword && property &&
               syntax(*property).kind == SyntaxKind::identifier &&
               syntax(*property).text == "target";
    }

    [[nodiscard]] bool reference_target_shape_supported(
        const NodeId node) const {
        const auto kind = syntax(node).kind;
        return kind == SyntaxKind::identifier ||
               kind == SyntaxKind::member_expression ||
               kind == SyntaxKind::element_access_expression;
    }

    [[nodiscard]] bool expression_shape_supported(const NodeId node) const {
        const auto& current = syntax(node);
        const auto supported_child = [this, node](const ChildRole role) {
            const auto value = child(node, role);
            return value && expression_shape_supported(*value);
        };
        switch (current.kind) {
        case SyntaxKind::identifier:
        case SyntaxKind::numeric_literal:
        case SyntaxKind::string_literal:
        case SyntaxKind::boolean_literal:
        case SyntaxKind::null_literal:
        case SyntaxKind::this_expression:
        case SyntaxKind::function_expression:
        case SyntaxKind::class_expression:
        case SyntaxKind::array_literal_expression:
        case SyntaxKind::object_literal_expression:
            return true;
        case SyntaxKind::parenthesized_expression:
        case SyntaxKind::non_null_expression:
        case SyntaxKind::as_expression:
        case SyntaxKind::satisfies_expression:
        case SyntaxKind::type_assertion_expression:
        case SyntaxKind::instantiation_expression:
            return supported_child(ChildRole::expression);
        case SyntaxKind::meta_property_expression:
            return is_new_target(node) && owns_new_target();
        case SyntaxKind::unary_expression:
            return binder_unary_operator(current.operator_token) &&
                   supported_child(ChildRole::operand);
        case SyntaxKind::update_expression: {
            const auto operand = child(node, ChildRole::operand);
            return (current.operator_token == TokenKind::plus_plus ||
                    current.operator_token == TokenKind::minus_minus) &&
                   operand && reference_target_shape_supported(*operand) &&
                   expression_shape_supported(*operand);
        }
        case SyntaxKind::binary_expression:
            return binder_binary_operator(current.operator_token) &&
                   supported_child(ChildRole::left) &&
                   supported_child(ChildRole::right);
        case SyntaxKind::logical_expression:
            return (current.operator_token == TokenKind::ampersand_ampersand ||
                    current.operator_token == TokenKind::bar_bar ||
                    current.operator_token == TokenKind::question_question) &&
                   supported_child(ChildRole::left) &&
                   supported_child(ChildRole::right);
        case SyntaxKind::conditional_expression:
            return supported_child(ChildRole::condition) &&
                   supported_child(ChildRole::when_true) &&
                   supported_child(ChildRole::when_false);
        case SyntaxKind::assignment_expression: {
            const auto left = child(node, ChildRole::left);
            return binder_assignment_operator(current.operator_token) && left &&
                   reference_target_shape_supported(*left) &&
                   expression_shape_supported(*left) &&
                   supported_child(ChildRole::right);
        }
        case SyntaxKind::sequence_expression:
            return supported_child(ChildRole::left) &&
                   supported_child(ChildRole::right);
        case SyntaxKind::call_expression: {
            const auto callee = child(node, ChildRole::callee);
            if (!callee) {
                return false;
            }
            if (is_super_expression(*callee)) {
                if (!owns_derived_constructor() ||
                    has_child_role(current, ChildRole::type_argument)) {
                    return false;
                }
            } else if (!expression_shape_supported(*callee)) {
                return false;
            }
            return std::all_of(
                current.children.begin(), current.children.end(),
                [this](const SyntaxChild& edge) {
                    return edge.role != ChildRole::argument ||
                           expression_shape_supported(edge.node);
                });
        }
        case SyntaxKind::new_expression:
            if (!supported_child(ChildRole::callee)) {
                return false;
            }
            return std::all_of(
                current.children.begin(), current.children.end(),
                [this](const SyntaxChild& edge) {
                    return edge.role != ChildRole::argument ||
                           expression_shape_supported(edge.node);
                });
        case SyntaxKind::member_expression: {
            const auto object = child(node, ChildRole::object);
            const auto property = child(node, ChildRole::property);
            if (!object || !property ||
                syntax(*property).kind != SyntaxKind::identifier) {
                return false;
            }
            return is_super_expression(*object)
                       ? owns_home_object()
                       : expression_shape_supported(*object);
        }
        case SyntaxKind::element_access_expression: {
            const auto object = child(node, ChildRole::object);
            const auto index = child(node, ChildRole::index);
            return object && index &&
                   (is_super_expression(*object)
                        ? owns_home_object()
                        : expression_shape_supported(*object)) &&
                   expression_shape_supported(*index);
        }
        default:
            return false;
        }
    }

    void bind_computed_property_name(const NodeId node) {
        mark_owner(node);
        if (const auto expression = child(node, ChildRole::expression)) {
            bind_expression(*expression);
        }
    }

    void bind_object_property(const NodeId node) {
        mark_owner(node);
        const auto& current = syntax(node);
        switch (current.kind) {
        case SyntaxKind::property_assignment: {
            if (current.flags != NodeFlags::none) {
                return;
            }
            const auto key = child(node, ChildRole::key);
            const auto value = child(node, ChildRole::value);
            if (!key || !value) {
                return;
            }
            const auto key_kind = syntax(*key).kind;
            if ((key_kind == SyntaxKind::identifier ||
                 key_kind == SyntaxKind::string_literal) &&
                syntax(*key).text == "__proto__") {
                // Colon-form __proto__ is prototype-setting syntax in
                // ECMAScript. Lowering emits the sole unsupported diagnostic;
                // keep its initializer opaque to prevent a cascade.
                mark_owner(*key);
                return;
            }
            if (key_kind == SyntaxKind::computed_property_name) {
                bind_computed_property_name(*key);
            } else if (key_kind == SyntaxKind::identifier ||
                       key_kind == SyntaxKind::string_literal ||
                       key_kind == SyntaxKind::numeric_literal) {
                // A literal property name is syntax metadata, not an identifier
                // reference. It deliberately receives no symbol/reference entry.
                mark_owner(*key);
            } else {
                // Lowering owns the one stable diagnostic for unsupported keys.
                return;
            }
            bind_expression(*value);
            return;
        }
        case SyntaxKind::shorthand_property_assignment: {
            const auto allowed_flags = NodeFlags::shorthand;
            if (current.flags != allowed_flags ||
                child(node, ChildRole::initializer).has_value()) {
                return;
            }
            const auto name = child(node, ChildRole::name);
            if (!name || syntax(*name).kind != SyntaxKind::identifier) {
                return;
            }
            bind_expression(*name);
            return;
        }
        default:
            // Spread, methods and accessors are opaque so their unsupported
            // subtree cannot create secondary binding diagnostics.
            return;
        }
    }

    void bind_array_literal(const NodeId node) {
        for (const auto& edge : syntax(node).children) {
            if (edge.role != ChildRole::element) {
                continue;
            }
            mark_owner(edge.node);
            const auto kind = syntax(edge.node).kind;
            if (kind == SyntaxKind::omitted_expression) {
                continue;
            }
            if (kind == SyntaxKind::spread_element) {
                // Lowering reports the unsupported spread as one outermost
                // diagnostic; do not bind through it.
                continue;
            }
            bind_expression(edge.node);
        }
    }

    void bind_object_literal(const NodeId node) {
        for (const auto& edge : syntax(node).children) {
            if (edge.role == ChildRole::property) {
                bind_object_property(edge.node);
            }
        }
    }

    void bind_expression(const NodeId node) {
        mark_owner(node);
        if (!expression_shape_supported(node)) {
            return;
        }
        const auto& current = syntax(node);
        switch (current.kind) {
        case SyntaxKind::identifier:
            bind_identifier(node);
            return;
        case SyntaxKind::numeric_literal:
        case SyntaxKind::string_literal:
        case SyntaxKind::boolean_literal:
        case SyntaxKind::null_literal:
        case SyntaxKind::this_expression:
            return;
        case SyntaxKind::array_literal_expression:
            bind_array_literal(node);
            return;
        case SyntaxKind::object_literal_expression:
            bind_object_literal(node);
            return;
        case SyntaxKind::parenthesized_expression:
        case SyntaxKind::non_null_expression:
        case SyntaxKind::as_expression:
        case SyntaxKind::satisfies_expression:
        case SyntaxKind::type_assertion_expression:
        case SyntaxKind::instantiation_expression:
            if (const auto expression = child(node, ChildRole::expression)) {
                bind_expression(*expression);
            }
            return;
        case SyntaxKind::meta_property_expression:
            set_reference(node, BoundReferenceKind::new_target);
            if (const auto property = child(node, ChildRole::property)) {
                mark_owner(*property);
            }
            return;
        case SyntaxKind::unary_expression:
            if (const auto operand = child(node, ChildRole::operand)) {
                if (current.operator_token == TokenKind::typeof_keyword &&
                    syntax(*operand).kind == SyntaxKind::identifier) {
                    mark_owner(*operand);
                    bind_identifier(*operand, true);
                } else {
                    bind_expression(*operand);
                }
            }
            return;
        case SyntaxKind::update_expression:
            if (const auto operand = child(node, ChildRole::operand)) {
                bind_assignment_target(*operand, true);
            }
            return;
        case SyntaxKind::binary_expression:
        case SyntaxKind::logical_expression:
        case SyntaxKind::sequence_expression:
            if (const auto left = child(node, ChildRole::left)) {
                bind_expression(*left);
            }
            if (const auto right = child(node, ChildRole::right)) {
                bind_expression(*right);
            }
            return;
        case SyntaxKind::conditional_expression:
            if (const auto condition = child(node, ChildRole::condition)) {
                bind_expression(*condition);
            }
            if (const auto when_true = child(node, ChildRole::when_true)) {
                bind_expression(*when_true);
            }
            if (const auto when_false = child(node, ChildRole::when_false)) {
                bind_expression(*when_false);
            }
            return;
        case SyntaxKind::assignment_expression:
            if (const auto left = child(node, ChildRole::left)) {
                bind_assignment_target(*left, true);
            }
            if (const auto right = child(node, ChildRole::right)) {
                bind_expression(*right);
            }
            return;
        case SyntaxKind::call_expression:
            if (const auto callee = child(node, ChildRole::callee)) {
                if (is_super_expression(*callee)) {
                    set_reference(node, BoundReferenceKind::super_constructor);
                    mark_owner(*callee);
                } else {
                    bind_expression(*callee);
                }
            }
            for (const auto& edge : current.children) {
                if (edge.role == ChildRole::argument) {
                    bind_expression(edge.node);
                }
            }
            return;
        case SyntaxKind::new_expression:
            if (const auto callee = child(node, ChildRole::callee)) {
                bind_expression(*callee);
            }
            for (const auto& edge : current.children) {
                if (edge.role == ChildRole::argument) {
                    bind_expression(edge.node);
                }
            }
            return;
        case SyntaxKind::member_expression:
            if (const auto object = child(node, ChildRole::object)) {
                if (is_super_expression(*object)) {
                    set_reference(node, BoundReferenceKind::super_property);
                    mark_owner(*object);
                } else {
                    set_reference(node, BoundReferenceKind::property);
                    bind_expression(*object);
                }
            }
            if (const auto property = child(node, ChildRole::property)) {
                // Dot names are property keys, not lexical references.
                mark_owner(*property);
            }
            return;
        case SyntaxKind::element_access_expression:
            if (const auto object = child(node, ChildRole::object)) {
                if (is_super_expression(*object)) {
                    set_reference(node, BoundReferenceKind::super_property);
                    mark_owner(*object);
                } else {
                    set_reference(node, BoundReferenceKind::property);
                    bind_expression(*object);
                }
            }
            if (const auto index = child(node, ChildRole::index)) {
                bind_expression(*index);
            }
            return;
        case SyntaxKind::function_expression:
            static_cast<void>(bind_function_node(node, {}));
            return;
        case SyntaxKind::class_expression:
            bind_class_node(node);
            return;
        default:
            return;
        }
    }
};

} // namespace

std::optional<std::uint32_t> BoundFunction::capture_index(
    const SymbolId symbol) const noexcept {
    for (std::size_t index = 0; index < captures.size(); ++index) {
        if (captures[index].symbol == symbol) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return std::nullopt;
}

bool BindingResult::has_errors() const noexcept {
    return std::any_of(diagnostics.begin(), diagnostics.end(), is_error);
}

std::optional<SymbolId> BindingResult::symbol_for(const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_symbols.size() ||
        !node_symbols[node.value].valid()) {
        return std::nullopt;
    }
    return node_symbols[node.value];
}

std::optional<FunctionId> BindingResult::function_for(const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_functions.size() ||
        !node_functions[node.value].valid()) {
        return std::nullopt;
    }
    return node_functions[node.value];
}

std::optional<FunctionId> BindingResult::owner_for(const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_owners.size() ||
        !node_owners[node.value].valid()) {
        return std::nullopt;
    }
    return node_owners[node.value];
}

std::optional<ScopeId> BindingResult::scope_for(const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_scopes.size() ||
        !node_scopes[node.value].valid()) {
        return std::nullopt;
    }
    return node_scopes[node.value];
}

std::optional<BoundReferenceKind> BindingResult::reference_for(
    const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_references.size()) {
        return std::nullopt;
    }
    return node_references[node.value];
}

std::optional<ClassId> BindingResult::class_for(const NodeId node) const noexcept {
    const bool foreign_arena = tree && node.arena != 0U &&
                               tree->root().arena != 0U &&
                               node.arena != tree->root().arena;
    if (!node.valid() || foreign_arena || node.value >= node_classes.size() ||
        !node_classes[node.value].valid()) {
        return std::nullopt;
    }
    return node_classes[node.value];
}

BindingResult bind(std::shared_ptr<const SyntaxTree> tree) {
    return Binder{std::move(tree)}.run();
}

} // namespace tsc::frontend
