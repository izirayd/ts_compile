#include <tsc/frontend/syntax.hpp>

#include <array>
#include <stdexcept>
#include <utility>

namespace tsc::frontend {
namespace {

struct FlagName final {
    NodeFlags flag;
    std::string_view name;
};

constexpr std::array flag_names{
    FlagName{NodeFlags::export_modifier, "export"},
    FlagName{NodeFlags::default_modifier, "default"},
    FlagName{NodeFlags::declare_modifier, "declare"},
    FlagName{NodeFlags::async_modifier, "async"},
    FlagName{NodeFlags::generator, "generator"},
    FlagName{NodeFlags::const_declaration, "const"},
    FlagName{NodeFlags::let_declaration, "let"},
    FlagName{NodeFlags::var_declaration, "var"},
    FlagName{NodeFlags::abstract_modifier, "abstract"},
    FlagName{NodeFlags::static_modifier, "static"},
    FlagName{NodeFlags::readonly_modifier, "readonly"},
    FlagName{NodeFlags::optional, "optional"},
    FlagName{NodeFlags::definite, "definite"},
    FlagName{NodeFlags::public_modifier, "public"},
    FlagName{NodeFlags::protected_modifier, "protected"},
    FlagName{NodeFlags::private_modifier, "private"},
    FlagName{NodeFlags::override_modifier, "override"},
    FlagName{NodeFlags::accessor_modifier, "accessor"},
    FlagName{NodeFlags::in_modifier, "in"},
    FlagName{NodeFlags::out_modifier, "out"},
    FlagName{NodeFlags::rest, "rest"},
    FlagName{NodeFlags::type_only, "type_only"},
    FlagName{NodeFlags::await_modifier, "await"},
    FlagName{NodeFlags::computed, "computed"},
    FlagName{NodeFlags::shorthand, "shorthand"},
    FlagName{NodeFlags::ambient, "ambient"},
    FlagName{NodeFlags::cooked_missing, "cooked_missing"},
};

void append_escaped_text(std::string& output, const std::string_view text) {
    constexpr char hex_digits[] = "0123456789ABCDEF";

    const auto byte_at = [&text](const std::size_t index) {
        return static_cast<unsigned char>(text[index]);
    };
    const auto continuation = [](const unsigned char byte) {
        return (byte & 0xC0U) == 0x80U;
    };

    std::size_t offset = 0U;
    while (offset < text.size()) {
        const auto byte = byte_at(offset);
        if (text.size() - offset >= 3U && byte == 0xE2U &&
            byte_at(offset + 1U) == 0x80U &&
            (byte_at(offset + 2U) == 0xA8U || byte_at(offset + 2U) == 0xA9U)) {
            output += byte_at(offset + 2U) == 0xA8U
                          ? "\\u2028"
                          : "\\u2029";
            offset += 3U;
            continue;
        }

        // Token cooked strings use WTF-8 to preserve lone UTF-16 surrogates.
        // Render those code units explicitly so dump() itself remains UTF-8.
        if (text.size() - offset >= 3U && byte == 0xEDU &&
            byte_at(offset + 1U) >= 0xA0U && byte_at(offset + 1U) <= 0xBFU &&
            continuation(byte_at(offset + 2U))) {
            const auto code_unit = static_cast<unsigned>(
                ((byte & 0x0FU) << 12U) |
                ((byte_at(offset + 1U) & 0x3FU) << 6U) |
                (byte_at(offset + 2U) & 0x3FU));
            output += "\\u";
            output.push_back(hex_digits[(code_unit >> 12U) & 0x0FU]);
            output.push_back(hex_digits[(code_unit >> 8U) & 0x0FU]);
            output.push_back(hex_digits[(code_unit >> 4U) & 0x0FU]);
            output.push_back(hex_digits[code_unit & 0x0FU]);
            offset += 3U;
            continue;
        }

        if (byte >= 0x80U) {
            std::size_t width = 0U;
            if (byte >= 0xC2U && byte <= 0xDFU && text.size() - offset >= 2U &&
                continuation(byte_at(offset + 1U))) {
                width = 2U;
            } else if (byte >= 0xE0U && byte <= 0xEFU &&
                       text.size() - offset >= 3U &&
                       continuation(byte_at(offset + 2U))) {
                const auto second = byte_at(offset + 1U);
                const bool valid_second =
                    (byte == 0xE0U && second >= 0xA0U && second <= 0xBFU) ||
                    (byte >= 0xE1U && byte <= 0xECU && continuation(second)) ||
                    (byte == 0xEDU && second >= 0x80U && second <= 0x9FU) ||
                    (byte >= 0xEEU && byte <= 0xEFU && continuation(second));
                width = valid_second ? 3U : 0U;
            } else if (byte >= 0xF0U && byte <= 0xF4U &&
                       text.size() - offset >= 4U &&
                       continuation(byte_at(offset + 2U)) &&
                       continuation(byte_at(offset + 3U))) {
                const auto second = byte_at(offset + 1U);
                const bool valid_second =
                    (byte == 0xF0U && second >= 0x90U && second <= 0xBFU) ||
                    (byte >= 0xF1U && byte <= 0xF3U && continuation(second)) ||
                    (byte == 0xF4U && second >= 0x80U && second <= 0x8FU);
                width = valid_second ? 4U : 0U;
            }
            if (width != 0U) {
                output.append(text.substr(offset, width));
                offset += width;
                continue;
            }
            output += "\\x";
            output.push_back(hex_digits[(byte >> 4U) & 0x0FU]);
            output.push_back(hex_digits[byte & 0x0FU]);
            ++offset;
            continue;
        }

        switch (byte) {
        case '"':
            output += "\\\"";
            break;
        case '\\':
            output += "\\\\";
            break;
        case '\b':
            output += "\\b";
            break;
        case '\f':
            output += "\\f";
            break;
        case '\n':
            output += "\\n";
            break;
        case '\r':
            output += "\\r";
            break;
        case '\t':
            output += "\\t";
            break;
        default:
            if (byte < 0x20U || byte == 0x7FU) {
                output += "\\x";
                output.push_back(hex_digits[(byte >> 4U) & 0x0FU]);
                output.push_back(hex_digits[byte & 0x0FU]);
            } else {
                output.push_back(text[offset]);
            }
            break;
        }
        ++offset;
    }
}

void append_flags(std::string& output, const NodeFlags flags) {
    if (flags == NodeFlags::none) {
        return;
    }

    output += " flags=";
    bool first = true;
    std::uint64_t named_bits = 0U;
    for (const auto& entry : flag_names) {
        if (!has_flag(flags, entry.flag)) {
            continue;
        }
        if (!first) {
            output.push_back('|');
        }
        output += entry.name;
        first = false;
        named_bits |= static_cast<std::uint64_t>(entry.flag);
    }

    const auto all_bits = static_cast<std::uint64_t>(flags);
    const auto unknown_bits = all_bits & ~named_bits;
    if (unknown_bits != 0U) {
        if (!first) {
            output.push_back('|');
        }
        output += std::to_string(unknown_bits);
    }
}

void append_node_attributes(std::string& output, const SyntaxNode& node) {
    output.push_back(' ');
    output.push_back('[');
    output += std::to_string(node.span.begin);
    output.push_back(',');
    output += std::to_string(node.span.end);
    output.push_back(')');

    append_flags(output, node.flags);
    if (node.operator_token != TokenKind::unknown) {
        output += " operator=";
        output += token_kind_name(node.operator_token);
    }
    if (!node.text.empty()) {
        output += " text=\"";
        append_escaped_text(output, node.text);
        output.push_back('"');
    }
}

[[nodiscard]] const SourceText& empty_source() {
    static const SourceText source{""};
    return source;
}

} // namespace

std::optional<NodeId> SyntaxNode::child(const ChildRole role) const noexcept {
    for (const auto& candidate : children) {
        if (candidate.role == role) {
            return candidate.node;
        }
    }
    return std::nullopt;
}

SyntaxTree::SyntaxTree(std::shared_ptr<const SourceText> source,
                       std::vector<Token> tokens,
                       std::vector<Diagnostic> diagnostics,
                       std::vector<SyntaxNode> nodes,
                       const NodeId root)
    : source_(std::move(source)),
      tokens_(std::move(tokens)),
      diagnostics_(std::move(diagnostics)),
      nodes_(std::move(nodes)),
      root_(root) {}

const SourceText& SyntaxTree::source() const & noexcept {
    return source_ ? *source_ : empty_source();
}

std::shared_ptr<const SourceText> SyntaxTree::source_ptr() const noexcept {
    return source_;
}

NodeId SyntaxTree::root() const & noexcept {
    return root_;
}

const SyntaxNode& SyntaxTree::node(const NodeId id) const & {
    if (!id.valid() || static_cast<std::size_t>(id.value) >= nodes_.size() ||
        (id.arena != 0U && root_.arena != 0U && id.arena != root_.arena)) {
        throw std::out_of_range("invalid syntax node id");
    }
    return nodes_[id.value];
}

std::span<const SyntaxNode> SyntaxTree::nodes() const & noexcept {
    return nodes_;
}

std::span<const Token> SyntaxTree::tokens() const & noexcept {
    return tokens_;
}

std::span<const Diagnostic> SyntaxTree::diagnostics() const & noexcept {
    return diagnostics_;
}

bool SyntaxTree::has_errors() const noexcept {
    for (const auto& diagnostic : diagnostics_) {
        if (diagnostic.severity == DiagnosticSeverity::error) {
            return true;
        }
    }
    return false;
}

std::string SyntaxTree::dump() const {
    if (!root_.valid()) {
        return "<empty>";
    }

    struct Frame final {
        NodeId id{};
        std::string_view role;
        std::size_t depth = 0;
        std::size_t next_child = 0;
        bool entered = false;
        bool activated = false;
    };

    std::string output;
    std::vector<bool> active(nodes_.size(), false);
    std::vector<Frame> stack;
    stack.push_back(Frame{root_, {}, 0U, 0U, false, false});

    while (!stack.empty()) {
        auto& frame = stack.back();
        if (!frame.entered) {
            output.append(frame.depth * 2U, ' ');
            if (!frame.role.empty()) {
                output += frame.role;
                output += ": ";
            }

            if (!frame.id.valid() ||
                static_cast<std::size_t>(frame.id.value) >= nodes_.size() ||
                (frame.id.arena != 0U && root_.arena != 0U &&
                 frame.id.arena != root_.arena)) {
                output += "<invalid-node>\n";
                stack.pop_back();
                continue;
            }

            const auto index = static_cast<std::size_t>(frame.id.value);
            if (active[index]) {
                output += "<cycle #";
                output += std::to_string(frame.id.value);
                output += ">\n";
                stack.pop_back();
                continue;
            }

            const auto& current = nodes_[index];
            output += syntax_kind_name(current.kind);
            append_node_attributes(output, current);
            output.push_back('\n');
            active[index] = true;
            frame.entered = true;
            frame.activated = true;
        }

        const auto index = static_cast<std::size_t>(frame.id.value);
        const auto& current = nodes_[index];
        if (frame.next_child < current.children.size()) {
            const auto child = current.children[frame.next_child++];
            stack.push_back(Frame{child.node, child_role_name(child.role),
                                  frame.depth + 1U, 0U, false, false});
            continue;
        }

        if (frame.activated) {
            active[index] = false;
        }
        stack.pop_back();
    }

    if (!output.empty()) {
        output.pop_back();
    }
    return output;
}

std::string_view syntax_kind_name(const SyntaxKind kind) noexcept {
#define TSC_SYNTAX_NAME(value, name) \
    case SyntaxKind::value:           \
        return name

    switch (kind) {
        TSC_SYNTAX_NAME(missing, "Missing");
        TSC_SYNTAX_NAME(error_expression, "ErrorExpression");
        TSC_SYNTAX_NAME(error_statement, "ErrorStatement");
        TSC_SYNTAX_NAME(error_type, "ErrorType");
        TSC_SYNTAX_NAME(source_file, "SourceFile");
        TSC_SYNTAX_NAME(identifier, "Identifier");
        TSC_SYNTAX_NAME(private_identifier, "PrivateIdentifier");
        TSC_SYNTAX_NAME(numeric_literal, "NumericLiteral");
        TSC_SYNTAX_NAME(bigint_literal, "BigIntLiteral");
        TSC_SYNTAX_NAME(string_literal, "StringLiteral");
        TSC_SYNTAX_NAME(boolean_literal, "BooleanLiteral");
        TSC_SYNTAX_NAME(null_literal, "NullLiteral");
        TSC_SYNTAX_NAME(regular_expression_literal, "RegularExpressionLiteral");
        TSC_SYNTAX_NAME(this_expression, "ThisExpression");
        TSC_SYNTAX_NAME(super_expression, "SuperExpression");
        TSC_SYNTAX_NAME(array_literal_expression, "ArrayLiteralExpression");
        TSC_SYNTAX_NAME(object_literal_expression, "ObjectLiteralExpression");
        TSC_SYNTAX_NAME(property_assignment, "PropertyAssignment");
        TSC_SYNTAX_NAME(shorthand_property_assignment, "ShorthandPropertyAssignment");
        TSC_SYNTAX_NAME(spread_element, "SpreadElement");
        TSC_SYNTAX_NAME(computed_property_name, "ComputedPropertyName");
        TSC_SYNTAX_NAME(template_expression, "TemplateExpression");
        TSC_SYNTAX_NAME(template_span, "TemplateSpan");
        TSC_SYNTAX_NAME(tagged_template_expression, "TaggedTemplateExpression");
        TSC_SYNTAX_NAME(parenthesized_expression, "ParenthesizedExpression");
        TSC_SYNTAX_NAME(function_expression, "FunctionExpression");
        TSC_SYNTAX_NAME(class_expression, "ClassExpression");
        TSC_SYNTAX_NAME(arrow_function, "ArrowFunction");
        TSC_SYNTAX_NAME(unary_expression, "UnaryExpression");
        TSC_SYNTAX_NAME(update_expression, "UpdateExpression");
        TSC_SYNTAX_NAME(binary_expression, "BinaryExpression");
        TSC_SYNTAX_NAME(logical_expression, "LogicalExpression");
        TSC_SYNTAX_NAME(conditional_expression, "ConditionalExpression");
        TSC_SYNTAX_NAME(assignment_expression, "AssignmentExpression");
        TSC_SYNTAX_NAME(sequence_expression, "SequenceExpression");
        TSC_SYNTAX_NAME(member_expression, "MemberExpression");
        TSC_SYNTAX_NAME(element_access_expression, "ElementAccessExpression");
        TSC_SYNTAX_NAME(optional_chain_expression, "OptionalChainExpression");
        TSC_SYNTAX_NAME(optional_member_segment, "OptionalMemberSegment");
        TSC_SYNTAX_NAME(optional_element_segment, "OptionalElementSegment");
        TSC_SYNTAX_NAME(optional_call_segment, "OptionalCallSegment");
        TSC_SYNTAX_NAME(call_expression, "CallExpression");
        TSC_SYNTAX_NAME(instantiation_expression, "InstantiationExpression");
        TSC_SYNTAX_NAME(new_expression, "NewExpression");
        TSC_SYNTAX_NAME(await_expression, "AwaitExpression");
        TSC_SYNTAX_NAME(yield_expression, "YieldExpression");
        TSC_SYNTAX_NAME(non_null_expression, "NonNullExpression");
        TSC_SYNTAX_NAME(as_expression, "AsExpression");
        TSC_SYNTAX_NAME(satisfies_expression, "SatisfiesExpression");
        TSC_SYNTAX_NAME(type_assertion_expression, "TypeAssertionExpression");
        TSC_SYNTAX_NAME(meta_property_expression, "MetaPropertyExpression");
        TSC_SYNTAX_NAME(empty_statement, "EmptyStatement");
        TSC_SYNTAX_NAME(block, "Block");
        TSC_SYNTAX_NAME(expression_statement, "ExpressionStatement");
        TSC_SYNTAX_NAME(variable_statement, "VariableStatement");
        TSC_SYNTAX_NAME(variable_declaration_list, "VariableDeclarationList");
        TSC_SYNTAX_NAME(variable_declaration, "VariableDeclaration");
        TSC_SYNTAX_NAME(using_declaration, "UsingDeclaration");
        TSC_SYNTAX_NAME(function_declaration, "FunctionDeclaration");
        TSC_SYNTAX_NAME(parameter, "Parameter");
        TSC_SYNTAX_NAME(if_statement, "IfStatement");
        TSC_SYNTAX_NAME(switch_statement, "SwitchStatement");
        TSC_SYNTAX_NAME(case_clause, "CaseClause");
        TSC_SYNTAX_NAME(default_clause, "DefaultClause");
        TSC_SYNTAX_NAME(while_statement, "WhileStatement");
        TSC_SYNTAX_NAME(do_while_statement, "DoWhileStatement");
        TSC_SYNTAX_NAME(for_statement, "ForStatement");
        TSC_SYNTAX_NAME(for_in_statement, "ForInStatement");
        TSC_SYNTAX_NAME(for_of_statement, "ForOfStatement");
        TSC_SYNTAX_NAME(break_statement, "BreakStatement");
        TSC_SYNTAX_NAME(continue_statement, "ContinueStatement");
        TSC_SYNTAX_NAME(return_statement, "ReturnStatement");
        TSC_SYNTAX_NAME(throw_statement, "ThrowStatement");
        TSC_SYNTAX_NAME(try_statement, "TryStatement");
        TSC_SYNTAX_NAME(catch_clause, "CatchClause");
        TSC_SYNTAX_NAME(finally_clause, "FinallyClause");
        TSC_SYNTAX_NAME(labeled_statement, "LabeledStatement");
        TSC_SYNTAX_NAME(debugger_statement, "DebuggerStatement");
        TSC_SYNTAX_NAME(with_statement, "WithStatement");
        TSC_SYNTAX_NAME(binding_element, "BindingElement");
        TSC_SYNTAX_NAME(object_binding_pattern, "ObjectBindingPattern");
        TSC_SYNTAX_NAME(array_binding_pattern, "ArrayBindingPattern");
        TSC_SYNTAX_NAME(omitted_expression, "OmittedExpression");
        TSC_SYNTAX_NAME(decorator, "Decorator");
        TSC_SYNTAX_NAME(class_declaration, "ClassDeclaration");
        TSC_SYNTAX_NAME(class_body, "ClassBody");
        TSC_SYNTAX_NAME(constructor_declaration, "ConstructorDeclaration");
        TSC_SYNTAX_NAME(method_declaration, "MethodDeclaration");
        TSC_SYNTAX_NAME(get_accessor_declaration, "GetAccessorDeclaration");
        TSC_SYNTAX_NAME(set_accessor_declaration, "SetAccessorDeclaration");
        TSC_SYNTAX_NAME(property_declaration, "PropertyDeclaration");
        TSC_SYNTAX_NAME(static_block, "StaticBlock");
        TSC_SYNTAX_NAME(semicolon_class_element, "SemicolonClassElement");
        TSC_SYNTAX_NAME(heritage_clause, "HeritageClause");
        TSC_SYNTAX_NAME(interface_declaration, "InterfaceDeclaration");
        TSC_SYNTAX_NAME(type_alias_declaration, "TypeAliasDeclaration");
        TSC_SYNTAX_NAME(enum_declaration, "EnumDeclaration");
        TSC_SYNTAX_NAME(enum_member, "EnumMember");
        TSC_SYNTAX_NAME(namespace_declaration, "NamespaceDeclaration");
        TSC_SYNTAX_NAME(module_block, "ModuleBlock");
        TSC_SYNTAX_NAME(import_declaration, "ImportDeclaration");
        TSC_SYNTAX_NAME(import_clause, "ImportClause");
        TSC_SYNTAX_NAME(namespace_import, "NamespaceImport");
        TSC_SYNTAX_NAME(named_imports, "NamedImports");
        TSC_SYNTAX_NAME(import_specifier, "ImportSpecifier");
        TSC_SYNTAX_NAME(import_equals_declaration, "ImportEqualsDeclaration");
        TSC_SYNTAX_NAME(external_module_reference, "ExternalModuleReference");
        TSC_SYNTAX_NAME(export_declaration, "ExportDeclaration");
        TSC_SYNTAX_NAME(named_exports, "NamedExports");
        TSC_SYNTAX_NAME(export_specifier, "ExportSpecifier");
        TSC_SYNTAX_NAME(export_assignment, "ExportAssignment");
        TSC_SYNTAX_NAME(namespace_export, "NamespaceExport");
        TSC_SYNTAX_NAME(type_parameter, "TypeParameter");
        TSC_SYNTAX_NAME(type_parameter_list, "TypeParameterList");
        TSC_SYNTAX_NAME(type_argument_list, "TypeArgumentList");
        TSC_SYNTAX_NAME(primitive_type, "PrimitiveType");
        TSC_SYNTAX_NAME(type_reference, "TypeReference");
        TSC_SYNTAX_NAME(qualified_name, "QualifiedName");
        TSC_SYNTAX_NAME(union_type, "UnionType");
        TSC_SYNTAX_NAME(intersection_type, "IntersectionType");
        TSC_SYNTAX_NAME(function_type, "FunctionType");
        TSC_SYNTAX_NAME(constructor_type, "ConstructorType");
        TSC_SYNTAX_NAME(array_type, "ArrayType");
        TSC_SYNTAX_NAME(tuple_type, "TupleType");
        TSC_SYNTAX_NAME(named_tuple_member, "NamedTupleMember");
        TSC_SYNTAX_NAME(type_literal, "TypeLiteral");
        TSC_SYNTAX_NAME(property_signature, "PropertySignature");
        TSC_SYNTAX_NAME(method_signature, "MethodSignature");
        TSC_SYNTAX_NAME(call_signature, "CallSignature");
        TSC_SYNTAX_NAME(construct_signature, "ConstructSignature");
        TSC_SYNTAX_NAME(index_signature, "IndexSignature");
        TSC_SYNTAX_NAME(literal_type, "LiteralType");
        TSC_SYNTAX_NAME(conditional_type, "ConditionalType");
        TSC_SYNTAX_NAME(infer_type, "InferType");
        TSC_SYNTAX_NAME(type_operator, "TypeOperator");
        TSC_SYNTAX_NAME(indexed_access_type, "IndexedAccessType");
        TSC_SYNTAX_NAME(mapped_type, "MappedType");
        TSC_SYNTAX_NAME(parenthesized_type, "ParenthesizedType");
        TSC_SYNTAX_NAME(type_query, "TypeQuery");
        TSC_SYNTAX_NAME(type_predicate, "TypePredicate");
        TSC_SYNTAX_NAME(import_type, "ImportType");
        TSC_SYNTAX_NAME(this_type, "ThisType");
        TSC_SYNTAX_NAME(optional_type, "OptionalType");
        TSC_SYNTAX_NAME(rest_type, "RestType");
        TSC_SYNTAX_NAME(template_literal_type, "TemplateLiteralType");
    }

#undef TSC_SYNTAX_NAME
    return "UnknownSyntaxKind";
}

std::string_view child_role_name(const ChildRole role) noexcept {
#define TSC_ROLE_NAME(value) \
    case ChildRole::value:    \
        return #value

    switch (role) {
        TSC_ROLE_NAME(statement);
        TSC_ROLE_NAME(declaration);
        TSC_ROLE_NAME(name);
        TSC_ROLE_NAME(body);
        TSC_ROLE_NAME(parameter);
        TSC_ROLE_NAME(type_parameter);
        TSC_ROLE_NAME(type);
        TSC_ROLE_NAME(return_type);
        TSC_ROLE_NAME(initializer);
        TSC_ROLE_NAME(condition);
        TSC_ROLE_NAME(then_branch);
        TSC_ROLE_NAME(else_branch);
        TSC_ROLE_NAME(expression);
        TSC_ROLE_NAME(left);
        TSC_ROLE_NAME(right);
        TSC_ROLE_NAME(operand);
        TSC_ROLE_NAME(when_true);
        TSC_ROLE_NAME(when_false);
        TSC_ROLE_NAME(callee);
        TSC_ROLE_NAME(argument);
        TSC_ROLE_NAME(object);
        TSC_ROLE_NAME(property);
        TSC_ROLE_NAME(element);
        TSC_ROLE_NAME(index);
        TSC_ROLE_NAME(member);
        TSC_ROLE_NAME(key);
        TSC_ROLE_NAME(value);
        TSC_ROLE_NAME(template_part);
        TSC_ROLE_NAME(tag);
        TSC_ROLE_NAME(constraint);
        TSC_ROLE_NAME(default_type);
        TSC_ROLE_NAME(heritage);
        TSC_ROLE_NAME(clause);
        TSC_ROLE_NAME(catch_clause);
        TSC_ROLE_NAME(finally_clause);
        TSC_ROLE_NAME(binding);
        TSC_ROLE_NAME(module_specifier);
        TSC_ROLE_NAME(import_clause);
        TSC_ROLE_NAME(export_clause);
        TSC_ROLE_NAME(local_name);
        TSC_ROLE_NAME(imported_name);
        TSC_ROLE_NAME(exported_name);
        TSC_ROLE_NAME(qualifier);
        TSC_ROLE_NAME(check_type);
        TSC_ROLE_NAME(extends_type);
        TSC_ROLE_NAME(true_type);
        TSC_ROLE_NAME(false_type);
        TSC_ROLE_NAME(type_argument);
        TSC_ROLE_NAME(label);
        TSC_ROLE_NAME(update);
        TSC_ROLE_NAME(iterator);
        TSC_ROLE_NAME(decorator);
    }

#undef TSC_ROLE_NAME
    return "unknown_role";
}

} // namespace tsc::frontend
