#include <tsc/frontend/lexer.hpp>
#include <tsc/frontend/parser.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <optional>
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
        throw std::runtime_error("check failed at line " + std::to_string(line) + ": " +
                                 std::string(expression));
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

[[nodiscard]] NodeId node_id(const std::size_t index) {
    CHECK(index < static_cast<std::size_t>(NodeId::invalid_value));
    return NodeId{static_cast<std::uint32_t>(index)};
}

[[nodiscard]] std::size_t count_tokens(const std::span<const Token> tokens,
                                       const TokenKind kind) {
    return static_cast<std::size_t>(std::count_if(tokens.begin(), tokens.end(),
                                                   [kind](const Token& token) {
                                                       return token.kind == kind;
                                                   }));
}

[[nodiscard]] std::size_t count_nodes(const SyntaxTree& tree, const SyntaxKind kind) {
    return static_cast<std::size_t>(std::count_if(tree.nodes().begin(), tree.nodes().end(),
                                                   [kind](const SyntaxNode& node) {
                                                       return node.kind == kind;
                                                   }));
}

[[nodiscard]] std::size_t count_children(const SyntaxNode& node, const ChildRole role) {
    return static_cast<std::size_t>(std::count_if(node.children.begin(), node.children.end(),
                                                   [role](const SyntaxChild& child) {
                                                       return child.role == role;
                                                   }));
}

[[nodiscard]] const Token& require_token(const std::span<const Token> tokens,
                                         const TokenKind kind,
                                         const std::size_t occurrence = 0) {
    std::size_t current = 0;
    for (const auto& token : tokens) {
        if (token.kind == kind) {
            if (current == occurrence) {
                return token;
            }
            ++current;
        }
    }
    throw std::runtime_error("required token was not found: " +
                             std::string(token_kind_name(kind)));
}

[[nodiscard]] const Token& require_raw_token(const LexResult& result,
                                             const std::string_view raw) {
    for (const auto& token : result.tokens) {
        if (result.source->slice(token.span) == raw) {
            return token;
        }
    }
    throw std::runtime_error("required raw token was not found: " + std::string(raw));
}

[[nodiscard]] NodeId require_node_id(const SyntaxTree& tree,
                                     const SyntaxKind kind,
                                     const std::size_t occurrence = 0) {
    std::size_t current = 0;
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index].kind == kind) {
            if (current == occurrence) {
                return node_id(index);
            }
            ++current;
        }
    }
    throw std::runtime_error("required syntax node was not found: " +
                             std::string(syntax_kind_name(kind)));
}

[[nodiscard]] const SyntaxNode& require_node(const SyntaxTree& tree,
                                             const SyntaxKind kind,
                                             const std::size_t occurrence = 0) {
    return tree.node(require_node_id(tree, kind, occurrence));
}

[[nodiscard]] NodeId require_child_id(const SyntaxNode& parent,
                                      const ChildRole role,
                                      const std::size_t occurrence = 0) {
    std::size_t current = 0;
    for (const auto& child : parent.children) {
        if (child.role == role) {
            if (current == occurrence) {
                CHECK(child.node.valid());
                return child.node;
            }
            ++current;
        }
    }
    throw std::runtime_error("required child role was not found: " +
                             std::string(child_role_name(role)));
}

[[nodiscard]] const SyntaxNode& require_child(const SyntaxTree& tree,
                                              const SyntaxNode& parent,
                                              const ChildRole role,
                                              const std::size_t occurrence = 0) {
    return tree.node(require_child_id(parent, role, occurrence));
}

[[nodiscard]] NodeId require_named_node_id(const SyntaxTree& tree,
                                           const SyntaxKind kind,
                                           const std::string_view name) {
    const auto nodes = tree.nodes();
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const auto& candidate = nodes[index];
        if (candidate.kind != kind) {
            continue;
        }
        auto name_id = candidate.child(ChildRole::name);
        if (!name_id) {
            name_id = candidate.child(ChildRole::binding);
        }
        if (name_id && tree.node(*name_id).text == name) {
            return node_id(index);
        }
    }
    throw std::runtime_error("required named syntax node was not found: " +
                             std::string(syntax_kind_name(kind)) + " " + std::string(name));
}

[[nodiscard]] const SyntaxNode& require_named_node(const SyntaxTree& tree,
                                                   const SyntaxKind kind,
                                                   const std::string_view name) {
    return tree.node(require_named_node_id(tree, kind, name));
}

[[nodiscard]] const SyntaxNode& require_operator_node(const SyntaxTree& tree,
                                                      const SyntaxKind kind,
                                                      const TokenKind operator_token,
                                                      const std::size_t occurrence = 0) {
    std::size_t current = 0;
    for (const auto& node : tree.nodes()) {
        if (node.kind == kind && node.operator_token == operator_token) {
            if (current == occurrence) {
                return node;
            }
            ++current;
        }
    }
    throw std::runtime_error("required operator node was not found: " +
                             std::string(syntax_kind_name(kind)) + " " +
                             std::string(token_kind_name(operator_token)));
}

[[nodiscard]] const SyntaxNode& require_spelled_node(
    const SyntaxTree& tree,
    const SyntaxKind kind,
    const std::string_view spelling) {
    for (const auto& node : tree.nodes()) {
        if (node.kind == kind && tree.source().slice(node.span) == spelling) {
            return node;
        }
    }
    throw std::runtime_error("required spelled syntax node was not found: " +
                             std::string(syntax_kind_name(kind)) + " " +
                             std::string(spelling));
}

[[nodiscard]] bool has_diagnostic(const std::span<const Diagnostic> diagnostics,
                                  const DiagnosticCode code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(),
                       [code](const Diagnostic& diagnostic) {
                           return diagnostic.code == code;
                       });
}

void require_no_lex_errors(const LexResult& result) {
    if (!result.has_errors()) {
        return;
    }
    CHECK(!result.diagnostics.empty());
    throw std::runtime_error(format_diagnostic(*result.source, result.diagnostics.front()));
}

void require_no_parse_errors(const SyntaxTree& tree) {
    if (!tree.has_errors()) {
        return;
    }
    CHECK(!tree.diagnostics().empty());
    throw std::runtime_error(format_diagnostic(tree.source(), tree.diagnostics().front()));
}

[[nodiscard]] LexResult lex_valid(std::string source) {
    auto result = lex(std::move(source), "test.ts");
    require_no_lex_errors(result);
    return result;
}

[[nodiscard]] SyntaxTree parse_valid(std::string source) {
    auto tree = parse(std::move(source), "test.ts");
    require_no_parse_errors(tree);
    return tree;
}

void check_token_sequence(const std::span<const Token> actual,
                          const std::initializer_list<TokenKind> expected) {
    CHECK(actual.size() == expected.size());
    std::size_t index = 0;
    for (const auto kind : expected) {
        CHECK(actual[index].kind == kind);
        ++index;
    }
}

void check_subtree_spans(const SyntaxTree& tree,
                         const NodeId id,
                         std::vector<bool>& visited,
                         std::vector<bool>& active) {
    CHECK(id.valid());
    CHECK(static_cast<std::size_t>(id.value) < tree.nodes().size());
    CHECK(!active[id.value]);
    if (visited[id.value]) {
        return;
    }
    visited[id.value] = true;
    active[id.value] = true;

    const auto& parent = tree.node(id);
    CHECK(parent.span.begin <= parent.span.end);
    CHECK(parent.span.end <= tree.source().size());
    for (const auto& child : parent.children) {
        CHECK(child.node.valid());
        const auto& child_node = tree.node(child.node);
        CHECK(child_node.span.begin >= parent.span.begin);
        CHECK(child_node.span.end <= parent.span.end);
        check_subtree_spans(tree, child.node, visited, active);
    }
    active[id.value] = false;
}

void check_tree_spans(const SyntaxTree& tree) {
    std::vector<bool> visited(tree.nodes().size(), false);
    std::vector<bool> active(tree.nodes().size(), false);
    check_subtree_spans(tree, tree.root(), visited, active);
    CHECK(std::all_of(visited.begin(), visited.end(), [](const bool value) {
        return value;
    }));
}

void test_source_text_utf16_and_crlf() {
    const std::string text = "a\xF0\x9F\x98\x80" "b\r\n" "\xC3\xA9" "\rZ";
    SourceText source(text, "unicode.ts");

    CHECK(source.file_name() == "unicode.ts");
    CHECK(source.size() == 12);
    CHECK(source.line_count() == 3);
    CHECK(source.line_starts().size() == 3);
    CHECK(source.line_starts()[0] == 0);
    CHECK(source.line_starts()[1] == 8);
    CHECK(source.line_starts()[2] == 11);

    const auto before_astral = source.position_at(1);
    const auto after_astral = source.position_at(5);
    const auto second_line = source.position_at(8);
    const auto third_line = source.position_at(11);
    const auto end = source.position_at(source.size());
    CHECK(before_astral.line == 0 && before_astral.column_utf16 == 1);
    CHECK(after_astral.line == 0 && after_astral.column_utf16 == 3);
    CHECK(second_line.line == 1 && second_line.column_utf16 == 0);
    CHECK(source.position_at(10).line == 1);
    CHECK(source.position_at(10).column_utf16 == 1);
    CHECK(third_line.line == 2 && third_line.column_utf16 == 0);
    CHECK(end.line == 2 && end.column_utf16 == 1);

    CHECK(source.slice(SourceSpan{1, 5}) == std::string_view(text).substr(1, 4));
    CHECK(source.line_span(0).begin == 0 && source.line_span(0).end == 6);
    CHECK(source.line_span(1).begin == 8 && source.line_span(1).end == 10);
    CHECK(source.line_span(2).begin == 11 && source.line_span(2).end == 12);
}

void test_source_text_all_line_endings() {
    SourceText source("a\rb\nc\r\nd");
    CHECK(source.line_count() == 4);
    CHECK(source.line_starts()[0] == 0);
    CHECK(source.line_starts()[1] == 2);
    CHECK(source.line_starts()[2] == 4);
    CHECK(source.line_starts()[3] == 7);
    CHECK(source.line_span(0).length() == 1);
    CHECK(source.line_span(1).length() == 1);
    CHECK(source.line_span(2).length() == 1);
    CHECK(source.line_span(3).length() == 1);
}

void test_lexer_literals_and_keywords() {
    const std::string unicode_name = "\xCE\xB1";
    auto result = lex_valid("const " + unicode_name +
                            " = 0x2A + 0b1010 + 0o77 + 1_000 + 1.5e2; "
                            "let text = \"line\\n\"; let big = 42n; "
                            "true false null undefined;");

    CHECK(count_tokens(result.tokens, TokenKind::numeric_literal) == 5);
    CHECK(count_tokens(result.tokens, TokenKind::bigint_literal) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::string_literal) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::true_keyword) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::false_keyword) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::null_keyword) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::undefined_keyword) == 1);

    const auto& identifier = require_raw_token(result, unicode_name);
    CHECK(identifier.kind == TokenKind::identifier);
    CHECK(identifier.value == unicode_name);

    const auto& separated = require_raw_token(result, "1_000");
    CHECK(separated.kind == TokenKind::numeric_literal);
    CHECK(has_flag(separated.flags, TokenFlags::numeric_separator));

    const auto& string = require_token(result.tokens, TokenKind::string_literal);
    CHECK(string.value == "line\n");
    CHECK(result.source->slice(string.span) == "\"line\\n\"");

    CHECK(!result.tokens.empty());
    CHECK(result.tokens.back().kind == TokenKind::end_of_file);
    CHECK(result.tokens.back().span.begin == result.source->size());
    CHECK(result.tokens.back().span.empty());
}

void test_lexer_operators_comments_and_line_breaks() {
    auto result = lex_valid(
        "a === b !== c; f => g; x **= 2; y?.z ??= q; "
        "p &&= q; r ||= s; u <<= 2; v ... w;");
    CHECK(count_tokens(result.tokens, TokenKind::equals_equals_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::exclamation_equals_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::equals_greater_than) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::asterisk_asterisk_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::question_dot) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::question_question_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::ampersand_ampersand_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::bar_bar_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::less_than_less_than_equals) == 1);
    CHECK(count_tokens(result.tokens, TokenKind::dot_dot_dot) == 1);

    auto numeric_edge = lex_valid("a?.3:0");
    check_token_sequence(numeric_edge.tokens,
                         {TokenKind::identifier, TokenKind::question,
                          TokenKind::numeric_literal, TokenKind::colon,
                          TokenKind::numeric_literal, TokenKind::end_of_file});

    auto comments = lex_valid("a/* same line */b// line\r\nc");
    CHECK(count_tokens(comments.tokens, TokenKind::identifier) == 3);
    CHECK(!require_token(comments.tokens, TokenKind::identifier, 1)
               .has_leading_line_break());
    CHECK(require_token(comments.tokens, TokenKind::identifier, 2)
              .has_leading_line_break());
}

void test_lexer_templates_and_contextual_rescans() {
    auto template_source = SourceText::from("`head ${value} tail`");
    Lexer template_lexer(template_source);
    const auto head = template_lexer.scan();
    const auto value = template_lexer.scan();
    const auto close = template_lexer.scan();
    const auto tail = template_lexer.rescan_template_continuation(close);
    const auto template_eof = template_lexer.scan();
    CHECK(head.kind == TokenKind::template_head);
    CHECK(head.value == "head ");
    CHECK(value.kind == TokenKind::identifier && value.value == "value");
    CHECK(close.kind == TokenKind::close_brace);
    CHECK(tail.kind == TokenKind::template_tail);
    CHECK(tail.value == " tail");
    CHECK(template_source->slice(tail.span) == "} tail`");
    CHECK(template_eof.kind == TokenKind::end_of_file);
    CHECK(template_lexer.diagnostics().empty());

    auto nested = lex_valid("`outer ${`inner ${value}`} tail`");
    CHECK(count_tokens(nested.tokens, TokenKind::template_head) == 2);
    CHECK(count_tokens(nested.tokens, TokenKind::template_tail) == 2);

    const std::string regex_text = R"TS(/ab+c\/d[0-9]/gi)TS";
    auto regex_source = SourceText::from(regex_text);
    Lexer regex_lexer(regex_source);
    const auto slash = regex_lexer.scan();
    const auto regex = regex_lexer.rescan_regular_expression(slash);
    const auto regex_eof = regex_lexer.scan();
    CHECK(slash.kind == TokenKind::slash);
    CHECK(regex.kind == TokenKind::regular_expression_literal);
    CHECK(regex_source->slice(regex.span) == regex_text);
    CHECK(regex_eof.kind == TokenKind::end_of_file);
    CHECK(regex_lexer.diagnostics().empty());

    auto division_source = SourceText::from("left / right");
    Lexer division_lexer(division_source);
    CHECK(division_lexer.scan().kind == TokenKind::identifier);
    CHECK(division_lexer.scan().kind == TokenKind::slash);
    CHECK(division_lexer.scan().kind == TokenKind::identifier);

    auto greater_source = SourceText::from(">>>=");
    Lexer greater_lexer(greater_source);
    const auto first_greater = greater_lexer.scan();
    const auto shift = greater_lexer.rescan_greater_than(first_greater);
    CHECK(first_greater.kind == TokenKind::greater_than);
    CHECK(shift.kind == TokenKind::greater_than_greater_than_greater_than_equals);
    CHECK(greater_source->slice(shift.span) == ">>>=");
    CHECK(greater_lexer.scan().kind == TokenKind::end_of_file);
}

void test_lexer_reports_unterminated_literals() {
    const auto string_result = lex("\"unterminated", "broken.ts");
    CHECK(string_result.has_errors());
    CHECK(has_diagnostic(string_result.diagnostics, DiagnosticCode::unterminated_string));
    CHECK(has_flag(require_token(string_result.tokens, TokenKind::string_literal).flags,
                   TokenFlags::unterminated));

    const auto comment_result = lex("/* unterminated", "broken.ts");
    CHECK(comment_result.has_errors());
    CHECK(has_diagnostic(comment_result.diagnostics, DiagnosticCode::unterminated_comment));
    CHECK(comment_result.tokens.back().kind == TokenKind::end_of_file);
}

void test_parser_vertical_slice_add() {
    auto tree = parse_valid(R"TS(
        export function add(a: any, b: any): any {
            return a + b;
        }
    )TS");

    CHECK(tree.node(tree.root()).kind == SyntaxKind::source_file);
    const auto& function = require_named_node(tree, SyntaxKind::function_declaration, "add");
    CHECK(has_flag(function.flags, NodeFlags::export_modifier));
    CHECK(count_children(function, ChildRole::parameter) == 2);
    CHECK(require_child(tree, function, ChildRole::return_type).kind ==
          SyntaxKind::primitive_type);
    for (std::size_t index = 0; index < 2; ++index) {
        const auto& parameter = require_child(tree, function, ChildRole::parameter, index);
        CHECK(parameter.kind == SyntaxKind::parameter);
        CHECK(parameter.child(ChildRole::binding).has_value());
        CHECK(require_child(tree, parameter, ChildRole::type).kind ==
              SyntaxKind::primitive_type);
    }

    const auto& return_statement = require_node(tree, SyntaxKind::return_statement);
    const auto& addition = require_child(tree, return_statement, ChildRole::expression);
    CHECK(addition.kind == SyntaxKind::binary_expression);
    CHECK(addition.operator_token == TokenKind::plus);
    CHECK(require_child(tree, addition, ChildRole::left).text == "a");
    CHECK(require_child(tree, addition, ChildRole::right).text == "b");
    check_tree_spans(tree);
}

void test_parser_expression_precedence() {
    auto tree = parse_valid(R"TS(
        const value = 1 + 2 * 3 ** 4;
        const assigned = a = b = value;
        const choice = a || b && c ? x : y;
    )TS");

    const auto& value = require_named_node(tree, SyntaxKind::variable_declaration, "value");
    const auto& addition = require_child(tree, value, ChildRole::initializer);
    CHECK(addition.kind == SyntaxKind::binary_expression);
    CHECK(addition.operator_token == TokenKind::plus);
    CHECK(require_child(tree, addition, ChildRole::left).kind == SyntaxKind::numeric_literal);
    const auto& multiplication = require_child(tree, addition, ChildRole::right);
    CHECK(multiplication.kind == SyntaxKind::binary_expression);
    CHECK(multiplication.operator_token == TokenKind::asterisk);
    const auto& exponentiation = require_child(tree, multiplication, ChildRole::right);
    CHECK(exponentiation.kind == SyntaxKind::binary_expression);
    CHECK(exponentiation.operator_token == TokenKind::asterisk_asterisk);

    const auto& assigned = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "assigned");
    const auto& outer_assignment = require_child(tree, assigned, ChildRole::initializer);
    CHECK(outer_assignment.kind == SyntaxKind::assignment_expression);
    CHECK(outer_assignment.operator_token == TokenKind::equals);
    const auto& inner_assignment = require_child(tree, outer_assignment, ChildRole::right);
    CHECK(inner_assignment.kind == SyntaxKind::assignment_expression);
    CHECK(inner_assignment.operator_token == TokenKind::equals);

    const auto& choice = require_named_node(tree, SyntaxKind::variable_declaration, "choice");
    const auto& conditional = require_child(tree, choice, ChildRole::initializer);
    CHECK(conditional.kind == SyntaxKind::conditional_expression);
    const auto& disjunction = require_child(tree, conditional, ChildRole::condition);
    CHECK(disjunction.kind == SyntaxKind::logical_expression);
    CHECK(disjunction.operator_token == TokenKind::bar_bar);
    const auto& conjunction = require_child(tree, disjunction, ChildRole::right);
    CHECK(conjunction.kind == SyntaxKind::logical_expression);
    CHECK(conjunction.operator_token == TokenKind::ampersand_ampersand);
    CHECK(require_child(tree, conditional, ChildRole::when_true).text == "x");
    CHECK(require_child(tree, conditional, ChildRole::when_false).text == "y");

    check_tree_spans(tree);
}

void test_parser_object_array_and_reference_forms() {
    auto tree = parse_valid(R"TS(
        const x = 10;
        const key = "value";
        const object = {
            value: 1,
            "text": 2,
            3: 4,
            x,
            [key]: 42
        };
        const values = [10,, undefined];
        object.value;
        object["value"];
        object.value = 42;
        object[key] += 1;
        object.count++;
        ++object.count;
        object.read();
        object["read"]();
        function read() { return this.value; }
    )TS");

    const auto& object_declaration =
        require_named_node(tree, SyntaxKind::variable_declaration, "object");
    const auto& object = require_child(tree, object_declaration,
                                       ChildRole::initializer);
    CHECK(object.kind == SyntaxKind::object_literal_expression);
    CHECK(count_children(object, ChildRole::property) == 5U);

    const auto& identifier_property =
        require_child(tree, object, ChildRole::property, 0U);
    CHECK(identifier_property.kind == SyntaxKind::property_assignment);
    CHECK(require_child(tree, identifier_property, ChildRole::key).kind ==
          SyntaxKind::identifier);
    CHECK(require_child(tree, identifier_property, ChildRole::key).text == "value");

    const auto& string_property =
        require_child(tree, object, ChildRole::property, 1U);
    CHECK(require_child(tree, string_property, ChildRole::key).kind ==
          SyntaxKind::string_literal);
    CHECK(require_child(tree, string_property, ChildRole::key).text == "text");

    const auto& numeric_property =
        require_child(tree, object, ChildRole::property, 2U);
    CHECK(require_child(tree, numeric_property, ChildRole::key).kind ==
          SyntaxKind::numeric_literal);
    CHECK(require_child(tree, numeric_property, ChildRole::key).text == "3");

    const auto& shorthand = require_child(tree, object, ChildRole::property, 3U);
    CHECK(shorthand.kind == SyntaxKind::shorthand_property_assignment);
    CHECK(has_flag(shorthand.flags, NodeFlags::shorthand));
    CHECK(require_child(tree, shorthand, ChildRole::name).text == "x");

    const auto& computed_property =
        require_child(tree, object, ChildRole::property, 4U);
    const auto& computed_name =
        require_child(tree, computed_property, ChildRole::key);
    CHECK(computed_name.kind == SyntaxKind::computed_property_name);
    CHECK(has_flag(computed_name.flags, NodeFlags::computed));
    CHECK(require_child(tree, computed_name, ChildRole::expression).text == "key");

    const auto& array_declaration =
        require_named_node(tree, SyntaxKind::variable_declaration, "values");
    const auto& array = require_child(tree, array_declaration,
                                      ChildRole::initializer);
    CHECK(array.kind == SyntaxKind::array_literal_expression);
    CHECK(count_children(array, ChildRole::element) == 3U);
    const auto& hole = require_child(tree, array, ChildRole::element, 1U);
    CHECK(hole.kind == SyntaxKind::omitted_expression);
    CHECK(hole.span.begin == hole.span.end);
    CHECK(require_child(tree, array, ChildRole::element, 2U).text == "undefined");

    const auto& simple_assignment = require_operator_node(
        tree, SyntaxKind::assignment_expression, TokenKind::equals);
    CHECK(require_child(tree, simple_assignment, ChildRole::left).kind ==
          SyntaxKind::member_expression);
    const auto& compound_assignment = require_operator_node(
        tree, SyntaxKind::assignment_expression, TokenKind::plus_equals);
    CHECK(require_child(tree, compound_assignment, ChildRole::left).kind ==
          SyntaxKind::element_access_expression);

    const auto updates = count_nodes(tree, SyntaxKind::update_expression);
    CHECK(updates == 2U);
    const auto calls = count_nodes(tree, SyntaxKind::call_expression);
    CHECK(calls == 2U);
    bool found_member_call = false;
    bool found_element_call = false;
    for (const auto& node : tree.nodes()) {
        if (node.kind != SyntaxKind::call_expression) {
            continue;
        }
        const auto callee = node.child(ChildRole::callee);
        CHECK(callee.has_value());
        found_member_call = found_member_call ||
                            tree.node(*callee).kind == SyntaxKind::member_expression;
        found_element_call = found_element_call ||
                             tree.node(*callee).kind ==
                                 SyntaxKind::element_access_expression;
    }
    CHECK(found_member_call);
    CHECK(found_element_call);
    CHECK(count_nodes(tree, SyntaxKind::this_expression) == 1U);
    check_tree_spans(tree);
}

void test_parser_object_literal_recovery_keeps_following_nodes() {
    constexpr std::string_view source =
        "const broken = { value: , next: 2 }; const tail = [1,,3];";
    auto tree = parse(std::string{source}, "object-recovery.ts");
    CHECK(tree.has_errors());
    const auto diagnostic = std::find_if(
        tree.diagnostics().begin(), tree.diagnostics().end(),
        [](const Diagnostic& value) {
            return value.code == DiagnosticCode::expected_expression;
        });
    CHECK(diagnostic != tree.diagnostics().end());
    const auto comma = source.find(',', source.find("value:"));
    CHECK(comma != std::string_view::npos);
    CHECK(diagnostic->span.begin == comma);
    CHECK(diagnostic->span.end == comma + 1U);
    static_cast<void>(
        require_named_node(tree, SyntaxKind::variable_declaration, "tail"));
    CHECK(count_nodes(tree, SyntaxKind::property_assignment) == 2U);
    CHECK(count_nodes(tree, SyntaxKind::omitted_expression) == 1U);
    check_tree_spans(tree);
}

void test_parser_malformed_object_accessors_do_not_leak_into_properties() {
    const auto check_accessor = [](const std::string_view source,
                                   const std::string_view malformed) {
        auto tree = parse(std::string{source}, "object-accessor-recovery.ts");
        CHECK(tree.has_errors());
        CHECK(tree.diagnostics().size() == 1U);
        const auto& diagnostic = tree.diagnostics().front();
        CHECK(diagnostic.code == DiagnosticCode::unexpected_token);
        const auto begin = source.find(malformed);
        CHECK(begin != std::string_view::npos);
        CHECK(diagnostic.span.begin == begin);
        CHECK(diagnostic.span.end == begin + malformed.size());
        CHECK(tree.source().slice(diagnostic.span) == malformed);
        static_cast<void>(require_named_node(
            tree, SyntaxKind::variable_declaration, "after"));
        CHECK(count_nodes(tree, SyntaxKind::get_accessor_declaration) == 0U);
        CHECK(count_nodes(tree, SyntaxKind::set_accessor_declaration) == 0U);
        check_tree_spans(tree);
    };

    check_accessor("const broken = { get value: 1 }; const after = 2;",
                   "get value");
    check_accessor("const broken = { set value }; const after = 2;",
                   "set value");
}

void test_parser_reference_form_spans_are_exact() {
    constexpr std::string_view source =
        "function read() { return this.value; } object[key]();";
    const auto tree = parse_valid(std::string{source});

    const auto this_begin = source.find("this");
    const auto object_begin = source.find("object");
    CHECK(this_begin != std::string_view::npos);
    CHECK(object_begin != std::string_view::npos);

    const auto& this_expression = require_node(tree, SyntaxKind::this_expression);
    CHECK(this_expression.span.begin == this_begin);
    CHECK(this_expression.span.end == this_begin + 4U);
    const auto& member = require_node(tree, SyntaxKind::member_expression);
    CHECK(member.span.begin == this_begin);
    CHECK(member.span.end == this_begin + 10U);
    const auto& element =
        require_node(tree, SyntaxKind::element_access_expression);
    CHECK(element.span.begin == object_begin);
    CHECK(element.span.end == object_begin + 11U);
    const auto& call = require_node(tree, SyntaxKind::call_expression);
    CHECK(call.span.begin == object_begin);
    CHECK(call.span.end == object_begin + 13U);
    check_tree_spans(tree);
}

void test_parser_new_instanceof_and_meta_property_forms() {
    constexpr std::string_view source =
        "const direct = new Box(1, 2); "
        "const bare = new Box; "
        "const typed = new registry.Box<number>(42); "
        "const typedBare = new Box<string>; "
        "const nested = new (factory())(argument()); "
        "const computed = new registry[key](3); "
        "const checked = nested instanceof registry.Box; "
        "function target() { return new.target; }";
    const auto tree = parse_valid(std::string{source});

    CHECK(count_nodes(tree, SyntaxKind::new_expression) == 6U);

    const auto& direct = require_spelled_node(
        tree, SyntaxKind::new_expression, "new Box(1, 2)");
    CHECK(require_child(tree, direct, ChildRole::callee).kind ==
          SyntaxKind::identifier);
    CHECK(count_children(direct, ChildRole::argument) == 2U);
    CHECK(count_children(direct, ChildRole::type_argument) == 0U);

    const auto& bare =
        require_spelled_node(tree, SyntaxKind::new_expression, "new Box");
    CHECK(count_children(bare, ChildRole::argument) == 0U);

    const auto& typed = require_spelled_node(
        tree, SyntaxKind::new_expression, "new registry.Box<number>(42)");
    CHECK(require_child(tree, typed, ChildRole::callee).kind ==
          SyntaxKind::member_expression);
    CHECK(count_children(typed, ChildRole::type_argument) == 1U);
    CHECK(count_children(typed, ChildRole::argument) == 1U);

    const auto& typed_bare = require_spelled_node(
        tree, SyntaxKind::new_expression, "new Box<string>");
    CHECK(count_children(typed_bare, ChildRole::type_argument) == 1U);
    CHECK(count_children(typed_bare, ChildRole::argument) == 0U);

    const auto& nested = require_spelled_node(
        tree, SyntaxKind::new_expression, "new (factory())(argument())");
    CHECK(require_child(tree, nested, ChildRole::callee).kind ==
          SyntaxKind::parenthesized_expression);
    CHECK(count_children(nested, ChildRole::argument) == 1U);

    const auto& computed = require_spelled_node(
        tree, SyntaxKind::new_expression, "new registry[key](3)");
    const auto& computed_callee =
        require_child(tree, computed, ChildRole::callee);
    CHECK(computed_callee.kind == SyntaxKind::element_access_expression);
    CHECK(tree.source().slice(
              require_child(tree, computed_callee, ChildRole::index).span) ==
          "key");
    CHECK(tree.source().slice(
              require_child(tree, computed, ChildRole::argument).span) ==
          "3");

    const auto& instance_of = require_operator_node(
        tree, SyntaxKind::binary_expression, TokenKind::instanceof_keyword);
    CHECK(tree.source().slice(instance_of.span) ==
          "nested instanceof registry.Box");
    CHECK(require_child(tree, instance_of, ChildRole::left).kind ==
          SyntaxKind::identifier);
    CHECK(require_child(tree, instance_of, ChildRole::right).kind ==
          SyntaxKind::member_expression);

    const auto& meta = require_spelled_node(
        tree, SyntaxKind::meta_property_expression, "new.target");
    CHECK(meta.operator_token == TokenKind::new_keyword);
    CHECK(require_child(tree, meta, ChildRole::property).text == "target");
    check_tree_spans(tree);

    constexpr std::string_view malformed =
        "const broken = new ; const tail = 1;";
    const auto recovered = parse(std::string{malformed}, "new-recovery.ts");
    CHECK(recovered.has_errors());
    const auto diagnostic = std::find_if(
        recovered.diagnostics().begin(), recovered.diagnostics().end(),
        [](const Diagnostic& item) {
            return item.code == DiagnosticCode::expected_expression;
        });
    CHECK(diagnostic != recovered.diagnostics().end());
    const auto semicolon = malformed.find(';');
    CHECK(semicolon != std::string_view::npos);
    CHECK(diagnostic->span.begin == semicolon);
    CHECK(diagnostic->span.end == semicolon + 1U);
    const auto& malformed_new =
        require_node(recovered, SyntaxKind::new_expression);
    CHECK(require_child(recovered, malformed_new, ChildRole::callee).kind ==
          SyntaxKind::error_expression);
    static_cast<void>(require_named_node(
        recovered, SyntaxKind::variable_declaration, "tail"));
    check_tree_spans(recovered);

    constexpr std::string_view invalid_meta =
        "const broken = new.foo; const tail = 1;";
    const auto recovered_meta =
        parse(std::string{invalid_meta}, "new-meta-recovery.ts");
    CHECK(recovered_meta.has_errors());
    const auto meta_diagnostic = std::find_if(
        recovered_meta.diagnostics().begin(), recovered_meta.diagnostics().end(),
        [](const Diagnostic& item) {
            return item.code == DiagnosticCode::unexpected_token;
        });
    CHECK(meta_diagnostic != recovered_meta.diagnostics().end());
    const auto foo = invalid_meta.find("foo");
    CHECK(foo != std::string_view::npos);
    CHECK(meta_diagnostic->span.begin == foo);
    CHECK(meta_diagnostic->span.end == foo + 3U);
    static_cast<void>(require_spelled_node(
        recovered_meta, SyntaxKind::meta_property_expression, "new.foo"));
    static_cast<void>(require_named_node(
        recovered_meta, SyntaxKind::variable_declaration, "tail"));
    check_tree_spans(recovered_meta);

    constexpr std::string_view invalid_postfix_target =
        "function Box() {} const broken = new Box++(); const tail = 1;";
    const auto recovered_postfix =
        parse(std::string{invalid_postfix_target}, "new-postfix-recovery.ts");
    CHECK(recovered_postfix.has_errors());
    const auto postfix_diagnostic = std::find_if(
        recovered_postfix.diagnostics().begin(),
        recovered_postfix.diagnostics().end(), [](const Diagnostic& item) {
            return item.code == DiagnosticCode::invalid_update_target;
        });
    CHECK(postfix_diagnostic != recovered_postfix.diagnostics().end());
    const auto invalid_target = invalid_postfix_target.find("new Box");
    CHECK(invalid_target != std::string_view::npos);
    CHECK(postfix_diagnostic->span.begin == invalid_target);
    CHECK(postfix_diagnostic->span.end == invalid_target + 7U);
    const auto& postfix_new = require_spelled_node(
        recovered_postfix, SyntaxKind::new_expression, "new Box");
    CHECK(require_child(recovered_postfix, postfix_new, ChildRole::callee).kind ==
          SyntaxKind::identifier);
    static_cast<void>(require_named_node(
        recovered_postfix, SyntaxKind::variable_declaration, "tail"));
    check_tree_spans(recovered_postfix);
}

void test_parser_functions_and_core_control_flow() {
    auto tree = parse_valid(R"TS(
        export async function compute(a: number, b: number = 2): number {
            let value = add(a, b);
            if (value > 10) {
                return value;
            } else {
                value += 1;
            }
            while (value < 10) {
                value++;
            }
            return value;
        }
    )TS");

    const auto& function = require_named_node(tree, SyntaxKind::function_declaration,
                                              "compute");
    CHECK(has_flag(function.flags, NodeFlags::export_modifier));
    CHECK(has_flag(function.flags, NodeFlags::async_modifier));
    CHECK(count_children(function, ChildRole::parameter) == 2);
    CHECK(require_child(tree, function, ChildRole::return_type).kind ==
          SyntaxKind::primitive_type);
    CHECK(require_child(tree, function, ChildRole::body).kind == SyntaxKind::block);

    const auto& parameter_b = require_child(tree, function, ChildRole::parameter, 1);
    CHECK(require_child(tree, parameter_b, ChildRole::binding).text == "b");
    CHECK(require_child(tree, parameter_b, ChildRole::type).kind ==
          SyntaxKind::primitive_type);
    CHECK(require_child(tree, parameter_b, ChildRole::initializer).kind ==
          SyntaxKind::numeric_literal);

    const auto& declaration_list = require_node(tree, SyntaxKind::variable_declaration_list);
    CHECK(has_flag(declaration_list.flags, NodeFlags::let_declaration));
    const auto& call = require_node(tree, SyntaxKind::call_expression);
    CHECK(require_child(tree, call, ChildRole::callee).text == "add");
    CHECK(count_children(call, ChildRole::argument) == 2);

    const auto& if_statement = require_node(tree, SyntaxKind::if_statement);
    CHECK(require_child(tree, if_statement, ChildRole::condition).kind ==
          SyntaxKind::binary_expression);
    CHECK(require_child(tree, if_statement, ChildRole::then_branch).kind == SyntaxKind::block);
    CHECK(require_child(tree, if_statement, ChildRole::else_branch).kind == SyntaxKind::block);

    const auto& while_statement = require_node(tree, SyntaxKind::while_statement);
    CHECK(require_child(tree, while_statement, ChildRole::condition).kind ==
          SyntaxKind::binary_expression);
    CHECK(require_child(tree, while_statement, ChildRole::body).kind == SyntaxKind::block);
    CHECK(count_nodes(tree, SyntaxKind::return_statement) == 2);
    CHECK(count_nodes(tree, SyntaxKind::update_expression) == 1);

    check_tree_spans(tree);
}

void test_parser_extended_control_flow() {
    auto tree = parse_valid(R"TS(
        function visit(items: any[]): number {
            let total = 0;
            for (let i = 0; i < items.length; i++) {
                if (i === 2) continue;
                total += i;
            }
            for (const item of items) {
                if (!item) break;
            }
            switch (total) {
                case 0: total = 1; break;
                default: total = 2;
            }
            try { use(total); }
            catch (error) { throw error; }
            finally { cleanup(); }
            return total;
        }
    )TS");

    CHECK(count_nodes(tree, SyntaxKind::for_statement) == 1);
    CHECK(count_nodes(tree, SyntaxKind::for_of_statement) == 1);
    CHECK(count_nodes(tree, SyntaxKind::continue_statement) == 1);
    CHECK(count_nodes(tree, SyntaxKind::break_statement) == 2);
    CHECK(count_nodes(tree, SyntaxKind::switch_statement) == 1);
    CHECK(count_nodes(tree, SyntaxKind::case_clause) == 1);
    CHECK(count_nodes(tree, SyntaxKind::default_clause) == 1);
    CHECK(count_nodes(tree, SyntaxKind::try_statement) == 1);
    CHECK(count_nodes(tree, SyntaxKind::catch_clause) == 1);
    CHECK(count_nodes(tree, SyntaxKind::finally_clause) == 1);
    CHECK(count_nodes(tree, SyntaxKind::throw_statement) == 1);

    const auto& for_statement = require_node(tree, SyntaxKind::for_statement);
    CHECK(for_statement.child(ChildRole::initializer).has_value());
    CHECK(for_statement.child(ChildRole::condition).has_value());
    CHECK(for_statement.child(ChildRole::update).has_value());
    CHECK(for_statement.child(ChildRole::body).has_value());

    const auto& for_of = require_node(tree, SyntaxKind::for_of_statement);
    CHECK(for_of.child(ChildRole::initializer).has_value());
    CHECK(for_of.child(ChildRole::iterator).has_value());
    CHECK(for_of.child(ChildRole::body).has_value());

    const auto& try_statement = require_node(tree, SyntaxKind::try_statement);
    CHECK(try_statement.child(ChildRole::body).has_value());
    CHECK(try_statement.child(ChildRole::catch_clause).has_value());
    CHECK(try_statement.child(ChildRole::finally_clause).has_value());
    check_tree_spans(tree);
}

void test_parser_typescript_types() {
    auto tree = parse_valid(R"TS(
        type Unbox<T> = T extends { value: infer U }
            ? U | null
            : keyof T & string;
        type Pair<T> = readonly [first: T, second?: T, ...rest: T[]];
        type Mapped<T> = { readonly [K in keyof T]?: T[K] };

        interface Box<T extends object> extends Base<T> {
            readonly value?: T;
            map<U>(fn: (value: T) => U): Box<U>;
            [key: string]: unknown;
        }
    )TS");

    CHECK(count_nodes(tree, SyntaxKind::type_alias_declaration) == 3);
    CHECK(count_nodes(tree, SyntaxKind::interface_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::conditional_type) == 1);
    CHECK(count_nodes(tree, SyntaxKind::infer_type) == 1);
    CHECK(count_nodes(tree, SyntaxKind::union_type) >= 1);
    CHECK(count_nodes(tree, SyntaxKind::intersection_type) >= 1);
    CHECK(count_nodes(tree, SyntaxKind::type_operator) >= 2);
    CHECK(count_nodes(tree, SyntaxKind::tuple_type) == 1);
    CHECK(count_nodes(tree, SyntaxKind::named_tuple_member) == 3);
    CHECK(count_nodes(tree, SyntaxKind::mapped_type) == 1);
    CHECK(count_nodes(tree, SyntaxKind::indexed_access_type) == 1);
    CHECK(count_nodes(tree, SyntaxKind::property_signature) >= 2);
    CHECK(count_nodes(tree, SyntaxKind::method_signature) == 1);
    CHECK(count_nodes(tree, SyntaxKind::index_signature) == 1);
    CHECK(count_nodes(tree, SyntaxKind::function_type) == 1);

    const auto& unbox = require_named_node(tree, SyntaxKind::type_alias_declaration, "Unbox");
    CHECK(count_children(unbox, ChildRole::type_parameter) == 1);
    CHECK(require_child(tree, unbox, ChildRole::type).kind == SyntaxKind::conditional_type);

    const auto& conditional = require_node(tree, SyntaxKind::conditional_type);
    CHECK(conditional.child(ChildRole::check_type).has_value());
    CHECK(conditional.child(ChildRole::extends_type).has_value());
    CHECK(conditional.child(ChildRole::true_type).has_value());
    CHECK(conditional.child(ChildRole::false_type).has_value());

    const auto& interface_node = require_named_node(tree, SyntaxKind::interface_declaration,
                                                    "Box");
    CHECK(count_children(interface_node, ChildRole::type_parameter) == 1);
    CHECK(interface_node.child(ChildRole::heritage).has_value());

    bool found_readonly_optional_property = false;
    bool found_rest_tuple_member = false;
    for (const auto& node : tree.nodes()) {
        if (node.kind == SyntaxKind::property_signature &&
            has_flag(node.flags, NodeFlags::readonly_modifier) &&
            has_flag(node.flags, NodeFlags::optional)) {
            found_readonly_optional_property = true;
        }
        if (node.kind == SyntaxKind::named_tuple_member &&
            has_flag(node.flags, NodeFlags::rest)) {
            CHECK(require_child(tree, node, ChildRole::type).kind == SyntaxKind::array_type);
            found_rest_tuple_member = true;
        }
    }
    CHECK(found_readonly_optional_property);
    CHECK(found_rest_tuple_member);
    check_tree_spans(tree);
}

void test_parser_classes() {
    auto tree = parse_valid(R"TS(
        @sealed
        export abstract class Box<T> extends Base<T> implements Printable {
            public readonly value: T;
            constructor(value: T) { this.value = value; }
            static make(): Box<number> { return new Box<number>(1); }
            abstract map<U>(fn: (x: T) => U): Box<U>;
        }
    )TS");

    const auto& class_node = require_named_node(tree, SyntaxKind::class_declaration, "Box");
    CHECK(has_flag(class_node.flags, NodeFlags::export_modifier));
    CHECK(has_flag(class_node.flags, NodeFlags::abstract_modifier));
    CHECK(count_children(class_node, ChildRole::type_parameter) == 1);
    CHECK(count_children(class_node, ChildRole::heritage) == 2);
    CHECK(count_children(class_node, ChildRole::decorator) == 1);
    CHECK(require_child(tree, class_node, ChildRole::body).kind == SyntaxKind::class_body);

    CHECK(count_nodes(tree, SyntaxKind::decorator) == 1);
    CHECK(count_nodes(tree, SyntaxKind::constructor_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::property_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::method_declaration) == 2);
    CHECK(count_nodes(tree, SyntaxKind::new_expression) == 1);
    CHECK(count_nodes(tree, SyntaxKind::member_expression) >= 1);

    const auto& property = require_named_node(tree, SyntaxKind::property_declaration, "value");
    CHECK(has_flag(property.flags, NodeFlags::public_modifier));
    CHECK(has_flag(property.flags, NodeFlags::readonly_modifier));
    CHECK(property.child(ChildRole::type).has_value());

    const auto& make = require_named_node(tree, SyntaxKind::method_declaration, "make");
    CHECK(has_flag(make.flags, NodeFlags::static_modifier));
    CHECK(make.child(ChildRole::return_type).has_value());
    CHECK(make.child(ChildRole::body).has_value());

    const auto& map = require_named_node(tree, SyntaxKind::method_declaration, "map");
    CHECK(has_flag(map.flags, NodeFlags::abstract_modifier));
    CHECK(count_children(map, ChildRole::type_parameter) == 1);
    CHECK(count_children(map, ChildRole::parameter) == 1);
    CHECK(!map.child(ChildRole::body).has_value());
    check_tree_spans(tree);
}

void test_parser_runtime_inheritance_super_and_new_target_forms() {
    const auto tree = parse_valid(R"TS(
        class Derived<T> extends registry.Base<T> implements Shape {
            constructor(value: number) { super(value); }
            read() { return super.name; }
            computed(key: string) {
                super[key] += 1;
                return super[key]();
            }
            static target<U>(): unknown { return new.target; }
        }
        const Anonymous = class extends selectBase() {};
        const NamedNull = class Inner extends null {};
    )TS");

    const auto& derived = require_named_node(
        tree, SyntaxKind::class_declaration, "Derived");
    CHECK(count_children(derived, ChildRole::heritage) == 2U);
    NodeId runtime_heritage{};
    for (const auto& edge : derived.children) {
        if (edge.role == ChildRole::heritage &&
            tree.node(edge.node).operator_token == TokenKind::extends_keyword) {
            const auto expression =
                tree.node(edge.node).child(ChildRole::extends_type);
            CHECK(expression.has_value());
            runtime_heritage = *expression;
        }
    }
    CHECK(runtime_heritage.valid());
    CHECK(tree.node(runtime_heritage).kind ==
          SyntaxKind::instantiation_expression);
    CHECK(count_children(tree.node(runtime_heritage),
                         ChildRole::type_argument) == 1U);
    CHECK(require_child(tree, tree.node(runtime_heritage),
                        ChildRole::expression).kind ==
          SyntaxKind::member_expression);

    const auto& super_call = require_spelled_node(
        tree, SyntaxKind::call_expression, "super(value)");
    CHECK(require_child(tree, super_call, ChildRole::callee).kind ==
          SyntaxKind::super_expression);
    const auto& super_member = require_spelled_node(
        tree, SyntaxKind::member_expression, "super.name");
    CHECK(require_child(tree, super_member, ChildRole::object).kind ==
          SyntaxKind::super_expression);
    const auto& super_element = require_spelled_node(
        tree, SyntaxKind::element_access_expression, "super[key]");
    CHECK(require_child(tree, super_element, ChildRole::object).kind ==
          SyntaxKind::super_expression);
    CHECK(count_nodes(tree, SyntaxKind::meta_property_expression) == 1U);
    const auto& target = require_spelled_node(
        tree, SyntaxKind::meta_property_expression, "new.target");
    CHECK(target.operator_token == TokenKind::new_keyword);

    std::vector<NodeId> classes;
    for (std::size_t index = 0; index < tree.nodes().size(); ++index) {
        if (tree.nodes()[index].kind == SyntaxKind::class_expression) {
            classes.push_back(node_id(index));
        }
    }
    CHECK(classes.size() == 2U);
    bool found_anonymous_call = false;
    bool found_named_null = false;
    for (const auto class_id : classes) {
        const auto& class_node = tree.node(class_id);
        const auto name = class_node.child(ChildRole::name);
        for (const auto& edge : class_node.children) {
            if (edge.role != ChildRole::heritage ||
                tree.node(edge.node).operator_token !=
                    TokenKind::extends_keyword) {
                continue;
            }
            const auto expression =
                tree.node(edge.node).child(ChildRole::extends_type);
            CHECK(expression.has_value());
            if (!name) {
                CHECK(tree.node(*expression).kind ==
                      SyntaxKind::call_expression);
                found_anonymous_call = true;
            } else if (tree.node(*name).text == "Inner") {
                CHECK(tree.node(*expression).kind == SyntaxKind::null_literal);
                found_named_null = true;
            }
        }
    }
    CHECK(found_anonymous_call);
    CHECK(found_named_null);
    check_tree_spans(tree);
}

void test_parser_modules() {
    auto tree = parse_valid(R"TS(
        import type { Foo as ImportedFoo, Bar } from "./types";
        import * as ns from "./ns";
        import value from "./value";
        export { value, ns };
        export type { ImportedFoo as Foo };
        export * from "./all";
        export default function main(): void {}
    )TS");

    CHECK(count_nodes(tree, SyntaxKind::import_declaration) == 3);
    CHECK(count_nodes(tree, SyntaxKind::export_declaration) == 3);
    CHECK(count_nodes(tree, SyntaxKind::named_imports) == 1);
    CHECK(count_nodes(tree, SyntaxKind::namespace_import) == 1);
    CHECK(count_nodes(tree, SyntaxKind::import_specifier) == 2);
    CHECK(count_nodes(tree, SyntaxKind::named_exports) == 2);
    CHECK(count_nodes(tree, SyntaxKind::export_specifier) == 3);

    bool found_type_only_import = false;
    bool found_type_only_export = false;
    for (const auto& node : tree.nodes()) {
        if (node.kind == SyntaxKind::import_declaration &&
            has_flag(node.flags, NodeFlags::type_only)) {
            found_type_only_import = true;
        }
        if (node.kind == SyntaxKind::export_declaration &&
            has_flag(node.flags, NodeFlags::type_only)) {
            found_type_only_export = true;
        }
        if (node.kind == SyntaxKind::import_declaration ||
            node.kind == SyntaxKind::export_declaration) {
            if (node.child(ChildRole::module_specifier)) {
                CHECK(require_child(tree, node, ChildRole::module_specifier).kind ==
                      SyntaxKind::string_literal);
            }
        }
    }
    CHECK(found_type_only_import);
    CHECK(found_type_only_export);

    const auto& main = require_named_node(tree, SyntaxKind::function_declaration, "main");
    CHECK(has_flag(main.flags, NodeFlags::export_modifier));
    CHECK(has_flag(main.flags, NodeFlags::default_modifier));
    CHECK(main.child(ChildRole::return_type).has_value());
    CHECK(main.child(ChildRole::body).has_value());
    check_tree_spans(tree);
}

void test_parser_generic_arrow_and_greater_than_ambiguities() {
    auto tree = parse_valid(R"TS(
        const identity = <T extends object>(value: T): T => value;
        const compared = a < b > c;
        let nested: Box<Box<number>>;
        const shifted = a >> b;
    )TS");

    const auto& identity = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "identity");
    const auto& arrow = require_child(tree, identity, ChildRole::initializer);
    CHECK(arrow.kind == SyntaxKind::arrow_function);
    CHECK(count_children(arrow, ChildRole::type_parameter) == 1);
    CHECK(count_children(arrow, ChildRole::parameter) == 1);
    CHECK(arrow.child(ChildRole::return_type).has_value());
    CHECK(arrow.child(ChildRole::body).has_value());

    const auto& compared = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "compared");
    const auto& greater = require_child(tree, compared, ChildRole::initializer);
    CHECK(greater.kind == SyntaxKind::binary_expression);
    CHECK(greater.operator_token == TokenKind::greater_than);
    const auto& less = require_child(tree, greater, ChildRole::left);
    CHECK(less.kind == SyntaxKind::binary_expression);
    CHECK(less.operator_token == TokenKind::less_than);

    const auto& nested = require_named_node(tree, SyntaxKind::variable_declaration, "nested");
    const auto& outer_reference = require_child(tree, nested, ChildRole::type);
    CHECK(outer_reference.kind == SyntaxKind::type_reference);
    CHECK(count_children(outer_reference, ChildRole::type_argument) == 1);
    CHECK(require_child(tree, outer_reference, ChildRole::type_argument).kind ==
          SyntaxKind::type_reference);

    const auto& shifted = require_named_node(tree, SyntaxKind::variable_declaration, "shifted");
    const auto& shift = require_child(tree, shifted, ChildRole::initializer);
    CHECK(shift.kind == SyntaxKind::binary_expression);
    CHECK(shift.operator_token == TokenKind::greater_than_greater_than);
    check_tree_spans(tree);
}

void test_parser_regex_and_template_ambiguities() {
    auto tree = parse_valid(R"TS(
        const pattern = /ab+c\/d/gi;
        const quotient = total / count;
        const message = `value=${quotient + 1}!`;
        const nested = `outer ${`inner ${value}`}`;
    )TS");

    const auto& pattern = require_named_node(tree, SyntaxKind::variable_declaration, "pattern");
    CHECK(require_child(tree, pattern, ChildRole::initializer).kind ==
          SyntaxKind::regular_expression_literal);

    const auto& quotient = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "quotient");
    const auto& division = require_child(tree, quotient, ChildRole::initializer);
    CHECK(division.kind == SyntaxKind::binary_expression);
    CHECK(division.operator_token == TokenKind::slash);

    const auto& message = require_named_node(tree, SyntaxKind::variable_declaration, "message");
    const auto& message_template = require_child(tree, message, ChildRole::initializer);
    CHECK(message_template.kind == SyntaxKind::template_expression);
    CHECK(count_children(message_template, ChildRole::template_part) >= 2);
    CHECK(count_nodes(tree, SyntaxKind::template_expression) == 3);
    CHECK(count_nodes(tree, SyntaxKind::template_span) >= 3);
    CHECK(count_nodes(tree, SyntaxKind::regular_expression_literal) == 1);
    check_tree_spans(tree);
}

void test_parser_typescript_expression_forms() {
    auto tree = parse_valid(R"TS(
        const result = input?.items?.[0]?.map?.((x: number) => x!)
            as Output satisfies Contract;
        const asserted = <number>value;
    )TS");

    const auto& result = require_named_node(tree, SyntaxKind::variable_declaration, "result");
    const auto& satisfies = require_child(tree, result, ChildRole::initializer);
    CHECK(satisfies.kind == SyntaxKind::satisfies_expression);
    const auto& as_expression = require_child(tree, satisfies, ChildRole::expression);
    CHECK(as_expression.kind == SyntaxKind::as_expression);
    CHECK(as_expression.child(ChildRole::type).has_value());
    CHECK(satisfies.child(ChildRole::type).has_value());
    CHECK(count_nodes(tree, SyntaxKind::optional_chain_expression) == 1);
    CHECK(count_nodes(tree, SyntaxKind::optional_member_segment) == 2);
    CHECK(count_nodes(tree, SyntaxKind::optional_element_segment) == 1);
    CHECK(count_nodes(tree, SyntaxKind::optional_call_segment) == 1);
    const auto& chain = require_node(tree, SyntaxKind::optional_chain_expression);
    CHECK(chain.child(ChildRole::object).has_value());
    CHECK(count_children(chain, ChildRole::member) == 4);
    for (std::size_t index = 0; index < 4; ++index) {
        const auto& segment = require_child(tree, chain, ChildRole::member, index);
        if (segment.kind == SyntaxKind::optional_member_segment) {
            CHECK(segment.child(ChildRole::property).has_value());
        } else if (segment.kind == SyntaxKind::optional_element_segment) {
            CHECK(segment.child(ChildRole::index).has_value());
        } else {
            CHECK(segment.kind == SyntaxKind::optional_call_segment);
            CHECK(segment.child(ChildRole::argument).has_value());
        }
    }
    CHECK(count_nodes(tree, SyntaxKind::non_null_expression) == 1);
    CHECK(count_nodes(tree, SyntaxKind::arrow_function) == 1);

    const auto& asserted = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "asserted");
    CHECK(require_child(tree, asserted, ChildRole::initializer).kind ==
          SyntaxKind::type_assertion_expression);
    check_tree_spans(tree);
}

void test_parser_async_line_break_is_not_a_modifier() {
    auto tree = parse_valid("async\nfunction work() {}\n");

    const auto& root = tree.node(tree.root());
    CHECK(count_children(root, ChildRole::statement) == 2);
    const auto& async_statement = require_child(tree, root, ChildRole::statement, 0);
    CHECK(async_statement.kind == SyntaxKind::expression_statement);
    const auto& async_identifier = require_child(tree, async_statement,
                                                 ChildRole::expression);
    CHECK(async_identifier.kind == SyntaxKind::identifier);
    CHECK(async_identifier.text == "async");

    const auto& function = require_named_node(tree, SyntaxKind::function_declaration,
                                              "work");
    CHECK(!has_flag(function.flags, NodeFlags::async_modifier));
    CHECK(require_token(tree.tokens(), TokenKind::function_keyword)
              .has_leading_line_break());
    check_tree_spans(tree);
}

void test_parser_export_default_async_function() {
    auto tree = parse_valid("export default async function load() {}\n");

    const auto& function = require_named_node(tree, SyntaxKind::function_declaration,
                                              "load");
    CHECK(has_flag(function.flags, NodeFlags::export_modifier));
    CHECK(has_flag(function.flags, NodeFlags::default_modifier));
    CHECK(has_flag(function.flags, NodeFlags::async_modifier));
    CHECK(function.child(ChildRole::body).has_value());
    check_tree_spans(tree);
}

void test_parser_anonymous_default_declarations() {
    auto function_tree = parse_valid("export default function () {}\n");
    const auto& function = require_node(function_tree, SyntaxKind::function_declaration);
    CHECK(has_flag(function.flags, NodeFlags::export_modifier));
    CHECK(has_flag(function.flags, NodeFlags::default_modifier));
    CHECK(!function.child(ChildRole::name).has_value());
    CHECK(function.child(ChildRole::body).has_value());
    check_tree_spans(function_tree);

    auto class_tree = parse_valid("export default class {}\n");
    const auto& class_node = require_node(class_tree, SyntaxKind::class_declaration);
    CHECK(has_flag(class_node.flags, NodeFlags::export_modifier));
    CHECK(has_flag(class_node.flags, NodeFlags::default_modifier));
    CHECK(!class_node.child(ChildRole::name).has_value());
    CHECK(require_child(class_tree, class_node, ChildRole::body).kind ==
          SyntaxKind::class_body);
    check_tree_spans(class_tree);
}

void test_parser_const_enum() {
    auto tree = parse_valid("const enum Color { Red, Green = 2 }\n");

    const auto& declaration = require_named_node(tree, SyntaxKind::enum_declaration,
                                                 "Color");
    CHECK(has_flag(declaration.flags, NodeFlags::const_declaration));
    CHECK(count_children(declaration, ChildRole::member) == 2);
    CHECK(count_nodes(tree, SyntaxKind::enum_member) == 2);
    check_tree_spans(tree);
}

void test_parser_declare_global() {
    auto tree = parse_valid(R"TS(
        declare global {
            interface Window { value: number; }
        }
    )TS");

    const auto& declaration = require_named_node(tree, SyntaxKind::namespace_declaration,
                                                 "global");
    CHECK(has_flag(declaration.flags, NodeFlags::declare_modifier));
    CHECK(has_flag(declaration.flags, NodeFlags::ambient));
    CHECK(require_child(tree, declaration, ChildRole::body).kind ==
          SyntaxKind::module_block);
    const auto& window = require_named_node(tree, SyntaxKind::interface_declaration,
                                            "Window");
    CHECK(has_flag(window.flags, NodeFlags::ambient));
    check_tree_spans(tree);
}

void test_parser_await_using() {
    auto tree = parse_valid("await using resource = acquire();\n");

    const auto& statement = require_node(tree, SyntaxKind::variable_statement);
    CHECK(has_flag(statement.flags, NodeFlags::await_modifier));
    const auto& list = require_child(tree, statement, ChildRole::declaration);
    CHECK(list.kind == SyntaxKind::using_declaration);
    CHECK(has_flag(list.flags, NodeFlags::const_declaration));
    CHECK(count_children(list, ChildRole::declaration) == 1);
    const auto& resource = require_named_node(tree, SyntaxKind::variable_declaration,
                                              "resource");
    CHECK(require_child(tree, resource, ChildRole::initializer).kind ==
          SyntaxKind::call_expression);
    check_tree_spans(tree);
}

void test_parser_optional_generic_call() {
    auto tree = parse_valid("const result = fn?.<T>(x);\n");

    const auto& result = require_named_node(tree, SyntaxKind::variable_declaration,
                                            "result");
    const auto& chain = require_child(tree, result, ChildRole::initializer);
    CHECK(chain.kind == SyntaxKind::optional_chain_expression);
    CHECK(has_flag(chain.flags, NodeFlags::optional));
    CHECK(require_child(tree, chain, ChildRole::object).text == "fn");
    CHECK(count_children(chain, ChildRole::member) == 1);
    const auto& call = require_child(tree, chain, ChildRole::member);
    CHECK(call.kind == SyntaxKind::optional_call_segment);
    CHECK(has_flag(call.flags, NodeFlags::optional));
    CHECK(count_children(call, ChildRole::type_argument) == 1);
    CHECK(count_children(call, ChildRole::argument) == 1);
    CHECK(require_child(tree, call, ChildRole::type_argument).kind ==
          SyntaxKind::type_reference);
    CHECK(require_child(tree, call, ChildRole::argument).text == "x");
    check_tree_spans(tree);
}

void test_parser_resource_limits() {
    ParseOptions depth_options;
    depth_options.maximum_nesting_depth = 4;
    depth_options.maximum_diagnostics = 32;

    std::string deeply_nested = "const deep = ";
    deeply_nested.append(16, '(');
    deeply_nested += '1';
    deeply_nested.append(16, ')');
    deeply_nested += "; const afterDepth = 2;";
    auto depth_tree = parse(std::move(deeply_nested), "depth-limit.ts", depth_options);
    CHECK(depth_tree.has_errors());
    CHECK(depth_tree.diagnostics().size() <= depth_options.maximum_diagnostics);
    CHECK(has_diagnostic(depth_tree.diagnostics(), DiagnosticCode::unexpected_token));
    CHECK(count_nodes(depth_tree, SyntaxKind::error_expression) >= 1);
    static_cast<void>(require_named_node(depth_tree, SyntaxKind::variable_declaration,
                                         "afterDepth"));
    CHECK(depth_tree.node(depth_tree.root()).span.end == depth_tree.source().size());

    ParseOptions diagnostic_options;
    diagnostic_options.maximum_diagnostics = 3;
    auto diagnostic_tree = parse(
        "let a = ; let b = ; let c = ; let d = ; let e = ; const afterErrors = 1;",
        "diagnostic-limit.ts", diagnostic_options);
    CHECK(diagnostic_tree.has_errors());
    CHECK(diagnostic_tree.diagnostics().size() == diagnostic_options.maximum_diagnostics);
    CHECK(count_nodes(diagnostic_tree, SyntaxKind::error_expression) == 5);
    static_cast<void>(require_named_node(diagnostic_tree, SyntaxKind::variable_declaration,
                                         "afterErrors"));
    CHECK(diagnostic_tree.node(diagnostic_tree.root()).span.end ==
          diagnostic_tree.source().size());
}

void test_parser_recent_typescript_regressions() {
    auto tree = parse_valid(R"TS(
        const object = { async *generate() { yield await next(); } };
        const makeStringBox = makeBox<string>;
        const factoryName = makeBox<string>.name;
        class ContextualNames {
            static() {} async() {}
            static = 1; async = 2; readonly = 3; accessor = 4;
        }
        interface Accessors {
            get value(): string;
            set value(next: string);
        }
        export default interface DefaultShape { value: string }
        export import LegacyAlias = Namespace.Value;
        type Predicate<T> = (value: unknown) => value is T;
    )TS");

    bool found_async_generator = false;
    for (const auto& node : tree.nodes()) {
        if (node.kind == SyntaxKind::method_declaration &&
            has_flag(node.flags, NodeFlags::async_modifier) &&
            has_flag(node.flags, NodeFlags::generator)) {
            found_async_generator = true;
        }
    }
    CHECK(found_async_generator);
    CHECK(count_nodes(tree, SyntaxKind::instantiation_expression) == 2);
    CHECK(count_nodes(tree, SyntaxKind::get_accessor_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::set_accessor_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::import_equals_declaration) == 1);
    CHECK(count_nodes(tree, SyntaxKind::type_predicate) == 1);

    const auto& contextual = require_named_node(tree, SyntaxKind::class_declaration,
                                                "ContextualNames");
    CHECK(require_child(tree, contextual, ChildRole::body).kind == SyntaxKind::class_body);
    CHECK(count_nodes(tree, SyntaxKind::method_declaration) >= 3);
    static_cast<void>(require_named_node(tree, SyntaxKind::property_declaration, "static"));
    static_cast<void>(require_named_node(tree, SyntaxKind::property_declaration, "async"));
    static_cast<void>(require_named_node(tree, SyntaxKind::property_declaration, "readonly"));
    static_cast<void>(require_named_node(tree, SyntaxKind::property_declaration, "accessor"));

    const auto& default_interface = require_named_node(
        tree, SyntaxKind::interface_declaration, "DefaultShape");
    CHECK(has_flag(default_interface.flags, NodeFlags::export_modifier));
    CHECK(has_flag(default_interface.flags, NodeFlags::default_modifier));
    check_tree_spans(tree);
}

void test_parser_invalid_assignment_targets() {
    auto tree = parse(R"TS(
        optional?.value = 1;
        optional?.value += 1;
        ({ value } += source);
        [value] *= source;
        ({ value } = source);
        [value] = source;
    )TS", "targets.ts");

    CHECK(tree.has_errors());
    CHECK(static_cast<std::size_t>(std::count_if(
              tree.diagnostics().begin(), tree.diagnostics().end(),
              [](const Diagnostic& diagnostic) {
                  return diagnostic.code == DiagnosticCode::invalid_assignment_target;
              })) == 4);
    check_tree_spans(tree);
}

void test_empty_strings_and_escape_recovery() {
    auto tree = parse_valid("const empty = \"\"; import \"\";");
    const auto& empty = require_named_node(tree, SyntaxKind::variable_declaration, "empty");
    CHECK(require_child(tree, empty, ChildRole::initializer).text.empty());
    const auto& import_node = require_node(tree, SyntaxKind::import_declaration);
    CHECK(require_child(tree, import_node, ChildRole::module_specifier).text.empty());

    auto surrogate = lex_valid("\"\\uD800\"");
    const auto& surrogate_token = require_token(surrogate.tokens,
                                                TokenKind::string_literal);
    CHECK(surrogate_token.value.size() == 3);
    CHECK(static_cast<unsigned char>(surrogate_token.value[0]) == 0xEDU);
    auto surrogate_tree = parse_valid("const lone = \"\\uD800\";");
    CHECK(surrogate_tree.dump().find("\\uD800") != std::string::npos);

    const std::string escaped_non_ascii = "`a${x}\\\xC3\xA9`";
    auto continued_template = lex_valid(escaped_non_ascii);
    const auto& tail = require_token(continued_template.tokens,
                                     TokenKind::template_tail);
    CHECK(tail.value == std::string("\xC3\xA9"));

    auto invalid_identifier = lex("let \\uD800 = 1;", "surrogate.ts");
    CHECK(invalid_identifier.has_errors());
    CHECK(has_diagnostic(invalid_identifier.diagnostics,
                         DiagnosticCode::invalid_identifier_escape));

    auto malformed = lex("\"\\u{oops\"; const recovered = 1;", "escape.ts");
    CHECK(malformed.has_errors());
    CHECK(has_diagnostic(malformed.diagnostics,
                         DiagnosticCode::invalid_escape_sequence));
    CHECK(count_tokens(malformed.tokens, TokenKind::const_keyword) == 1);

    auto malformed_identifier = lex("let \\u{oops; const recovered = 1;",
                                    "identifier-escape.ts");
    CHECK(malformed_identifier.has_errors());
    CHECK(count_tokens(malformed_identifier.tokens, TokenKind::const_keyword) == 1);

    auto equivalent = lex_valid("\"\\xE9\" \"\xC3\xA9\"");
    const auto& escaped_latin = require_token(equivalent.tokens,
                                              TokenKind::string_literal, 0);
    const auto& direct_latin = require_token(equivalent.tokens,
                                             TokenKind::string_literal, 1);
    CHECK(escaped_latin.value == direct_latin.value);

    auto braced_surrogate = lex_valid("\"\\u{D800}\"");
    CHECK(require_token(braced_surrogate.tokens, TokenKind::string_literal)
              .value.size() == 3);

    std::string invalid_comment = "//";
    invalid_comment.push_back(static_cast<char>(0xFF));
    auto invalid_trivia = lex(std::move(invalid_comment), "comment.ts");
    CHECK(has_diagnostic(invalid_trivia.diagnostics, DiagnosticCode::invalid_utf8));
}

void test_tagged_template_invalid_cooked_value() {
    auto tagged = parse_valid("const value = tag`\\unicode`;");
    const auto& tagged_template = require_node(
        tagged, SyntaxKind::tagged_template_expression);
    const auto& part = require_child(tagged, tagged_template,
                                     ChildRole::template_part);
    CHECK(has_flag(part.flags, NodeFlags::cooked_missing));

    auto lexed_tagged = lex("tag`\\unicode`", "tagged.ts");
    CHECK(!lexed_tagged.has_errors());
    CHECK(has_flag(require_token(lexed_tagged.tokens,
                                 TokenKind::no_substitution_template_literal).flags,
                   TokenFlags::invalid_template_escape));

    auto untagged = parse("const value = `\\unicode`;", "untagged.ts");
    CHECK(untagged.has_errors());
    CHECK(has_diagnostic(untagged.diagnostics(),
                         DiagnosticCode::invalid_escape_sequence));
}

void test_lexer_public_rescan_and_numeric_recovery() {
    auto source = SourceText::from(">");
    Lexer lexer(source);
    Token forged;
    forged.kind = TokenKind::greater_than;
    forged.span = {0, std::numeric_limits<std::size_t>::max()};
    const auto unchanged = lexer.rescan_greater_than(forged);
    CHECK(unchanged.span.end == forged.span.end);
    CHECK(lexer.scan().kind == TokenKind::greater_than);

    for (const auto spelling : {"0_1", "01.2", "01e2"}) {
        auto invalid = lex(spelling, "number.ts");
        CHECK(has_diagnostic(invalid.diagnostics,
                             DiagnosticCode::invalid_numeric_literal));
    }
    auto hexadecimal_property = lex_valid("0x1.toString()");
    check_token_sequence(hexadecimal_property.tokens,
                         {TokenKind::numeric_literal, TokenKind::dot,
                          TokenKind::identifier, TokenKind::open_paren,
                          TokenKind::close_paren, TokenKind::end_of_file});
    auto division = lex_valid("undefined / 2");
    CHECK(count_tokens(division.tokens, TokenKind::slash) == 1);
}

void test_dump_handles_deep_iterative_tree() {
    std::string source = "const value = a";
    for (std::size_t index = 0; index < 1200; ++index) {
        source += "+a";
    }
    source += ';';
    auto tree = parse_valid(std::move(source));
    const auto dump = tree.dump();
    CHECK(!dump.empty());
    CHECK(dump.find("BinaryExpression") != std::string::npos);

    auto first = parse_valid("const first = 1;");
    auto second = parse_valid("const second = 2;");
    bool rejected_foreign_id = false;
    try {
        static_cast<void>(second.node(first.root()));
    } catch (const std::out_of_range&) {
        rejected_foreign_id = true;
    }
    CHECK(rejected_foreign_id);
}

void test_binding_and_legacy_decorator_diagnostics() {
    auto reserved = parse("let if = 1; function return() {}", "reserved.ts");
    CHECK(reserved.has_errors());
    CHECK(has_diagnostic(reserved.diagnostics(), DiagnosticCode::expected_identifier));

    ParseOptions options;
    options.allow_legacy_decorators = false;
    auto decorated = parse("class C { method(@legacy value: number) {} }",
                           "decorator.ts", options);
    CHECK(decorated.has_errors());
    CHECK(has_diagnostic(decorated.diagnostics(), DiagnosticCode::unexpected_token));
    check_tree_spans(decorated);
}

void test_parser_recovery_keeps_following_declarations() {
    auto tree = parse(R"TS(
        let broken = ;
        const good = 42;
        if (good { use(good); }
        type Bad = { item: ; next: string };
        function after(value: number): number { return value; }
        const tail = "ok";
    )TS", "recovery.ts");

    CHECK(tree.has_errors());
    CHECK(tree.diagnostics().size() >= 3);
    CHECK(has_diagnostic(tree.diagnostics(), DiagnosticCode::expected_expression));
    CHECK(has_diagnostic(tree.diagnostics(), DiagnosticCode::expected_token));
    CHECK(has_diagnostic(tree.diagnostics(), DiagnosticCode::invalid_type) ||
          has_diagnostic(tree.diagnostics(), DiagnosticCode::expected_token));
    CHECK(count_nodes(tree, SyntaxKind::error_expression) >= 1);
    CHECK(count_nodes(tree, SyntaxKind::error_type) >= 1);

    static_cast<void>(require_named_node(tree, SyntaxKind::variable_declaration, "good"));
    static_cast<void>(require_named_node(tree, SyntaxKind::type_alias_declaration, "Bad"));
    static_cast<void>(require_named_node(tree, SyntaxKind::function_declaration, "after"));
    static_cast<void>(require_named_node(tree, SyntaxKind::variable_declaration, "tail"));
    CHECK(tree.node(tree.root()).kind == SyntaxKind::source_file);
    CHECK(tree.node(tree.root()).span.end == tree.source().size());
}

void test_parser_restricted_line_break_recovery() {
    auto tree = parse("function f() { throw\nvalue; const afterThrow = 1; }",
                      "line-break.ts");
    CHECK(tree.has_errors());
    CHECK(has_diagnostic(tree.diagnostics(), DiagnosticCode::line_break_not_permitted));
    static_cast<void>(require_named_node(tree, SyntaxKind::variable_declaration,
                                         "afterThrow"));
    CHECK(count_nodes(tree, SyntaxKind::function_declaration) == 1);
}

void run_test(const std::string_view name, void (*const test)()) {
    try {
        test();
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("source_text_utf16_and_crlf", test_source_text_utf16_and_crlf);
        run_test("source_text_all_line_endings", test_source_text_all_line_endings);
        run_test("lexer_literals_and_keywords", test_lexer_literals_and_keywords);
        run_test("lexer_operators_comments_and_line_breaks",
                 test_lexer_operators_comments_and_line_breaks);
        run_test("lexer_templates_and_contextual_rescans",
                 test_lexer_templates_and_contextual_rescans);
        run_test("lexer_reports_unterminated_literals",
                 test_lexer_reports_unterminated_literals);
        run_test("parser_vertical_slice_add", test_parser_vertical_slice_add);
        run_test("parser_expression_precedence", test_parser_expression_precedence);
        run_test("parser_object_array_and_reference_forms",
                 test_parser_object_array_and_reference_forms);
        run_test("parser_object_literal_recovery_keeps_following_nodes",
                 test_parser_object_literal_recovery_keeps_following_nodes);
        run_test("parser_malformed_object_accessors_do_not_leak_into_properties",
                 test_parser_malformed_object_accessors_do_not_leak_into_properties);
        run_test("parser_reference_form_spans_are_exact",
                 test_parser_reference_form_spans_are_exact);
        run_test("parser_new_instanceof_and_meta_property_forms",
                 test_parser_new_instanceof_and_meta_property_forms);
        run_test("parser_functions_and_core_control_flow",
                 test_parser_functions_and_core_control_flow);
        run_test("parser_extended_control_flow", test_parser_extended_control_flow);
        run_test("parser_typescript_types", test_parser_typescript_types);
        run_test("parser_classes", test_parser_classes);
        run_test("parser_runtime_inheritance_super_and_new_target_forms",
                 test_parser_runtime_inheritance_super_and_new_target_forms);
        run_test("parser_modules", test_parser_modules);
        run_test("parser_generic_arrow_and_greater_than_ambiguities",
                 test_parser_generic_arrow_and_greater_than_ambiguities);
        run_test("parser_regex_and_template_ambiguities",
                 test_parser_regex_and_template_ambiguities);
        run_test("parser_typescript_expression_forms",
                 test_parser_typescript_expression_forms);
        run_test("parser_async_line_break_is_not_a_modifier",
                 test_parser_async_line_break_is_not_a_modifier);
        run_test("parser_export_default_async_function",
                 test_parser_export_default_async_function);
        run_test("parser_anonymous_default_declarations",
                 test_parser_anonymous_default_declarations);
        run_test("parser_const_enum", test_parser_const_enum);
        run_test("parser_declare_global", test_parser_declare_global);
        run_test("parser_await_using", test_parser_await_using);
        run_test("parser_optional_generic_call", test_parser_optional_generic_call);
        run_test("parser_resource_limits", test_parser_resource_limits);
        run_test("parser_recent_typescript_regressions",
                 test_parser_recent_typescript_regressions);
        run_test("parser_invalid_assignment_targets",
                 test_parser_invalid_assignment_targets);
        run_test("empty_strings_and_escape_recovery",
                 test_empty_strings_and_escape_recovery);
        run_test("tagged_template_invalid_cooked_value",
                 test_tagged_template_invalid_cooked_value);
        run_test("lexer_public_rescan_and_numeric_recovery",
                 test_lexer_public_rescan_and_numeric_recovery);
        run_test("dump_handles_deep_iterative_tree",
                 test_dump_handles_deep_iterative_tree);
        run_test("binding_and_legacy_decorator_diagnostics",
                 test_binding_and_legacy_decorator_diagnostics);
        run_test("parser_recovery_keeps_following_declarations",
                 test_parser_recovery_keeps_following_declarations);
        run_test("parser_restricted_line_break_recovery",
                 test_parser_restricted_line_break_recovery);
        std::cout << "all frontend tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
