#include <tsc/frontend/binder.hpp>
#include <tsc/frontend/lowering.hpp>
#include <tsc/frontend/parser.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tsc::frontend;

void check(const bool condition, const std::string_view expression, const int line) {
    if (!condition) {
        throw std::runtime_error("check failed at line " + std::to_string(line) +
                                 ": " + std::string{expression});
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

[[nodiscard]] std::shared_ptr<SyntaxTree> parse_shared(std::string source) {
    auto tree = std::make_shared<SyntaxTree>(parse(std::move(source), "binder-test.ts"));
    if (tree->has_errors()) {
        throw std::runtime_error(format_diagnostic(tree->source(),
                                                   tree->diagnostics().front()));
    }
    return tree;
}

[[nodiscard]] NodeId node_id(const std::size_t index) {
    CHECK(index < NodeId::invalid_value);
    return NodeId{static_cast<std::uint32_t>(index)};
}

[[nodiscard]] NodeId named_node(const SyntaxTree& tree,
                                const SyntaxKind kind,
                                const std::string_view name) {
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const auto& node = nodes[index];
        if (node.kind != kind) {
            continue;
        }
        auto name_node = node.child(ChildRole::name);
        if (!name_node) {
            name_node = node.child(ChildRole::binding);
        }
        if (name_node && tree.node(*name_node).text == name) {
            return node_id(index);
        }
    }
    throw std::runtime_error("named syntax node was not found");
}

[[nodiscard]] NodeId first_node(const SyntaxTree& tree, const SyntaxKind kind) {
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == kind) {
            return node_id(index);
        }
    }
    throw std::runtime_error("syntax node was not found");
}

[[nodiscard]] NodeId spelled_node(const SyntaxTree& tree,
                                  const SyntaxKind kind,
                                  const std::string_view spelling) {
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == kind &&
            tree.source().slice(nodes[index].span) == spelling) {
            return node_id(index);
        }
    }
    throw std::runtime_error("spelled syntax node was not found");
}

[[nodiscard]] std::vector<NodeId> nodes_of_kind(const SyntaxTree& tree,
                                                const SyntaxKind kind) {
    std::vector<NodeId> result;
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == kind) {
            result.push_back(node_id(index));
        }
    }
    return result;
}

[[nodiscard]] std::vector<NodeId> identifiers_named(const SyntaxTree& tree,
                                                    const std::string_view name) {
    std::vector<NodeId> result;
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == SyntaxKind::identifier &&
            nodes[index].text == name) {
            result.push_back(node_id(index));
        }
    }
    return result;
}

[[nodiscard]] NodeId named_function_expression(const SyntaxTree& tree,
                                               const std::string_view name) {
    for (const auto node : nodes_of_kind(tree, SyntaxKind::function_expression)) {
        const auto binding = tree.node(node).child(ChildRole::name);
        if (binding && tree.node(*binding).text == name) {
            return node;
        }
    }
    throw std::runtime_error("named function expression was not found");
}

[[nodiscard]] const BoundSymbol& symbol_named(const BindingResult& binding,
                                              const std::string_view name,
                                              const DeclarationKind declaration_kind) {
    const auto found = std::find_if(
        binding.symbols.begin(), binding.symbols.end(),
        [name, declaration_kind](const BoundSymbol& symbol) {
            return symbol.name == name &&
                   symbol.declaration_kind == declaration_kind;
        });
    if (found == binding.symbols.end()) {
        throw std::runtime_error("bound symbol was not found");
    }
    return *found;
}

[[nodiscard]] std::size_t count_identifier_bindings(const BindingResult& binding,
                                                    const std::string_view name,
                                                    const SymbolId symbol) {
    std::size_t result = 0U;
    for (const auto node : identifiers_named(*binding.tree, name)) {
        const auto resolved = binding.symbol_for(node);
        if (resolved && *resolved == symbol) {
            ++result;
        }
    }
    return result;
}

[[nodiscard]] std::size_t count_unresolved_identifiers(const BindingResult& binding,
                                                       const std::string_view name) {
    std::size_t result = 0U;
    for (const auto node : identifiers_named(*binding.tree, name)) {
        if (!binding.symbol_for(node)) {
            ++result;
        }
    }
    return result;
}

[[nodiscard]] std::size_t count_diagnostic(const std::vector<Diagnostic>& diagnostics,
                                           const DiagnosticCode code) {
    return static_cast<std::size_t>(std::count_if(
        diagnostics.begin(), diagnostics.end(), [code](const Diagnostic& diagnostic) {
            return diagnostic.code == code;
        }));
}

[[nodiscard]] BoundReferenceKind reference_kind(const BindingResult& binding,
                                                const NodeId node) {
    const auto result = binding.reference_for(node);
    CHECK(result.has_value());
    return *result;
}

[[nodiscard]] const BoundFunction& named_function(const BindingResult& binding,
                                                  const std::string_view name) {
    const auto node = named_node(*binding.tree, SyntaxKind::function_declaration, name);
    const auto function = binding.function_for(node);
    CHECK(function.has_value());
    return binding.functions[function->value];
}

void test_hoisting_recursion_and_defaults() {
    auto tree = parse_shared(R"TS(
        factorial(4);
        let seed = 1;
        function factorial(n: number = seed): number {
            if (n <= 1) return 1;
            return n * factorial(n - 1);
        }
    )TS");
    auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(binding.functions.size() == 2U);
    CHECK(binding.functions[0].hoisted_function_declarations.size() == 1U);

    const auto& factorial = named_function(binding, "factorial");
    CHECK(factorial.parameters.size() == 1U);
    CHECK(factorial.captures.size() == 2U);
    for (const auto& capture : factorial.captures) {
        CHECK(capture.from_local);
        CHECK(binding.symbols[capture.symbol.value].name == "seed" ||
              binding.symbols[capture.symbol.value].name == "factorial");
    }

    const auto& hoisted = binding.functions[0].hoisted_function_declarations.front();
    CHECK(hoisted.function == factorial.id);
    CHECK(binding.symbols[hoisted.symbol.value].name == "factorial");
}

void test_transitive_closure_captures() {
    auto tree = parse_shared(R"TS(
        function outer() {
            let value = 7;
            function middle() {
                function inner() { return value; }
                return inner;
            }
            return middle;
        }
    )TS");
    auto binding = bind(tree);
    CHECK(!binding.has_errors());
    const auto& middle = named_function(binding, "middle");
    const auto& inner = named_function(binding, "inner");
    CHECK(middle.captures.size() == 1U);
    CHECK(inner.captures.size() == 1U);
    CHECK(middle.captures[0].from_local);
    CHECK(!inner.captures[0].from_local);
    CHECK(inner.captures[0].index == 0U);
    CHECK(middle.captures[0].symbol == inner.captures[0].symbol);
    CHECK(binding.symbols[inner.captures[0].symbol.value].name == "value");
}

void test_var_hoisting_shadowing_and_builtins() {
    auto tree = parse_shared(R"TS(
        undefined; NaN; Infinity;
        let value = 1;
        function use() {
            before = 2;
            if (true) { var before; }
            { let value = before; value; }
            return value;
        }
        { let undefined = 3; undefined; }
    )TS");
    auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto& use = named_function(binding, "use");
    const auto before = std::find_if(
        binding.symbols.begin(), binding.symbols.end(),
        [function = use.id](const BoundSymbol& symbol) {
            return symbol.function == function && symbol.name == "before";
        });
    CHECK(before != binding.symbols.end());
    CHECK(before->hoisted);

    const auto undefined_count = static_cast<std::size_t>(std::count_if(
        binding.symbols.begin(), binding.symbols.end(), [](const BoundSymbol& symbol) {
            return symbol.name == "undefined";
        }));
    CHECK(undefined_count == 2U);
}

void test_semantic_diagnostics() {
    auto tree = parse_shared(R"TS(
        let duplicate = 1;
        const duplicate = 2;
        const fixed = 1;
        fixed = 2;
        fixed++;
        ++fixed;
        missing;
    )TS");
    auto binding = bind(tree);
    CHECK(binding.has_errors());
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::duplicate_lexical_declaration) == 1U);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::assignment_to_const) == 3U);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 1U);

    auto hoist_conflicts = bind(parse_shared(R"TS(
        function blockConflict() {
            { let value = 1; { var value = 2; } }
        }
        function loopConflict() {
            for (let index = 0; index < 1; index++) { var index = 9; }
        }
        function functionConflict() {
            { let same = 1; function same() { return 2; } }
        }
    )TS"));
    CHECK(count_diagnostic(hoist_conflicts.diagnostics,
                           DiagnosticCode::duplicate_lexical_declaration) == 3U);
}

void test_loop_labels() {
    auto valid_tree = parse_shared(R"TS(
        outer: while (true) {
            continue outer;
            break outer;
        }
    )TS");
    auto valid = bind(valid_tree);
    CHECK(!valid.has_errors());

    auto invalid_tree = parse_shared(R"TS(
        break;
        continue;
        label: { continue label; }
        break absent;
    )TS");
    auto invalid = bind(invalid_tree);
    CHECK(invalid.has_errors());
    CHECK(count_diagnostic(invalid.diagnostics,
                           DiagnosticCode::invalid_break_statement) == 2U);
    CHECK(count_diagnostic(invalid.diagnostics,
                           DiagnosticCode::invalid_continue_statement) == 2U);
}

void test_binding_initialization_metadata() {
    auto tree = parse_shared(R"TS(
        let lexical = lexical;
        const fixed = 2;
        var legacy = 3;
        function declared(parameter: number) { return parameter; }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto& lexical = symbol_named(binding, "lexical", DeclarationKind::let);
    const auto& fixed =
        symbol_named(binding, "fixed", DeclarationKind::const_declaration);
    const auto& legacy = symbol_named(binding, "legacy", DeclarationKind::var);
    const auto& declared =
        symbol_named(binding, "declared", DeclarationKind::function);
    const auto& parameter =
        symbol_named(binding, "parameter", DeclarationKind::parameter);
    const auto& undefined =
        symbol_named(binding, "undefined", DeclarationKind::builtin);

    CHECK(lexical.initialization == BindingInitialization::let_uninitialized);
    CHECK(!lexical.is_const);
    CHECK(!lexical.hoisted);
    CHECK(fixed.initialization == BindingInitialization::const_uninitialized);
    CHECK(fixed.is_const);
    CHECK(!fixed.hoisted);
    CHECK(legacy.initialization == BindingInitialization::var_undefined);
    CHECK(!legacy.is_const);
    CHECK(legacy.hoisted);
    CHECK(declared.initialization == BindingInitialization::hoisted_function);
    CHECK(declared.hoisted);
    CHECK(parameter.initialization == BindingInitialization::parameter);
    CHECK(!parameter.hoisted);
    CHECK(undefined.initialization == BindingInitialization::builtin);

    CHECK(identifiers_named(*tree, "lexical").size() == 2U);
    CHECK(count_identifier_bindings(binding, "lexical", lexical.id) == 2U);
}

void test_scope_activation_and_per_iteration_metadata() {
    auto tree = parse_shared(R"TS(
        { let blockValue = 1; }
        for (let index = 0; index < 2; index++) {
            let bodyValue = index;
        }
        for (const fixed = 0; fixed < 1;) {
            break;
        }
        try { throw 1; } catch (caught) { caught; }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    std::size_t source_scopes = 0U;
    std::size_t block_scopes = 0U;
    std::size_t loop_scopes = 0U;
    std::size_t catch_scopes = 0U;
    std::size_t let_iterations = 0U;
    std::size_t const_iterations = 0U;

    for (const auto& scope : binding.scopes) {
        if (scope.owner.valid()) {
            const auto mapped = binding.scope_for(scope.owner);
            CHECK(mapped.has_value());
            CHECK(*mapped == scope.id);
        }
        if (scope.kind == ScopeKind::source) {
            ++source_scopes;
            CHECK(scope.activation == ScopeActivation::frame_entry);
        } else if (scope.kind == ScopeKind::block) {
            ++block_scopes;
            CHECK(scope.activation == ScopeActivation::block_entry);
            CHECK(!scope.per_iteration);
        } else if (scope.kind == ScopeKind::loop) {
            ++loop_scopes;
            CHECK(scope.activation == ScopeActivation::loop_entry);
            CHECK(scope.per_iteration);
            CHECK(scope.per_iteration_symbols.size() == 1U);
            const auto symbol = scope.per_iteration_symbols.front();
            CHECK(std::find(scope.symbols.begin(), scope.symbols.end(), symbol) !=
                  scope.symbols.end());
            const auto initialization = binding.symbols[symbol.value].initialization;
            if (initialization == BindingInitialization::let_uninitialized) {
                ++let_iterations;
            } else if (initialization ==
                       BindingInitialization::const_uninitialized) {
                ++const_iterations;
            }
        } else if (scope.kind == ScopeKind::catch_clause) {
            ++catch_scopes;
            CHECK(scope.activation == ScopeActivation::catch_entry);
            CHECK(!scope.per_iteration);
            CHECK(scope.symbols.size() == 1U);
            CHECK(binding.symbols[scope.symbols.front().value].initialization ==
                  BindingInitialization::catch_parameter);
        }
    }

    CHECK(source_scopes == 1U);
    CHECK(block_scopes >= 5U);
    CHECK(loop_scopes == 2U);
    CHECK(catch_scopes == 1U);
    CHECK(let_iterations == 1U);
    CHECK(const_iterations == 1U);
}

void test_named_function_self_resolution_and_shadowing() {
    constexpr std::string_view source = R"TS(
        const recurse = function inner(n: number): number {
            return n <= 0 ? 1 : inner(n - 1);
        };
        inner;
        const shadow = function hidden(hidden: number): number {
            return hidden;
        };
    )TS";
    auto tree = parse_shared(std::string{source});
    const auto binding = bind(tree);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 1U);

    const auto recursive_node = named_function_expression(*tree, "inner");
    const auto recursive_id = binding.function_for(recursive_node);
    CHECK(recursive_id.has_value());
    const auto& recursive = binding.functions[recursive_id->value];
    CHECK(recursive.self_symbol.valid());
    CHECK(recursive.name_scope.valid());
    CHECK(binding.scopes[recursive.name_scope.value].kind ==
          ScopeKind::function_name);
    CHECK(binding.scopes[recursive.name_scope.value].activation ==
          ScopeActivation::frame_entry);
    CHECK(binding.scopes[recursive.scope.value].parent == recursive.name_scope);
    const auto& self = binding.symbols[recursive.self_symbol.value];
    CHECK(self.initialization == BindingInitialization::named_function_self);
    CHECK(self.is_const);
    CHECK(count_identifier_bindings(binding, "inner", self.id) == 2U);
    CHECK(count_unresolved_identifiers(binding, "inner") == 1U);
    CHECK(recursive.captures.empty());

    const auto outside = source.rfind("inner;");
    CHECK(outside != std::string_view::npos);
    const auto unknown = std::find_if(
        binding.diagnostics.begin(), binding.diagnostics.end(),
        [](const Diagnostic& diagnostic) {
            return diagnostic.code == DiagnosticCode::unknown_identifier;
        });
    CHECK(unknown != binding.diagnostics.end());
    CHECK(unknown->span.begin == outside);
    CHECK(unknown->span.end == outside + std::string_view{"inner"}.size());

    const auto shadow_node = named_function_expression(*tree, "hidden");
    const auto shadow_id = binding.function_for(shadow_node);
    CHECK(shadow_id.has_value());
    const auto& shadow = binding.functions[shadow_id->value];
    CHECK(shadow.self_symbol.valid());
    CHECK(shadow.parameters.size() == 1U);
    const auto self_symbol = shadow.self_symbol;
    const auto parameter_symbol = shadow.parameters.front();
    CHECK(binding.symbols[parameter_symbol.value].initialization ==
          BindingInitialization::parameter);
    CHECK(count_identifier_bindings(binding, "hidden", self_symbol) == 1U);
    CHECK(count_identifier_bindings(binding, "hidden", parameter_symbol) == 2U);
    CHECK(shadow.captures.empty());
}

void test_catch_scope_capture_and_shadowing() {
    auto tree = parse_shared(R"TS(
        let caught = 1;
        let saved;
        try { throw 2; } catch (caught) {
            saved = function () { return caught; };
        }
        caught;
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto& outer = symbol_named(binding, "caught", DeclarationKind::let);
    const auto& caught =
        symbol_named(binding, "caught", DeclarationKind::catch_parameter);
    CHECK(outer.id != caught.id);
    CHECK(caught.kind == SymbolKind::catch_parameter);
    CHECK(caught.initialization == BindingInitialization::catch_parameter);
    CHECK(binding.scopes[caught.scope.value].kind == ScopeKind::catch_clause);
    CHECK(binding.scopes[caught.scope.value].activation ==
          ScopeActivation::catch_entry);
    CHECK(count_identifier_bindings(binding, "caught", outer.id) == 2U);
    CHECK(count_identifier_bindings(binding, "caught", caught.id) == 2U);

    const auto functions = nodes_of_kind(*tree, SyntaxKind::function_expression);
    CHECK(functions.size() == 1U);
    const auto function_id = binding.function_for(functions.front());
    CHECK(function_id.has_value());
    const auto& closure = binding.functions[function_id->value];
    CHECK(closure.captures.size() == 1U);
    CHECK(closure.captures.front().symbol == caught.id);
    CHECK(closure.captures.front().from_local);

    const auto catch_nodes = nodes_of_kind(*tree, SyntaxKind::catch_clause);
    CHECK(catch_nodes.size() == 1U);
    const auto catch_scope = binding.scope_for(catch_nodes.front());
    CHECK(catch_scope.has_value());
    const auto body = tree->node(catch_nodes.front()).child(ChildRole::body);
    CHECK(body.has_value());
    const auto body_scope = binding.scope_for(*body);
    CHECK(body_scope.has_value());
    CHECK(binding.scopes[body_scope->value].parent == *catch_scope);
}

void test_hoisting_through_try_regions() {
    auto tree = parse_shared(R"TS(
        function host() {
            try {
                fromTry();
                var tryValue;
                function fromTry() { return tryValue; }
            } catch (error) {
                fromCatch();
                var catchValue;
                function fromCatch() { return catchValue; }
            } finally {
                fromFinally();
                var finallyValue;
                function fromFinally() { return finallyValue; }
            }
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());
    const auto& host = named_function(binding, "host");
    CHECK(host.hoisted_function_declarations.size() == 3U);

    for (const auto name : {std::string_view{"tryValue"},
                            std::string_view{"catchValue"},
                            std::string_view{"finallyValue"}}) {
        const auto& symbol = symbol_named(binding, name, DeclarationKind::var);
        CHECK(symbol.function == host.id);
        CHECK(symbol.scope == host.scope);
        CHECK(symbol.hoisted);
        CHECK(symbol.initialization == BindingInitialization::var_undefined);
    }

    for (const auto name : {std::string_view{"fromTry"},
                            std::string_view{"fromCatch"},
                            std::string_view{"fromFinally"}}) {
        const auto& symbol = symbol_named(binding, name, DeclarationKind::function);
        CHECK(symbol.function == host.id);
        CHECK(symbol.scope == host.scope);
        CHECK(symbol.hoisted);
        CHECK(symbol.initialization == BindingInitialization::hoisted_function);
        const auto found = std::find_if(
            host.hoisted_function_declarations.begin(),
            host.hoisted_function_declarations.end(),
            [&binding, name](const HoistedFunction& hoisted) {
                return binding.symbols[hoisted.symbol.value].name == name;
            });
        CHECK(found != host.hoisted_function_declarations.end());
    }
}

void test_named_function_expression() {
    auto tree = parse_shared(R"TS(
        const recurse = function self(n: number = 2): number {
            if (n) return self(n - 1);
            return 0;
        };
    )TS");
    auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(binding.functions.size() == 2U);
    const auto& function = binding.functions[1];
    CHECK(function.self_symbol.valid());
    CHECK(binding.symbols[function.self_symbol.value].name == "self");
    CHECK(function.captures.empty());
}

void test_type_erasure_and_identity() {
    auto tree = parse_shared(R"TS(
        interface Shape { value: number }
        type Alias = Shape | null;
        function identity<T>(value: T): T {
            return (value as T satisfies T)!;
        }
        identity<number>(1);
    )TS");
    auto binding = std::make_shared<BindingResult>(bind(tree));
    CHECK(!binding->has_errors());
    const auto lowered = lower(binding);
    CHECK(!lowered.has_errors());

    const auto interface_node = first_node(*tree, SyntaxKind::interface_declaration);
    const auto alias_node = first_node(*tree, SyntaxKind::type_alias_declaration);
    const auto as_node = first_node(*tree, SyntaxKind::as_expression);
    const auto satisfies_node = first_node(*tree, SyntaxKind::satisfies_expression);
    const auto non_null_node = first_node(*tree, SyntaxKind::non_null_expression);
    CHECK(lowered.disposition(interface_node) == NodeDisposition::erased);
    CHECK(lowered.disposition(alias_node) == NodeDisposition::erased);
    CHECK(lowered.disposition(as_node) == NodeDisposition::identity);
    CHECK(lowered.disposition(satisfies_node) == NodeDisposition::identity);
    CHECK(lowered.disposition(non_null_node) == NodeDisposition::identity);

    const auto call = first_node(*tree, SyntaxKind::call_expression);
    const auto type_argument = tree->node(call).child(ChildRole::type_argument);
    CHECK(type_argument.has_value());
    CHECK(lowered.disposition(*type_argument) == NodeDisposition::erased);
}

void test_object_property_binding_and_reference_metadata() {
    constexpr std::string_view source = R"TS(
        const value = 1;
        const key = "dynamic";
        const object = {
            value: missing,
            "text": value,
            3: value,
            value,
            [key]: value
        };
        object.value = 2;
        object[key] += 3;
        object.value++;
        object[key]();
    )TS";
    auto tree = parse_shared(std::string{source});
    const auto binding = bind(tree);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 1U);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::assignment_to_const) == 0U);

    const auto object = first_node(*tree, SyntaxKind::object_literal_expression);
    std::vector<NodeId> properties;
    for (const auto& edge : tree->node(object).children) {
        if (edge.role == ChildRole::property) {
            properties.push_back(edge.node);
        }
    }
    CHECK(properties.size() == 5U);

    const auto static_key = tree->node(properties[0]).child(ChildRole::key);
    CHECK(static_key.has_value());
    CHECK(tree->node(*static_key).kind == SyntaxKind::identifier);
    CHECK(tree->node(*static_key).text == "value");
    CHECK(!binding.symbol_for(*static_key).has_value());
    CHECK(reference_kind(binding, *static_key) == BoundReferenceKind::none);

    const auto shorthand_name =
        tree->node(properties[3]).child(ChildRole::name);
    CHECK(shorthand_name.has_value());
    CHECK(binding.symbol_for(*shorthand_name).has_value());
    CHECK(reference_kind(binding, *shorthand_name) ==
          BoundReferenceKind::binding);

    const auto computed = tree->node(properties[4]).child(ChildRole::key);
    CHECK(computed.has_value());
    CHECK(tree->node(*computed).kind == SyntaxKind::computed_property_name);
    const auto computed_expression =
        tree->node(*computed).child(ChildRole::expression);
    CHECK(computed_expression.has_value());
    CHECK(binding.symbol_for(*computed_expression).has_value());
    CHECK(reference_kind(binding, *computed_expression) ==
          BoundReferenceKind::binding);

    const auto missing_position = source.find("missing");
    CHECK(missing_position != std::string_view::npos);
    const auto unknown = std::find_if(
        binding.diagnostics.begin(), binding.diagnostics.end(),
        [](const Diagnostic& diagnostic) {
            return diagnostic.code == DiagnosticCode::unknown_identifier;
        });
    CHECK(unknown != binding.diagnostics.end());
    CHECK(unknown->span.begin == missing_position);
    CHECK(unknown->span.end == missing_position + std::string_view{"missing"}.size());

    const auto members = nodes_of_kind(*tree, SyntaxKind::member_expression);
    const auto elements = nodes_of_kind(*tree, SyntaxKind::element_access_expression);
    CHECK(members.size() == 2U);
    CHECK(elements.size() == 2U);
    for (const auto member : members) {
        CHECK(reference_kind(binding, member) == BoundReferenceKind::property);
        const auto property = tree->node(member).child(ChildRole::property);
        CHECK(property.has_value());
        CHECK(!binding.symbol_for(*property).has_value());
        CHECK(reference_kind(binding, *property) == BoundReferenceKind::none);
    }
    for (const auto element : elements) {
        CHECK(reference_kind(binding, element) == BoundReferenceKind::property);
    }
}

void test_this_ownership_and_unresolved_typeof_reference() {
    constexpr std::string_view source = R"TS(
        typeof missing;
        missing;
        let value;
        typeof value;
        const object = {
            read: function () {
                const nested = function () { return this; };
                return this.value;
            }
        };
    )TS";
    auto tree = parse_shared(std::string{source});
    const auto binding = bind(tree);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 1U);

    const auto missing_nodes = identifiers_named(*tree, "missing");
    CHECK(missing_nodes.size() == 2U);
    const auto typeof_position = source.find("missing");
    const auto ordinary_position = source.find("missing", typeof_position + 1U);
    CHECK(typeof_position != std::string_view::npos);
    CHECK(ordinary_position != std::string_view::npos);
    NodeId typeof_missing{};
    NodeId ordinary_missing{};
    for (const auto node : missing_nodes) {
        if (tree->node(node).span.begin == typeof_position) {
            typeof_missing = node;
        } else if (tree->node(node).span.begin == ordinary_position) {
            ordinary_missing = node;
        }
    }
    CHECK(typeof_missing.valid());
    CHECK(ordinary_missing.valid());
    CHECK(reference_kind(binding, typeof_missing) ==
          BoundReferenceKind::unresolved_typeof);
    CHECK(reference_kind(binding, ordinary_missing) == BoundReferenceKind::none);
    CHECK(!binding.symbol_for(typeof_missing).has_value());

    const auto value_nodes = identifiers_named(*tree, "value");
    const auto typeof_value = source.find("typeof value");
    CHECK(typeof_value != std::string_view::npos);
    const auto value_use_position = source.find("value", typeof_value);
    const auto value_use = std::find_if(
        value_nodes.begin(), value_nodes.end(),
        [&tree, value_use_position](const NodeId node) {
            return tree->node(node).span.begin == value_use_position;
        });
    CHECK(value_use != value_nodes.end());
    CHECK(binding.symbol_for(*value_use).has_value());
    CHECK(reference_kind(binding, *value_use) == BoundReferenceKind::binding);

    const auto functions = nodes_of_kind(*tree, SyntaxKind::function_expression);
    CHECK(functions.size() == 2U);
    const auto this_nodes = nodes_of_kind(*tree, SyntaxKind::this_expression);
    CHECK(this_nodes.size() == 2U);
    const auto nested_this_position = source.find("this;");
    const auto outer_this_position = source.find("this.value");
    CHECK(nested_this_position != std::string_view::npos);
    CHECK(outer_this_position != std::string_view::npos);
    NodeId nested_this{};
    NodeId outer_this{};
    for (const auto node : this_nodes) {
        if (tree->node(node).span.begin == nested_this_position) {
            nested_this = node;
        } else if (tree->node(node).span.begin == outer_this_position) {
            outer_this = node;
        }
    }
    CHECK(nested_this.valid());
    CHECK(outer_this.valid());
    const auto nested_owner = binding.owner_for(nested_this);
    const auto outer_owner = binding.owner_for(outer_this);
    CHECK(nested_owner.has_value());
    CHECK(outer_owner.has_value());
    CHECK(*nested_owner != *outer_owner);
    CHECK(reference_kind(binding, nested_this) == BoundReferenceKind::none);
    CHECK(reference_kind(binding, outer_this) == BoundReferenceKind::none);
}

void test_new_and_instanceof_binding_order() {
    auto tree = parse_shared(R"TS(
        function outer() {
            const Constructor = function () {};
            const first = 1;
            const second = 2;
            return function build() {
                return (new Constructor<MissingType>(first, second))
                    instanceof Constructor;
            };
        }
        function compareOuter() {
            const candidate = {};
            const RightConstructor = function () {};
            return function compare() {
                return candidate instanceof RightConstructor;
            };
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto build_node = named_function_expression(*tree, "build");
    const auto build_id = binding.function_for(build_node);
    CHECK(build_id.has_value());
    const auto& build = binding.functions[build_id->value];
    CHECK(build.captures.size() == 3U);
    CHECK(binding.symbols[build.captures[0].symbol.value].name == "Constructor");
    CHECK(binding.symbols[build.captures[1].symbol.value].name == "first");
    CHECK(binding.symbols[build.captures[2].symbol.value].name == "second");

    const auto construct = first_node(*tree, SyntaxKind::new_expression);
    const auto construct_callee = tree->node(construct).child(ChildRole::callee);
    CHECK(construct_callee.has_value());
    CHECK(reference_kind(binding, *construct_callee) ==
          BoundReferenceKind::binding);
    CHECK(binding.symbol_for(*construct_callee).has_value());
    CHECK(binding.symbols[binding.symbol_for(*construct_callee)->value].name ==
          "Constructor");

    std::vector<std::string> argument_names;
    for (const auto& edge : tree->node(construct).children) {
        if (edge.role == ChildRole::argument) {
            CHECK(reference_kind(binding, edge.node) ==
                  BoundReferenceKind::binding);
            CHECK(binding.symbol_for(edge.node).has_value());
            argument_names.push_back(
                binding.symbols[binding.symbol_for(edge.node)->value].name);
        }
    }
    CHECK(argument_names == std::vector<std::string>({"first", "second"}));

    const auto instance_of = first_node(*tree, SyntaxKind::binary_expression);
    CHECK(tree->node(instance_of).operator_token ==
          TokenKind::instanceof_keyword);
    const auto left = tree->node(instance_of).child(ChildRole::left);
    const auto right = tree->node(instance_of).child(ChildRole::right);
    CHECK(left.has_value());
    CHECK(right.has_value());
    CHECK(binding.owner_for(*left).has_value());
    CHECK(binding.symbol_for(*right).has_value());
    CHECK(binding.symbols[binding.symbol_for(*right)->value].name ==
          "Constructor");

    const auto compare_node = named_function_expression(*tree, "compare");
    const auto compare_id = binding.function_for(compare_node);
    CHECK(compare_id.has_value());
    const auto& compare = binding.functions[compare_id->value];
    CHECK(compare.captures.size() == 2U);
    CHECK(binding.symbols[compare.captures[0].symbol.value].name == "candidate");
    CHECK(binding.symbols[compare.captures[1].symbol.value].name ==
          "RightConstructor");
}

void test_new_tdz_property_reference_and_opaque_boundaries() {
    auto tree = parse_shared(R"TS(
        {
            const instance = new Later();
            const Later = function () {};
            instance instanceof Later;
        }
        const registry = { Later: function () {} };
        const key = "Later";
        new registry.Later();
        new registry[key]();
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto& later_symbol =
        symbol_named(binding, "Later", DeclarationKind::const_declaration);
    const auto tdz_construct =
        spelled_node(*tree, SyntaxKind::new_expression, "new Later()");
    const auto tdz_callee = tree->node(tdz_construct).child(ChildRole::callee);
    CHECK(tdz_callee.has_value());
    CHECK(binding.symbol_for(*tdz_callee).has_value());
    CHECK(*binding.symbol_for(*tdz_callee) == later_symbol.id);

    const auto property_construct = spelled_node(
        *tree, SyntaxKind::new_expression, "new registry.Later()");
    const auto property_callee =
        tree->node(property_construct).child(ChildRole::callee);
    CHECK(property_callee.has_value());
    CHECK(tree->node(*property_callee).kind == SyntaxKind::member_expression);
    CHECK(reference_kind(binding, *property_callee) ==
          BoundReferenceKind::property);

    const auto element_construct = spelled_node(
        *tree, SyntaxKind::new_expression, "new registry[key]()");
    const auto element_callee =
        tree->node(element_construct).child(ChildRole::callee);
    CHECK(element_callee.has_value());
    CHECK(tree->node(*element_callee).kind ==
          SyntaxKind::element_access_expression);
    CHECK(reference_kind(binding, *element_callee) ==
          BoundReferenceKind::property);
    const auto key_expression =
        tree->node(*element_callee).child(ChildRole::index);
    CHECK(key_expression.has_value());
    CHECK(reference_kind(binding, *key_expression) ==
          BoundReferenceKind::binding);

    auto opaque_tree = parse_shared(R"TS(
        class Opaque extends (() => missingBase) { method() { missingClass; } }
        new.target + missingMeta;
        super.method(missingSuper);
    )TS");
    auto opaque_binding = std::make_shared<BindingResult>(bind(opaque_tree));
    CHECK(!opaque_binding->has_errors());
    CHECK(count_diagnostic(opaque_binding->diagnostics,
                           DiagnosticCode::unknown_identifier) == 0U);
    const auto opaque_lowering = lower(opaque_binding);
    CHECK(count_diagnostic(opaque_lowering.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 3U);
}

void test_base_class_binding_metadata_and_scopes() {
    auto tree = parse_shared(R"TS(
        let outer = 1;
        function Ordinary() {}
        class Box<T> implements Shape {
            constructor(value: number = outer) { this.value = value; }
            read<U>(): number { return this.value + outer; }
            static create(value: number) { return new Box<number>(value); }
        }
        const Expression = class Inner {
            identity() { return Inner; }
        };
        typeof Inner;
        class RuntimeImmutable {
            static replace() { RuntimeImmutable = 1; }
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::assignment_to_const) == 0U);
    CHECK(binding.classes.size() == 3U);
    CHECK(binding.functions[0].flavor == FunctionFlavor::script);
    CHECK(binding.functions[0].constructor_kind == ConstructorKind::none);
    CHECK(named_function(binding, "Ordinary").flavor ==
          FunctionFlavor::ordinary_constructor);
    CHECK(named_function(binding, "Ordinary").constructor_kind ==
          ConstructorKind::base);

    const auto box_node = named_node(*tree, SyntaxKind::class_declaration, "Box");
    const auto box_id = binding.class_for(box_node);
    CHECK(box_id.has_value());
    const auto& box = binding.classes[box_id->value];
    CHECK(box.outer_symbol.valid());
    CHECK(box.self_symbol.valid());
    CHECK(box.outer_symbol != box.self_symbol);
    CHECK(box.name_scope.valid());
    CHECK(!box.has_default_constructor);
    CHECK(box.constructor_function.valid());
    CHECK(box.methods.size() == 2U);
    CHECK(box.methods[0].property_name == "read");
    CHECK(box.methods[0].target == ClassMethodTarget::instance);
    CHECK(box.methods[1].property_name == "create");
    CHECK(box.methods[1].target == ClassMethodTarget::static_method);

    const auto& outer_symbol = binding.symbols[box.outer_symbol.value];
    const auto& self_symbol = binding.symbols[box.self_symbol.value];
    CHECK(outer_symbol.declaration_kind == DeclarationKind::class_declaration);
    CHECK(outer_symbol.initialization ==
          BindingInitialization::class_uninitialized);
    CHECK(!outer_symbol.is_const);
    CHECK(self_symbol.declaration_kind == DeclarationKind::class_self);
    CHECK(self_symbol.initialization ==
          BindingInitialization::class_self_uninitialized);
    CHECK(!self_symbol.is_const);
    CHECK(binding.scopes[box.name_scope.value].kind == ScopeKind::class_name);
    CHECK(binding.scopes[box.name_scope.value].activation ==
          ScopeActivation::class_evaluation);
    CHECK(self_symbol.scope == box.name_scope);

    const auto& constructor =
        binding.functions[box.constructor_function.value];
    CHECK(constructor.flavor == FunctionFlavor::class_constructor);
    CHECK(constructor.constructor_kind == ConstructorKind::base);
    CHECK(constructor.origin == FunctionOrigin::syntax);
    CHECK(constructor.class_owner == box.id);
    for (const auto& method : box.methods) {
        const auto& function = binding.functions[method.function.value];
        CHECK(function.flavor == FunctionFlavor::method);
        CHECK(function.constructor_kind == ConstructorKind::none);
        CHECK(function.origin == FunctionOrigin::syntax);
        CHECK(function.class_owner == box.id);
        CHECK(function.method_target == method.target);
    }

    const auto read_node = named_node(*tree, SyntaxKind::method_declaration,
                                      "read");
    const auto read_name = tree->node(read_node).child(ChildRole::name);
    CHECK(read_name.has_value());
    CHECK(!binding.symbol_for(*read_name).has_value());
    const auto create_node = named_node(*tree, SyntaxKind::method_declaration,
                                        "create");
    const auto create_id = binding.function_for(create_node);
    CHECK(create_id.has_value());
    const auto& create = binding.functions[create_id->value];
    CHECK(std::any_of(create.captures.begin(), create.captures.end(),
                      [&binding, &box](const BoundCapture& capture) {
                          return capture.symbol == box.self_symbol &&
                                 binding.symbols[capture.symbol.value].name ==
                                     "Box";
                      }));

    const auto expression_node = first_node(*tree, SyntaxKind::class_expression);
    const auto expression_id = binding.class_for(expression_node);
    CHECK(expression_id.has_value());
    const auto& expression = binding.classes[expression_id->value];
    CHECK(!expression.outer_symbol.valid());
    CHECK(expression.self_symbol.valid());
    CHECK(expression.has_default_constructor);
    CHECK(binding.functions[expression.constructor_function.value].origin ==
          FunctionOrigin::synthetic_default_constructor);
    CHECK(binding.functions[expression.constructor_function.value].flavor ==
          FunctionFlavor::class_constructor);
    CHECK(binding.functions[expression.constructor_function.value]
              .constructor_kind == ConstructorKind::base);

    bool found_unresolved_inner_typeof = false;
    for (const auto identifier : identifiers_named(*tree, "Inner")) {
        const auto reference = binding.reference_for(identifier);
        if (reference && *reference == BoundReferenceKind::unresolved_typeof) {
            found_unresolved_inner_typeof = true;
        }
    }
    CHECK(found_unresolved_inner_typeof);
}

void test_class_outer_tdz_and_per_iteration_captures() {
    auto tree = parse_shared(R"TS(
        typeof Later;
        Later;
        class Later {}
        Later = 1;
        for (let index = 0; index < 2; index++) {
            const Current = class {
                value() { return index; }
            };
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());

    const auto& later =
        symbol_named(binding, "Later", DeclarationKind::class_declaration);
    CHECK(later.initialization == BindingInitialization::class_uninitialized);
    CHECK(!later.is_const);
    CHECK(count_identifier_bindings(binding, "Later", later.id) == 4U);
    for (const auto identifier : identifiers_named(*tree, "Later")) {
        const auto reference = binding.reference_for(identifier);
        if (reference) {
            CHECK(*reference != BoundReferenceKind::unresolved_typeof);
        }
    }

    const auto class_expression = first_node(*tree, SyntaxKind::class_expression);
    const auto class_id = binding.class_for(class_expression);
    CHECK(class_id.has_value());
    const auto& loop_class = binding.classes[class_id->value];
    CHECK(loop_class.methods.size() == 1U);
    const auto& method =
        binding.functions[loop_class.methods.front().function.value];
    CHECK(method.captures.size() == 1U);
    const auto captured = method.captures.front().symbol;
    CHECK(binding.symbols[captured.value].name == "index");
    CHECK(binding.scopes[binding.symbols[captured.value].scope.value].kind ==
          ScopeKind::loop);
}

void test_inheritance_super_and_new_target_binding_metadata() {
    constexpr std::string_view source = R"TS(
        let outer = function () {};
        class Base {}
        class Derived<T> extends outer {
            constructor(value = new.target) {
                super(value);
                super.value = value;
                return super["read"]();
            }
            method(key: string) {
                super[key]++;
                return new.target;
            }
            static staticMethod() { return super.value; }
        }
        const Expression = class Inner extends Inner {};
        class Self extends Self {}
        function wrapper() {
            const Captured = class extends outer {};
            return Captured;
        }
        class InvalidBase {
            constructor() { super(missingSuperArgument); }
        }
        class Nested extends Base {
            method() {
                return function inner() { return super[missingNested]; };
            }
        }
        new.target + missingTop;
    )TS";
    auto tree = parse_shared(std::string{source});
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 0U);

    const auto base_node = named_node(*tree, SyntaxKind::class_declaration,
                                      "Base");
    const auto derived_node = named_node(*tree, SyntaxKind::class_declaration,
                                         "Derived");
    const auto base_id = binding.class_for(base_node);
    const auto derived_id = binding.class_for(derived_node);
    CHECK(base_id.has_value());
    CHECK(derived_id.has_value());
    const auto& base = binding.classes[base_id->value];
    const auto& derived = binding.classes[derived_id->value];
    CHECK(!base.heritage_expression.valid());
    CHECK(derived.heritage_expression.valid());
    CHECK(tree->source().slice(tree->node(derived.heritage_expression).span) ==
          "outer");
    CHECK(binding.functions[base.constructor_function.value].constructor_kind ==
          ConstructorKind::base);
    CHECK(binding.functions[derived.constructor_function.value]
              .constructor_kind == ConstructorKind::derived);
    for (const auto& method : derived.methods) {
        CHECK(binding.functions[method.function.value].constructor_kind ==
              ConstructorKind::none);
    }

    const auto super_call = spelled_node(*tree, SyntaxKind::call_expression,
                                         "super(value)");
    CHECK(reference_kind(binding, super_call) ==
          BoundReferenceKind::super_constructor);
    const auto invalid_super = spelled_node(
        *tree, SyntaxKind::call_expression, "super(missingSuperArgument)");
    CHECK(reference_kind(binding, invalid_super) == BoundReferenceKind::none);

    std::size_t super_properties = 0U;
    for (const auto kind : {SyntaxKind::member_expression,
                            SyntaxKind::element_access_expression}) {
        for (const auto node : nodes_of_kind(*tree, kind)) {
            const auto object = tree->node(node).child(ChildRole::object);
            if (!object ||
                tree->node(*object).kind != SyntaxKind::super_expression) {
                continue;
            }
            const auto reference = reference_kind(binding, node);
            if (tree->source().slice(tree->node(node).span) ==
                "super[missingNested]") {
                CHECK(reference == BoundReferenceKind::none);
            } else {
                CHECK(reference == BoundReferenceKind::super_property);
                ++super_properties;
            }
        }
    }
    CHECK(super_properties == 4U);

    const auto expression_node = named_node(*tree, SyntaxKind::class_expression,
                                            "Inner");
    const auto expression_id = binding.class_for(expression_node);
    CHECK(expression_id.has_value());
    const auto& expression = binding.classes[expression_id->value];
    CHECK(expression.heritage_expression.valid());
    CHECK(binding.symbol_for(expression.heritage_expression).has_value());
    CHECK(*binding.symbol_for(expression.heritage_expression) ==
          expression.self_symbol);
    CHECK(binding.symbols[expression.self_symbol.value].initialization ==
          BindingInitialization::class_self_uninitialized);
    CHECK(binding.functions[expression.constructor_function.value]
              .constructor_kind == ConstructorKind::derived);

    const auto self_node = named_node(*tree, SyntaxKind::class_declaration,
                                      "Self");
    const auto self_id = binding.class_for(self_node);
    CHECK(self_id.has_value());
    const auto& self_class = binding.classes[self_id->value];
    CHECK(self_class.heritage_expression.valid());
    CHECK(self_class.outer_symbol.valid());
    CHECK(self_class.self_symbol.valid());
    CHECK(self_class.outer_symbol != self_class.self_symbol);
    CHECK(binding.symbol_for(self_class.heritage_expression).has_value());
    CHECK(*binding.symbol_for(self_class.heritage_expression) ==
          self_class.self_symbol);

    const auto& wrapper = named_function(binding, "wrapper");
    CHECK(std::any_of(wrapper.captures.begin(), wrapper.captures.end(),
                      [&binding](const BoundCapture& capture) {
                          return binding.symbols[capture.symbol.value].name ==
                                 "outer";
                      }));

    std::size_t valid_new_targets = 0U;
    std::size_t invalid_new_targets = 0U;
    for (const auto meta :
         nodes_of_kind(*tree, SyntaxKind::meta_property_expression)) {
        const auto reference = reference_kind(binding, meta);
        const auto owner = binding.owner_for(meta);
        if (reference == BoundReferenceKind::new_target) {
            CHECK(owner.has_value());
            CHECK(binding.functions[owner->value].flavor !=
                  FunctionFlavor::script);
            ++valid_new_targets;
        } else {
            CHECK(reference == BoundReferenceKind::none);
            if (owner) {
                CHECK(binding.functions[owner->value].flavor ==
                      FunctionFlavor::script);
            }
            ++invalid_new_targets;
        }
    }
    CHECK(valid_new_targets == 2U);
    CHECK(invalid_new_targets == 1U);
    CHECK(count_unresolved_identifiers(binding, "missingSuperArgument") == 1U);
    CHECK(count_unresolved_identifiers(binding, "missingNested") == 1U);
    CHECK(count_unresolved_identifiers(binding, "missingTop") == 1U);
}

void test_class_constructor_property_name_classification() {
    auto tree = parse_shared(R"TS(
        class Names {
            static constructor() { return this; }
            "constructor"(value: number) { this.value = value; }
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(binding.classes.size() == 1U);
    const auto& bound_class = binding.classes.front();
    CHECK(!bound_class.has_default_constructor);
    CHECK(bound_class.constructor_function.valid());
    CHECK(binding.functions[bound_class.constructor_function.value].flavor ==
          FunctionFlavor::class_constructor);
    CHECK(bound_class.methods.size() == 1U);
    CHECK(bound_class.methods.front().property_name == "constructor");
    CHECK(bound_class.methods.front().target ==
          ClassMethodTarget::static_method);
    CHECK(binding.functions[bound_class.methods.front().function.value].flavor ==
          FunctionFlavor::method);
}

void test_class_invalid_elements_are_opaque_and_semantic_errors_stable() {
    auto tree = parse_shared(R"TS(
        class Broken {
            constructor() {}
            constructor() { missingDuplicate; }
            static "prototype"() { missingReserved; }
            [missingComputed]() { missingComputedBody; }
            field = missingField;
            get value() { return missingGetter; }
            method(public value: number) { missingParameter; }
        }
    )TS");
    const auto binding = bind(tree);
    CHECK(binding.has_errors());
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::duplicate_class_constructor) == 1U);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::invalid_static_class_prototype) == 1U);
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 0U);

    const auto constructors =
        nodes_of_kind(*tree, SyntaxKind::constructor_declaration);
    CHECK(constructors.size() == 2U);
    const auto duplicate = std::find_if(
        binding.diagnostics.begin(), binding.diagnostics.end(),
        [](const Diagnostic& diagnostic) {
            return diagnostic.code ==
                   DiagnosticCode::duplicate_class_constructor;
        });
    CHECK(duplicate != binding.diagnostics.end());
    CHECK(duplicate->span.begin == tree->node(constructors[1]).span.begin);
    CHECK(duplicate->span.end == tree->node(constructors[1]).span.end);

    const auto prototype = named_node(*tree, SyntaxKind::method_declaration,
                                      "prototype");
    const auto reserved = std::find_if(
        binding.diagnostics.begin(), binding.diagnostics.end(),
        [](const Diagnostic& diagnostic) {
            return diagnostic.code ==
                   DiagnosticCode::invalid_static_class_prototype;
        });
    CHECK(reserved != binding.diagnostics.end());
    CHECK(reserved->span.begin == tree->node(prototype).span.begin);
    CHECK(reserved->span.end == tree->node(prototype).span.end);
}

void test_unsupported_object_members_do_not_cascade_binding_diagnostics() {
    auto tree = parse_shared(R"TS(
        const source = [];
        const object = {
            ...missingSpread,
            method() { missingMethod; },
            get value() { return missingGetter; }
        };
    )TS");
    const auto binding = bind(tree);
    CHECK(!binding.has_errors());
    CHECK(count_diagnostic(binding.diagnostics,
                           DiagnosticCode::unknown_identifier) == 0U);
}

void test_unsupported_is_stable_and_non_cascading() {
    auto tree = parse_shared(R"TS(
        const values = [...missing];
    )TS");
    auto binding = std::make_shared<BindingResult>(bind(tree));
    CHECK(!binding->has_errors());
    auto lowered = lower(binding);
    CHECK(lowered.has_errors());
    CHECK(count_diagnostic(lowered.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 1U);
    const auto array = first_node(*tree, SyntaxKind::array_literal_expression);
    const auto spread = first_node(*tree, SyntaxKind::spread_element);
    CHECK(lowered.disposition(array) == NodeDisposition::executable);
    CHECK(lowered.disposition(spread) == NodeDisposition::unsupported);

    auto operator_tree = parse_shared("const value = missing & 1;");
    auto operator_binding =
        std::make_shared<BindingResult>(bind(operator_tree));
    CHECK(!operator_binding->has_errors());
    auto operator_lowering = lower(operator_binding);
    CHECK(count_diagnostic(operator_lowering.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 1U);

    auto independent_tree = parse_shared("unknown; const value = [...inside];");
    auto independent_binding =
        std::make_shared<BindingResult>(bind(independent_tree));
    CHECK(count_diagnostic(independent_binding->diagnostics,
                           DiagnosticCode::unknown_identifier) == 1U);
    auto independent_lowering = lower(independent_binding);
    CHECK(count_diagnostic(independent_lowering.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 1U);

    auto label_tree = parse_shared("label: { break label; }");
    auto label_binding = std::make_shared<BindingResult>(bind(label_tree));
    CHECK(!label_binding->has_errors());
    auto label_lowering = lower(label_binding);
    CHECK(count_diagnostic(label_lowering.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 1U);

    auto async_tree = parse_shared("async function task() { missing; }");
    auto async_binding = std::make_shared<BindingResult>(bind(async_tree));
    CHECK(!async_binding->has_errors());
    auto async_lowered = lower(async_binding);
    CHECK(count_diagnostic(async_lowered.diagnostics,
                           DiagnosticCode::unsupported_runtime_syntax) == 1U);
}

void run_test(const std::string_view name, void (*const test)()) {
    try {
        test();
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string{name} + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("hoisting_recursion_and_defaults", test_hoisting_recursion_and_defaults);
        run_test("transitive_closure_captures", test_transitive_closure_captures);
        run_test("var_hoisting_shadowing_and_builtins",
                 test_var_hoisting_shadowing_and_builtins);
        run_test("semantic_diagnostics", test_semantic_diagnostics);
        run_test("loop_labels", test_loop_labels);
        run_test("binding_initialization_metadata",
                 test_binding_initialization_metadata);
        run_test("scope_activation_and_per_iteration_metadata",
                 test_scope_activation_and_per_iteration_metadata);
        run_test("named_function_self_resolution_and_shadowing",
                 test_named_function_self_resolution_and_shadowing);
        run_test("catch_scope_capture_and_shadowing",
                 test_catch_scope_capture_and_shadowing);
        run_test("hoisting_through_try_regions",
                 test_hoisting_through_try_regions);
        run_test("named_function_expression", test_named_function_expression);
        run_test("type_erasure_and_identity", test_type_erasure_and_identity);
        run_test("object_property_binding_and_reference_metadata",
                 test_object_property_binding_and_reference_metadata);
        run_test("this_ownership_and_unresolved_typeof_reference",
                 test_this_ownership_and_unresolved_typeof_reference);
        run_test("new_and_instanceof_binding_order",
                 test_new_and_instanceof_binding_order);
        run_test("new_tdz_property_reference_and_opaque_boundaries",
                 test_new_tdz_property_reference_and_opaque_boundaries);
        run_test("base_class_binding_metadata_and_scopes",
                 test_base_class_binding_metadata_and_scopes);
        run_test("class_outer_tdz_and_per_iteration_captures",
                 test_class_outer_tdz_and_per_iteration_captures);
        run_test("inheritance_super_and_new_target_binding_metadata",
                 test_inheritance_super_and_new_target_binding_metadata);
        run_test("class_constructor_property_name_classification",
                 test_class_constructor_property_name_classification);
        run_test("class_invalid_elements_are_opaque_and_semantic_errors_stable",
                 test_class_invalid_elements_are_opaque_and_semantic_errors_stable);
        run_test("unsupported_object_members_do_not_cascade_binding_diagnostics",
                 test_unsupported_object_members_do_not_cascade_binding_diagnostics);
        run_test("unsupported_is_stable_and_non_cascading",
                 test_unsupported_is_stable_and_non_cascading);
        std::cout << "all binder tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
