#include <tsc/frontend/binder.hpp>
#include <tsc/frontend/lowering.hpp>
#include <tsc/frontend/parser.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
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

[[nodiscard]] std::string diagnostics_text(
    const SourceText& source,
    const std::span<const Diagnostic> diagnostics) {
    std::string result;
    for (const auto& diagnostic : diagnostics) {
        if (!result.empty()) {
            result.push_back('\n');
        }
        result += format_diagnostic(source, diagnostic);
    }
    return result;
}

[[nodiscard]] std::shared_ptr<BindingResult> bind_source(
    std::string source,
    std::string file_name = "lowering-test.ts") {
    auto tree = std::make_shared<SyntaxTree>(
        parse(std::move(source), std::move(file_name)));
    if (tree->has_errors()) {
        throw std::runtime_error(
            "parse failed:\n" + diagnostics_text(tree->source(), tree->diagnostics()));
    }

    auto binding = std::make_shared<BindingResult>(bind(tree));
    if (binding->has_errors()) {
        throw std::runtime_error(
            "binding failed:\n" +
            diagnostics_text(tree->source(),
                             std::span<const Diagnostic>{binding->diagnostics}));
    }
    return binding;
}

[[nodiscard]] LoweringResult lower_source(
    std::string source,
    std::string file_name = "lowering-test.ts") {
    return lower(bind_source(std::move(source), std::move(file_name)));
}

[[nodiscard]] NodeId node_id(const SyntaxTree& tree, const std::size_t index) {
    CHECK(index < NodeId::invalid_value);
    return NodeId{static_cast<std::uint32_t>(index), tree.root().arena};
}

[[nodiscard]] std::vector<NodeId> nodes_of_kind(const SyntaxTree& tree,
                                                const SyntaxKind kind) {
    std::vector<NodeId> result;
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == kind) {
            result.push_back(node_id(tree, index));
        }
    }
    return result;
}

[[nodiscard]] NodeId first_node(const SyntaxTree& tree, const SyntaxKind kind) {
    const auto nodes = nodes_of_kind(tree, kind);
    if (nodes.empty()) {
        throw std::runtime_error("syntax node was not found");
    }
    return nodes.front();
}

void check_disposition(const LoweringResult& lowering,
                       const NodeId node,
                       const NodeDisposition expected) {
    const auto actual = lowering.disposition(node);
    CHECK(actual.has_value());
    CHECK(*actual == expected);
}

[[nodiscard]] SourceSpan substring_span(const std::string_view source,
                                        const std::string_view text) {
    const auto begin = source.find(text);
    CHECK(begin != std::string_view::npos);
    return {begin, begin + text.size()};
}

void check_single_unsupported_diagnostic(const LoweringResult& lowering,
                                         const SourceSpan expected_span) {
    CHECK(lowering.has_errors());
    CHECK(lowering.diagnostics.size() == 1U);
    const auto& diagnostic = lowering.diagnostics.front();
    CHECK(diagnostic.code == DiagnosticCode::unsupported_runtime_syntax);
    CHECK(diagnostic.severity == DiagnosticSeverity::error);
    CHECK(diagnostic.span.begin == expected_span.begin);
    CHECK(diagnostic.span.end == expected_span.end);
}

void test_named_function_expression_is_executable() {
    constexpr std::string_view source = R"TS(
const factorial = function inner(n: number): number {
    return n <= 1 ? 1 : n * inner(n - 1);
};
)TS";

    const auto lowering = lower_source(std::string{source}, "named-function.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    CHECK(lowering.binding->tree);

    const auto& tree = *lowering.binding->tree;
    const auto functions = nodes_of_kind(tree, SyntaxKind::function_expression);
    CHECK(functions.size() == 1U);
    check_disposition(lowering, functions.front(), NodeDisposition::executable);

    const auto name = tree.node(functions.front()).child(ChildRole::name);
    CHECK(name.has_value());
    CHECK(tree.node(*name).kind == SyntaxKind::identifier);
    CHECK(tree.node(*name).text == "inner");
    check_disposition(lowering, *name, NodeDisposition::executable);

    const auto body = tree.node(functions.front()).child(ChildRole::body);
    CHECK(body.has_value());
    check_disposition(lowering, *body, NodeDisposition::executable);
}

void test_new_and_instanceof_are_executable() {
    constexpr std::string_view source = R"TS(
function Box(value: number) {}
function factory() { return Box; }
function argument() { return 42; }
const registry = { Box: Box };
const key = "Box";
const direct = new Box(argument());
const bare = new Box;
const typed = new Box<number>(argument());
const typedBare = new Box<string>;
const nested = new (factory())(argument());
const member = new registry.Box(argument());
const computed = new registry[key](argument());
direct instanceof Box;
)TS";

    const auto lowering = lower_source(std::string{source}, "construct.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    CHECK(lowering.binding->tree);
    const auto& tree = *lowering.binding->tree;

    const auto constructs = nodes_of_kind(tree, SyntaxKind::new_expression);
    CHECK(constructs.size() == 7U);
    bool found_erased_type_argument = false;
    bool found_member_callee = false;
    bool found_element_callee = false;
    for (const auto construct : constructs) {
        check_disposition(lowering, construct, NodeDisposition::executable);
        const auto callee = tree.node(construct).child(ChildRole::callee);
        CHECK(callee.has_value());
        const auto callee_disposition = lowering.disposition(*callee);
        CHECK(callee_disposition.has_value());
        CHECK(*callee_disposition == NodeDisposition::executable ||
              *callee_disposition == NodeDisposition::identity);
        found_member_callee = found_member_callee ||
                              tree.node(*callee).kind ==
                                  SyntaxKind::member_expression;
        found_element_callee = found_element_callee ||
                               tree.node(*callee).kind ==
                                   SyntaxKind::element_access_expression;
        for (const auto& edge : tree.node(construct).children) {
            if (edge.role == ChildRole::argument) {
                check_disposition(lowering, edge.node,
                                  NodeDisposition::executable);
            } else if (edge.role == ChildRole::type_argument) {
                check_disposition(lowering, edge.node, NodeDisposition::erased);
                found_erased_type_argument = true;
            }
        }
    }
    CHECK(found_erased_type_argument);
    CHECK(found_member_callee);
    CHECK(found_element_callee);

    const auto binaries = nodes_of_kind(tree, SyntaxKind::binary_expression);
    const auto instance_of = std::find_if(
        binaries.begin(), binaries.end(), [&tree](const NodeId node) {
            return tree.node(node).operator_token ==
                   TokenKind::instanceof_keyword;
        });
    CHECK(instance_of != binaries.end());
    check_disposition(lowering, *instance_of, NodeDisposition::executable);
    const auto left = tree.node(*instance_of).child(ChildRole::left);
    const auto right = tree.node(*instance_of).child(ChildRole::right);
    CHECK(left.has_value());
    CHECK(right.has_value());
    check_disposition(lowering, *left, NodeDisposition::executable);
    check_disposition(lowering, *right, NodeDisposition::executable);
}

void test_new_target_class_and_super_are_stable_opaque() {
    const auto check_opaque = [](const std::string_view source,
                                 const std::string_view offending_text,
                                 const SyntaxKind offending_kind) {
        const auto first = lower_source(std::string{source}, "opaque.ts");
        const auto second = lower_source(std::string{source}, "opaque.ts");
        check_single_unsupported_diagnostic(
            first, substring_span(source, offending_text));
        check_single_unsupported_diagnostic(
            second, substring_span(source, offending_text));
        CHECK(first.diagnostics.front().message ==
              second.diagnostics.front().message);
        CHECK(first.binding);
        CHECK(first.binding->diagnostics.empty());
        CHECK(first.binding->tree);
        const auto offending = first_node(*first.binding->tree, offending_kind);
        check_disposition(first, offending, NodeDisposition::unsupported);
    };

    check_opaque("new.target + missingMeta;",
                 "new.target", SyntaxKind::meta_property_expression);
    check_opaque("class Box extends (() => missingBase) { method() { missingClass; } }",
                 "(() => missingBase)", SyntaxKind::arrow_function);
    check_opaque("const Box = class Inner extends (() => missingBase) { method() { missingClass; } };",
                 "(() => missingBase)", SyntaxKind::arrow_function);
    check_opaque("const Box = class extends (() => missingBase) { method() { missingClass; } };",
                 "(() => missingBase)", SyntaxKind::arrow_function);
    check_opaque("super.method(missingSuper);",
                 "super.method(missingSuper)", SyntaxKind::call_expression);
    check_opaque("const arrow = () => missingArrow;",
                 "() => missingArrow", SyntaxKind::arrow_function);
    check_opaque("function* generated() { missingGenerator; }",
                 "function* generated() { missingGenerator; }",
                 SyntaxKind::function_declaration);
}

void test_base_classes_are_executable_and_types_are_erased() {
    constexpr std::string_view source = R"TS(
class Box<T> implements Shape {
    ;
    constructor(value: number = 0) { this.value = value; }
    "read"<U>(): number { return this.value; }
    static 1(value: number) { return value; }
}
const Expression = class Inner {
    value() { return Inner; }
};
)TS";
    const auto lowering = lower_source(std::string{source}, "classes.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    const auto& binding = *lowering.binding;
    const auto& tree = *binding.tree;

    const auto classes = nodes_of_kind(tree, SyntaxKind::class_declaration);
    const auto expressions = nodes_of_kind(tree, SyntaxKind::class_expression);
    CHECK(classes.size() == 1U);
    CHECK(expressions.size() == 1U);
    check_disposition(lowering, classes.front(), NodeDisposition::executable);
    check_disposition(lowering, expressions.front(), NodeDisposition::executable);

    for (const auto body : nodes_of_kind(tree, SyntaxKind::class_body)) {
        check_disposition(lowering, body, NodeDisposition::executable);
    }
    for (const auto constructor :
         nodes_of_kind(tree, SyntaxKind::constructor_declaration)) {
        check_disposition(lowering, constructor, NodeDisposition::executable);
    }
    const auto methods = nodes_of_kind(tree, SyntaxKind::method_declaration);
    CHECK(methods.size() == 3U);
    for (const auto method : methods) {
        check_disposition(lowering, method, NodeDisposition::executable);
    }
    const auto semicolons =
        nodes_of_kind(tree, SyntaxKind::semicolon_class_element);
    CHECK(semicolons.size() == 1U);
    check_disposition(lowering, semicolons.front(), NodeDisposition::erased);
    for (const auto type_parameter :
         nodes_of_kind(tree, SyntaxKind::type_parameter)) {
        check_disposition(lowering, type_parameter, NodeDisposition::erased);
    }
    for (const auto heritage :
         nodes_of_kind(tree, SyntaxKind::heritage_clause)) {
        CHECK(tree.node(heritage).operator_token ==
              TokenKind::implements_keyword);
        check_disposition(lowering, heritage, NodeDisposition::erased);
    }

    const auto box_id = binding.class_for(classes.front());
    CHECK(box_id.has_value());
    const auto& box = binding.classes[box_id->value];
    CHECK(!box.has_default_constructor);
    CHECK(box.methods.size() == 2U);
    CHECK(box.methods[0].property_name == "read");
    CHECK(box.methods[0].target == ClassMethodTarget::instance);
    CHECK(box.methods[1].property_name == "1");
    CHECK(box.methods[1].target == ClassMethodTarget::static_method);
    CHECK(binding.functions[box.constructor_function.value].flavor ==
          FunctionFlavor::class_constructor);
    for (const auto& method : box.methods) {
        CHECK(binding.functions[method.function.value].flavor ==
              FunctionFlavor::method);
    }

    const auto expression_id = binding.class_for(expressions.front());
    CHECK(expression_id.has_value());
    const auto& expression = binding.classes[expression_id->value];
    CHECK(expression.has_default_constructor);
    CHECK(binding.functions[expression.constructor_function.value].origin ==
          FunctionOrigin::synthetic_default_constructor);
}

void test_runtime_heritage_and_derived_metadata_are_executable() {
    constexpr std::string_view source = R"TS(
function selectBase() { return class {}; }
const registry = { Base: class {} };
class Direct extends selectBase() {}
const Member = class extends registry.Base {};
class Generic<T> extends registry.Base<MissingType> implements Shape {}
class NullBase extends null {}
)TS";
    const auto lowering = lower_source(std::string{source}, "heritage.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    const auto& binding = *lowering.binding;
    const auto& tree = *binding.tree;

    std::size_t derived_classes = 0U;
    for (const auto& bound_class : binding.classes) {
        const auto& constructor =
            binding.functions[bound_class.constructor_function.value];
        if (bound_class.heritage_expression.valid()) {
            CHECK(constructor.constructor_kind == ConstructorKind::derived);
            ++derived_classes;
        } else {
            CHECK(constructor.constructor_kind == ConstructorKind::base);
        }
    }
    CHECK(derived_classes == 4U);

    for (const auto heritage :
         nodes_of_kind(tree, SyntaxKind::heritage_clause)) {
        if (tree.node(heritage).operator_token == TokenKind::extends_keyword) {
            check_disposition(lowering, heritage, NodeDisposition::executable);
            const auto expression = tree.node(heritage).child(ChildRole::extends_type);
            CHECK(expression.has_value());
            CHECK(binding.owner_for(*expression).has_value());
        } else {
            CHECK(tree.node(heritage).operator_token ==
                  TokenKind::implements_keyword);
            check_disposition(lowering, heritage, NodeDisposition::erased);
        }
    }

    const auto instantiations =
        nodes_of_kind(tree, SyntaxKind::instantiation_expression);
    CHECK(instantiations.size() == 1U);
    check_disposition(lowering, instantiations.front(), NodeDisposition::identity);
    const auto runtime_base =
        tree.node(instantiations.front()).child(ChildRole::expression);
    const auto erased_type =
        tree.node(instantiations.front()).child(ChildRole::type_argument);
    CHECK(runtime_base.has_value());
    CHECK(erased_type.has_value());
    CHECK(tree.node(*runtime_base).kind == SyntaxKind::member_expression);
    check_disposition(lowering, *runtime_base, NodeDisposition::executable);
    check_disposition(lowering, *erased_type, NodeDisposition::erased);
    CHECK(!binding.symbol_for(*erased_type).has_value());
}

void test_unsupported_class_elements_are_exact_and_non_cascading() {
    constexpr std::string_view source = R"TS(
class Unsupported {
    [missingKey]() { missingComputedBody; }
    field = missingField;
    get item() { return missingGetter; }
    static { missingStaticBlock; }
    async asynchronous() { missingAsyncBody; }
    *generated() { missingGeneratorBody; }
    constructor(public value: number) { missingParameterBody; }
}
)TS";
    const auto first = lower_source(std::string{source}, "class-elements.ts");
    const auto second = lower_source(std::string{source}, "class-elements.ts");
    CHECK(first.has_errors());
    CHECK(first.binding);
    CHECK(first.binding->diagnostics.empty());
    CHECK(first.diagnostics.size() == 7U);
    CHECK(second.diagnostics.size() == first.diagnostics.size());
    const auto& tree = *first.binding->tree;
    const auto body = first_node(tree, SyntaxKind::class_body);

    std::vector<SourceSpan> expected_spans;
    for (const auto& edge : tree.node(body).children) {
        if (edge.role != ChildRole::member) {
            continue;
        }
        expected_spans.push_back(tree.node(edge.node).span);
        check_disposition(first, edge.node, NodeDisposition::unsupported);
    }
    CHECK(expected_spans.size() == first.diagnostics.size());
    for (std::size_t index = 0; index < first.diagnostics.size(); ++index) {
        const auto& diagnostic = first.diagnostics[index];
        CHECK(diagnostic.code == DiagnosticCode::unsupported_runtime_syntax);
        CHECK(std::find_if(expected_spans.begin(), expected_spans.end(),
                           [&diagnostic](const SourceSpan span) {
                               return span.begin == diagnostic.span.begin &&
                                      span.end == diagnostic.span.end;
                           }) != expected_spans.end());
        CHECK(diagnostic.code == second.diagnostics[index].code);
        CHECK(diagnostic.span.begin == second.diagnostics[index].span.begin);
        CHECK(diagnostic.span.end == second.diagnostics[index].span.end);
        CHECK(diagnostic.message == second.diagnostics[index].message);
    }
}

void test_super_and_new_target_inside_class_methods_keep_exact_boundaries() {
    constexpr std::string_view valid_source = R"TS(
class Base {}
class Derived extends Base {
    constructor(value: number = new.target) {
        super(value);
        super.value = value;
    }
    method(key: string) {
        super[key]++;
        return new.target;
    }
    static staticMethod() { return super.value; }
}
function ordinary() { return new.target; }
)TS";
    const auto valid = lower_source(std::string{valid_source}, "class-inner.ts");
    CHECK(!valid.has_errors());
    CHECK(valid.binding);
    const auto& tree = *valid.binding->tree;
    for (const auto meta :
         nodes_of_kind(tree, SyntaxKind::meta_property_expression)) {
        check_disposition(valid, meta, NodeDisposition::executable);
        CHECK(valid.binding->reference_for(meta) ==
              BoundReferenceKind::new_target);
    }
    for (const auto super : nodes_of_kind(tree, SyntaxKind::super_expression)) {
        check_disposition(valid, super, NodeDisposition::executable);
    }
    const auto derived = first_node(tree, SyntaxKind::class_declaration);
    check_disposition(valid, derived, NodeDisposition::executable);

    const auto check_invalid = [](const std::string_view source,
                                  const std::string_view offending,
                                  const SyntaxKind kind) {
        const auto lowering = lower_source(std::string{source}, "invalid-super.ts");
        check_single_unsupported_diagnostic(
            lowering, substring_span(source, offending));
        CHECK(lowering.binding);
        CHECK(lowering.binding->diagnostics.empty());
        const auto node = first_node(*lowering.binding->tree, kind);
        check_disposition(lowering, node, NodeDisposition::unsupported);
    };

    check_invalid("class Base { constructor() { super(missing); } }",
                  "super(missing)", SyntaxKind::call_expression);
    check_invalid(R"TS(
class Base {}
class Derived extends Base {
    method() { return function inner() { return super.value + missing; }; }
}
)TS",
                  "super.value", SyntaxKind::member_expression);
}

void test_try_forms_are_executable() {
    constexpr std::string_view source = R"TS(
try { throw 1; } catch (first) { first; }
try { 1; } finally { 2; }
try { throw 3; } catch (second) { second; } finally { 4; }
try { throw 5; } catch { 6; }
)TS";

    const auto lowering = lower_source(std::string{source}, "try-forms.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    CHECK(lowering.binding->tree);
    const auto& tree = *lowering.binding->tree;

    const auto try_statements = nodes_of_kind(tree, SyntaxKind::try_statement);
    const auto catch_clauses = nodes_of_kind(tree, SyntaxKind::catch_clause);
    const auto finally_clauses = nodes_of_kind(tree, SyntaxKind::finally_clause);
    CHECK(try_statements.size() == 4U);
    CHECK(catch_clauses.size() == 3U);
    CHECK(finally_clauses.size() == 2U);

    for (const auto node : try_statements) {
        check_disposition(lowering, node, NodeDisposition::executable);
        const auto body = tree.node(node).child(ChildRole::body);
        CHECK(body.has_value());
        check_disposition(lowering, *body, NodeDisposition::executable);
    }

    std::size_t catch_bindings = 0U;
    std::size_t optional_catches = 0U;
    for (const auto node : catch_clauses) {
        check_disposition(lowering, node, NodeDisposition::executable);
        const auto body = tree.node(node).child(ChildRole::body);
        CHECK(body.has_value());
        check_disposition(lowering, *body, NodeDisposition::executable);

        const auto binding = tree.node(node).child(ChildRole::binding);
        if (!binding) {
            ++optional_catches;
            continue;
        }
        ++catch_bindings;
        CHECK(tree.node(*binding).kind == SyntaxKind::identifier);
        check_disposition(lowering, *binding, NodeDisposition::executable);
    }
    CHECK(catch_bindings == 2U);
    CHECK(optional_catches == 1U);

    for (const auto node : finally_clauses) {
        check_disposition(lowering, node, NodeDisposition::executable);
        const auto body = tree.node(node).child(ChildRole::body);
        CHECK(body.has_value());
        check_disposition(lowering, *body, NodeDisposition::executable);
    }
}

void test_destructuring_catch_binding_is_stable_unsupported() {
    constexpr std::string_view source =
        "try { throw 1; } catch ({ value }) { }\n";
    const auto expected_span = substring_span(source, "{ value }");

    const auto first = lower_source(std::string{source}, "catch-pattern.ts");
    const auto second = lower_source(std::string{source}, "catch-pattern.ts");
    check_single_unsupported_diagnostic(first, expected_span);
    check_single_unsupported_diagnostic(second, expected_span);

    const auto& first_diagnostic = first.diagnostics.front();
    const auto& second_diagnostic = second.diagnostics.front();
    CHECK(first_diagnostic.code == second_diagnostic.code);
    CHECK(first_diagnostic.span.begin == second_diagnostic.span.begin);
    CHECK(first_diagnostic.span.end == second_diagnostic.span.end);
    CHECK(first_diagnostic.message == second_diagnostic.message);

    CHECK(first.binding);
    CHECK(first.binding->tree);
    const auto& tree = *first.binding->tree;
    const auto pattern = first_node(tree, SyntaxKind::object_binding_pattern);
    check_disposition(first, pattern, NodeDisposition::unsupported);

    const auto catch_clause = first_node(tree, SyntaxKind::catch_clause);
    check_disposition(first, catch_clause, NodeDisposition::executable);
}

void test_object_array_and_reference_forms_are_executable() {
    constexpr std::string_view source = R"TS(
        const x = 1;
        const key = "value";
        const object = {
            value: 1,
            "text": 2,
            3: 4,
            x,
            [key]: function () { return this.value; }
        };
        const values = [1,,3];
        object.value = 2;
        object[key] += 1;
        object.value++;
        ++object[key];
        object.value;
        object[key]();
    )TS";
    const auto lowering = lower_source(std::string{source}, "objects.ts");
    CHECK(!lowering.has_errors());
    CHECK(lowering.binding);
    CHECK(lowering.binding->tree);
    const auto& tree = *lowering.binding->tree;

    const std::vector kinds{
        SyntaxKind::object_literal_expression,
        SyntaxKind::array_literal_expression,
        SyntaxKind::property_assignment,
        SyntaxKind::shorthand_property_assignment,
        SyntaxKind::computed_property_name,
        SyntaxKind::omitted_expression,
        SyntaxKind::member_expression,
        SyntaxKind::element_access_expression,
        SyntaxKind::this_expression,
        SyntaxKind::assignment_expression,
        SyntaxKind::update_expression,
        SyntaxKind::call_expression,
    };
    for (const auto kind : kinds) {
        const auto nodes = nodes_of_kind(tree, kind);
        CHECK(!nodes.empty());
        for (const auto node : nodes) {
            check_disposition(lowering, node, NodeDisposition::executable);
        }
    }

    const auto array = first_node(tree, SyntaxKind::array_literal_expression);
    const auto elements = tree.node(array).children;
    CHECK(elements.size() == 3U);
    CHECK(tree.node(elements[1].node).kind == SyntaxKind::omitted_expression);
}

void test_unsupported_object_array_forms_are_stable_and_non_cascading() {
    const auto check_unsupported = [](const std::string_view source,
                                      const std::string_view offending_text,
                                      const SyntaxKind offending_kind) {
        const auto first = lower_source(std::string{source}, "object-unsupported.ts");
        const auto second = lower_source(std::string{source}, "object-unsupported.ts");
        check_single_unsupported_diagnostic(
            first, substring_span(source, offending_text));
        check_single_unsupported_diagnostic(
            second, substring_span(source, offending_text));
        CHECK(first.diagnostics.front().message ==
              second.diagnostics.front().message);
        CHECK(first.binding);
        CHECK(first.binding->tree);
        const auto offending = first_node(*first.binding->tree, offending_kind);
        check_disposition(first, offending, NodeDisposition::unsupported);
    };

    check_unsupported("const value = { ...missingSpread };",
                      "...missingSpread", SyntaxKind::spread_element);
    check_unsupported("const value = [ ...missingSpread ];",
                      "...missingSpread", SyntaxKind::spread_element);
    check_unsupported("const value = { read() { return missing; } };",
                      "read() { return missing; }",
                      SyntaxKind::method_declaration);
    check_unsupported("const value = { get item() { return missing; } };",
                      "get item() { return missing; }",
                      SyntaxKind::get_accessor_declaration);
    check_unsupported("const value = { set item(next) { missing; } };",
                      "set item(next) { missing; }",
                      SyntaxKind::set_accessor_declaration);
    check_unsupported("const value = { 1n: 2 };", "1n: 2",
                      SyntaxKind::property_assignment);
    check_unsupported("const value = { #secret: 1 };", "#secret: 1",
                      SyntaxKind::property_assignment);
    check_unsupported("const item = 1; const value = { item = 2 };",
                      "item = 2", SyntaxKind::shorthand_property_assignment);
    check_unsupported("const value = { __proto__: missing };",
                      "__proto__: missing", SyntaxKind::property_assignment);
    check_unsupported("const value = { \"__proto__\": missing };",
                      "\"__proto__\": missing",
                      SyntaxKind::property_assignment);
}

void test_hoisted_block_function_capture_is_stable_unsupported() {
    constexpr std::string_view source =
        "{ let value = 1; function read() { return value; } read(); }\n";
    constexpr std::string_view declaration =
        "function read() { return value; }";
    const auto lowering = lower_source(std::string{source}, "block-function.ts");
    check_single_unsupported_diagnostic(lowering,
                                        substring_span(source, declaration));
    CHECK(lowering.binding);
    CHECK(lowering.binding->tree);
    const auto function = first_node(*lowering.binding->tree,
                                     SyntaxKind::function_declaration);
    check_disposition(lowering, function, NodeDisposition::unsupported);
}

void run_test(const std::string_view name, void (*const test)()) {
    try {
        test();
        std::cout << "[pass] " << name << '\n';
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string{name} + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("named_function_expression_is_executable",
                 test_named_function_expression_is_executable);
        run_test("new_and_instanceof_are_executable",
                 test_new_and_instanceof_are_executable);
        run_test("new_target_class_and_super_are_stable_opaque",
                 test_new_target_class_and_super_are_stable_opaque);
        run_test("base_classes_are_executable_and_types_are_erased",
                 test_base_classes_are_executable_and_types_are_erased);
        run_test("runtime_heritage_and_derived_metadata_are_executable",
                 test_runtime_heritage_and_derived_metadata_are_executable);
        run_test("unsupported_class_elements_are_exact_and_non_cascading",
                 test_unsupported_class_elements_are_exact_and_non_cascading);
        run_test("super_and_new_target_inside_class_methods_keep_exact_boundaries",
                 test_super_and_new_target_inside_class_methods_keep_exact_boundaries);
        run_test("try_forms_are_executable", test_try_forms_are_executable);
        run_test("destructuring_catch_binding_is_stable_unsupported",
                 test_destructuring_catch_binding_is_stable_unsupported);
        run_test("object_array_and_reference_forms_are_executable",
                 test_object_array_and_reference_forms_are_executable);
        run_test("unsupported_object_array_forms_are_stable_and_non_cascading",
                 test_unsupported_object_array_forms_are_stable_and_non_cascading);
        run_test("hoisted_block_function_capture_is_stable_unsupported",
                 test_hoisted_block_function_capture_is_stable_unsupported);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[fail] " << error.what() << '\n';
        return 1;
    }
}
