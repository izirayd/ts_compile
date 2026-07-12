#include <tsc/frontend/parser.hpp>

#include <tsc/frontend/lexer.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tsc::frontend {
namespace {

[[nodiscard]] bool is_identifier_name_token(const TokenKind kind) noexcept {
    return kind == TokenKind::identifier || is_keyword(kind);
}

[[nodiscard]] std::uint32_t next_syntax_arena_id() noexcept {
    static std::atomic<std::uint32_t> next{1U};
    auto value = next.fetch_add(1U, std::memory_order_relaxed);
    if (value == 0U) {
        value = next.fetch_add(1U, std::memory_order_relaxed);
    }
    return value;
}

[[nodiscard]] bool is_literal_property_name_token(const TokenKind kind) noexcept {
    return is_identifier_name_token(kind) || kind == TokenKind::string_literal ||
           kind == TokenKind::numeric_literal || kind == TokenKind::bigint_literal;
}

[[nodiscard]] bool starts_type(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::identifier:
    case TokenKind::private_identifier:
    case TokenKind::any_keyword:
    case TokenKind::unknown_keyword:
    case TokenKind::never_keyword:
    case TokenKind::number_keyword:
    case TokenKind::string_keyword:
    case TokenKind::boolean_keyword:
    case TokenKind::bigint_keyword:
    case TokenKind::symbol_keyword:
    case TokenKind::object_keyword:
    case TokenKind::undefined_keyword:
    case TokenKind::void_keyword:
    case TokenKind::null_keyword:
    case TokenKind::this_keyword:
    case TokenKind::true_keyword:
    case TokenKind::false_keyword:
    case TokenKind::typeof_keyword:
    case TokenKind::keyof_keyword:
    case TokenKind::readonly_keyword:
    case TokenKind::unique_keyword:
    case TokenKind::infer_keyword:
    case TokenKind::import_keyword:
    case TokenKind::new_keyword:
    case TokenKind::abstract_keyword:
    case TokenKind::string_literal:
    case TokenKind::numeric_literal:
    case TokenKind::bigint_literal:
    case TokenKind::no_substitution_template_literal:
    case TokenKind::template_head:
    case TokenKind::open_paren:
    case TokenKind::open_bracket:
    case TokenKind::open_brace:
    case TokenKind::less_than:
    case TokenKind::bar:
    case TokenKind::ampersand:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] int binary_precedence(const TokenKind kind, const bool allow_in) noexcept {
    switch (kind) {
    case TokenKind::question_question: return 1;
    case TokenKind::bar_bar: return 2;
    case TokenKind::ampersand_ampersand: return 3;
    case TokenKind::bar: return 4;
    case TokenKind::caret: return 5;
    case TokenKind::ampersand: return 6;
    case TokenKind::equals_equals:
    case TokenKind::exclamation_equals:
    case TokenKind::equals_equals_equals:
    case TokenKind::exclamation_equals_equals:
        return 7;
    case TokenKind::less_than:
    case TokenKind::less_than_equals:
    case TokenKind::greater_than:
    case TokenKind::greater_than_equals:
    case TokenKind::instanceof_keyword:
    case TokenKind::as_keyword:
    case TokenKind::satisfies_keyword:
        return 8;
    case TokenKind::in_keyword:
        return allow_in ? 8 : 0;
    case TokenKind::less_than_less_than:
    case TokenKind::greater_than_greater_than:
    case TokenKind::greater_than_greater_than_greater_than:
        return 9;
    case TokenKind::plus:
    case TokenKind::minus:
        return 10;
    case TokenKind::asterisk:
    case TokenKind::slash:
    case TokenKind::percent:
        return 11;
    case TokenKind::asterisk_asterisk:
        return 12;
    default:
        return 0;
    }
}

[[nodiscard]] bool is_logical_operator(const TokenKind kind) noexcept {
    return kind == TokenKind::ampersand_ampersand || kind == TokenKind::bar_bar ||
           kind == TokenKind::question_question;
}

[[nodiscard]] bool is_prefix_unary_operator(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::plus:
    case TokenKind::minus:
    case TokenKind::exclamation:
    case TokenKind::tilde:
    case TokenKind::typeof_keyword:
    case TokenKind::void_keyword:
    case TokenKind::delete_keyword:
    case TokenKind::plus_plus:
    case TokenKind::minus_minus:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] NodeFlags modifier_flag(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::export_keyword: return NodeFlags::export_modifier;
    case TokenKind::default_keyword: return NodeFlags::default_modifier;
    case TokenKind::declare_keyword: return NodeFlags::declare_modifier;
    case TokenKind::async_keyword: return NodeFlags::async_modifier;
    case TokenKind::abstract_keyword: return NodeFlags::abstract_modifier;
    case TokenKind::static_keyword: return NodeFlags::static_modifier;
    case TokenKind::readonly_keyword: return NodeFlags::readonly_modifier;
    case TokenKind::public_keyword: return NodeFlags::public_modifier;
    case TokenKind::protected_keyword: return NodeFlags::protected_modifier;
    case TokenKind::private_keyword: return NodeFlags::private_modifier;
    case TokenKind::override_keyword: return NodeFlags::override_modifier;
    case TokenKind::accessor_keyword: return NodeFlags::accessor_modifier;
    case TokenKind::in_keyword: return NodeFlags::in_modifier;
    case TokenKind::out_keyword: return NodeFlags::out_modifier;
    default: return NodeFlags::none;
    }
}

[[nodiscard]] bool is_declaration_modifier(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::declare_keyword:
    case TokenKind::async_keyword:
    case TokenKind::abstract_keyword:
    case TokenKind::readonly_keyword:
    case TokenKind::public_keyword:
    case TokenKind::protected_keyword:
    case TokenKind::private_keyword:
    case TokenKind::override_keyword:
    case TokenKind::accessor_keyword:
    case TokenKind::static_keyword:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool is_greater_token(const TokenKind kind) noexcept {
    switch (kind) {
    case TokenKind::greater_than:
    case TokenKind::greater_than_equals:
    case TokenKind::greater_than_greater_than:
    case TokenKind::greater_than_greater_than_equals:
    case TokenKind::greater_than_greater_than_greater_than:
    case TokenKind::greater_than_greater_than_greater_than_equals:
        return true;
    default:
        return false;
    }
}

} // namespace

class Parser::Impl final {
public:
    Impl(std::shared_ptr<const SourceText> source, ParseOptions options)
        : source_(std::move(source)), options_(options), lexer_(source_) {
        if (!source_) {
            throw std::invalid_argument("parser source must not be null");
        }
        constexpr std::size_t hard_nesting_limit = 128;
        options_.maximum_nesting_depth =
            std::min(options_.maximum_nesting_depth, hard_nesting_limit);
        current_ = lexer_.scan();
    }

    [[nodiscard]] SyntaxTree parse_file();

private:
    struct Mark final {
        Lexer::Checkpoint lexer;
        Token current;
        std::size_t token_count = 0;
        std::size_t diagnostic_count = 0;
        std::size_t node_count = 0;
        std::size_t previous_end = 0;
        bool in_function = false;
        bool in_async = false;
        bool in_generator = false;
        bool allow_return = false;
    };

    struct Modifiers final {
        std::size_t start = 0;
        NodeFlags flags = NodeFlags::none;
        std::vector<NodeId> decorators;
    };

    class RecursionGuard final {
    public:
        explicit RecursionGuard(std::size_t& depth) noexcept : depth_(depth) {
            ++depth_;
        }
        ~RecursionGuard() { --depth_; }

        RecursionGuard(const RecursionGuard&) = delete;
        RecursionGuard& operator=(const RecursionGuard&) = delete;

    private:
        std::size_t& depth_;
    };

    std::shared_ptr<const SourceText> source_;
    ParseOptions options_;
    Lexer lexer_;
    Token current_;
    std::vector<Token> tokens_;
    std::vector<Diagnostic> diagnostics_;
    std::vector<SyntaxNode> nodes_;
    std::uint32_t arena_id_ = next_syntax_arena_id();
    std::size_t previous_end_ = 0;
    std::size_t nesting_depth_ = 0;
    bool parsed_ = false;
    bool in_function_ = false;
    bool in_async_ = false;
    bool in_generator_ = false;
    bool allow_return_ = false;

    [[nodiscard]] bool at(TokenKind kind) const noexcept { return current_.kind == kind; }
    [[nodiscard]] bool at_identifier_name() const noexcept {
        return is_identifier_name_token(current_.kind);
    }
    [[nodiscard]] std::size_t position() const noexcept { return current_.span.begin; }
    [[nodiscard]] std::string raw(const Token& token) const {
        return std::string(source_->slice(token.span));
    }

    [[nodiscard]] Token consume();
    [[nodiscard]] bool consume_if(TokenKind kind);
    [[nodiscard]] Token expect(TokenKind kind, std::string_view expectation = {});
    void semicolon();
    void report(DiagnosticCode code, SourceSpan span, std::string message);
    void report_expected(TokenKind kind, std::string_view expectation = {});

    [[nodiscard]] Mark mark() const;
    void restore(const Mark& mark);

    [[nodiscard]] NodeId make_node(SyntaxKind kind,
                                   std::size_t start,
                                   std::size_t end,
                                   std::vector<SyntaxChild> children = {},
                                   NodeFlags flags = NodeFlags::none,
                                   TokenKind operator_token = TokenKind::unknown,
                                   std::string text = {});
    [[nodiscard]] NodeId missing_node(SyntaxKind kind = SyntaxKind::missing);
    static void add(std::vector<SyntaxChild>& children, ChildRole role, NodeId node);
    static void add_many(std::vector<SyntaxChild>& children,
                         ChildRole role,
                         std::span<const NodeId> nodes);

    [[nodiscard]] NodeId parse_statement();
    [[nodiscard]] NodeId parse_declaration_after_modifiers(Modifiers modifiers,
                                                           bool allow_expression_fallback);
    [[nodiscard]] Modifiers parse_modifiers(bool include_export = false,
                                            bool stop_before_contextual_name = false);
    [[nodiscard]] NodeId parse_decorator();
    [[nodiscard]] NodeId parse_block();
    [[nodiscard]] NodeId parse_variable_statement(NodeFlags outer_flags = NodeFlags::none,
                                                  std::size_t forced_start = NodeId::invalid_value,
                                                  bool consume_terminator = true,
                                                  bool allow_in = true);
    [[nodiscard]] NodeId parse_variable_declaration_list(bool allow_in);
    [[nodiscard]] NodeId parse_variable_declaration(bool allow_in);
    [[nodiscard]] NodeId parse_function(bool declaration,
                                        std::size_t start,
                                        NodeFlags flags,
                                        std::vector<NodeId> decorators = {});
    [[nodiscard]] std::vector<NodeId> parse_parameters();
    [[nodiscard]] NodeId parse_parameter();
    [[nodiscard]] NodeId parse_if_statement();
    [[nodiscard]] NodeId parse_while_statement();
    [[nodiscard]] NodeId parse_do_statement();
    [[nodiscard]] NodeId parse_for_statement();
    [[nodiscard]] NodeId parse_switch_statement();
    [[nodiscard]] NodeId parse_try_statement();
    [[nodiscard]] NodeId parse_jump_statement(SyntaxKind kind);
    [[nodiscard]] NodeId parse_return_statement();
    [[nodiscard]] NodeId parse_throw_statement();
    [[nodiscard]] NodeId parse_class(bool declaration,
                                     std::size_t start,
                                     NodeFlags flags,
                                     std::vector<NodeId> decorators = {});
    [[nodiscard]] NodeId parse_class_member();
    [[nodiscard]] NodeId parse_interface(std::size_t start, NodeFlags flags);
    [[nodiscard]] NodeId parse_type_alias(std::size_t start, NodeFlags flags);
    [[nodiscard]] NodeId parse_enum(std::size_t start, NodeFlags flags);
    [[nodiscard]] NodeId parse_namespace(std::size_t start, NodeFlags flags);
    [[nodiscard]] NodeId parse_import_declaration();
    [[nodiscard]] NodeId parse_export_declaration();
    [[nodiscard]] NodeId parse_named_imports(bool exports);
    [[nodiscard]] NodeId parse_import_attributes();

    [[nodiscard]] NodeId parse_binding_name();
    [[nodiscard]] NodeId parse_binding_pattern(bool object_pattern);
    [[nodiscard]] NodeId parse_binding_identifier();
    [[nodiscard]] NodeId parse_identifier_node(bool private_allowed = false);
    [[nodiscard]] NodeId parse_property_name();

    [[nodiscard]] NodeId parse_expression(bool allow_in = true);
    [[nodiscard]] NodeId parse_assignment_expression(bool allow_in);
    [[nodiscard]] std::optional<NodeId> try_parse_arrow_function();
    [[nodiscard]] NodeId parse_conditional_expression(bool allow_in);
    [[nodiscard]] NodeId parse_binary_expression(int minimum_precedence, bool allow_in);
    [[nodiscard]] NodeId parse_unary_expression();
    [[nodiscard]] NodeId parse_postfix_expression();
    [[nodiscard]] NodeId parse_postfix_tail(NodeId expression,
                                            bool allow_calls = true,
                                            bool allow_updates = true);
    [[nodiscard]] NodeId parse_primary_expression();
    [[nodiscard]] NodeId parse_array_literal();
    [[nodiscard]] NodeId parse_object_literal();
    [[nodiscard]] NodeId parse_template_literal(NodeId tag = {});
    [[nodiscard]] NodeId parse_new_expression();
    [[nodiscard]] std::vector<NodeId> parse_arguments();

    [[nodiscard]] NodeId parse_type();
    [[nodiscard]] NodeId parse_conditional_type();
    [[nodiscard]] NodeId parse_union_type();
    [[nodiscard]] NodeId parse_intersection_type();
    [[nodiscard]] NodeId parse_postfix_type();
    [[nodiscard]] NodeId parse_primary_type();
    [[nodiscard]] NodeId parse_type_reference();
    [[nodiscard]] NodeId parse_type_literal_or_mapped();
    [[nodiscard]] NodeId parse_type_member();
    [[nodiscard]] NodeId parse_tuple_type();
    [[nodiscard]] NodeId parse_function_or_parenthesized_type();
    [[nodiscard]] NodeId parse_template_literal_type();
    [[nodiscard]] std::vector<NodeId> parse_type_parameters();
    [[nodiscard]] std::vector<NodeId> parse_type_arguments(bool* closed = nullptr);
    [[nodiscard]] NodeId parse_return_type();
    void consume_type_greater_than();

    [[nodiscard]] bool can_start_declaration_after_modifiers() const noexcept;
    [[nodiscard]] bool is_statement_terminator() const noexcept;
    [[nodiscard]] std::size_t node_end(NodeId id) const noexcept;
};

Token Parser::Impl::consume() {
    const auto token = current_;
    tokens_.push_back(token);
    previous_end_ = token.span.end;
    if (token.kind != TokenKind::end_of_file) {
        current_ = lexer_.scan();
    }
    return token;
}

bool Parser::Impl::consume_if(const TokenKind kind) {
    if (!at(kind)) {
        return false;
    }
    static_cast<void>(consume());
    return true;
}

Token Parser::Impl::expect(const TokenKind kind, const std::string_view expectation) {
    if (at(kind)) {
        return consume();
    }
    report_expected(kind, expectation);
    Token missing;
    missing.kind = kind;
    missing.span = {position(), position()};
    missing.flags = current_.flags;
    return missing;
}

void Parser::Impl::semicolon() {
    if (consume_if(TokenKind::semicolon)) {
        return;
    }
    if (at(TokenKind::close_brace) || at(TokenKind::end_of_file) ||
        current_.has_leading_line_break()) {
        return;
    }
    report_expected(TokenKind::semicolon);
}

void Parser::Impl::report(const DiagnosticCode code,
                          const SourceSpan span,
                          std::string message) {
    if (diagnostics_.size() >= options_.maximum_diagnostics) {
        return;
    }
    diagnostics_.push_back(Diagnostic{code, DiagnosticSeverity::error, span, std::move(message)});
}

void Parser::Impl::report_expected(const TokenKind kind, const std::string_view expectation) {
    std::string message = "expected ";
    if (!expectation.empty()) {
        message += expectation;
    } else {
        message += '\'';
        message += token_kind_name(kind);
        message += '\'';
    }
    message += ", found '";
    message += token_kind_name(current_.kind);
    message += '\'';
    report(DiagnosticCode::expected_token, current_.span, std::move(message));
}

Parser::Impl::Mark Parser::Impl::mark() const {
    return Mark{lexer_.checkpoint(), current_, tokens_.size(), diagnostics_.size(),
                nodes_.size(), previous_end_, in_function_, in_async_,
                in_generator_, allow_return_};
}

void Parser::Impl::restore(const Mark& saved) {
    lexer_.restore(saved.lexer);
    current_ = saved.current;
    tokens_.resize(saved.token_count);
    diagnostics_.resize(saved.diagnostic_count);
    nodes_.resize(saved.node_count);
    previous_end_ = saved.previous_end;
    in_function_ = saved.in_function;
    in_async_ = saved.in_async;
    in_generator_ = saved.in_generator;
    allow_return_ = saved.allow_return;
}

NodeId Parser::Impl::make_node(const SyntaxKind kind,
                               const std::size_t start,
                               const std::size_t end,
                               std::vector<SyntaxChild> children,
                               const NodeFlags flags,
                               const TokenKind operator_token,
                               std::string text) {
    if (nodes_.size() >= NodeId::invalid_value) {
        throw std::length_error("syntax tree contains too many nodes");
    }
    SyntaxNode node;
    node.kind = kind;
    auto covered_start = start;
    auto covered_end = end;
    for (const auto child : children) {
        if (!child.node.valid() || child.node.value >= nodes_.size()) {
            continue;
        }
        covered_start = std::min(covered_start, nodes_[child.node.value].span.begin);
        covered_end = std::max(covered_end, nodes_[child.node.value].span.end);
    }
    node.span = {std::min(covered_start, source_->size()),
                 std::min(std::max(covered_start, covered_end), source_->size())};
    node.children = std::move(children);
    node.flags = flags;
    node.operator_token = operator_token;
    node.text = std::move(text);
    const NodeId id{static_cast<std::uint32_t>(nodes_.size()), arena_id_};
    nodes_.push_back(std::move(node));
    return id;
}

NodeId Parser::Impl::missing_node(const SyntaxKind kind) {
    return make_node(kind, position(), position());
}

void Parser::Impl::add(std::vector<SyntaxChild>& children,
                       const ChildRole role,
                       const NodeId node) {
    if (node.valid()) {
        children.push_back(SyntaxChild{role, node});
    }
}

void Parser::Impl::add_many(std::vector<SyntaxChild>& children,
                            const ChildRole role,
                            const std::span<const NodeId> nodes) {
    for (const auto node : nodes) {
        add(children, role, node);
    }
}

std::size_t Parser::Impl::node_end(const NodeId id) const noexcept {
    return id.valid() && id.value < nodes_.size() ? nodes_[id.value].span.end : previous_end_;
}

SyntaxTree Parser::Impl::parse_file() {
    if (parsed_) {
        throw std::logic_error("a Parser instance can only parse once");
    }
    parsed_ = true;

    std::vector<SyntaxChild> children;
    while (!at(TokenKind::end_of_file)) {
        const auto before_position = position();
        const auto before_tokens = tokens_.size();
        const auto statement = parse_statement();
        add(children, ChildRole::statement, statement);

        if (!at(TokenKind::end_of_file) && position() == before_position &&
            tokens_.size() == before_tokens) {
            report(DiagnosticCode::unexpected_token, current_.span,
                   "parser could not make progress; token was skipped");
            const auto skipped = consume();
            add(children, ChildRole::statement,
                make_node(SyntaxKind::error_statement, skipped.span.begin, skipped.span.end,
                          {}, NodeFlags::none, skipped.kind, raw(skipped)));
        }
    }
    const auto eof = consume();

    auto lexer_diagnostics = lexer_.diagnostics();
    diagnostics_.insert(diagnostics_.end(), lexer_diagnostics.begin(), lexer_diagnostics.end());
    std::stable_sort(diagnostics_.begin(), diagnostics_.end(),
                     [](const Diagnostic& left, const Diagnostic& right) {
                         if (left.span.begin != right.span.begin) {
                             return left.span.begin < right.span.begin;
                         }
                         return static_cast<std::uint16_t>(left.code) <
                                static_cast<std::uint16_t>(right.code);
                     });
    if (diagnostics_.size() > options_.maximum_diagnostics) {
        diagnostics_.resize(options_.maximum_diagnostics);
    }

    const auto root = make_node(SyntaxKind::source_file, 0, eof.span.end,
                                std::move(children));
    return SyntaxTree{std::move(source_), std::move(tokens_), std::move(diagnostics_),
                      std::move(nodes_), root};
}

bool Parser::Impl::is_statement_terminator() const noexcept {
    return at(TokenKind::semicolon) || at(TokenKind::close_brace) ||
           at(TokenKind::end_of_file);
}

Parser::Impl::Modifiers Parser::Impl::parse_modifiers(
    const bool include_export, const bool stop_before_contextual_name) {
    Modifiers result;
    result.start = position();
    while (at(TokenKind::at)) {
        result.decorators.push_back(parse_decorator());
    }
    while ((include_export && (at(TokenKind::export_keyword) || at(TokenKind::default_keyword))) ||
           is_declaration_modifier(current_.kind)) {
        const auto saved = mark();
        const auto modifier = consume();
        if (modifier.kind == TokenKind::async_keyword &&
            current_.has_leading_line_break()) {
            restore(saved);
            break;
        }
        if (stop_before_contextual_name &&
            (at(TokenKind::open_paren) || at(TokenKind::less_than) ||
             at(TokenKind::question) || at(TokenKind::exclamation) ||
             at(TokenKind::colon) || at(TokenKind::equals) ||
             at(TokenKind::semicolon) || at(TokenKind::comma) ||
             at(TokenKind::close_brace))) {
            restore(saved);
            break;
        }
        result.flags |= modifier_flag(modifier.kind);
    }
    return result;
}

NodeId Parser::Impl::parse_decorator() {
    const auto start = expect(TokenKind::at).span.begin;
    auto expression = parse_postfix_expression();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::expression, expression);
    return make_node(SyntaxKind::decorator, start, node_end(expression), std::move(children));
}

bool Parser::Impl::can_start_declaration_after_modifiers() const noexcept {
    switch (current_.kind) {
    case TokenKind::function_keyword:
    case TokenKind::class_keyword:
    case TokenKind::interface_keyword:
    case TokenKind::type_keyword:
    case TokenKind::enum_keyword:
    case TokenKind::namespace_keyword:
    case TokenKind::module_keyword:
    case TokenKind::global_keyword:
    case TokenKind::var_keyword:
    case TokenKind::let_keyword:
    case TokenKind::const_keyword:
    case TokenKind::using_keyword:
        return true;
    default:
        return false;
    }
}

NodeId Parser::Impl::parse_declaration_after_modifiers(
    Modifiers modifiers, const bool allow_expression_fallback) {
    const auto attach_decorators = [this, &modifiers](const NodeId declaration) {
        if (!declaration.valid()) {
            return declaration;
        }
        auto& node = nodes_[declaration.value];
        for (auto iterator = modifiers.decorators.rbegin();
             iterator != modifiers.decorators.rend(); ++iterator) {
            const auto decorator = *iterator;
            node.children.insert(node.children.begin(),
                                 SyntaxChild{ChildRole::decorator, decorator});
            node.span.begin = std::min(node.span.begin,
                                       nodes_[decorator.value].span.begin);
            report(DiagnosticCode::unexpected_token,
                   nodes_[decorator.value].span,
                   "decorators are not valid on this declaration kind");
        }
        return declaration;
    };

    switch (current_.kind) {
    case TokenKind::function_keyword:
        return parse_function(true, modifiers.start, modifiers.flags,
                              std::move(modifiers.decorators));
    case TokenKind::class_keyword:
        return parse_class(true, modifiers.start, modifiers.flags,
                           std::move(modifiers.decorators));
    case TokenKind::interface_keyword:
        return attach_decorators(parse_interface(modifiers.start, modifiers.flags));
    case TokenKind::type_keyword:
        return attach_decorators(parse_type_alias(modifiers.start, modifiers.flags));
    case TokenKind::enum_keyword:
        return attach_decorators(parse_enum(modifiers.start, modifiers.flags));
    case TokenKind::namespace_keyword:
    case TokenKind::module_keyword:
    case TokenKind::global_keyword:
        return attach_decorators(parse_namespace(modifiers.start, modifiers.flags));
    case TokenKind::var_keyword:
    case TokenKind::let_keyword:
    case TokenKind::const_keyword:
    case TokenKind::using_keyword:
        return attach_decorators(
            parse_variable_statement(modifiers.flags, modifiers.start));
    case TokenKind::import_keyword: {
        const auto declaration = parse_import_declaration();
        nodes_[declaration.value].flags |= modifiers.flags;
        return attach_decorators(declaration);
    }
    default:
        if (!allow_expression_fallback) {
            report(DiagnosticCode::expected_statement, current_.span,
                   "expected a declaration after modifiers");
            return make_node(SyntaxKind::error_statement, modifiers.start, previous_end_);
        }
        return {};
    }
}

NodeId Parser::Impl::parse_statement() {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::unexpected_token, current_.span,
               "maximum parser nesting depth exceeded");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_statement, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_statement);
    }
    if (at(TokenKind::semicolon)) {
        const auto token = consume();
        return make_node(SyntaxKind::empty_statement, token.span.begin, token.span.end);
    }
    if (at(TokenKind::open_brace)) {
        return parse_block();
    }
    if (at(TokenKind::export_keyword)) {
        return parse_export_declaration();
    }
    if (at(TokenKind::import_keyword)) {
        const auto saved = mark();
        static_cast<void>(consume());
        const bool expression_import = at(TokenKind::open_paren) || at(TokenKind::dot);
        restore(saved);
        if (!expression_import) {
            return parse_import_declaration();
        }
    }

    if (at(TokenKind::at) || is_declaration_modifier(current_.kind)) {
        const auto saved = mark();
        auto modifiers = parse_modifiers(at(TokenKind::at));
        if (can_start_declaration_after_modifiers()) {
            return parse_declaration_after_modifiers(std::move(modifiers), false);
        }
        restore(saved);
    }

    if (at(TokenKind::await_keyword)) {
        const auto saved = mark();
        const auto start = consume().span.begin;
        if (!current_.has_leading_line_break() && at(TokenKind::using_keyword)) {
            return parse_variable_statement(NodeFlags::await_modifier, start);
        }
        restore(saved);
    }

    if (at(TokenKind::const_keyword)) {
        const auto saved = mark();
        const auto start = consume().span.begin;
        if (at(TokenKind::enum_keyword)) {
            return parse_enum(start, NodeFlags::const_declaration);
        }
        restore(saved);
    }

    switch (current_.kind) {
    case TokenKind::var_keyword:
    case TokenKind::let_keyword:
    case TokenKind::const_keyword:
    case TokenKind::using_keyword:
        return parse_variable_statement();
    case TokenKind::function_keyword:
        return parse_function(true, position(), NodeFlags::none);
    case TokenKind::class_keyword:
        return parse_class(true, position(), NodeFlags::none);
    case TokenKind::interface_keyword:
        return parse_interface(position(), NodeFlags::none);
    case TokenKind::type_keyword: {
        const auto saved = mark();
        static_cast<void>(consume());
        const bool declaration = at_identifier_name();
        restore(saved);
        if (declaration) {
            return parse_type_alias(position(), NodeFlags::none);
        }
        break;
    }
    case TokenKind::enum_keyword:
        return parse_enum(position(), NodeFlags::none);
    case TokenKind::namespace_keyword:
    case TokenKind::module_keyword:
        return parse_namespace(position(), NodeFlags::none);
    case TokenKind::if_keyword:
        return parse_if_statement();
    case TokenKind::while_keyword:
        return parse_while_statement();
    case TokenKind::do_keyword:
        return parse_do_statement();
    case TokenKind::for_keyword:
        return parse_for_statement();
    case TokenKind::switch_keyword:
        return parse_switch_statement();
    case TokenKind::try_keyword:
        return parse_try_statement();
    case TokenKind::return_keyword:
        return parse_return_statement();
    case TokenKind::throw_keyword:
        return parse_throw_statement();
    case TokenKind::break_keyword:
        return parse_jump_statement(SyntaxKind::break_statement);
    case TokenKind::continue_keyword:
        return parse_jump_statement(SyntaxKind::continue_statement);
    case TokenKind::debugger_keyword: {
        const auto start = consume().span.begin;
        semicolon();
        return make_node(SyntaxKind::debugger_statement, start, previous_end_);
    }
    case TokenKind::with_keyword: {
        const auto start = consume().span.begin;
        static_cast<void>(expect(TokenKind::open_paren));
        const auto expression = parse_expression();
        static_cast<void>(expect(TokenKind::close_paren));
        const auto body = parse_statement();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        add(children, ChildRole::body, body);
        return make_node(SyntaxKind::with_statement, start, node_end(body), std::move(children));
    }
    default:
        break;
    }

    // A label is the only statement-level ambiguity left after declarations.
    if (at_identifier_name()) {
        const auto saved = mark();
        const auto start = position();
        const auto label = parse_binding_identifier();
        if (consume_if(TokenKind::colon)) {
            const auto body = parse_statement();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::label, label);
            add(children, ChildRole::body, body);
            return make_node(SyntaxKind::labeled_statement, start, node_end(body),
                             std::move(children));
        }
        restore(saved);
    }

    const auto start = position();
    const auto expression = parse_expression();
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::expression, expression);
    return make_node(SyntaxKind::expression_statement, start,
                     std::max(previous_end_, node_end(expression)), std::move(children));
}

NodeId Parser::Impl::parse_block() {
    const auto start = expect(TokenKind::open_brace).span.begin;
    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto before = position();
        const auto statement = parse_statement();
        add(children, ChildRole::statement, statement);
        if (position() == before && !at(TokenKind::end_of_file)) {
            const auto skipped = consume();
            report(DiagnosticCode::unexpected_token, skipped.span,
                   "unexpected token in block");
        }
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(SyntaxKind::block, start, close.span.end, std::move(children));
}

NodeId Parser::Impl::parse_identifier_node(const bool private_allowed) {
    if (at_identifier_name() || (private_allowed && at(TokenKind::private_identifier))) {
        const auto token = consume();
        const auto kind = token.kind == TokenKind::private_identifier
                              ? SyntaxKind::private_identifier
                              : SyntaxKind::identifier;
        return make_node(kind, token.span.begin, token.span.end, {}, NodeFlags::none,
                         TokenKind::unknown, token.value.empty() ? raw(token) : token.value);
    }
    report(DiagnosticCode::expected_identifier, current_.span, "expected an identifier");
    return missing_node(SyntaxKind::identifier);
}

NodeId Parser::Impl::parse_binding_identifier() {
    if (!at_identifier_name()) {
        report(DiagnosticCode::expected_identifier, current_.span,
               "expected a binding identifier");
        return missing_node(SyntaxKind::identifier);
    }
    const auto token = consume();
    const bool reserved = token.kind != TokenKind::identifier &&
                          !is_contextual_keyword(token.kind);
    const bool contextual_restriction =
        (token.kind == TokenKind::await_keyword && in_async_) ||
        (token.kind == TokenKind::yield_keyword && in_generator_);
    if (reserved || contextual_restriction) {
        report(DiagnosticCode::expected_identifier, token.span,
               "a reserved word cannot be used as a binding identifier");
    }
    return make_node(SyntaxKind::identifier, token.span.begin, token.span.end, {},
                     NodeFlags::none, TokenKind::unknown,
                     token.value.empty() ? raw(token) : token.value);
}

NodeId Parser::Impl::parse_property_name() {
    if (consume_if(TokenKind::open_bracket)) {
        const auto start = tokens_.back().span.begin;
        const auto expression = parse_expression();
        const auto close = expect(TokenKind::close_bracket);
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        return make_node(SyntaxKind::computed_property_name, start, close.span.end,
                         std::move(children), NodeFlags::computed);
    }
    if (at(TokenKind::private_identifier)) {
        return parse_identifier_node(true);
    }
    if (at(TokenKind::string_literal) || at(TokenKind::numeric_literal) ||
        at(TokenKind::bigint_literal)) {
        const auto token = consume();
        SyntaxKind kind = SyntaxKind::string_literal;
        if (token.kind == TokenKind::numeric_literal) {
            kind = SyntaxKind::numeric_literal;
        } else if (token.kind == TokenKind::bigint_literal) {
            kind = SyntaxKind::bigint_literal;
        }
        const auto text = token.kind == TokenKind::string_literal
                              ? token.value
                              : raw(token);
        return make_node(kind, token.span.begin, token.span.end, {}, NodeFlags::none,
                         TokenKind::unknown, text);
    }
    return parse_identifier_node();
}

NodeId Parser::Impl::parse_binding_name() {
    if (at(TokenKind::open_brace)) {
        return parse_binding_pattern(true);
    }
    if (at(TokenKind::open_bracket)) {
        return parse_binding_pattern(false);
    }
    return parse_binding_identifier();
}

NodeId Parser::Impl::parse_binding_pattern(const bool object_pattern) {
    const auto start = position();
    const auto open = object_pattern ? TokenKind::open_brace : TokenKind::open_bracket;
    const auto close_kind = object_pattern ? TokenKind::close_brace : TokenKind::close_bracket;
    static_cast<void>(expect(open));
    std::vector<SyntaxChild> children;

    while (!at(close_kind) && !at(TokenKind::end_of_file)) {
        if (!object_pattern && at(TokenKind::comma)) {
            const auto comma = consume();
            add(children, ChildRole::element,
                make_node(SyntaxKind::omitted_expression, comma.span.begin, comma.span.begin));
            continue;
        }

        const auto element_start = position();
        NodeFlags flags = NodeFlags::none;
        if (consume_if(TokenKind::dot_dot_dot)) {
            flags |= NodeFlags::rest;
        }

        NodeId key{};
        NodeId binding{};
        if (object_pattern) {
            key = parse_property_name();
            if (consume_if(TokenKind::colon)) {
                binding = parse_binding_name();
            } else {
                binding = key;
                flags |= NodeFlags::shorthand;
            }
        } else {
            binding = parse_binding_name();
        }

        NodeId initializer{};
        if (consume_if(TokenKind::equals)) {
            initializer = parse_assignment_expression(true);
        }
        std::vector<SyntaxChild> element_children;
        if (object_pattern) {
            add(element_children, ChildRole::key, key);
        }
        add(element_children, ChildRole::binding, binding);
        add(element_children, ChildRole::initializer, initializer);
        const auto element = make_node(SyntaxKind::binding_element, element_start,
                                       std::max(previous_end_, node_end(binding)),
                                       std::move(element_children), flags);
        add(children, ChildRole::element, element);
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(close_kind);
    return make_node(object_pattern ? SyntaxKind::object_binding_pattern
                                    : SyntaxKind::array_binding_pattern,
                     start, close.span.end, std::move(children));
}

NodeId Parser::Impl::parse_variable_declaration(const bool allow_in) {
    const auto start = position();
    const auto binding = parse_binding_name();
    NodeFlags flags = NodeFlags::none;
    if (consume_if(TokenKind::exclamation)) {
        flags |= NodeFlags::definite;
    }
    if (consume_if(TokenKind::question)) {
        flags |= NodeFlags::optional;
    }
    NodeId type{};
    if (consume_if(TokenKind::colon)) {
        type = parse_type();
    }
    NodeId initializer{};
    if (consume_if(TokenKind::equals)) {
        initializer = parse_assignment_expression(allow_in);
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::binding, binding);
    add(children, ChildRole::type, type);
    add(children, ChildRole::initializer, initializer);
    return make_node(SyntaxKind::variable_declaration, start,
                     std::max(previous_end_, node_end(binding)), std::move(children), flags);
}

NodeId Parser::Impl::parse_variable_declaration_list(const bool allow_in) {
    const auto start = position();
    NodeFlags flags = NodeFlags::none;
    SyntaxKind kind = SyntaxKind::variable_declaration_list;
    if (consume_if(TokenKind::const_keyword)) {
        flags |= NodeFlags::const_declaration;
    } else if (consume_if(TokenKind::let_keyword)) {
        flags |= NodeFlags::let_declaration;
    } else if (consume_if(TokenKind::var_keyword)) {
        flags |= NodeFlags::var_declaration;
    } else if (consume_if(TokenKind::using_keyword)) {
        flags |= NodeFlags::const_declaration;
        kind = SyntaxKind::using_declaration;
    } else {
        report_expected(TokenKind::let_keyword, "a variable declaration keyword");
    }

    std::vector<SyntaxChild> children;
    do {
        add(children, ChildRole::declaration, parse_variable_declaration(allow_in));
    } while (consume_if(TokenKind::comma));
    return make_node(kind, start, previous_end_, std::move(children), flags);
}

NodeId Parser::Impl::parse_variable_statement(const NodeFlags outer_flags,
                                               const std::size_t forced_start,
                                               const bool consume_terminator,
                                               const bool allow_in) {
    const auto start = forced_start == NodeId::invalid_value ? position() : forced_start;
    const auto list = parse_variable_declaration_list(allow_in);
    if (consume_terminator) {
        semicolon();
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::declaration, list);
    return make_node(SyntaxKind::variable_statement, start,
                     std::max(previous_end_, node_end(list)), std::move(children), outer_flags);
}

std::vector<NodeId> Parser::Impl::parse_parameters() {
    std::vector<NodeId> parameters;
    static_cast<void>(expect(TokenKind::open_paren));
    while (!at(TokenKind::close_paren) && !at(TokenKind::end_of_file)) {
        const auto before = position();
        parameters.push_back(parse_parameter());
        if (!consume_if(TokenKind::comma)) {
            break;
        }
        if (position() == before) {
            break;
        }
    }
    static_cast<void>(expect(TokenKind::close_paren));
    return parameters;
}

NodeId Parser::Impl::parse_parameter() {
    const auto start = position();
    auto modifiers = parse_modifiers(false, true);
    if (!options_.allow_legacy_decorators) {
        for (const auto decorator : modifiers.decorators) {
            report(DiagnosticCode::unexpected_token, nodes_[decorator.value].span,
                   "parameter decorators require legacy decorator syntax");
        }
    }
    NodeFlags flags = modifiers.flags;
    if (consume_if(TokenKind::dot_dot_dot)) {
        flags |= NodeFlags::rest;
    }
    NodeId binding{};
    if (at(TokenKind::this_keyword)) {
        const auto token = consume();
        binding = make_node(SyntaxKind::identifier, token.span.begin, token.span.end,
                            {}, NodeFlags::none, TokenKind::unknown, "this");
    } else {
        binding = parse_binding_name();
    }
    if (consume_if(TokenKind::question)) {
        flags |= NodeFlags::optional;
    }
    NodeId type{};
    if (consume_if(TokenKind::colon)) {
        type = parse_type();
    }
    NodeId initializer{};
    if (consume_if(TokenKind::equals)) {
        initializer = parse_assignment_expression(true);
    }
    std::vector<SyntaxChild> children;
    add_many(children, ChildRole::decorator, modifiers.decorators);
    add(children, ChildRole::binding, binding);
    add(children, ChildRole::type, type);
    add(children, ChildRole::initializer, initializer);
    return make_node(SyntaxKind::parameter, start,
                     std::max(previous_end_, node_end(binding)), std::move(children), flags);
}

NodeId Parser::Impl::parse_return_type() {
    const auto start = position();
    if (consume_if(TokenKind::asserts_keyword)) {
        const auto parameter = at(TokenKind::this_keyword)
                                   ? make_node(SyntaxKind::this_type,
                                               consume().span.begin, previous_end_)
                                   : parse_binding_identifier();
        NodeId asserted{};
        if (consume_if(TokenKind::is_keyword)) {
            asserted = parse_type();
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::parameter, parameter);
        add(children, ChildRole::type, asserted);
        return make_node(SyntaxKind::type_predicate, start, previous_end_,
                         std::move(children), NodeFlags::ambient,
                         TokenKind::asserts_keyword);
    }

    if ((at_identifier_name() || at(TokenKind::this_keyword))) {
        const auto saved = mark();
        NodeId parameter;
        if (at(TokenKind::this_keyword)) {
            const auto token = consume();
            parameter = make_node(SyntaxKind::this_type, token.span.begin, token.span.end);
        } else {
            parameter = parse_binding_identifier();
        }
        if (consume_if(TokenKind::is_keyword)) {
            const auto asserted = parse_type();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::parameter, parameter);
            add(children, ChildRole::type, asserted);
            return make_node(SyntaxKind::type_predicate, start, node_end(asserted),
                             std::move(children), NodeFlags::none,
                             TokenKind::is_keyword);
        }
        restore(saved);
    }
    return parse_type();
}

NodeId Parser::Impl::parse_function(const bool declaration,
                                    const std::size_t start,
                                    NodeFlags flags,
                                    std::vector<NodeId> decorators) {
    static_cast<void>(expect(TokenKind::function_keyword));
    if (consume_if(TokenKind::asterisk)) {
        flags |= NodeFlags::generator;
    }
    NodeId name{};
    if (at_identifier_name()) {
        name = parse_binding_identifier();
    } else if (declaration && !has_flag(flags, NodeFlags::default_modifier)) {
        report(DiagnosticCode::expected_identifier, current_.span,
               "a function declaration requires a name");
        name = missing_node(SyntaxKind::identifier);
    }
    const auto type_parameters = at(TokenKind::less_than)
                                     ? parse_type_parameters()
                                     : std::vector<NodeId>{};
    const auto parameters = parse_parameters();
    NodeId return_type{};
    if (consume_if(TokenKind::colon)) {
        return_type = parse_return_type();
    }

    const bool old_in_function = in_function_;
    const bool old_in_async = in_async_;
    const bool old_in_generator = in_generator_;
    const bool old_allow_return = allow_return_;
    in_function_ = true;
    in_async_ = has_flag(flags, NodeFlags::async_modifier);
    in_generator_ = has_flag(flags, NodeFlags::generator);
    allow_return_ = true;

    NodeId body{};
    if (at(TokenKind::open_brace)) {
        body = parse_block();
    } else {
        semicolon();
    }
    in_function_ = old_in_function;
    in_async_ = old_in_async;
    in_generator_ = old_in_generator;
    allow_return_ = old_allow_return;

    std::vector<SyntaxChild> children;
    add_many(children, ChildRole::decorator, decorators);
    add(children, ChildRole::name, name);
    add_many(children, ChildRole::type_parameter, type_parameters);
    add_many(children, ChildRole::parameter, parameters);
    add(children, ChildRole::return_type, return_type);
    add(children, ChildRole::body, body);
    return make_node(declaration ? SyntaxKind::function_declaration
                                 : SyntaxKind::function_expression,
                     start, std::max(previous_end_, node_end(name)), std::move(children), flags);
}

NodeId Parser::Impl::parse_if_statement() {
    const auto start = consume().span.begin;
    static_cast<void>(expect(TokenKind::open_paren));
    const auto condition = parse_expression();
    static_cast<void>(expect(TokenKind::close_paren));
    const auto then_branch = parse_statement();
    NodeId else_branch{};
    if (consume_if(TokenKind::else_keyword)) {
        else_branch = parse_statement();
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::condition, condition);
    add(children, ChildRole::then_branch, then_branch);
    add(children, ChildRole::else_branch, else_branch);
    return make_node(SyntaxKind::if_statement, start,
                     else_branch.valid() ? node_end(else_branch) : node_end(then_branch),
                     std::move(children));
}

NodeId Parser::Impl::parse_while_statement() {
    const auto start = consume().span.begin;
    static_cast<void>(expect(TokenKind::open_paren));
    const auto condition = parse_expression();
    static_cast<void>(expect(TokenKind::close_paren));
    const auto body = parse_statement();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::condition, condition);
    add(children, ChildRole::body, body);
    return make_node(SyntaxKind::while_statement, start, node_end(body), std::move(children));
}

NodeId Parser::Impl::parse_do_statement() {
    const auto start = consume().span.begin;
    const auto body = parse_statement();
    static_cast<void>(expect(TokenKind::while_keyword));
    static_cast<void>(expect(TokenKind::open_paren));
    const auto condition = parse_expression();
    static_cast<void>(expect(TokenKind::close_paren));
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::body, body);
    add(children, ChildRole::condition, condition);
    return make_node(SyntaxKind::do_while_statement, start, previous_end_, std::move(children));
}

NodeId Parser::Impl::parse_for_statement() {
    const auto start = consume().span.begin;
    NodeFlags flags = NodeFlags::none;
    if (consume_if(TokenKind::await_keyword)) {
        flags |= NodeFlags::await_modifier;
    }
    static_cast<void>(expect(TokenKind::open_paren));

    NodeId initializer{};
    if (!at(TokenKind::semicolon)) {
        if (at(TokenKind::var_keyword) || at(TokenKind::let_keyword) ||
            at(TokenKind::const_keyword) || at(TokenKind::using_keyword)) {
            initializer = parse_variable_declaration_list(false);
        } else {
            initializer = parse_expression(false);
        }
    }

    if (at(TokenKind::in_keyword) || at(TokenKind::of_keyword)) {
        const auto operation = consume();
        const auto iterator = parse_expression();
        static_cast<void>(expect(TokenKind::close_paren));
        const auto body = parse_statement();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::initializer, initializer);
        add(children, ChildRole::iterator, iterator);
        add(children, ChildRole::body, body);
        return make_node(operation.kind == TokenKind::in_keyword
                             ? SyntaxKind::for_in_statement
                             : SyntaxKind::for_of_statement,
                         start, node_end(body), std::move(children), flags,
                         operation.kind);
    }

    static_cast<void>(expect(TokenKind::semicolon));
    NodeId condition{};
    if (!at(TokenKind::semicolon)) {
        condition = parse_expression();
    }
    static_cast<void>(expect(TokenKind::semicolon));
    NodeId update{};
    if (!at(TokenKind::close_paren)) {
        update = parse_expression();
    }
    static_cast<void>(expect(TokenKind::close_paren));
    const auto body = parse_statement();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::initializer, initializer);
    add(children, ChildRole::condition, condition);
    add(children, ChildRole::update, update);
    add(children, ChildRole::body, body);
    return make_node(SyntaxKind::for_statement, start, node_end(body),
                     std::move(children), flags);
}

NodeId Parser::Impl::parse_switch_statement() {
    const auto start = consume().span.begin;
    static_cast<void>(expect(TokenKind::open_paren));
    const auto expression = parse_expression();
    static_cast<void>(expect(TokenKind::close_paren));
    static_cast<void>(expect(TokenKind::open_brace));
    std::vector<SyntaxChild> children;
    add(children, ChildRole::expression, expression);
    bool saw_default = false;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto clause_start = position();
        SyntaxKind clause_kind;
        NodeId test{};
        if (consume_if(TokenKind::case_keyword)) {
            clause_kind = SyntaxKind::case_clause;
            test = parse_expression();
        } else if (consume_if(TokenKind::default_keyword)) {
            clause_kind = SyntaxKind::default_clause;
            if (saw_default) {
                report(DiagnosticCode::duplicate_default_clause,
                       {clause_start, previous_end_},
                       "a switch statement may only contain one default clause");
            }
            saw_default = true;
        } else {
            report(DiagnosticCode::expected_token, current_.span,
                   "expected 'case' or 'default' in switch statement");
            const auto skipped = consume();
            add(children, ChildRole::clause,
                make_node(SyntaxKind::error_statement, skipped.span.begin,
                          skipped.span.end, {}, NodeFlags::none, skipped.kind,
                          raw(skipped)));
            continue;
        }
        static_cast<void>(expect(TokenKind::colon));
        std::vector<SyntaxChild> clause_children;
        add(clause_children, ChildRole::condition, test);
        while (!at(TokenKind::case_keyword) && !at(TokenKind::default_keyword) &&
               !at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
            const auto before = position();
            add(clause_children, ChildRole::statement, parse_statement());
            if (position() == before) {
                static_cast<void>(consume());
            }
        }
        add(children, ChildRole::clause,
            make_node(clause_kind, clause_start, previous_end_,
                      std::move(clause_children)));
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(SyntaxKind::switch_statement, start, close.span.end,
                     std::move(children));
}

NodeId Parser::Impl::parse_try_statement() {
    const auto start = consume().span.begin;
    const auto try_block = parse_block();
    NodeId catch_clause{};
    NodeId finally_clause{};
    if (consume_if(TokenKind::catch_keyword)) {
        const auto catch_start = tokens_.back().span.begin;
        NodeId binding{};
        NodeId type{};
        if (consume_if(TokenKind::open_paren)) {
            binding = parse_binding_name();
            if (consume_if(TokenKind::colon)) {
                type = parse_type();
            }
            static_cast<void>(expect(TokenKind::close_paren));
        }
        const auto body = parse_block();
        std::vector<SyntaxChild> catch_children;
        add(catch_children, ChildRole::binding, binding);
        add(catch_children, ChildRole::type, type);
        add(catch_children, ChildRole::body, body);
        catch_clause = make_node(SyntaxKind::catch_clause, catch_start, node_end(body),
                                 std::move(catch_children));
    }
    if (consume_if(TokenKind::finally_keyword)) {
        const auto finally_start = tokens_.back().span.begin;
        const auto body = parse_block();
        std::vector<SyntaxChild> finally_children;
        add(finally_children, ChildRole::body, body);
        finally_clause = make_node(SyntaxKind::finally_clause, finally_start,
                                   node_end(body), std::move(finally_children));
    }
    if (!catch_clause.valid() && !finally_clause.valid()) {
        report(DiagnosticCode::expected_token, current_.span,
               "a try statement requires catch or finally");
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::body, try_block);
    add(children, ChildRole::catch_clause, catch_clause);
    add(children, ChildRole::finally_clause, finally_clause);
    const auto end = finally_clause.valid()
                         ? node_end(finally_clause)
                         : (catch_clause.valid() ? node_end(catch_clause) : node_end(try_block));
    return make_node(SyntaxKind::try_statement, start, end, std::move(children));
}

NodeId Parser::Impl::parse_jump_statement(const SyntaxKind kind) {
    const auto keyword = consume();
    NodeId label{};
    if (!current_.has_leading_line_break() && at_identifier_name()) {
        label = parse_binding_identifier();
    }
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::label, label);
    return make_node(kind, keyword.span.begin, previous_end_, std::move(children));
}

NodeId Parser::Impl::parse_return_statement() {
    const auto keyword = consume();
    if (!allow_return_) {
        report(DiagnosticCode::unexpected_token, keyword.span,
               "return is only valid inside a function body");
    }
    NodeId expression{};
    if (!current_.has_leading_line_break() && !is_statement_terminator()) {
        expression = parse_expression();
    }
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::expression, expression);
    return make_node(SyntaxKind::return_statement, keyword.span.begin,
                     std::max(previous_end_, keyword.span.end), std::move(children));
}

NodeId Parser::Impl::parse_throw_statement() {
    const auto keyword = consume();
    NodeId expression{};
    if (current_.has_leading_line_break()) {
        report(DiagnosticCode::line_break_not_permitted,
               {keyword.span.end, current_.span.begin},
               "a line break is not permitted after throw");
    } else if (!is_statement_terminator()) {
        expression = parse_expression();
    } else {
        report(DiagnosticCode::expected_expression, current_.span,
               "throw requires an expression");
    }
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::expression, expression);
    return make_node(SyntaxKind::throw_statement, keyword.span.begin,
                     std::max(previous_end_, keyword.span.end), std::move(children));
}

NodeId Parser::Impl::parse_class(const bool declaration,
                                 const std::size_t start,
                                 const NodeFlags flags,
                                 std::vector<NodeId> decorators) {
    static_cast<void>(expect(TokenKind::class_keyword));
    NodeId name{};
    if (at_identifier_name() && !at(TokenKind::extends_keyword) &&
        !at(TokenKind::implements_keyword)) {
        name = parse_binding_identifier();
    } else if (declaration && !has_flag(flags, NodeFlags::default_modifier)) {
        report(DiagnosticCode::expected_identifier, current_.span,
               "a class declaration requires a name");
        name = missing_node(SyntaxKind::identifier);
    }
    const auto type_parameters = at(TokenKind::less_than)
                                     ? parse_type_parameters()
                                     : std::vector<NodeId>{};

    std::vector<NodeId> heritage;
    if (consume_if(TokenKind::extends_keyword)) {
        const auto heritage_start = tokens_.back().span.begin;
        // Heritage is a runtime AssignmentExpression. Generic arguments are
        // represented by the ordinary instantiation-expression syntax and
        // erased later, preserving the underlying runtime callee/member value.
        const auto base = parse_assignment_expression(true);
        std::vector<SyntaxChild> clause_children;
        add(clause_children, ChildRole::extends_type, base);
        heritage.push_back(make_node(SyntaxKind::heritage_clause, heritage_start,
                                     node_end(base), std::move(clause_children),
                                     NodeFlags::none, TokenKind::extends_keyword));
    }
    if (consume_if(TokenKind::implements_keyword)) {
        const auto heritage_start = tokens_.back().span.begin;
        std::vector<SyntaxChild> clause_children;
        do {
            add(clause_children, ChildRole::type, parse_type());
        } while (consume_if(TokenKind::comma));
        heritage.push_back(make_node(SyntaxKind::heritage_clause, heritage_start,
                                     previous_end_, std::move(clause_children),
                                     NodeFlags::none, TokenKind::implements_keyword));
    }

    const auto body_start = expect(TokenKind::open_brace).span.begin;
    std::vector<SyntaxChild> body_children;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto before = position();
        add(body_children, ChildRole::member, parse_class_member());
        if (position() == before && !at(TokenKind::end_of_file)) {
            const auto bad = consume();
            report(DiagnosticCode::invalid_class_member, bad.span,
                   "invalid class member");
        }
    }
    const auto close = expect(TokenKind::close_brace);
    const auto body = make_node(SyntaxKind::class_body, body_start, close.span.end,
                                std::move(body_children));

    std::vector<SyntaxChild> children;
    add_many(children, ChildRole::decorator, decorators);
    add(children, ChildRole::name, name);
    add_many(children, ChildRole::type_parameter, type_parameters);
    add_many(children, ChildRole::heritage, heritage);
    add(children, ChildRole::body, body);
    return make_node(declaration ? SyntaxKind::class_declaration
                                 : SyntaxKind::class_expression,
                     start, close.span.end, std::move(children), flags);
}

NodeId Parser::Impl::parse_class_member() {
    if (at(TokenKind::semicolon)) {
        const auto token = consume();
        return make_node(SyntaxKind::semicolon_class_element,
                         token.span.begin, token.span.end);
    }

    const auto start = position();
    auto modifiers = parse_modifiers(false, true);
    NodeFlags flags = modifiers.flags;
    if (has_flag(flags, NodeFlags::static_modifier) && at(TokenKind::open_brace)) {
        const auto body = parse_block();
        std::vector<SyntaxChild> children;
        add_many(children, ChildRole::decorator, modifiers.decorators);
        add(children, ChildRole::body, body);
        return make_node(SyntaxKind::static_block, start, node_end(body),
                         std::move(children), flags);
    }

    if (consume_if(TokenKind::asterisk)) {
        flags |= NodeFlags::generator;
    }

    SyntaxKind member_kind = SyntaxKind::property_declaration;
    bool accessor = false;
    if (at(TokenKind::get_keyword) || at(TokenKind::set_keyword)) {
        const auto saved = mark();
        const auto accessor_token = consume();
        if (is_literal_property_name_token(current_.kind) ||
            at(TokenKind::open_bracket) || at(TokenKind::private_identifier)) {
            member_kind = accessor_token.kind == TokenKind::get_keyword
                              ? SyntaxKind::get_accessor_declaration
                              : SyntaxKind::set_accessor_declaration;
            accessor = true;
        } else {
            restore(saved);
        }
    }

    if (!accessor && at(TokenKind::constructor_keyword)) {
        const auto saved = mark();
        const auto constructor_name = parse_identifier_node();
        if (at(TokenKind::open_paren) || at(TokenKind::less_than)) {
            const auto type_parameters = at(TokenKind::less_than)
                                             ? parse_type_parameters()
                                             : std::vector<NodeId>{};
            const auto parameters = parse_parameters();
            NodeId body{};
            if (at(TokenKind::open_brace)) {
                const bool old_in_function = in_function_;
                const bool old_in_async = in_async_;
                const bool old_in_generator = in_generator_;
                const bool old_allow_return = allow_return_;
                in_function_ = true;
                in_async_ = false;
                in_generator_ = false;
                allow_return_ = true;
                body = parse_block();
                in_function_ = old_in_function;
                in_async_ = old_in_async;
                in_generator_ = old_in_generator;
                allow_return_ = old_allow_return;
            } else {
                semicolon();
            }
            std::vector<SyntaxChild> children;
            add_many(children, ChildRole::decorator, modifiers.decorators);
            add(children, ChildRole::name, constructor_name);
            add_many(children, ChildRole::type_parameter, type_parameters);
            add_many(children, ChildRole::parameter, parameters);
            add(children, ChildRole::body, body);
            return make_node(SyntaxKind::constructor_declaration, start,
                             std::max(previous_end_, node_end(constructor_name)),
                             std::move(children), flags);
        }
        restore(saved);
    }

    if (at(TokenKind::open_bracket)) {
        const auto saved = mark();
        static_cast<void>(consume());
        if (at_identifier_name()) {
            const auto parameter_start = position();
            const auto parameter_name = parse_binding_identifier();
            if (consume_if(TokenKind::colon)) {
                const auto parameter_type = parse_type();
                if (consume_if(TokenKind::close_bracket) && consume_if(TokenKind::colon)) {
                    const auto value_type = parse_type();
                    semicolon();
                    std::vector<SyntaxChild> parameter_children;
                    add(parameter_children, ChildRole::binding, parameter_name);
                    add(parameter_children, ChildRole::type, parameter_type);
                    const auto parameter = make_node(SyntaxKind::parameter,
                                                     parameter_start,
                                                     node_end(parameter_type),
                                                     std::move(parameter_children));
                    std::vector<SyntaxChild> children;
                    add_many(children, ChildRole::decorator, modifiers.decorators);
                    add(children, ChildRole::parameter, parameter);
                    add(children, ChildRole::type, value_type);
                    return make_node(SyntaxKind::index_signature, start, previous_end_,
                                     std::move(children), flags);
                }
            }
        }
        restore(saved);
    }

    const auto name = parse_property_name();
    if (consume_if(TokenKind::question)) {
        flags |= NodeFlags::optional;
    }
    if (consume_if(TokenKind::exclamation)) {
        flags |= NodeFlags::definite;
    }

    if (accessor || at(TokenKind::open_paren) || at(TokenKind::less_than)) {
        if (!accessor) {
            member_kind = SyntaxKind::method_declaration;
        }
        const auto type_parameters = at(TokenKind::less_than)
                                         ? parse_type_parameters()
                                         : std::vector<NodeId>{};
        const auto parameters = parse_parameters();
        NodeId return_type{};
        if (consume_if(TokenKind::colon)) {
            return_type = parse_return_type();
        }
        NodeId body{};
        if (at(TokenKind::open_brace)) {
            const bool old_in_function = in_function_;
            const bool old_in_async = in_async_;
            const bool old_in_generator = in_generator_;
            const bool old_allow_return = allow_return_;
            in_function_ = true;
            in_async_ = has_flag(flags, NodeFlags::async_modifier);
            in_generator_ = has_flag(flags, NodeFlags::generator);
            allow_return_ = true;
            body = parse_block();
            in_function_ = old_in_function;
            in_async_ = old_in_async;
            in_generator_ = old_in_generator;
            allow_return_ = old_allow_return;
        } else {
            semicolon();
        }
        std::vector<SyntaxChild> children;
        add_many(children, ChildRole::decorator, modifiers.decorators);
        add(children, ChildRole::name, name);
        add_many(children, ChildRole::type_parameter, type_parameters);
        add_many(children, ChildRole::parameter, parameters);
        add(children, ChildRole::return_type, return_type);
        add(children, ChildRole::body, body);
        return make_node(member_kind, start, std::max(previous_end_, node_end(name)),
                         std::move(children), flags);
    }

    NodeId type{};
    if (consume_if(TokenKind::colon)) {
        type = parse_type();
    }
    NodeId initializer{};
    if (consume_if(TokenKind::equals)) {
        initializer = parse_assignment_expression(true);
    }
    semicolon();
    std::vector<SyntaxChild> children;
    add_many(children, ChildRole::decorator, modifiers.decorators);
    add(children, ChildRole::name, name);
    add(children, ChildRole::type, type);
    add(children, ChildRole::initializer, initializer);
    return make_node(SyntaxKind::property_declaration, start,
                     std::max(previous_end_, node_end(name)), std::move(children), flags);
}

NodeId Parser::Impl::parse_interface(const std::size_t start, const NodeFlags flags) {
    static_cast<void>(expect(TokenKind::interface_keyword));
    NodeId name{};
    if (at_identifier_name()) {
        name = parse_binding_identifier();
    } else if (!has_flag(flags, NodeFlags::default_modifier)) {
        report(DiagnosticCode::expected_identifier, current_.span,
               "an interface declaration requires a name");
        name = missing_node(SyntaxKind::identifier);
    }
    const auto type_parameters = at(TokenKind::less_than)
                                     ? parse_type_parameters()
                                     : std::vector<NodeId>{};
    std::vector<NodeId> heritage;
    if (consume_if(TokenKind::extends_keyword)) {
        const auto heritage_start = tokens_.back().span.begin;
        std::vector<SyntaxChild> clause_children;
        do {
            add(clause_children, ChildRole::type, parse_type_reference());
        } while (consume_if(TokenKind::comma));
        heritage.push_back(make_node(SyntaxKind::heritage_clause, heritage_start,
                                     previous_end_, std::move(clause_children),
                                     NodeFlags::none, TokenKind::extends_keyword));
    }
    const auto body = parse_type_literal_or_mapped();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    add_many(children, ChildRole::type_parameter, type_parameters);
    add_many(children, ChildRole::heritage, heritage);
    add(children, ChildRole::body, body);
    return make_node(SyntaxKind::interface_declaration, start, node_end(body),
                     std::move(children), flags | NodeFlags::ambient);
}

NodeId Parser::Impl::parse_type_alias(const std::size_t start, const NodeFlags flags) {
    static_cast<void>(expect(TokenKind::type_keyword));
    const auto name = parse_binding_identifier();
    const auto type_parameters = at(TokenKind::less_than)
                                     ? parse_type_parameters()
                                     : std::vector<NodeId>{};
    static_cast<void>(expect(TokenKind::equals));
    const auto type = parse_type();
    semicolon();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    add_many(children, ChildRole::type_parameter, type_parameters);
    add(children, ChildRole::type, type);
    return make_node(SyntaxKind::type_alias_declaration, start,
                     std::max(previous_end_, node_end(type)), std::move(children),
                     flags | NodeFlags::ambient);
}

NodeId Parser::Impl::parse_enum(const std::size_t start, const NodeFlags flags) {
    static_cast<void>(expect(TokenKind::enum_keyword));
    const auto name = parse_binding_identifier();
    static_cast<void>(expect(TokenKind::open_brace));
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto member_start = position();
        const auto member_name = parse_property_name();
        NodeId initializer{};
        if (consume_if(TokenKind::equals)) {
            initializer = parse_assignment_expression(true);
        }
        std::vector<SyntaxChild> member_children;
        add(member_children, ChildRole::name, member_name);
        add(member_children, ChildRole::initializer, initializer);
        add(children, ChildRole::member,
            make_node(SyntaxKind::enum_member, member_start,
                      std::max(previous_end_, node_end(member_name)),
                      std::move(member_children)));
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(SyntaxKind::enum_declaration, start, close.span.end,
                     std::move(children), flags);
}

NodeId Parser::Impl::parse_namespace(const std::size_t start, NodeFlags flags) {
    const auto keyword = consume();
    if (keyword.kind == TokenKind::global_keyword ||
        has_flag(flags, NodeFlags::declare_modifier)) {
        flags |= NodeFlags::ambient;
    }
    NodeId name{};
    if (keyword.kind == TokenKind::global_keyword) {
        name = make_node(SyntaxKind::identifier, keyword.span.begin, keyword.span.end,
                         {}, NodeFlags::none, TokenKind::unknown,
                         keyword.value.empty() ? raw(keyword) : keyword.value);
    } else if (at(TokenKind::string_literal)) {
        const auto token = consume();
        name = make_node(SyntaxKind::string_literal, token.span.begin, token.span.end,
                         {}, NodeFlags::none, TokenKind::unknown,
                         token.value);
    } else {
        name = parse_binding_identifier();
        while (consume_if(TokenKind::dot)) {
            const auto right = parse_identifier_node();
            std::vector<SyntaxChild> qualified_children;
            add(qualified_children, ChildRole::left, name);
            add(qualified_children, ChildRole::right, right);
            name = make_node(SyntaxKind::qualified_name, nodes_[name.value].span.begin,
                             node_end(right), std::move(qualified_children));
        }
    }
    NodeId body{};
    if (at(TokenKind::open_brace)) {
        body = parse_block();
        nodes_[body.value].kind = SyntaxKind::module_block;
    } else {
        semicolon();
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    add(children, ChildRole::body, body);
    return make_node(SyntaxKind::namespace_declaration, start,
                     body.valid() ? node_end(body) : previous_end_,
                     std::move(children), flags);
}

NodeId Parser::Impl::parse_named_imports(const bool exports) {
    const auto start = expect(TokenKind::open_brace).span.begin;
    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto specifier_start = position();
        NodeFlags flags = NodeFlags::none;
        if (at(TokenKind::type_keyword)) {
            const auto saved = mark();
            static_cast<void>(consume());
            if (at_identifier_name() && !at(TokenKind::as_keyword)) {
                flags |= NodeFlags::type_only;
            } else {
                restore(saved);
            }
        }
        const auto first = is_literal_property_name_token(current_.kind)
                               ? parse_property_name()
                               : parse_identifier_node();
        NodeId second{};
        if (consume_if(TokenKind::as_keyword)) {
            second = exports ? parse_identifier_node() : parse_binding_identifier();
        }
        std::vector<SyntaxChild> specifier_children;
        if (exports) {
            add(specifier_children, ChildRole::local_name, first);
            add(specifier_children, ChildRole::exported_name,
                second.valid() ? second : first);
        } else {
            add(specifier_children, ChildRole::imported_name, first);
            add(specifier_children, ChildRole::local_name,
                second.valid() ? second : first);
        }
        add(children, ChildRole::element,
            make_node(exports ? SyntaxKind::export_specifier
                              : SyntaxKind::import_specifier,
                      specifier_start, previous_end_,
                      std::move(specifier_children), flags));
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(exports ? SyntaxKind::named_exports : SyntaxKind::named_imports,
                     start, close.span.end, std::move(children));
}

NodeId Parser::Impl::parse_import_attributes() {
    const bool assertion = at(TokenKind::identifier) && current_.value == "assert";
    if (!at(TokenKind::with_keyword) && !assertion) {
        return {};
    }
    const auto keyword = consume();
    if (!at(TokenKind::open_brace)) {
        report_expected(TokenKind::open_brace, "an import attributes object");
        return make_node(SyntaxKind::object_literal_expression, keyword.span.end,
                         keyword.span.end);
    }
    return parse_object_literal();
}

NodeId Parser::Impl::parse_import_declaration() {
    const auto start = expect(TokenKind::import_keyword).span.begin;
    NodeFlags flags = NodeFlags::none;
    if (consume_if(TokenKind::type_keyword)) {
        flags |= NodeFlags::type_only;
    }

    auto make_module_specifier = [&]() -> NodeId {
        if (!at(TokenKind::string_literal)) {
            report_expected(TokenKind::string_literal, "a module string literal");
            return missing_node(SyntaxKind::string_literal);
        }
        const auto token = consume();
        return make_node(SyntaxKind::string_literal, token.span.begin, token.span.end,
                         {}, NodeFlags::none, TokenKind::unknown,
                         token.value);
    };

    if (at(TokenKind::string_literal)) {
        const auto module = make_module_specifier();
        const auto attributes = parse_import_attributes();
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::module_specifier, module);
        add(children, ChildRole::argument, attributes);
        return make_node(SyntaxKind::import_declaration, start, previous_end_,
                         std::move(children), flags);
    }

    NodeId default_binding{};
    NodeId named_binding{};
    if (at_identifier_name()) {
        default_binding = parse_binding_identifier();
        if (consume_if(TokenKind::equals)) {
            NodeId reference{};
            if (consume_if(TokenKind::require_keyword)) {
                const auto reference_start = tokens_.back().span.begin;
                static_cast<void>(expect(TokenKind::open_paren));
                const auto module = make_module_specifier();
                const auto close = expect(TokenKind::close_paren);
                std::vector<SyntaxChild> reference_children;
                add(reference_children, ChildRole::module_specifier, module);
                reference = make_node(SyntaxKind::external_module_reference,
                                      reference_start, close.span.end,
                                      std::move(reference_children));
            } else {
                reference = parse_type_reference();
            }
            semicolon();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::name, default_binding);
            add(children, ChildRole::module_specifier, reference);
            return make_node(SyntaxKind::import_equals_declaration, start,
                             previous_end_, std::move(children), flags);
        }
        static_cast<void>(consume_if(TokenKind::comma));
    }

    if (consume_if(TokenKind::asterisk)) {
        const auto namespace_start = tokens_.back().span.begin;
        static_cast<void>(expect(TokenKind::as_keyword));
        const auto name = parse_binding_identifier();
        std::vector<SyntaxChild> namespace_children;
        add(namespace_children, ChildRole::name, name);
        named_binding = make_node(SyntaxKind::namespace_import, namespace_start,
                                  node_end(name), std::move(namespace_children));
    } else if (at(TokenKind::open_brace)) {
        named_binding = parse_named_imports(false);
    }

    static_cast<void>(expect(TokenKind::from_keyword));
    const auto module = make_module_specifier();
    const auto attributes = parse_import_attributes();
    semicolon();

    std::vector<SyntaxChild> clause_children;
    add(clause_children, ChildRole::name, default_binding);
    add(clause_children, ChildRole::import_clause, named_binding);
    const auto clause_end = named_binding.valid()
                                ? node_end(named_binding)
                                : node_end(default_binding);
    const auto clause = make_node(SyntaxKind::import_clause, start, clause_end,
                                  std::move(clause_children), flags);
    std::vector<SyntaxChild> children;
    add(children, ChildRole::import_clause, clause);
    add(children, ChildRole::module_specifier, module);
    add(children, ChildRole::argument, attributes);
    return make_node(SyntaxKind::import_declaration, start, previous_end_,
                     std::move(children), flags);
}

NodeId Parser::Impl::parse_export_declaration() {
    const auto start = expect(TokenKind::export_keyword).span.begin;
    NodeFlags flags = NodeFlags::export_modifier;

    if (consume_if(TokenKind::default_keyword)) {
        flags |= NodeFlags::default_modifier;
        if (at(TokenKind::at) || is_declaration_modifier(current_.kind)) {
            const auto saved = mark();
            auto modifiers = parse_modifiers();
            modifiers.start = start;
            modifiers.flags |= flags;
            if (can_start_declaration_after_modifiers()) {
                return parse_declaration_after_modifiers(std::move(modifiers), false);
            }
            restore(saved);
        }
        if (at(TokenKind::function_keyword)) {
            return parse_function(true, start, flags);
        }
        if (at(TokenKind::class_keyword)) {
            return parse_class(true, start, flags);
        }
        if (at(TokenKind::interface_keyword)) {
            return parse_interface(start, flags);
        }
        const auto expression = parse_assignment_expression(true);
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        return make_node(SyntaxKind::export_assignment, start, previous_end_,
                         std::move(children), flags);
    }

    if (consume_if(TokenKind::equals)) {
        const auto expression = parse_expression();
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        return make_node(SyntaxKind::export_assignment, start, previous_end_,
                         std::move(children), flags, TokenKind::equals);
    }

    if (consume_if(TokenKind::as_keyword)) {
        static_cast<void>(expect(TokenKind::namespace_keyword));
        const auto name = parse_binding_identifier();
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::name, name);
        return make_node(SyntaxKind::namespace_export, start, previous_end_,
                         std::move(children), flags);
    }

    if (at(TokenKind::type_keyword)) {
        const auto saved = mark();
        static_cast<void>(consume());
        if (at(TokenKind::open_brace) || at(TokenKind::asterisk)) {
            flags |= NodeFlags::type_only;
        } else {
            restore(saved);
            Modifiers modifiers;
            modifiers.start = start;
            modifiers.flags = flags;
            return parse_declaration_after_modifiers(std::move(modifiers), false);
        }
    }

    if (consume_if(TokenKind::asterisk)) {
        NodeId exported_name{};
        if (consume_if(TokenKind::as_keyword)) {
            exported_name = parse_identifier_node();
        }
        NodeId module{};
        if (consume_if(TokenKind::from_keyword)) {
            if (at(TokenKind::string_literal)) {
                const auto token = consume();
                module = make_node(SyntaxKind::string_literal, token.span.begin,
                                   token.span.end, {}, NodeFlags::none,
                                   TokenKind::unknown,
                                   token.value);
            } else {
                report_expected(TokenKind::string_literal, "a module string literal");
            }
        }
        const auto attributes = parse_import_attributes();
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::exported_name, exported_name);
        add(children, ChildRole::module_specifier, module);
        add(children, ChildRole::argument, attributes);
        return make_node(SyntaxKind::export_declaration, start, previous_end_,
                         std::move(children), flags, TokenKind::asterisk);
    }

    if (at(TokenKind::open_brace)) {
        const auto clause = parse_named_imports(true);
        NodeId module{};
        if (consume_if(TokenKind::from_keyword)) {
            if (at(TokenKind::string_literal)) {
                const auto token = consume();
                module = make_node(SyntaxKind::string_literal, token.span.begin,
                                   token.span.end, {}, NodeFlags::none,
                                   TokenKind::unknown,
                                   token.value);
            } else {
                report_expected(TokenKind::string_literal, "a module string literal");
            }
        }
        const auto attributes = parse_import_attributes();
        semicolon();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::export_clause, clause);
        add(children, ChildRole::module_specifier, module);
        add(children, ChildRole::argument, attributes);
        return make_node(SyntaxKind::export_declaration, start, previous_end_,
                         std::move(children), flags);
    }

    Modifiers modifiers;
    modifiers.start = start;
    modifiers.flags = flags;
    while (at(TokenKind::at)) {
        modifiers.decorators.push_back(parse_decorator());
    }
    while (is_declaration_modifier(current_.kind)) {
        modifiers.flags |= modifier_flag(current_.kind);
        static_cast<void>(consume());
    }
    if (at(TokenKind::const_keyword)) {
        const auto saved = mark();
        static_cast<void>(consume());
        if (at(TokenKind::enum_keyword)) {
            return parse_enum(start, modifiers.flags | NodeFlags::const_declaration);
        }
        restore(saved);
    }
    return parse_declaration_after_modifiers(std::move(modifiers), false);
}

NodeId Parser::Impl::parse_expression(const bool allow_in) {
    auto expression = parse_assignment_expression(allow_in);
    while (consume_if(TokenKind::comma)) {
        const auto operation = tokens_.back();
        const auto right = parse_assignment_expression(allow_in);
        std::vector<SyntaxChild> children;
        add(children, ChildRole::left, expression);
        add(children, ChildRole::right, right);
        expression = make_node(SyntaxKind::sequence_expression,
                               nodes_[expression.value].span.begin, node_end(right),
                               std::move(children), NodeFlags::none, operation.kind);
    }
    return expression;
}

std::optional<NodeId> Parser::Impl::try_parse_arrow_function() {
    if (!(at(TokenKind::identifier) || is_contextual_keyword(current_.kind) ||
          at(TokenKind::open_paren) || at(TokenKind::less_than))) {
        return std::nullopt;
    }

    const auto saved = mark();
    const auto start = position();
    NodeFlags flags = NodeFlags::none;
    bool async_is_parameter = false;
    if (at(TokenKind::async_keyword)) {
        static_cast<void>(consume());
        if (current_.has_leading_line_break()) {
            restore(saved);
            return std::nullopt;
        }
        if (at(TokenKind::equals_greater_than)) {
            restore(saved);
            async_is_parameter = true;
        } else {
            flags |= NodeFlags::async_modifier;
        }
    }

    std::vector<NodeId> type_parameters;
    if (at(TokenKind::less_than)) {
        type_parameters = parse_type_parameters();
        if (!at(TokenKind::open_paren)) {
            restore(saved);
            return std::nullopt;
        }
    }

    std::vector<NodeId> parameters;
    if (at(TokenKind::open_paren)) {
        parameters = parse_parameters();
    } else if (at(TokenKind::identifier) ||
               (is_contextual_keyword(current_.kind) &&
                (async_is_parameter || !has_flag(flags, NodeFlags::async_modifier)))) {
        const auto parameter_start = position();
        const auto binding = parse_binding_identifier();
        std::vector<SyntaxChild> parameter_children;
        add(parameter_children, ChildRole::binding, binding);
        parameters.push_back(make_node(SyntaxKind::parameter, parameter_start,
                                       node_end(binding), std::move(parameter_children)));
    } else {
        restore(saved);
        return std::nullopt;
    }

    NodeId return_type{};
    if (consume_if(TokenKind::colon)) {
        return_type = parse_return_type();
    }
    if (!at(TokenKind::equals_greater_than) || current_.has_leading_line_break()) {
        restore(saved);
        return std::nullopt;
    }
    static_cast<void>(consume());

    const bool old_in_function = in_function_;
    const bool old_in_async = in_async_;
    const bool old_in_generator = in_generator_;
    const bool old_allow_return = allow_return_;
    in_function_ = true;
    in_async_ = has_flag(flags, NodeFlags::async_modifier);
    in_generator_ = false;
    allow_return_ = true;
    NodeId body;
    if (at(TokenKind::open_brace)) {
        body = parse_block();
    } else {
        body = parse_assignment_expression(true);
    }
    in_function_ = old_in_function;
    in_async_ = old_in_async;
    in_generator_ = old_in_generator;
    allow_return_ = old_allow_return;

    std::vector<SyntaxChild> children;
    add_many(children, ChildRole::type_parameter, type_parameters);
    add_many(children, ChildRole::parameter, parameters);
    add(children, ChildRole::return_type, return_type);
    add(children, ChildRole::body, body);
    return make_node(SyntaxKind::arrow_function, start, node_end(body),
                     std::move(children), flags);
}

NodeId Parser::Impl::parse_assignment_expression(const bool allow_in) {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::unexpected_token, current_.span,
               "maximum parser nesting depth exceeded");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_expression, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_expression);
    }
    if (const auto arrow = try_parse_arrow_function()) {
        return *arrow;
    }

    if (at(TokenKind::yield_keyword) && in_generator_) {
        const auto keyword = consume();
        NodeFlags flags = NodeFlags::none;
        if (consume_if(TokenKind::asterisk)) {
            flags |= NodeFlags::generator;
        }
        NodeId expression{};
        if (!current_.has_leading_line_break() && !is_statement_terminator() &&
            !at(TokenKind::comma) && !at(TokenKind::close_paren) &&
            !at(TokenKind::close_bracket)) {
            expression = parse_assignment_expression(allow_in);
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        return make_node(SyntaxKind::yield_expression, keyword.span.begin,
                         expression.valid() ? node_end(expression) : keyword.span.end,
                         std::move(children), flags, TokenKind::yield_keyword);
    }

    auto left = parse_conditional_expression(allow_in);
    if (is_assignment_operator(current_.kind)) {
        const auto operation = consume();
        const auto kind = nodes_[left.value].kind;
        const bool simple_target = kind == SyntaxKind::identifier ||
                                   kind == SyntaxKind::private_identifier ||
                                   kind == SyntaxKind::member_expression ||
                                   kind == SyntaxKind::element_access_expression;
        const bool destructuring_target =
            operation.kind == TokenKind::equals &&
            (kind == SyntaxKind::object_literal_expression ||
             kind == SyntaxKind::array_literal_expression);
        const bool assignable = simple_target || destructuring_target;
        if (!assignable) {
            report(DiagnosticCode::invalid_assignment_target,
                   nodes_[left.value].span, "invalid assignment target");
        }
        const auto right = parse_assignment_expression(allow_in);
        std::vector<SyntaxChild> children;
        add(children, ChildRole::left, left);
        add(children, ChildRole::right, right);
        left = make_node(SyntaxKind::assignment_expression,
                         nodes_[left.value].span.begin, node_end(right),
                         std::move(children), NodeFlags::none, operation.kind);
    }
    return left;
}

NodeId Parser::Impl::parse_conditional_expression(const bool allow_in) {
    auto condition = parse_binary_expression(1, allow_in);
    if (!consume_if(TokenKind::question)) {
        return condition;
    }
    const auto when_true = parse_assignment_expression(true);
    static_cast<void>(expect(TokenKind::colon));
    const auto when_false = parse_assignment_expression(allow_in);
    std::vector<SyntaxChild> children;
    add(children, ChildRole::condition, condition);
    add(children, ChildRole::when_true, when_true);
    add(children, ChildRole::when_false, when_false);
    return make_node(SyntaxKind::conditional_expression,
                     nodes_[condition.value].span.begin, node_end(when_false),
                     std::move(children), NodeFlags::none, TokenKind::question);
}

NodeId Parser::Impl::parse_binary_expression(const int minimum_precedence,
                                             const bool allow_in) {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::unexpected_token, current_.span,
               "maximum parser nesting depth exceeded in a binary expression");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_expression, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_expression);
    }
    auto left = parse_unary_expression();
    while (true) {
        if (at(TokenKind::greater_than)) {
            current_ = lexer_.rescan_greater_than(current_);
        }
        const auto precedence = binary_precedence(current_.kind, allow_in);
        if (precedence < minimum_precedence || precedence == 0) {
            break;
        }
        const auto operation = consume();
        if (operation.kind == TokenKind::as_keyword ||
            operation.kind == TokenKind::satisfies_keyword) {
            const auto type = parse_type();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::expression, left);
            add(children, ChildRole::type, type);
            left = make_node(operation.kind == TokenKind::as_keyword
                                 ? SyntaxKind::as_expression
                                 : SyntaxKind::satisfies_expression,
                             nodes_[left.value].span.begin, node_end(type),
                             std::move(children), NodeFlags::none, operation.kind);
            continue;
        }

        const bool right_associative = operation.kind == TokenKind::asterisk_asterisk;
        if (right_associative && nodes_[left.value].kind == SyntaxKind::unary_expression) {
            report(DiagnosticCode::unexpected_token, operation.span,
                   "the left operand of '**' cannot be an unparenthesized unary expression");
        }
        const auto right = parse_binary_expression(
            right_associative ? precedence : precedence + 1, allow_in);
        const auto syntax_kind = is_logical_operator(operation.kind)
                                     ? SyntaxKind::logical_expression
                                     : SyntaxKind::binary_expression;
        if (is_logical_operator(operation.kind)) {
            const auto left_operator = nodes_[left.value].operator_token;
            const auto right_operator = nodes_[right.value].operator_token;
            const bool nullish = operation.kind == TokenKind::question_question;
            const bool mixed_left = nullish
                                        ? left_operator == TokenKind::bar_bar ||
                                              left_operator == TokenKind::ampersand_ampersand
                                        : left_operator == TokenKind::question_question;
            const bool mixed_right = nullish
                                         ? right_operator == TokenKind::bar_bar ||
                                               right_operator == TokenKind::ampersand_ampersand
                                         : right_operator == TokenKind::question_question;
            if (mixed_left || mixed_right) {
                report(DiagnosticCode::unexpected_token, operation.span,
                       "nullish coalescing cannot be mixed with && or || without parentheses");
            }
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::left, left);
        add(children, ChildRole::right, right);
        left = make_node(syntax_kind, nodes_[left.value].span.begin, node_end(right),
                         std::move(children), NodeFlags::none, operation.kind);
    }
    return left;
}

NodeId Parser::Impl::parse_unary_expression() {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::unexpected_token, current_.span,
               "maximum parser nesting depth exceeded in a unary expression");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_expression, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_expression);
    }
    if (at(TokenKind::await_keyword)) {
        const auto keyword = consume();
        const auto operand = parse_unary_expression();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::operand, operand);
        return make_node(SyntaxKind::await_expression, keyword.span.begin,
                         node_end(operand), std::move(children), NodeFlags::none,
                         keyword.kind);
    }
    if (is_prefix_unary_operator(current_.kind)) {
        const auto operation = consume();
        const auto operand = parse_unary_expression();
        const auto update = operation.kind == TokenKind::plus_plus ||
                            operation.kind == TokenKind::minus_minus;
        if (update) {
            const auto operand_kind = nodes_[operand.value].kind;
            if (operand_kind != SyntaxKind::identifier &&
                operand_kind != SyntaxKind::member_expression &&
                operand_kind != SyntaxKind::element_access_expression) {
                report(DiagnosticCode::invalid_update_target, nodes_[operand.value].span,
                       "invalid update target");
            }
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::operand, operand);
        return make_node(update ? SyntaxKind::update_expression
                                : SyntaxKind::unary_expression,
                         operation.span.begin, node_end(operand), std::move(children),
                         NodeFlags::none, operation.kind);
    }
    return parse_postfix_expression();
}

NodeId Parser::Impl::parse_postfix_expression() {
    return parse_postfix_tail(parse_primary_expression());
}

NodeId Parser::Impl::parse_postfix_tail(NodeId expression,
                                        const bool allow_calls,
                                        const bool allow_updates) {
    auto append_chain_segment = [this](const NodeId base, const NodeId segment) {
        if (nodes_[base.value].kind == SyntaxKind::optional_chain_expression) {
            nodes_[base.value].children.push_back({ChildRole::member, segment});
            nodes_[base.value].span.end = node_end(segment);
            return base;
        }
        std::vector<SyntaxChild> chain_children;
        add(chain_children, ChildRole::object, base);
        add(chain_children, ChildRole::member, segment);
        return make_node(SyntaxKind::optional_chain_expression,
                         nodes_[base.value].span.begin, node_end(segment),
                         std::move(chain_children), NodeFlags::optional);
    };

    while (true) {
        if (consume_if(TokenKind::dot)) {
            const auto segment_start = tokens_.back().span.begin;
            const auto property = parse_identifier_node(true);
            if (nodes_[expression.value].kind == SyntaxKind::optional_chain_expression) {
                std::vector<SyntaxChild> segment_children;
                add(segment_children, ChildRole::property, property);
                const auto segment = make_node(SyntaxKind::optional_member_segment,
                                               segment_start,
                                               node_end(property),
                                               std::move(segment_children),
                                               NodeFlags::none, TokenKind::dot);
                expression = append_chain_segment(expression, segment);
            } else {
                std::vector<SyntaxChild> children;
                add(children, ChildRole::object, expression);
                add(children, ChildRole::property, property);
                expression = make_node(SyntaxKind::member_expression,
                                       nodes_[expression.value].span.begin,
                                       node_end(property), std::move(children),
                                       NodeFlags::none, TokenKind::dot);
            }
            continue;
        }
        if (consume_if(TokenKind::open_bracket)) {
            const auto segment_start = tokens_.back().span.begin;
            const auto index = parse_expression();
            const auto close = expect(TokenKind::close_bracket);
            if (nodes_[expression.value].kind == SyntaxKind::optional_chain_expression) {
                std::vector<SyntaxChild> segment_children;
                add(segment_children, ChildRole::index, index);
                const auto segment = make_node(SyntaxKind::optional_element_segment,
                                               segment_start, close.span.end,
                                               std::move(segment_children));
                expression = append_chain_segment(expression, segment);
            } else {
                std::vector<SyntaxChild> children;
                add(children, ChildRole::object, expression);
                add(children, ChildRole::index, index);
                expression = make_node(SyntaxKind::element_access_expression,
                                       nodes_[expression.value].span.begin,
                                       close.span.end, std::move(children));
            }
            continue;
        }
        if (at(TokenKind::question_dot)) {
            const auto operation = consume();
            std::vector<SyntaxChild> segment_children;
            NodeId segment{};
            if (at(TokenKind::less_than)) {
                const auto type_arguments = parse_type_arguments();
                add_many(segment_children, ChildRole::type_argument, type_arguments);
                const auto arguments = parse_arguments();
                add_many(segment_children, ChildRole::argument, arguments);
                segment = make_node(SyntaxKind::optional_call_segment,
                                    operation.span.begin, previous_end_,
                                    std::move(segment_children), NodeFlags::optional,
                                    operation.kind);
            } else if (consume_if(TokenKind::open_paren)) {
                std::vector<NodeId> arguments;
                if (!at(TokenKind::close_paren)) {
                    do {
                        if (consume_if(TokenKind::dot_dot_dot)) {
                            const auto spread_start = tokens_.back().span.begin;
                            const auto value = parse_assignment_expression(true);
                            std::vector<SyntaxChild> spread_children;
                            add(spread_children, ChildRole::expression, value);
                            arguments.push_back(make_node(SyntaxKind::spread_element,
                                                          spread_start, node_end(value),
                                                          std::move(spread_children)));
                        } else {
                            arguments.push_back(parse_assignment_expression(true));
                        }
                    } while (consume_if(TokenKind::comma) &&
                             !at(TokenKind::close_paren));
                }
                const auto close = expect(TokenKind::close_paren);
                add_many(segment_children, ChildRole::argument, arguments);
                segment = make_node(SyntaxKind::optional_call_segment,
                                    operation.span.begin, close.span.end,
                                    std::move(segment_children), NodeFlags::optional,
                                    operation.kind);
            } else if (consume_if(TokenKind::open_bracket)) {
                const auto index = parse_expression();
                const auto close = expect(TokenKind::close_bracket);
                add(segment_children, ChildRole::index, index);
                segment = make_node(SyntaxKind::optional_element_segment,
                                    operation.span.begin, close.span.end,
                                    std::move(segment_children), NodeFlags::optional,
                                    operation.kind);
            } else {
                const auto property = parse_identifier_node(true);
                add(segment_children, ChildRole::property, property);
                segment = make_node(SyntaxKind::optional_member_segment,
                                    operation.span.begin, node_end(property),
                                    std::move(segment_children), NodeFlags::optional,
                                    operation.kind);
            }
            expression = append_chain_segment(expression, segment);
            continue;
        }
        if (allow_calls && at(TokenKind::less_than)) {
            const auto saved = mark();
            bool closed_type_arguments = false;
            const auto type_arguments = parse_type_arguments(&closed_type_arguments);
            if (!closed_type_arguments) {
                restore(saved);
                break;
            }
            if (at(TokenKind::open_paren)) {
                const auto arguments = parse_arguments();
                if (nodes_[expression.value].kind ==
                    SyntaxKind::optional_chain_expression) {
                    std::vector<SyntaxChild> segment_children;
                    add_many(segment_children, ChildRole::type_argument, type_arguments);
                    add_many(segment_children, ChildRole::argument, arguments);
                    const auto segment = make_node(SyntaxKind::optional_call_segment,
                                                   saved.current.span.begin,
                                                   previous_end_,
                                                   std::move(segment_children));
                    expression = append_chain_segment(expression, segment);
                } else {
                    std::vector<SyntaxChild> children;
                    add(children, ChildRole::callee, expression);
                    add_many(children, ChildRole::type_argument, type_arguments);
                    add_many(children, ChildRole::argument, arguments);
                    expression = make_node(SyntaxKind::call_expression,
                                           nodes_[expression.value].span.begin,
                                           previous_end_, std::move(children));
                }
                continue;
            }
            if (at(TokenKind::no_substitution_template_literal) ||
                at(TokenKind::template_head)) {
                std::vector<SyntaxChild> children;
                add(children, ChildRole::expression, expression);
                add_many(children, ChildRole::type_argument, type_arguments);
                expression = make_node(SyntaxKind::instantiation_expression,
                                       nodes_[expression.value].span.begin,
                                       previous_end_, std::move(children));
                expression = parse_template_literal(expression);
                continue;
            }

            const bool standalone_instantiation =
                current_.has_leading_line_break() ||
                at(TokenKind::end_of_file) || at(TokenKind::semicolon) ||
                at(TokenKind::comma) || at(TokenKind::close_paren) ||
                at(TokenKind::close_bracket) || at(TokenKind::close_brace) ||
                at(TokenKind::open_brace) || at(TokenKind::implements_keyword) ||
                at(TokenKind::dot) || at(TokenKind::question_dot) ||
                at(TokenKind::open_bracket) || at(TokenKind::exclamation) ||
                at(TokenKind::question) || at(TokenKind::colon) ||
                at(TokenKind::as_keyword) || at(TokenKind::satisfies_keyword) ||
                binary_precedence(current_.kind, true) != 0 ||
                is_assignment_operator(current_.kind) ||
                at(TokenKind::plus_plus) || at(TokenKind::minus_minus);
            if (standalone_instantiation) {
                std::vector<SyntaxChild> children;
                add(children, ChildRole::expression, expression);
                add_many(children, ChildRole::type_argument, type_arguments);
                expression = make_node(SyntaxKind::instantiation_expression,
                                       nodes_[expression.value].span.begin,
                                       previous_end_, std::move(children));
                continue;
            }
            restore(saved);
        }
        if (allow_calls && at(TokenKind::open_paren)) {
            const auto call_start = position();
            const auto arguments = parse_arguments();
            if (nodes_[expression.value].kind == SyntaxKind::optional_chain_expression) {
                std::vector<SyntaxChild> segment_children;
                add_many(segment_children, ChildRole::argument, arguments);
                const auto segment = make_node(SyntaxKind::optional_call_segment,
                                               call_start, previous_end_,
                                               std::move(segment_children));
                expression = append_chain_segment(expression, segment);
            } else {
                std::vector<SyntaxChild> children;
                add(children, ChildRole::callee, expression);
                add_many(children, ChildRole::argument, arguments);
                expression = make_node(SyntaxKind::call_expression,
                                       nodes_[expression.value].span.begin,
                                       previous_end_, std::move(children));
            }
            continue;
        }
        if (at(TokenKind::no_substitution_template_literal) ||
            at(TokenKind::template_head)) {
            expression = parse_template_literal(expression);
            continue;
        }
        if (at(TokenKind::exclamation) && !current_.has_leading_line_break()) {
            const auto operation = consume();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::expression, expression);
            expression = make_node(SyntaxKind::non_null_expression,
                                   nodes_[expression.value].span.begin,
                                   operation.span.end, std::move(children),
                                   NodeFlags::none, operation.kind);
            continue;
        }
        if (allow_updates &&
            (at(TokenKind::plus_plus) || at(TokenKind::minus_minus)) &&
            !current_.has_leading_line_break()) {
            const auto operation = consume();
            const auto kind = nodes_[expression.value].kind;
            if (kind != SyntaxKind::identifier && kind != SyntaxKind::member_expression &&
                kind != SyntaxKind::element_access_expression) {
                report(DiagnosticCode::invalid_update_target,
                       nodes_[expression.value].span, "invalid update target");
            }
            std::vector<SyntaxChild> children;
            add(children, ChildRole::operand, expression);
            expression = make_node(SyntaxKind::update_expression,
                                   nodes_[expression.value].span.begin,
                                   operation.span.end, std::move(children),
                                   NodeFlags::none, operation.kind, "postfix");
            continue;
        }
        break;
    }
    return expression;
}

std::vector<NodeId> Parser::Impl::parse_arguments() {
    std::vector<NodeId> arguments;
    static_cast<void>(expect(TokenKind::open_paren));
    while (!at(TokenKind::close_paren) && !at(TokenKind::end_of_file)) {
        if (consume_if(TokenKind::dot_dot_dot)) {
            const auto start = tokens_.back().span.begin;
            const auto expression = parse_assignment_expression(true);
            std::vector<SyntaxChild> children;
            add(children, ChildRole::expression, expression);
            arguments.push_back(make_node(SyntaxKind::spread_element, start,
                                          node_end(expression), std::move(children)));
        } else {
            arguments.push_back(parse_assignment_expression(true));
        }
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    static_cast<void>(expect(TokenKind::close_paren));
    return arguments;
}

NodeId Parser::Impl::parse_primary_expression() {
    if (++nesting_depth_ > options_.maximum_nesting_depth) {
        --nesting_depth_;
        report(DiagnosticCode::unexpected_token, current_.span,
               "maximum parser nesting depth exceeded");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_expression, bad.span.begin,
                             bad.span.end, {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_expression);
    }

    auto finish = [this](const NodeId result) {
        --nesting_depth_;
        return result;
    };

    if (at(TokenKind::async_keyword)) {
        const auto saved = mark();
        const auto start = consume().span.begin;
        if (!current_.has_leading_line_break() && at(TokenKind::function_keyword)) {
            return finish(parse_function(false, start, NodeFlags::async_modifier));
        }
        restore(saved);
    }

    switch (current_.kind) {
    case TokenKind::numeric_literal:
    case TokenKind::bigint_literal:
    case TokenKind::string_literal: {
        const auto token = consume();
        SyntaxKind kind = SyntaxKind::numeric_literal;
        if (token.kind == TokenKind::bigint_literal) {
            kind = SyntaxKind::bigint_literal;
        } else if (token.kind == TokenKind::string_literal) {
            kind = SyntaxKind::string_literal;
        }
        const auto value = token.kind == TokenKind::string_literal
                               ? token.value
                               : raw(token);
        return finish(make_node(kind, token.span.begin, token.span.end, {},
                                NodeFlags::none, TokenKind::unknown, value));
    }
    case TokenKind::true_keyword:
    case TokenKind::false_keyword: {
        const auto token = consume();
        return finish(make_node(SyntaxKind::boolean_literal, token.span.begin,
                                token.span.end, {}, NodeFlags::none,
                                TokenKind::unknown,
                                token.kind == TokenKind::true_keyword ? "true" : "false"));
    }
    case TokenKind::null_keyword: {
        const auto token = consume();
        return finish(make_node(SyntaxKind::null_literal, token.span.begin,
                                token.span.end, {}, NodeFlags::none,
                                TokenKind::unknown, "null"));
    }
    case TokenKind::this_keyword: {
        const auto token = consume();
        return finish(make_node(SyntaxKind::this_expression, token.span.begin,
                                token.span.end));
    }
    case TokenKind::super_keyword: {
        const auto token = consume();
        return finish(make_node(SyntaxKind::super_expression, token.span.begin,
                                token.span.end));
    }
    case TokenKind::open_paren: {
        const auto start = consume().span.begin;
        const auto expression = parse_expression();
        const auto close = expect(TokenKind::close_paren);
        std::vector<SyntaxChild> children;
        add(children, ChildRole::expression, expression);
        return finish(make_node(SyntaxKind::parenthesized_expression, start,
                                close.span.end, std::move(children)));
    }
    case TokenKind::open_bracket:
        return finish(parse_array_literal());
    case TokenKind::open_brace:
        return finish(parse_object_literal());
    case TokenKind::function_keyword:
        return finish(parse_function(false, position(), NodeFlags::none));
    case TokenKind::class_keyword:
        return finish(parse_class(false, position(), NodeFlags::none));
    case TokenKind::new_keyword:
        return finish(parse_new_expression());
    case TokenKind::no_substitution_template_literal:
    case TokenKind::template_head:
        return finish(parse_template_literal());
    case TokenKind::slash:
    case TokenKind::slash_equals: {
        current_ = lexer_.rescan_regular_expression(current_);
        const auto token = consume();
        return finish(make_node(SyntaxKind::regular_expression_literal,
                                token.span.begin, token.span.end, {},
                                NodeFlags::none, TokenKind::unknown, raw(token)));
    }
    case TokenKind::less_than: {
        const auto start = consume().span.begin;
        const auto type = parse_type();
        consume_type_greater_than();
        const auto expression = parse_unary_expression();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::type, type);
        add(children, ChildRole::expression, expression);
        return finish(make_node(SyntaxKind::type_assertion_expression, start,
                                node_end(expression), std::move(children)));
    }
    case TokenKind::import_keyword: {
        const auto token = consume();
        if (consume_if(TokenKind::dot)) {
            const auto property = parse_identifier_node();
            std::vector<SyntaxChild> children;
            add(children, ChildRole::property, property);
            return finish(make_node(SyntaxKind::meta_property_expression,
                                    token.span.begin, node_end(property),
                                    std::move(children), NodeFlags::none,
                                    TokenKind::import_keyword));
        }
        return finish(make_node(SyntaxKind::identifier, token.span.begin,
                                token.span.end, {}, NodeFlags::none,
                                TokenKind::unknown, "import"));
    }
    default:
        break;
    }

    if (at_identifier_name() || at(TokenKind::private_identifier)) {
        return finish(parse_identifier_node(true));
    }

    report(DiagnosticCode::expected_expression, current_.span,
           "expected an expression");
    if (!at(TokenKind::end_of_file) && !at(TokenKind::semicolon) &&
        !at(TokenKind::comma) && !at(TokenKind::close_paren) &&
        !at(TokenKind::close_bracket) && !at(TokenKind::close_brace) &&
        !at(TokenKind::colon)) {
        const auto bad = consume();
        return finish(make_node(SyntaxKind::error_expression, bad.span.begin,
                                bad.span.end, {}, NodeFlags::none, bad.kind, raw(bad)));
    }
    return finish(missing_node(SyntaxKind::error_expression));
}

NodeId Parser::Impl::parse_array_literal() {
    const auto start = expect(TokenKind::open_bracket).span.begin;
    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_bracket) && !at(TokenKind::end_of_file)) {
        if (at(TokenKind::comma)) {
            const auto comma = consume();
            add(children, ChildRole::element,
                make_node(SyntaxKind::omitted_expression, comma.span.begin,
                          comma.span.begin));
            continue;
        }
        NodeId element{};
        if (consume_if(TokenKind::dot_dot_dot)) {
            const auto spread_start = tokens_.back().span.begin;
            const auto expression = parse_assignment_expression(true);
            std::vector<SyntaxChild> spread_children;
            add(spread_children, ChildRole::expression, expression);
            element = make_node(SyntaxKind::spread_element, spread_start,
                                node_end(expression), std::move(spread_children));
        } else {
            element = parse_assignment_expression(true);
        }
        add(children, ChildRole::element, element);
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(TokenKind::close_bracket);
    return make_node(SyntaxKind::array_literal_expression, start,
                     close.span.end, std::move(children));
}

NodeId Parser::Impl::parse_object_literal() {
    const auto start = expect(TokenKind::open_brace).span.begin;
    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto property_start = position();
        if (consume_if(TokenKind::dot_dot_dot)) {
            const auto expression = parse_assignment_expression(true);
            std::vector<SyntaxChild> spread_children;
            add(spread_children, ChildRole::expression, expression);
            add(children, ChildRole::property,
                make_node(SyntaxKind::spread_element, property_start,
                          node_end(expression), std::move(spread_children)));
        } else {
            NodeFlags flags = NodeFlags::none;
            SyntaxKind property_kind = SyntaxKind::property_assignment;

            // Contextual method/accessor prefixes are only committed when a
            // following property name is present.
            if (at(TokenKind::async_keyword)) {
                const auto saved = mark();
                static_cast<void>(consume());
                if (!current_.has_leading_line_break() &&
                    (at(TokenKind::asterisk) ||
                     is_literal_property_name_token(current_.kind) ||
                     at(TokenKind::open_bracket))) {
                    flags |= NodeFlags::async_modifier;
                } else {
                    restore(saved);
                }
            }
            if (at(TokenKind::get_keyword) || at(TokenKind::set_keyword)) {
                const auto saved = mark();
                const auto accessor = consume();
                if (is_literal_property_name_token(current_.kind) ||
                    at(TokenKind::open_bracket)) {
                    property_kind = accessor.kind == TokenKind::get_keyword
                                        ? SyntaxKind::get_accessor_declaration
                                        : SyntaxKind::set_accessor_declaration;
                } else {
                    restore(saved);
                }
            }
            if (consume_if(TokenKind::asterisk)) {
                flags |= NodeFlags::generator;
            }
            const auto name = parse_property_name();

            if ((property_kind == SyntaxKind::get_accessor_declaration ||
                 property_kind == SyntaxKind::set_accessor_declaration) &&
                !at(TokenKind::open_paren) && !at(TokenKind::less_than)) {
                report(DiagnosticCode::unexpected_token,
                       SourceSpan{property_start, node_end(name)},
                       "an object accessor requires a parameter list and body");
            }

            if (at(TokenKind::open_paren) || at(TokenKind::less_than)) {
                if (property_kind == SyntaxKind::property_assignment) {
                    property_kind = SyntaxKind::method_declaration;
                }
                const auto type_parameters = at(TokenKind::less_than)
                                                 ? parse_type_parameters()
                                                 : std::vector<NodeId>{};
                const auto parameters = parse_parameters();
                NodeId return_type{};
                if (consume_if(TokenKind::colon)) {
                    return_type = parse_return_type();
                }
                const bool old_allow_return = allow_return_;
                const bool old_in_function = in_function_;
                const bool old_in_async = in_async_;
                const bool old_in_generator = in_generator_;
                allow_return_ = true;
                in_function_ = true;
                in_async_ = has_flag(flags, NodeFlags::async_modifier);
                in_generator_ = has_flag(flags, NodeFlags::generator);
                NodeId body{};
                if (at(TokenKind::open_brace)) {
                    body = parse_block();
                } else {
                    report_expected(TokenKind::open_brace, "a method body");
                }
                allow_return_ = old_allow_return;
                in_function_ = old_in_function;
                in_async_ = old_in_async;
                in_generator_ = old_in_generator;
                std::vector<SyntaxChild> property_children;
                add(property_children, ChildRole::name, name);
                add_many(property_children, ChildRole::type_parameter, type_parameters);
                add_many(property_children, ChildRole::parameter, parameters);
                add(property_children, ChildRole::return_type, return_type);
                add(property_children, ChildRole::body, body);
                add(children, ChildRole::property,
                    make_node(property_kind, property_start, previous_end_,
                              std::move(property_children), flags));
            } else if (consume_if(TokenKind::colon)) {
                const auto value = parse_assignment_expression(true);
                std::vector<SyntaxChild> property_children;
                add(property_children, ChildRole::key, name);
                add(property_children, ChildRole::value, value);
                add(children, ChildRole::property,
                    make_node(SyntaxKind::property_assignment, property_start,
                              node_end(value), std::move(property_children), flags));
            } else if (consume_if(TokenKind::equals)) {
                const auto initializer = parse_assignment_expression(true);
                std::vector<SyntaxChild> property_children;
                add(property_children, ChildRole::name, name);
                add(property_children, ChildRole::initializer, initializer);
                add(children, ChildRole::property,
                    make_node(SyntaxKind::shorthand_property_assignment,
                              property_start, node_end(initializer),
                              std::move(property_children),
                              flags | NodeFlags::shorthand));
            } else {
                std::vector<SyntaxChild> property_children;
                add(property_children, ChildRole::name, name);
                add(children, ChildRole::property,
                    make_node(SyntaxKind::shorthand_property_assignment,
                              property_start, node_end(name),
                              std::move(property_children),
                              flags | NodeFlags::shorthand));
            }
        }
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(SyntaxKind::object_literal_expression, start,
                     close.span.end, std::move(children));
}

NodeId Parser::Impl::parse_template_literal(const NodeId tag) {
    const auto start = tag.valid() ? nodes_[tag.value].span.begin : position();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::tag, tag);

    const auto template_part_flags = [this, tag](const Token& token) {
        if (!has_flag(token.flags, TokenFlags::invalid_template_escape)) {
            return NodeFlags::none;
        }
        if (tag.valid()) {
            return NodeFlags::cooked_missing;
        }
        report(DiagnosticCode::invalid_escape_sequence, token.span,
               "invalid escape sequence in an untagged template literal");
        return NodeFlags::none;
    };

    if (at(TokenKind::no_substitution_template_literal)) {
        const auto token = consume();
        const auto part = make_node(SyntaxKind::template_span, token.span.begin,
                                    token.span.end, {}, template_part_flags(token),
                                    TokenKind::unknown, token.value);
        add(children, ChildRole::template_part, part);
        return make_node(tag.valid() ? SyntaxKind::tagged_template_expression
                                     : SyntaxKind::template_expression,
                         start, token.span.end, std::move(children));
    }

    const auto head = expect(TokenKind::template_head);
    add(children, ChildRole::template_part,
        make_node(SyntaxKind::template_span, head.span.begin, head.span.end,
                  {}, template_part_flags(head), TokenKind::unknown, head.value));
    std::size_t end = head.span.end;
    while (!at(TokenKind::end_of_file)) {
        const auto expression = parse_expression();
        if (!at(TokenKind::close_brace)) {
            report_expected(TokenKind::close_brace,
                            "'}' ending a template substitution");
            add(children, ChildRole::expression, expression);
            end = node_end(expression);
            break;
        }
        current_ = lexer_.rescan_template_continuation(current_);
        if (!at(TokenKind::template_middle) && !at(TokenKind::template_tail)) {
            report(DiagnosticCode::unexpected_token, current_.span,
                   "invalid template literal continuation");
            add(children, ChildRole::expression, expression);
            break;
        }
        const auto continuation = consume();
        std::vector<SyntaxChild> part_children;
        add(part_children, ChildRole::expression, expression);
        const auto part = make_node(SyntaxKind::template_span,
                                    nodes_[expression.value].span.begin,
                                    continuation.span.end,
                                    std::move(part_children),
                                    template_part_flags(continuation),
                                    continuation.kind, continuation.value);
        add(children, ChildRole::template_part, part);
        end = continuation.span.end;
        if (continuation.kind == TokenKind::template_tail) {
            break;
        }
    }
    return make_node(tag.valid() ? SyntaxKind::tagged_template_expression
                                 : SyntaxKind::template_expression,
                     start, end, std::move(children));
}

NodeId Parser::Impl::parse_new_expression() {
    const auto keyword = expect(TokenKind::new_keyword);
    if (consume_if(TokenKind::dot)) {
        const auto property = parse_identifier_node();
        if (nodes_[property.value].text != "target") {
            report(DiagnosticCode::unexpected_token,
                   nodes_[property.value].span,
                   "the only supported new meta-property syntax is 'new.target'");
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::property, property);
        return make_node(SyntaxKind::meta_property_expression, keyword.span.begin,
                         node_end(property), std::move(children), NodeFlags::none,
                         TokenKind::new_keyword);
    }

    auto callee = parse_primary_expression();
    // The unparenthesized target is a MemberExpression, not an arbitrary
    // postfix expression. In particular, `new F++` is `(new F)++` and must
    // fail the ordinary update-target validation instead of constructing the
    // value produced by `F++`.
    callee = parse_postfix_tail(callee, false, false);
    std::vector<NodeId> type_arguments;
    if (at(TokenKind::less_than)) {
        const auto saved = mark();
        bool closed_type_arguments = false;
        type_arguments = parse_type_arguments(&closed_type_arguments);
        const bool can_end_without_arguments =
            current_.has_leading_line_break() ||
            at(TokenKind::end_of_file) || at(TokenKind::semicolon) ||
            at(TokenKind::comma) || at(TokenKind::close_paren) ||
            at(TokenKind::close_bracket) || at(TokenKind::close_brace) ||
            at(TokenKind::dot) || at(TokenKind::question_dot) ||
            at(TokenKind::open_bracket) || at(TokenKind::exclamation) ||
            at(TokenKind::question) || at(TokenKind::colon) ||
            at(TokenKind::as_keyword) || at(TokenKind::satisfies_keyword) ||
            binary_precedence(current_.kind, true) != 0 ||
            is_assignment_operator(current_.kind) ||
            at(TokenKind::plus_plus) || at(TokenKind::minus_minus);
        if (!closed_type_arguments ||
            (!at(TokenKind::open_paren) && !can_end_without_arguments)) {
            restore(saved);
            type_arguments.clear();
        }
    }
    std::vector<NodeId> arguments;
    if (at(TokenKind::open_paren)) {
        arguments = parse_arguments();
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::callee, callee);
    add_many(children, ChildRole::type_argument, type_arguments);
    add_many(children, ChildRole::argument, arguments);
    return make_node(SyntaxKind::new_expression, keyword.span.begin,
                     std::max(previous_end_, node_end(callee)), std::move(children),
                     NodeFlags::none, TokenKind::new_keyword);
}

NodeId Parser::Impl::parse_type() {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::invalid_type, current_.span,
               "maximum parser nesting depth exceeded while parsing a type");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_type, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_type);
    }
    return parse_conditional_type();
}

NodeId Parser::Impl::parse_conditional_type() {
    auto check = parse_union_type();
    if (!consume_if(TokenKind::extends_keyword)) {
        return check;
    }
    const auto extends_type = parse_union_type();
    static_cast<void>(expect(TokenKind::question));
    const auto true_type = parse_type();
    static_cast<void>(expect(TokenKind::colon));
    const auto false_type = parse_type();
    std::vector<SyntaxChild> children;
    add(children, ChildRole::check_type, check);
    add(children, ChildRole::extends_type, extends_type);
    add(children, ChildRole::true_type, true_type);
    add(children, ChildRole::false_type, false_type);
    return make_node(SyntaxKind::conditional_type, nodes_[check.value].span.begin,
                     node_end(false_type), std::move(children), NodeFlags::ambient,
                     TokenKind::extends_keyword);
}

NodeId Parser::Impl::parse_union_type() {
    const auto start = position();
    const bool leading = consume_if(TokenKind::bar);
    auto first = parse_intersection_type();
    if (!leading && !at(TokenKind::bar)) {
        return first;
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::type, first);
    while (consume_if(TokenKind::bar)) {
        add(children, ChildRole::type, parse_intersection_type());
    }
    return make_node(SyntaxKind::union_type, start, previous_end_,
                     std::move(children), NodeFlags::ambient, TokenKind::bar);
}

NodeId Parser::Impl::parse_intersection_type() {
    const auto start = position();
    const bool leading = consume_if(TokenKind::ampersand);
    auto first = parse_postfix_type();
    if (!leading && !at(TokenKind::ampersand)) {
        return first;
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::type, first);
    while (consume_if(TokenKind::ampersand)) {
        add(children, ChildRole::type, parse_postfix_type());
    }
    return make_node(SyntaxKind::intersection_type, start, previous_end_,
                     std::move(children), NodeFlags::ambient,
                     TokenKind::ampersand);
}

NodeId Parser::Impl::parse_postfix_type() {
    auto type = parse_primary_type();
    while (!current_.has_leading_line_break() && at(TokenKind::open_bracket)) {
        const auto saved = mark();
        static_cast<void>(consume());
        if (consume_if(TokenKind::close_bracket)) {
            std::vector<SyntaxChild> children;
            add(children, ChildRole::type, type);
            type = make_node(SyntaxKind::array_type, nodes_[type.value].span.begin,
                             previous_end_, std::move(children), NodeFlags::ambient);
            continue;
        }
        restore(saved);
        static_cast<void>(expect(TokenKind::open_bracket));
        const auto index = parse_type();
        const auto close = expect(TokenKind::close_bracket);
        std::vector<SyntaxChild> children;
        add(children, ChildRole::object, type);
        add(children, ChildRole::index, index);
        type = make_node(SyntaxKind::indexed_access_type,
                         nodes_[type.value].span.begin, close.span.end,
                         std::move(children), NodeFlags::ambient);
    }
    return type;
}

NodeId Parser::Impl::parse_type_reference() {
    const auto start = position();
    auto name = parse_identifier_node();
    while (consume_if(TokenKind::dot)) {
        const auto right = parse_identifier_node();
        std::vector<SyntaxChild> qualified_children;
        add(qualified_children, ChildRole::left, name);
        add(qualified_children, ChildRole::right, right);
        name = make_node(SyntaxKind::qualified_name, start, node_end(right),
                         std::move(qualified_children), NodeFlags::ambient);
    }
    const auto arguments = at(TokenKind::less_than)
                               ? parse_type_arguments()
                               : std::vector<NodeId>{};
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    add_many(children, ChildRole::type_argument, arguments);
    return make_node(SyntaxKind::type_reference, start,
                     arguments.empty() ? node_end(name) : previous_end_,
                     std::move(children), NodeFlags::ambient);
}

NodeId Parser::Impl::parse_primary_type() {
    RecursionGuard recursion{nesting_depth_};
    if (nesting_depth_ > options_.maximum_nesting_depth) {
        report(DiagnosticCode::invalid_type, current_.span,
               "maximum parser nesting depth exceeded in a type");
        if (!at(TokenKind::end_of_file)) {
            const auto bad = consume();
            return make_node(SyntaxKind::error_type, bad.span.begin, bad.span.end,
                             {}, NodeFlags::none, bad.kind, raw(bad));
        }
        return missing_node(SyntaxKind::error_type);
    }
    const auto start = position();
    switch (current_.kind) {
    case TokenKind::any_keyword:
    case TokenKind::unknown_keyword:
    case TokenKind::never_keyword:
    case TokenKind::number_keyword:
    case TokenKind::string_keyword:
    case TokenKind::boolean_keyword:
    case TokenKind::bigint_keyword:
    case TokenKind::symbol_keyword:
    case TokenKind::object_keyword:
    case TokenKind::undefined_keyword:
    case TokenKind::void_keyword: {
        const auto token = consume();
        return make_node(SyntaxKind::primitive_type, token.span.begin, token.span.end,
                         {}, NodeFlags::ambient, token.kind, raw(token));
    }
    case TokenKind::this_keyword: {
        const auto token = consume();
        return make_node(SyntaxKind::this_type, token.span.begin, token.span.end,
                         {}, NodeFlags::ambient);
    }
    case TokenKind::null_keyword:
    case TokenKind::true_keyword:
    case TokenKind::false_keyword:
    case TokenKind::string_literal:
    case TokenKind::numeric_literal:
    case TokenKind::bigint_literal: {
        const auto token = consume();
        SyntaxKind literal_kind = SyntaxKind::string_literal;
        if (token.kind == TokenKind::numeric_literal) {
            literal_kind = SyntaxKind::numeric_literal;
        } else if (token.kind == TokenKind::bigint_literal) {
            literal_kind = SyntaxKind::bigint_literal;
        } else if (token.kind == TokenKind::true_keyword ||
                   token.kind == TokenKind::false_keyword) {
            literal_kind = SyntaxKind::boolean_literal;
        } else if (token.kind == TokenKind::null_keyword) {
            literal_kind = SyntaxKind::null_literal;
        }
        const auto literal = make_node(literal_kind, token.span.begin, token.span.end,
                                       {}, NodeFlags::none, TokenKind::unknown,
                                       token.kind == TokenKind::string_literal
                                           ? token.value
                                           : raw(token));
        std::vector<SyntaxChild> children;
        add(children, ChildRole::type, literal);
        return make_node(SyntaxKind::literal_type, token.span.begin, token.span.end,
                         std::move(children), NodeFlags::ambient);
    }
    case TokenKind::minus: {
        const auto operation = consume();
        if (!at(TokenKind::numeric_literal) && !at(TokenKind::bigint_literal)) {
            report(DiagnosticCode::invalid_type, current_.span,
                   "only numeric literals may follow '-' in a literal type");
            return make_node(SyntaxKind::error_type, operation.span.begin,
                             operation.span.end, {}, NodeFlags::ambient,
                             operation.kind);
        }
        const auto token = consume();
        const auto literal = make_node(token.kind == TokenKind::bigint_literal
                                           ? SyntaxKind::bigint_literal
                                           : SyntaxKind::numeric_literal,
                                       operation.span.begin, token.span.end, {},
                                       NodeFlags::none, operation.kind,
                                       '-' + raw(token));
        std::vector<SyntaxChild> children;
        add(children, ChildRole::type, literal);
        return make_node(SyntaxKind::literal_type, operation.span.begin,
                         token.span.end, std::move(children), NodeFlags::ambient);
    }
    case TokenKind::keyof_keyword:
    case TokenKind::readonly_keyword:
    case TokenKind::unique_keyword: {
        const auto operation = consume();
        const auto operand = parse_postfix_type();
        std::vector<SyntaxChild> children;
        add(children, ChildRole::operand, operand);
        return make_node(SyntaxKind::type_operator, operation.span.begin,
                         node_end(operand), std::move(children),
                         NodeFlags::ambient, operation.kind);
    }
    case TokenKind::typeof_keyword: {
        const auto operation = consume();
        NodeId operand{};
        if (at(TokenKind::import_keyword)) {
            operand = parse_primary_type();
        } else {
            operand = parse_type_reference();
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::operand, operand);
        return make_node(SyntaxKind::type_query, operation.span.begin,
                         node_end(operand), std::move(children),
                         NodeFlags::ambient, operation.kind);
    }
    case TokenKind::infer_keyword: {
        const auto operation = consume();
        const auto name = parse_binding_identifier();
        NodeId constraint{};
        if (consume_if(TokenKind::extends_keyword)) {
            constraint = parse_postfix_type();
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::name, name);
        add(children, ChildRole::constraint, constraint);
        return make_node(SyntaxKind::infer_type, operation.span.begin,
                         constraint.valid() ? node_end(constraint) : node_end(name),
                         std::move(children), NodeFlags::ambient,
                         operation.kind);
    }
    case TokenKind::open_bracket:
        return parse_tuple_type();
    case TokenKind::open_brace:
        return parse_type_literal_or_mapped();
    case TokenKind::open_paren:
        return parse_function_or_parenthesized_type();
    case TokenKind::no_substitution_template_literal:
    case TokenKind::template_head:
        return parse_template_literal_type();
    case TokenKind::import_keyword: {
        const auto keyword = consume();
        static_cast<void>(expect(TokenKind::open_paren));
        NodeId module{};
        if (at(TokenKind::string_literal)) {
            const auto token = consume();
            module = make_node(SyntaxKind::string_literal, token.span.begin,
                               token.span.end, {}, NodeFlags::none,
                               TokenKind::unknown,
                               token.value);
        } else {
            report_expected(TokenKind::string_literal, "a module string literal");
        }
        // Import attributes are syntax-only here; retain the expression as a
        // second argument without assigning runtime semantics.
        NodeId attributes{};
        if (consume_if(TokenKind::comma)) {
            attributes = parse_object_literal();
        }
        static_cast<void>(expect(TokenKind::close_paren));
        NodeId qualifier{};
        if (consume_if(TokenKind::dot)) {
            qualifier = parse_identifier_node();
            while (consume_if(TokenKind::dot)) {
                const auto right = parse_identifier_node();
                std::vector<SyntaxChild> qualified_children;
                add(qualified_children, ChildRole::left, qualifier);
                add(qualified_children, ChildRole::right, right);
                qualifier = make_node(SyntaxKind::qualified_name,
                                      nodes_[qualifier.value].span.begin,
                                      node_end(right), std::move(qualified_children),
                                      NodeFlags::ambient);
            }
        }
        const auto arguments = at(TokenKind::less_than)
                                   ? parse_type_arguments()
                                   : std::vector<NodeId>{};
        std::vector<SyntaxChild> children;
        add(children, ChildRole::module_specifier, module);
        add(children, ChildRole::expression, attributes);
        add(children, ChildRole::qualifier, qualifier);
        add_many(children, ChildRole::type_argument, arguments);
        return make_node(SyntaxKind::import_type, keyword.span.begin,
                         previous_end_, std::move(children), NodeFlags::ambient);
    }
    default:
        break;
    }

    if (at(TokenKind::new_keyword) || at(TokenKind::abstract_keyword) ||
        at(TokenKind::less_than)) {
        const auto function_type_saved = mark();
        NodeFlags flags = NodeFlags::ambient;
        const bool constructor = at(TokenKind::new_keyword) ||
                                 at(TokenKind::abstract_keyword);
        if (consume_if(TokenKind::abstract_keyword)) {
            flags |= NodeFlags::abstract_modifier;
            static_cast<void>(expect(TokenKind::new_keyword));
        } else {
            static_cast<void>(consume_if(TokenKind::new_keyword));
        }
        const auto type_parameters = at(TokenKind::less_than)
                                         ? parse_type_parameters()
                                         : std::vector<NodeId>{};
        if (at(TokenKind::open_paren)) {
            const auto parameters = parse_parameters();
            static_cast<void>(expect(TokenKind::equals_greater_than));
            const auto result = constructor ? parse_type() : parse_return_type();
            std::vector<SyntaxChild> children;
            add_many(children, ChildRole::type_parameter, type_parameters);
            add_many(children, ChildRole::parameter, parameters);
            add(children, ChildRole::return_type, result);
            return make_node(constructor ? SyntaxKind::constructor_type
                                         : SyntaxKind::function_type,
                             start, node_end(result), std::move(children), flags);
        }
        restore(function_type_saved);
    }

    if (at_identifier_name()) {
        return parse_type_reference();
    }

    report(DiagnosticCode::invalid_type, current_.span, "expected a TypeScript type");
    if (!at(TokenKind::end_of_file) && !at(TokenKind::comma) &&
        !at(TokenKind::semicolon) && !at(TokenKind::close_paren) &&
        !at(TokenKind::close_bracket) && !at(TokenKind::close_brace) &&
        !is_greater_token(current_.kind)) {
        const auto bad = consume();
        return make_node(SyntaxKind::error_type, bad.span.begin, bad.span.end,
                         {}, NodeFlags::ambient, bad.kind, raw(bad));
    }
    return missing_node(SyntaxKind::error_type);
}

NodeId Parser::Impl::parse_function_or_parenthesized_type() {
    const auto saved = mark();
    const auto start = position();
    const auto parameters = parse_parameters();
    if (consume_if(TokenKind::equals_greater_than)) {
        const auto result = parse_return_type();
        std::vector<SyntaxChild> children;
        add_many(children, ChildRole::parameter, parameters);
        add(children, ChildRole::return_type, result);
        return make_node(SyntaxKind::function_type, start, node_end(result),
                         std::move(children), NodeFlags::ambient);
    }
    restore(saved);
    static_cast<void>(expect(TokenKind::open_paren));
    const auto type = parse_type();
    const auto close = expect(TokenKind::close_paren);
    std::vector<SyntaxChild> children;
    add(children, ChildRole::type, type);
    return make_node(SyntaxKind::parenthesized_type, start, close.span.end,
                     std::move(children), NodeFlags::ambient);
}

NodeId Parser::Impl::parse_tuple_type() {
    const auto start = expect(TokenKind::open_bracket).span.begin;
    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_bracket) && !at(TokenKind::end_of_file)) {
        const auto element_start = position();
        NodeFlags flags = NodeFlags::ambient;
        if (consume_if(TokenKind::dot_dot_dot)) {
            flags |= NodeFlags::rest;
        }

        NodeId element{};
        if (at_identifier_name()) {
            const auto saved = mark();
            const auto name = parse_binding_identifier();
            const bool optional_name = consume_if(TokenKind::question);
            if (consume_if(TokenKind::colon)) {
                auto type = parse_type();
                if (optional_name) {
                    flags |= NodeFlags::optional;
                }
                std::vector<SyntaxChild> named_children;
                add(named_children, ChildRole::name, name);
                add(named_children, ChildRole::type, type);
                element = make_node(SyntaxKind::named_tuple_member, element_start,
                                    node_end(type), std::move(named_children), flags);
            } else {
                restore(saved);
            }
        }
        if (!element.valid()) {
            auto type = parse_type();
            if (consume_if(TokenKind::question)) {
                std::vector<SyntaxChild> optional_children;
                add(optional_children, ChildRole::type, type);
                type = make_node(SyntaxKind::optional_type, element_start,
                                 previous_end_, std::move(optional_children),
                                 NodeFlags::ambient | NodeFlags::optional);
            }
            if (has_flag(flags, NodeFlags::rest)) {
                std::vector<SyntaxChild> rest_children;
                add(rest_children, ChildRole::type, type);
                type = make_node(SyntaxKind::rest_type, element_start,
                                 node_end(type), std::move(rest_children), flags);
            }
            element = type;
        }
        add(children, ChildRole::element, element);
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const auto close = expect(TokenKind::close_bracket);
    return make_node(SyntaxKind::tuple_type, start, close.span.end,
                     std::move(children), NodeFlags::ambient);
}

NodeId Parser::Impl::parse_type_literal_or_mapped() {
    const auto start = expect(TokenKind::open_brace).span.begin;

    // Mapped type detection is speculative because an index signature starts
    // with the same '[' token.
    const auto mapped_saved = mark();
    NodeFlags mapped_flags = NodeFlags::ambient;
    TokenKind readonly_operation = TokenKind::unknown;
    if (at(TokenKind::plus) || at(TokenKind::minus)) {
        readonly_operation = consume().kind;
    }
    if (consume_if(TokenKind::readonly_keyword)) {
        mapped_flags |= NodeFlags::readonly_modifier;
    } else if (readonly_operation != TokenKind::unknown) {
        restore(mapped_saved);
        readonly_operation = TokenKind::unknown;
    }
    if (at(TokenKind::open_bracket)) {
        static_cast<void>(consume());
        const auto parameter_start = position();
        const auto name = parse_identifier_node();
        if (consume_if(TokenKind::in_keyword)) {
            const auto constraint = parse_type();
            NodeId remap{};
            if (consume_if(TokenKind::as_keyword)) {
                remap = parse_type();
            }
            static_cast<void>(expect(TokenKind::close_bracket));
            TokenKind optional_operation = TokenKind::unknown;
            if (at(TokenKind::plus) || at(TokenKind::minus)) {
                optional_operation = consume().kind;
            }
            if (consume_if(TokenKind::question)) {
                mapped_flags |= NodeFlags::optional;
            } else if (optional_operation != TokenKind::unknown) {
                report_expected(TokenKind::question);
            }
            NodeId value_type{};
            if (consume_if(TokenKind::colon)) {
                value_type = parse_type();
            }
            static_cast<void>(consume_if(TokenKind::semicolon));
            const auto close = expect(TokenKind::close_brace);
            std::vector<SyntaxChild> parameter_children;
            add(parameter_children, ChildRole::name, name);
            add(parameter_children, ChildRole::constraint, constraint);
            const auto parameter = make_node(SyntaxKind::type_parameter,
                                             parameter_start, node_end(constraint),
                                             std::move(parameter_children),
                                             NodeFlags::in_modifier | NodeFlags::ambient);
            std::vector<SyntaxChild> children;
            add(children, ChildRole::type_parameter, parameter);
            add(children, ChildRole::exported_name, remap);
            add(children, ChildRole::type, value_type);
            return make_node(SyntaxKind::mapped_type, start, close.span.end,
                             std::move(children), mapped_flags,
                             optional_operation != TokenKind::unknown
                                 ? optional_operation
                                 : readonly_operation);
        }
    }
    restore(mapped_saved);

    std::vector<SyntaxChild> children;
    while (!at(TokenKind::close_brace) && !at(TokenKind::end_of_file)) {
        const auto before = position();
        const auto member = parse_type_member();
        add(children, ChildRole::member, member);
        if (at(TokenKind::semicolon) || at(TokenKind::comma)) {
            static_cast<void>(consume());
        } else if (position() == before) {
            static_cast<void>(consume());
        }
    }
    const auto close = expect(TokenKind::close_brace);
    return make_node(SyntaxKind::type_literal, start, close.span.end,
                     std::move(children), NodeFlags::ambient);
}

NodeId Parser::Impl::parse_type_member() {
    const auto start = position();
    NodeFlags flags = NodeFlags::ambient;
    while (at(TokenKind::readonly_keyword) || at(TokenKind::abstract_keyword) ||
           at(TokenKind::static_keyword)) {
        const auto saved = mark();
        const auto modifier = consume();
        if (at(TokenKind::open_paren) || at(TokenKind::less_than) ||
            at(TokenKind::question) || at(TokenKind::colon) ||
            at(TokenKind::semicolon) || at(TokenKind::comma) ||
            at(TokenKind::close_brace)) {
            restore(saved);
            break;
        }
        flags |= modifier_flag(modifier.kind);
    }

    if (at(TokenKind::get_keyword) || at(TokenKind::set_keyword)) {
        const auto saved = mark();
        const auto accessor = consume();
        if (is_literal_property_name_token(current_.kind) ||
            at(TokenKind::open_bracket)) {
            const auto name = parse_property_name();
            const auto parameters = parse_parameters();
            NodeId result{};
            if (consume_if(TokenKind::colon)) {
                result = parse_return_type();
            }
            std::vector<SyntaxChild> children;
            add(children, ChildRole::name, name);
            add_many(children, ChildRole::parameter, parameters);
            add(children, ChildRole::return_type, result);
            return make_node(accessor.kind == TokenKind::get_keyword
                                 ? SyntaxKind::get_accessor_declaration
                                 : SyntaxKind::set_accessor_declaration,
                             start, previous_end_, std::move(children), flags,
                             accessor.kind);
        }
        restore(saved);
    }

    if (at(TokenKind::open_paren) || at(TokenKind::less_than)) {
        const auto type_parameters = at(TokenKind::less_than)
                                         ? parse_type_parameters()
                                         : std::vector<NodeId>{};
        const auto parameters = parse_parameters();
        NodeId result{};
        if (consume_if(TokenKind::colon)) {
            result = parse_return_type();
        }
        std::vector<SyntaxChild> children;
        add_many(children, ChildRole::type_parameter, type_parameters);
        add_many(children, ChildRole::parameter, parameters);
        add(children, ChildRole::return_type, result);
        return make_node(SyntaxKind::call_signature, start, previous_end_,
                         std::move(children), flags);
    }

    if (consume_if(TokenKind::new_keyword)) {
        const auto type_parameters = at(TokenKind::less_than)
                                         ? parse_type_parameters()
                                         : std::vector<NodeId>{};
        const auto parameters = parse_parameters();
        NodeId result{};
        if (consume_if(TokenKind::colon)) {
            result = parse_type();
        }
        std::vector<SyntaxChild> children;
        add_many(children, ChildRole::type_parameter, type_parameters);
        add_many(children, ChildRole::parameter, parameters);
        add(children, ChildRole::return_type, result);
        return make_node(SyntaxKind::construct_signature, start, previous_end_,
                         std::move(children), flags);
    }

    if (at(TokenKind::open_bracket)) {
        const auto saved = mark();
        static_cast<void>(consume());
        if (at_identifier_name()) {
            const auto parameter_start = position();
            const auto name = parse_binding_identifier();
            if (consume_if(TokenKind::colon)) {
                const auto parameter_type = parse_type();
                if (consume_if(TokenKind::close_bracket)) {
                    NodeId result{};
                    if (consume_if(TokenKind::colon)) {
                        result = parse_type();
                    }
                    std::vector<SyntaxChild> parameter_children;
                    add(parameter_children, ChildRole::binding, name);
                    add(parameter_children, ChildRole::type, parameter_type);
                    const auto parameter = make_node(SyntaxKind::parameter,
                                                     parameter_start,
                                                     node_end(parameter_type),
                                                     std::move(parameter_children),
                                                     NodeFlags::ambient);
                    std::vector<SyntaxChild> children;
                    add(children, ChildRole::parameter, parameter);
                    add(children, ChildRole::type, result);
                    return make_node(SyntaxKind::index_signature, start,
                                     previous_end_, std::move(children), flags);
                }
            }
        }
        restore(saved);
    }

    const auto name = parse_property_name();
    if (consume_if(TokenKind::question)) {
        flags |= NodeFlags::optional;
    }
    if (at(TokenKind::open_paren) || at(TokenKind::less_than)) {
        const auto type_parameters = at(TokenKind::less_than)
                                         ? parse_type_parameters()
                                         : std::vector<NodeId>{};
        const auto parameters = parse_parameters();
        NodeId result{};
        if (consume_if(TokenKind::colon)) {
            result = parse_return_type();
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::name, name);
        add_many(children, ChildRole::type_parameter, type_parameters);
        add_many(children, ChildRole::parameter, parameters);
        add(children, ChildRole::return_type, result);
        return make_node(SyntaxKind::method_signature, start, previous_end_,
                         std::move(children), flags);
    }
    NodeId type{};
    if (consume_if(TokenKind::colon)) {
        type = parse_type();
    }
    std::vector<SyntaxChild> children;
    add(children, ChildRole::name, name);
    add(children, ChildRole::type, type);
    return make_node(SyntaxKind::property_signature, start,
                     type.valid() ? node_end(type) : node_end(name),
                     std::move(children), flags);
}

std::vector<NodeId> Parser::Impl::parse_type_parameters() {
    std::vector<NodeId> parameters;
    static_cast<void>(expect(TokenKind::less_than));
    while (!is_greater_token(current_.kind) && !at(TokenKind::end_of_file)) {
        const auto start = position();
        NodeFlags flags = NodeFlags::ambient;
        while (at(TokenKind::in_keyword) || at(TokenKind::out_keyword) ||
               at(TokenKind::const_keyword)) {
            if (at(TokenKind::const_keyword)) {
                flags |= NodeFlags::const_declaration;
                static_cast<void>(consume());
            } else {
                flags |= modifier_flag(consume().kind);
            }
        }
        const auto name = parse_binding_identifier();
        NodeId constraint{};
        if (consume_if(TokenKind::extends_keyword)) {
            constraint = parse_type();
        }
        NodeId default_type{};
        if (consume_if(TokenKind::equals)) {
            default_type = parse_type();
        }
        std::vector<SyntaxChild> children;
        add(children, ChildRole::name, name);
        add(children, ChildRole::constraint, constraint);
        add(children, ChildRole::default_type, default_type);
        parameters.push_back(make_node(SyntaxKind::type_parameter, start,
                                       std::max(previous_end_, node_end(name)),
                                       std::move(children), flags));
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    consume_type_greater_than();
    return parameters;
}

std::vector<NodeId> Parser::Impl::parse_type_arguments(bool* const closed) {
    std::vector<NodeId> arguments;
    static_cast<void>(expect(TokenKind::less_than));
    while (!is_greater_token(current_.kind) && !at(TokenKind::end_of_file)) {
        arguments.push_back(parse_type());
        if (!consume_if(TokenKind::comma)) {
            break;
        }
    }
    const bool has_closing_token = at(TokenKind::greater_than);
    consume_type_greater_than();
    if (closed != nullptr) {
        *closed = has_closing_token;
    }
    return arguments;
}

void Parser::Impl::consume_type_greater_than() {
    if (!is_greater_token(current_.kind)) {
        report_expected(TokenKind::greater_than);
        return;
    }
    static_cast<void>(expect(TokenKind::greater_than));
}

NodeId Parser::Impl::parse_template_literal_type() {
    const auto start = position();
    std::vector<SyntaxChild> children;
    if (at(TokenKind::no_substitution_template_literal)) {
        const auto token = consume();
        if (has_flag(token.flags, TokenFlags::invalid_template_escape)) {
            report(DiagnosticCode::invalid_escape_sequence, token.span,
                   "invalid escape sequence in a template literal type");
        }
        add(children, ChildRole::template_part,
            make_node(SyntaxKind::template_span, token.span.begin, token.span.end,
                      {}, NodeFlags::ambient, TokenKind::unknown, token.value));
        return make_node(SyntaxKind::template_literal_type, start, token.span.end,
                         std::move(children), NodeFlags::ambient);
    }
    const auto head = expect(TokenKind::template_head);
    if (has_flag(head.flags, TokenFlags::invalid_template_escape)) {
        report(DiagnosticCode::invalid_escape_sequence, head.span,
               "invalid escape sequence in a template literal type");
    }
    add(children, ChildRole::template_part,
        make_node(SyntaxKind::template_span, head.span.begin, head.span.end,
                  {}, NodeFlags::ambient, TokenKind::unknown, head.value));
    std::size_t end = head.span.end;
    while (!at(TokenKind::end_of_file)) {
        const auto type = parse_type();
        if (!at(TokenKind::close_brace)) {
            report_expected(TokenKind::close_brace,
                            "'}' ending a template type substitution");
            add(children, ChildRole::type, type);
            end = node_end(type);
            break;
        }
        current_ = lexer_.rescan_template_continuation(current_);
        if (!at(TokenKind::template_middle) && !at(TokenKind::template_tail)) {
            report(DiagnosticCode::unexpected_token, current_.span,
                   "invalid template literal type continuation");
            break;
        }
        const auto continuation = consume();
        if (has_flag(continuation.flags, TokenFlags::invalid_template_escape)) {
            report(DiagnosticCode::invalid_escape_sequence, continuation.span,
                   "invalid escape sequence in a template literal type");
        }
        std::vector<SyntaxChild> part_children;
        add(part_children, ChildRole::type, type);
        add(children, ChildRole::template_part,
            make_node(SyntaxKind::template_span, nodes_[type.value].span.begin,
                      continuation.span.end, std::move(part_children),
                      NodeFlags::ambient, continuation.kind,
                      continuation.value));
        end = continuation.span.end;
        if (continuation.kind == TokenKind::template_tail) {
            break;
        }
    }
    return make_node(SyntaxKind::template_literal_type, start, end,
                     std::move(children), NodeFlags::ambient);
}

Parser::Parser(std::shared_ptr<const SourceText> source, const ParseOptions options)
    : impl_(std::make_unique<Impl>(std::move(source), options)) {}

Parser::~Parser() = default;
Parser::Parser(Parser&&) noexcept = default;
Parser& Parser::operator=(Parser&&) noexcept = default;

SyntaxTree Parser::parse() {
    if (!impl_) {
        throw std::logic_error("cannot use a moved-from parser");
    }
    return impl_->parse_file();
}

SyntaxTree parse(std::string source,
                 std::string file_name,
                 const ParseOptions options) {
    return Parser{SourceText::from(std::move(source), std::move(file_name)), options}.parse();
}

SyntaxTree parse(std::shared_ptr<const SourceText> source,
                 const ParseOptions options) {
    return Parser{std::move(source), options}.parse();
}

} // namespace tsc::frontend
