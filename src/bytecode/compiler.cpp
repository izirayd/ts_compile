#include <tsc/bytecode/compiler.hpp>

#include <tsc/bytecode/verifier.hpp>
#include <tsc/frontend/lowering.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tsc::bytecode {
namespace {

using frontend::BindingResult;
using frontend::ChildRole;
using frontend::Diagnostic;
using frontend::DiagnosticCode;
using frontend::DiagnosticSeverity;
using frontend::FunctionId;
using frontend::NodeFlags;
using frontend::NodeId;
using frontend::SourceSpan;
using frontend::SymbolId;
using frontend::SyntaxKind;
using frontend::TokenKind;

class CompileAbort final : public std::exception {};

[[nodiscard]] NodeId child(const frontend::SyntaxNode& node,
                           const ChildRole role) noexcept {
    const auto result = node.child(role);
    return result ? *result : NodeId{};
}

[[nodiscard]] std::vector<NodeId> children(const frontend::SyntaxNode& node,
                                           const ChildRole role) {
    std::vector<NodeId> result;
    for (const auto entry : node.children) {
        if (entry.role == role) {
            result.push_back(entry.node);
        }
    }
    return result;
}

[[nodiscard]] double parse_numeric_literal(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '_'), text.end());
    if (text.size() > 2 && text[0] == '0') {
        int base = 0;
        switch (text[1]) {
        case 'x':
        case 'X': base = 16; break;
        case 'b':
        case 'B': base = 2; break;
        case 'o':
        case 'O': base = 8; break;
        default: break;
        }
        if (base != 0) {
            double value = 0.0;
            for (std::size_t index = 2; index < text.size(); ++index) {
                const char character = text[index];
                int digit = -1;
                if (character >= '0' && character <= '9') {
                    digit = character - '0';
                } else if (character >= 'a' && character <= 'f') {
                    digit = character - 'a' + 10;
                } else if (character >= 'A' && character <= 'F') {
                    digit = character - 'A' + 10;
                }
                if (digit < 0 || digit >= base) {
                    throw std::invalid_argument("invalid prefixed numeric literal");
                }
                value = value * static_cast<double>(base) + static_cast<double>(digit);
            }
            return value;
        }
    }

    double value = 0.0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value,
                                        std::chars_format::general);
    if (parsed.ptr == text.data() + text.size() && parsed.ec == std::errc{}) {
        return value;
    }
    if (parsed.ptr == text.data() + text.size() &&
        parsed.ec == std::errc::result_out_of_range) {
        std::size_t index = 0;
        std::size_t digits_before_point = 0;
        std::size_t first_nonzero = std::string::npos;
        std::size_t digit_index = 0;
        while (index < text.size() && text[index] != 'e' && text[index] != 'E') {
            if (text[index] == '.') {
                digits_before_point = digit_index;
            } else {
                if (first_nonzero == std::string::npos && text[index] != '0') {
                    first_nonzero = digit_index;
                }
                ++digit_index;
            }
            ++index;
        }
        if (text.find('.') == std::string::npos) {
            digits_before_point = digit_index;
        }
        if (first_nonzero == std::string::npos) {
            return 0.0;
        }

        long long explicit_exponent = 0;
        if (index < text.size()) {
            ++index;
            bool negative = false;
            if (index < text.size() && (text[index] == '+' || text[index] == '-')) {
                negative = text[index] == '-';
                ++index;
            }
            constexpr long long exponent_limit = 1'000'000;
            while (index < text.size()) {
                if (explicit_exponent < exponent_limit) {
                    explicit_exponent = explicit_exponent * 10 +
                                        static_cast<long long>(text[index] - '0');
                    explicit_exponent = std::min(explicit_exponent, exponent_limit);
                }
                ++index;
            }
            if (negative) {
                explicit_exponent = -explicit_exponent;
            }
        }
        const auto decimal_exponent =
            static_cast<long long>(digits_before_point) -
            static_cast<long long>(first_nonzero) - 1LL + explicit_exponent;
        return decimal_exponent >= 308
                   ? std::numeric_limits<double>::infinity()
                   : 0.0;
    }
    throw std::invalid_argument("invalid decimal numeric literal");
}

[[nodiscard]] std::string normalize_property_number(std::string spelling) {
    const auto exponent_position = spelling.find_first_of("eE");
    if (exponent_position == std::string::npos) {
        return spelling;
    }
    auto exponent_text = std::string_view(spelling).substr(exponent_position + 1U);
    bool negative_exponent = false;
    if (exponent_text.starts_with('+') || exponent_text.starts_with('-')) {
        negative_exponent = exponent_text.front() == '-';
        exponent_text.remove_prefix(1U);
    }
    unsigned magnitude = 0;
    const auto parsed = std::from_chars(exponent_text.data(),
                                        exponent_text.data() + exponent_text.size(),
                                        magnitude);
    if (parsed.ec != std::errc{} ||
        parsed.ptr != exponent_text.data() + exponent_text.size() ||
        magnitude > static_cast<unsigned>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("numeric property exponent cannot be formatted");
    }
    const int exponent = negative_exponent ? -static_cast<int>(magnitude)
                                           : static_cast<int>(magnitude);
    const bool negative = spelling.starts_with('-');
    const auto mantissa_begin = negative ? 1U : 0U;
    const auto mantissa = std::string_view(spelling).substr(
        mantissa_begin, exponent_position - mantissa_begin);
    const auto point = mantissa.find('.');
    const auto digits_before = point == std::string_view::npos
                                   ? mantissa.size()
                                   : point;

    if (exponent >= -6 && exponent < 21) {
        std::string digits;
        for (const char character : mantissa) {
            if (character != '.') {
                digits.push_back(character);
            }
        }
        const auto decimal_position =
            static_cast<long long>(digits_before) + exponent;
        std::string result = negative ? "-" : "";
        if (decimal_position <= 0) {
            result += "0.";
            result.append(static_cast<std::size_t>(-decimal_position), '0');
            result += digits;
        } else if (decimal_position >= static_cast<long long>(digits.size())) {
            result += digits;
            result.append(static_cast<std::size_t>(
                              decimal_position -
                              static_cast<long long>(digits.size())),
                          '0');
        } else {
            const auto split = static_cast<std::size_t>(decimal_position);
            result += digits.substr(0, split);
            result.push_back('.');
            result += digits.substr(split);
        }
        return result;
    }

    std::string result = spelling.substr(0, exponent_position);
    result.push_back('e');
    if (exponent >= 0) {
        result.push_back('+');
    }
    result += std::to_string(exponent);
    return result;
}

[[nodiscard]] std::string numeric_property_key(const double value) {
    if (std::isnan(value)) {
        return "NaN";
    }
    if (std::isinf(value)) {
        return std::signbit(value) ? "-Infinity" : "Infinity";
    }
    if (value == 0.0) {
        return "0";
    }
    std::array<char, 128> buffer{};
    const auto converted = std::to_chars(
        buffer.data(), buffer.data() + buffer.size(), value,
        std::chars_format::general);
    if (converted.ec != std::errc{}) {
        throw std::invalid_argument("numeric property name cannot be formatted");
    }
    return normalize_property_number(std::string(buffer.data(), converted.ptr));
}

class FunctionCompiler final {
public:
    FunctionCompiler(Module& module,
                     const frontend::LoweringResult& lowering,
                     const FunctionId function_id,
                     const CompileOptions options,
                     std::vector<Diagnostic>& diagnostics)
        : module_(module),
          lowering_(lowering),
          binding_(*lowering.binding),
          tree_(*binding_.tree),
          function_id_(function_id),
          bound_function_(binding_.functions[function_id.value]),
          output_(module.functions[function_id.value]),
          options_(options),
          diagnostics_(diagnostics),
          records_completion_(function_id.value == 0) {}

    void compile() {
        const auto& function_node = tree_.node(bound_function_.node);
        output_.name = function_name(function_node);
        output_.span = function_node.span;
        output_.parent_function = bound_function_.parent.valid()
                                      ? bound_function_.parent.value
                                      : invalid_function_index;
        output_.local_count = bound_function_.local_count;
        output_.locals.assign(output_.local_count, LocalDescriptor{});
        for (const auto& symbol : binding_.symbols) {
            if (symbol.function != function_id_ || !symbol.slot.valid() ||
                symbol.slot.value >= output_.locals.size()) {
                continue;
            }
            output_.locals[symbol.slot.value] =
                LocalDescriptor{symbol.name, local_kind(symbol.initialization)};
        }
        if (bound_function_.self_symbol.valid()) {
            output_.self_slot =
                binding_.symbols[bound_function_.self_symbol.value].slot.value;
        }
        for (const auto parameter : bound_function_.parameters) {
            output_.parameter_slots.push_back(
                binding_.symbols[parameter.value].slot.value);
        }
        for (const auto capture : bound_function_.captures) {
            output_.captures.push_back(
                CaptureDescriptor{capture.from_local ? CaptureSource::local
                                                     : CaptureSource::capture,
                                  capture.index,
                                  binding_.symbols[capture.symbol.value].name});
        }

        if (records_completion_) {
            completion_register_ = new_register(function_node.span);
            emit(Opcode::load_undefined, *completion_register_, 0, 0, 0,
                 function_node.span);
        }

        emit_default_parameters(function_node);
        emit_hoisted_functions();

        if (function_node.kind == SyntaxKind::source_file) {
            compile_statement_list(function_node);
        } else {
            const auto body = child(function_node, ChildRole::body);
            if (!body.valid()) {
                abort(function_node.span,
                      "runtime function declaration does not have a body");
            }
            compile_statement(body);
        }

        const auto result = completion_register_
                                ? *completion_register_
                                : emit_load_undefined(function_node.span);
        emit(Opcode::return_value, result, 0, 0, 0, function_node.span);
        output_.register_count = next_register_;
    }

private:
    struct LoopContext final {
        std::string label;
        std::vector<InstructionIndex> breaks;
        std::vector<InstructionIndex> continues;
    };

    struct Reference final {
        enum class Kind : std::uint8_t {
            binding,
            static_property,
            computed_property,
        };

        Kind kind = Kind::binding;
        SymbolId symbol{};
        RegisterIndex base = 0;
        RegisterIndex key = 0;
        ConstantIndex static_key = 0;
        SourceSpan span{};
    };

    [[nodiscard]] static LocalKind local_kind(
        const frontend::BindingInitialization initialization) noexcept {
        switch (initialization) {
        case frontend::BindingInitialization::let_uninitialized:
            return LocalKind::let_binding;
        case frontend::BindingInitialization::const_uninitialized:
            return LocalKind::const_binding;
        case frontend::BindingInitialization::parameter:
            return LocalKind::parameter;
        case frontend::BindingInitialization::hoisted_function:
            return LocalKind::function_binding;
        case frontend::BindingInitialization::named_function_self:
            return LocalKind::function_self;
        case frontend::BindingInitialization::catch_parameter:
            return LocalKind::catch_binding;
        case frontend::BindingInitialization::builtin:
        case frontend::BindingInitialization::var_undefined:
            return LocalKind::var_binding;
        }
        return LocalKind::var_binding;
    }

    [[nodiscard]] std::string function_name(
        const frontend::SyntaxNode& function_node) const {
        if (function_node.kind == SyntaxKind::source_file) {
            return "<script>";
        }
        const auto name = child(function_node, ChildRole::name);
        return name.valid() ? tree_.node(name).text : "<anonymous>";
    }

    [[noreturn]] void abort(const SourceSpan span, std::string message) {
        diagnostics_.push_back(Diagnostic{DiagnosticCode::bytecode_generation_failed,
                                          DiagnosticSeverity::error,
                                          span,
                                          std::move(message)});
        throw CompileAbort{};
    }

    [[nodiscard]] RegisterIndex new_register(const SourceSpan span) {
        if (next_register_ >= options_.maximum_registers) {
            abort(span, "bytecode register limit exceeded");
        }
        return next_register_++;
    }

    InstructionIndex emit(const Opcode opcode,
                          const std::uint32_t a,
                          const std::uint32_t b,
                          const std::uint32_t c,
                          const std::uint32_t d,
                          const SourceSpan span) {
        if (output_.code.size() >= options_.maximum_instructions_per_function ||
            output_.code.size() >= invalid_instruction_index) {
            abort(span, "bytecode instruction limit exceeded while compiling");
        }
        const auto index = static_cast<InstructionIndex>(output_.code.size());
        output_.code.push_back(Instruction{opcode, a, b, c, d, span});
        return index;
    }

    [[nodiscard]] InstructionIndex emit_jump(const Opcode opcode,
                                             const RegisterIndex condition,
                                             const SourceSpan span) {
        if (opcode_descriptor(opcode).unconditional_jump) {
            return emit(opcode, 0, 0, 0, 0, span);
        }
        return emit(opcode, condition, 0, 0, 0, span);
    }

    [[nodiscard]] InstructionIndex pc(const SourceSpan span) {
        if (output_.code.size() >= invalid_instruction_index) {
            abort(span, "bytecode instruction address space exhausted");
        }
        return static_cast<InstructionIndex>(output_.code.size());
    }

    void patch_jump(const InstructionIndex instruction,
                    const InstructionIndex target) {
        auto& jump = output_.code[instruction];
        if (opcode_descriptor(jump.opcode).unconditional_jump) {
            jump.a = target;
        } else {
            jump.b = target;
        }
    }

    [[nodiscard]] ConstantIndex add_constant(Constant constant) {
        const auto index = static_cast<ConstantIndex>(output_.constants.size());
        output_.constants.push_back(std::move(constant));
        return index;
    }

    [[nodiscard]] ConstantIndex add_property_key(std::string key) {
        return add_constant(Constant::string(std::move(key)));
    }

    [[nodiscard]] RegisterIndex emit_load_undefined(const SourceSpan span) {
        const auto target = new_register(span);
        emit(Opcode::load_undefined, target, 0, 0, 0, span);
        return target;
    }

    [[nodiscard]] RegisterIndex emit_load_number(const double value,
                                                 const SourceSpan span) {
        const auto target = new_register(span);
        emit(Opcode::load_constant, target, add_constant(Constant::number(value)),
             0, 0, span);
        return target;
    }

    void emit_hoisted_functions() {
        for (const auto& hoisted : bound_function_.hoisted_function_declarations) {
            const auto span = tree_.node(hoisted.declaration).span;
            const auto closure = new_register(span);
            emit(Opcode::make_closure, closure, hoisted.function.value, 0, 0, span);
            emit_store_symbol(hoisted.symbol, closure, span);
        }
    }

    void emit_default_parameters(const frontend::SyntaxNode& function_node) {
        for (const auto parameter_symbol : bound_function_.parameters) {
            const auto& symbol = binding_.symbols[parameter_symbol.value];
            emit(Opcode::prepare_parameter, symbol.slot.value, 0, 0, 0,
                 tree_.node(symbol.declaration).span);
        }

        const auto parameter_nodes = children(function_node, ChildRole::parameter);
        for (const auto parameter_node : parameter_nodes) {
            const auto& parameter = tree_.node(parameter_node);
            const auto binding_node = child(parameter, ChildRole::binding);
            if (!binding_node.valid()) {
                abort(parameter.span, "runtime parameter has no binding");
            }
            const auto bound_symbol = binding_.symbol_for(binding_node);
            if (!bound_symbol) {
                if (tree_.node(binding_node).kind == SyntaxKind::identifier &&
                    tree_.node(binding_node).text == "this") {
                    continue;
                }
                abort(parameter.span, "runtime parameter has no binder symbol");
            }
            const auto symbol = *bound_symbol;
            const auto value = new_register(parameter.span);
            emit(Opcode::load_parameter_value, value,
                 binding_.symbols[symbol.value].slot.value, 0, 0,
                 parameter.span);
            const auto initializer = child(parameter, ChildRole::initializer);
            if (initializer.valid()) {
                const auto undefined = emit_load_undefined(parameter.span);
                const auto is_undefined = new_register(parameter.span);
                emit(Opcode::strict_equal, is_undefined, value, undefined, 0,
                     parameter.span);
                const auto skip = emit_jump(Opcode::jump_if_falsy, is_undefined,
                                            parameter.span);
                const auto default_value = compile_expression(initializer);
                emit(Opcode::move, value, default_value, 0, 0,
                     tree_.node(initializer).span);
                patch_jump(skip, pc(parameter.span));
            }
            emit_initialize_symbol(symbol, value, parameter.span);
        }
    }

    [[nodiscard]] std::vector<SymbolId> lexical_symbols_for_scope(
        const NodeId owner) const {
        std::vector<SymbolId> result;
        const auto scope_id = binding_.scope_for(owner);
        if (!scope_id) {
            return result;
        }
        const auto& scope = binding_.scopes[scope_id->value];
        for (const auto symbol_id : scope.symbols) {
            const auto& symbol = binding_.symbols[symbol_id.value];
            if (symbol.function != function_id_) {
                continue;
            }
            if (symbol.initialization ==
                    frontend::BindingInitialization::let_uninitialized ||
                symbol.initialization ==
                    frontend::BindingInitialization::const_uninitialized ||
                symbol.initialization ==
                    frontend::BindingInitialization::catch_parameter) {
                result.push_back(symbol_id);
            }
        }
        return result;
    }

    void emit_scope_activation(const NodeId owner, const SourceSpan span) {
        for (const auto symbol_id : lexical_symbols_for_scope(owner)) {
            const auto& symbol = binding_.symbols[symbol_id.value];
            emit(Opcode::activate_lexical, symbol.slot.value, 0, 0, 0, span);
        }
    }

    void emit_per_iteration_clone(const NodeId loop, const SourceSpan span) {
        const auto scope_id = binding_.scope_for(loop);
        if (!scope_id) {
            return;
        }
        const auto& scope = binding_.scopes[scope_id->value];
        for (const auto symbol_id : scope.per_iteration_symbols) {
            const auto& symbol = binding_.symbols[symbol_id.value];
            if (symbol.function == function_id_) {
                emit(Opcode::clone_lexical, symbol.slot.value, 0, 0, 0, span);
            }
        }
    }

    void compile_statement_list(const frontend::SyntaxNode& parent) {
        for (const auto statement : children(parent, ChildRole::statement)) {
            compile_statement(statement);
        }
    }

    void compile_statement(const NodeId id) {
        const auto& node = tree_.node(id);
        switch (node.kind) {
        case SyntaxKind::empty_statement:
        case SyntaxKind::function_declaration:
        case SyntaxKind::interface_declaration:
        case SyntaxKind::type_alias_declaration:
            return;
        case SyntaxKind::block:
            emit_scope_activation(id, node.span);
            compile_statement_list(node);
            return;
        case SyntaxKind::source_file:
            compile_statement_list(node);
            return;
        case SyntaxKind::expression_statement: {
            const auto expression = child(node, ChildRole::expression);
            const auto value = compile_expression(expression);
            if (completion_register_ && records_expression_completion_) {
                emit(Opcode::move, *completion_register_, value, 0, 0, node.span);
            }
            return;
        }
        case SyntaxKind::variable_statement:
            compile_variable_list(child(node, ChildRole::declaration));
            return;
        case SyntaxKind::if_statement:
            compile_if(node);
            return;
        case SyntaxKind::while_statement:
            compile_while(node, {});
            return;
        case SyntaxKind::do_while_statement:
            compile_do_while(node, {});
            return;
        case SyntaxKind::for_statement:
            compile_for(id, node, {});
            return;
        case SyntaxKind::break_statement:
            compile_loop_jump(node, false);
            return;
        case SyntaxKind::continue_statement:
            compile_loop_jump(node, true);
            return;
        case SyntaxKind::return_statement: {
            const auto expression = child(node, ChildRole::expression);
            const auto value = expression.valid() ? compile_expression(expression)
                                                  : emit_load_undefined(node.span);
            emit(Opcode::return_value, value, 0, 0, 0, node.span);
            return;
        }
        case SyntaxKind::throw_statement: {
            const auto value = compile_expression(child(node, ChildRole::expression));
            emit(Opcode::throw_value, value, 0, 0, 0, node.span);
            return;
        }
        case SyntaxKind::try_statement:
            compile_try(node);
            return;
        case SyntaxKind::labeled_statement:
            compile_labeled(node);
            return;
        default:
            abort(node.span, "lowering admitted an unsupported statement: " +
                                 std::string(frontend::syntax_kind_name(node.kind)));
        }
    }

    void compile_variable_list(const NodeId list_id) {
        const auto& list = tree_.node(list_id);
        const bool is_var = frontend::has_flag(list.flags, NodeFlags::var_declaration);
        for (const auto declaration_id : children(list, ChildRole::declaration)) {
            const auto& declaration = tree_.node(declaration_id);
            const auto binding_node = child(declaration, ChildRole::binding);
            const auto symbol = binding_.symbol_for(binding_node);
            if (!symbol) {
                abort(declaration.span, "variable declaration has no bound symbol");
            }
            const auto initializer = child(declaration, ChildRole::initializer);
            if (initializer.valid()) {
                const auto value = compile_expression(initializer);
                if (is_var) {
                    emit_store_symbol(*symbol, value, declaration.span);
                } else {
                    emit_initialize_symbol(*symbol, value, declaration.span);
                }
            } else if (!is_var) {
                const auto undefined = emit_load_undefined(declaration.span);
                emit_initialize_symbol(*symbol, undefined, declaration.span);
            }
        }
    }

    void compile_if(const frontend::SyntaxNode& node) {
        const auto condition = compile_expression(child(node, ChildRole::condition));
        const auto else_jump = emit_jump(Opcode::jump_if_falsy, condition, node.span);
        compile_statement(child(node, ChildRole::then_branch));
        const auto else_branch = child(node, ChildRole::else_branch);
        if (else_branch.valid()) {
            const auto end_jump = emit_jump(Opcode::jump, 0, node.span);
            patch_jump(else_jump, pc(node.span));
            compile_statement(else_branch);
            patch_jump(end_jump, pc(node.span));
        } else {
            patch_jump(else_jump, pc(node.span));
        }
    }

    void compile_try(const frontend::SyntaxNode& node) {
        const auto try_body = child(node, ChildRole::body);
        const auto catch_clause = child(node, ChildRole::catch_clause);
        const auto finally_clause = child(node, ChildRole::finally_clause);
        if (!try_body.valid() || (!catch_clause.valid() && !finally_clause.valid())) {
            abort(node.span, "malformed try statement reached bytecode compiler");
        }

        const auto region_index = output_.exception_regions.size();
        output_.exception_regions.push_back(ExceptionRegion{});
        output_.exception_regions[region_index].span = node.span;
        output_.exception_regions[region_index].try_start = pc(node.span);

        compile_statement(try_body);
        const auto try_exit = emit_jump(
            finally_clause.valid() ? Opcode::complete_normal : Opcode::jump,
            0, node.span);
        output_.exception_regions[region_index].try_end = pc(node.span);

        InstructionIndex catch_exit = invalid_instruction_index;
        if (catch_clause.valid()) {
            const auto& clause = tree_.node(catch_clause);
            output_.exception_regions[region_index].catch_start = pc(clause.span);
            const auto exception = new_register(clause.span);
            emit(Opcode::load_exception, exception, 0, 0, 0, clause.span);
            emit_scope_activation(catch_clause, clause.span);
            const auto binding_node = child(clause, ChildRole::binding);
            if (binding_node.valid()) {
                const auto symbol = binding_.symbol_for(binding_node);
                if (!symbol) {
                    abort(tree_.node(binding_node).span,
                          "catch binding has no binder symbol");
                }
                emit_initialize_symbol(*symbol, exception,
                                       tree_.node(binding_node).span);
            }

            const auto catch_body = child(clause, ChildRole::body);
            if (!catch_body.valid()) {
                abort(clause.span, "catch clause has no body");
            }
            compile_statement(catch_body);
            catch_exit = emit_jump(
                finally_clause.valid() ? Opcode::complete_normal : Opcode::jump,
                0, clause.span);
            output_.exception_regions[region_index].catch_end = pc(clause.span);
        }

        if (finally_clause.valid()) {
            const auto& clause = tree_.node(finally_clause);
            output_.exception_regions[region_index].finally_start = pc(clause.span);
            const auto body = child(clause, ChildRole::body);
            if (!body.valid()) {
                abort(clause.span, "finally clause has no body");
            }
            const auto saved_completion_recording =
                records_expression_completion_;
            records_expression_completion_ = false;
            compile_statement(body);
            records_expression_completion_ = saved_completion_recording;
            emit(Opcode::end_finally, 0, 0, 0, 0, clause.span);
            output_.exception_regions[region_index].finally_end = pc(clause.span);
        }

        const auto exit = pc(node.span);
        patch_jump(try_exit, exit);
        if (catch_exit != invalid_instruction_index) {
            patch_jump(catch_exit, exit);
        }
    }

    void compile_while(const frontend::SyntaxNode& node, std::string label) {
        const auto condition_target = pc(node.span);
        const auto condition = compile_expression(child(node, ChildRole::condition));
        const auto exit_jump = emit_jump(Opcode::jump_if_falsy, condition, node.span);
        loops_.push_back(LoopContext{std::move(label), {}, {}});
        compile_statement(child(node, ChildRole::body));
        auto loop = std::move(loops_.back());
        loops_.pop_back();
        emit(Opcode::jump, condition_target, 0, 0, 0, node.span);
        const auto exit = pc(node.span);
        patch_jump(exit_jump, exit);
        patch_loop(loop, exit, condition_target);
    }

    void compile_do_while(const frontend::SyntaxNode& node, std::string label) {
        const auto body_target = pc(node.span);
        loops_.push_back(LoopContext{std::move(label), {}, {}});
        compile_statement(child(node, ChildRole::body));
        auto loop = std::move(loops_.back());
        loops_.pop_back();
        const auto condition_target = pc(node.span);
        const auto condition = compile_expression(child(node, ChildRole::condition));
        emit(Opcode::jump_if_truthy, condition, body_target, 0, 0, node.span);
        const auto exit = pc(node.span);
        patch_loop(loop, exit, condition_target);
    }

    void compile_for(const NodeId node_id,
                     const frontend::SyntaxNode& node,
                     std::string label) {
        emit_scope_activation(node_id, node.span);
        const auto initializer = child(node, ChildRole::initializer);
        if (initializer.valid()) {
            if (tree_.node(initializer).kind == SyntaxKind::variable_declaration_list) {
                compile_variable_list(initializer);
            } else {
                static_cast<void>(compile_expression(initializer));
            }
        }
        emit_per_iteration_clone(node_id, node.span);
        const auto condition_target = pc(node.span);
        InstructionIndex exit_jump = invalid_instruction_index;
        const auto condition_node = child(node, ChildRole::condition);
        if (condition_node.valid()) {
            const auto condition = compile_expression(condition_node);
            exit_jump = emit_jump(Opcode::jump_if_falsy, condition, node.span);
        } else {
            // Keep a structural exit edge in the verified CFG even though the
            // runtime condition is always true. This lets a valid `for (;;)`
            // reach the interpreter and be governed by its instruction budget.
            const auto condition = new_register(node.span);
            emit(Opcode::load_true, condition, 0, 0, 0, node.span);
            exit_jump = emit_jump(Opcode::jump_if_falsy, condition, node.span);
        }
        loops_.push_back(LoopContext{std::move(label), {}, {}});
        compile_statement(child(node, ChildRole::body));
        auto loop = std::move(loops_.back());
        loops_.pop_back();
        const auto update_target = pc(node.span);
        emit_per_iteration_clone(node_id, node.span);
        const auto update = child(node, ChildRole::update);
        if (update.valid()) {
            static_cast<void>(compile_expression(update));
        }
        emit(Opcode::jump, condition_target, 0, 0, 0, node.span);
        const auto exit = pc(node.span);
        if (exit_jump != invalid_instruction_index) {
            patch_jump(exit_jump, exit);
        }
        patch_loop(loop, exit, update_target);
    }

    void patch_loop(const LoopContext& loop,
                    const InstructionIndex break_target,
                    const InstructionIndex continue_target) {
        for (const auto jump : loop.breaks) {
            patch_jump(jump, break_target);
        }
        for (const auto jump : loop.continues) {
            patch_jump(jump, continue_target);
        }
    }

    void compile_loop_jump(const frontend::SyntaxNode& node, const bool is_continue) {
        const auto label_node = child(node, ChildRole::label);
        const std::string label = label_node.valid() ? tree_.node(label_node).text
                                                     : std::string{};
        auto found = loops_.rend();
        for (auto iterator = loops_.rbegin(); iterator != loops_.rend(); ++iterator) {
            if (label.empty() || iterator->label == label) {
                found = iterator;
                break;
            }
        }
        if (found == loops_.rend()) {
            abort(node.span, "bound loop jump has no bytecode target");
        }
        const auto jump = emit_jump(is_continue ? Opcode::complete_continue
                                                : Opcode::complete_break,
                                    0, node.span);
        (is_continue ? found->continues : found->breaks).push_back(jump);
    }

    void compile_labeled(const frontend::SyntaxNode& node) {
        const auto label_node = child(node, ChildRole::label);
        const auto body_id = child(node, ChildRole::body);
        const auto label = tree_.node(label_node).text;
        const auto& body = tree_.node(body_id);
        switch (body.kind) {
        case SyntaxKind::while_statement: compile_while(body, label); return;
        case SyntaxKind::do_while_statement: compile_do_while(body, label); return;
        case SyntaxKind::for_statement: compile_for(body_id, body, label); return;
        default:
            abort(node.span, "only loop labels are executable in this runtime subset");
        }
    }

    [[nodiscard]] RegisterIndex compile_expression(const NodeId id) {
        if (!id.valid()) {
            abort(SourceSpan{}, "missing expression reached bytecode compiler");
        }
        const auto& node = tree_.node(id);
        switch (node.kind) {
        case SyntaxKind::numeric_literal: {
            try {
                return emit_load_number(parse_numeric_literal(node.text), node.span);
            } catch (const std::invalid_argument&) {
                abort(node.span, "numeric literal could not be represented as a number");
            }
        }
        case SyntaxKind::string_literal: {
            const auto target = new_register(node.span);
            emit(Opcode::load_constant, target,
                 add_constant(Constant::string(node.text)), 0, 0, node.span);
            return target;
        }
        case SyntaxKind::boolean_literal: {
            const auto target = new_register(node.span);
            emit(node.text == "true" ? Opcode::load_true : Opcode::load_false,
                 target, 0, 0, 0, node.span);
            return target;
        }
        case SyntaxKind::null_literal: {
            const auto target = new_register(node.span);
            emit(Opcode::load_null, target, 0, 0, 0, node.span);
            return target;
        }
        case SyntaxKind::identifier: {
            const auto symbol = binding_.symbol_for(id);
            if (!symbol) {
                abort(node.span, "identifier has no binder symbol");
            }
            return emit_load_symbol(*symbol, node.span);
        }
        case SyntaxKind::this_expression: {
            const auto target = new_register(node.span);
            emit(Opcode::load_this, target, 0, 0, 0, node.span);
            return target;
        }
        case SyntaxKind::object_literal_expression:
            return compile_object_literal(node);
        case SyntaxKind::array_literal_expression:
            return compile_array_literal(node);
        case SyntaxKind::member_expression:
        case SyntaxKind::element_access_expression:
            return emit_read_reference(compile_reference(id), node.span);
        case SyntaxKind::parenthesized_expression:
        case SyntaxKind::non_null_expression:
        case SyntaxKind::as_expression:
        case SyntaxKind::satisfies_expression:
        case SyntaxKind::type_assertion_expression:
            return compile_expression(child(node, ChildRole::expression));
        case SyntaxKind::unary_expression:
            return compile_unary(node);
        case SyntaxKind::update_expression:
            return compile_update(node);
        case SyntaxKind::binary_expression:
            return compile_binary(node);
        case SyntaxKind::logical_expression:
            return compile_logical(node);
        case SyntaxKind::conditional_expression:
            return compile_conditional(node);
        case SyntaxKind::assignment_expression:
            return compile_assignment(node);
        case SyntaxKind::sequence_expression:
            static_cast<void>(compile_expression(child(node, ChildRole::left)));
            return compile_expression(child(node, ChildRole::right));
        case SyntaxKind::call_expression:
            return compile_call(node);
        case SyntaxKind::new_expression:
            return compile_construct(node);
        case SyntaxKind::function_expression: {
            const auto function = binding_.function_for(id);
            if (!function) {
                abort(node.span, "function expression has no bound function");
            }
            const auto target = new_register(node.span);
            emit(Opcode::make_closure, target, function->value, 0, 0, node.span);
            return target;
        }
        default:
            abort(node.span, "lowering admitted an unsupported expression: " +
                                 std::string(frontend::syntax_kind_name(node.kind)));
        }
    }

    [[nodiscard]] std::string literal_property_key(const NodeId key_node) {
        const auto& key = tree_.node(key_node);
        switch (key.kind) {
        case SyntaxKind::identifier:
        case SyntaxKind::string_literal:
            return key.text;
        case SyntaxKind::numeric_literal:
            try {
                return numeric_property_key(parse_numeric_literal(key.text));
            } catch (const std::invalid_argument&) {
                abort(key.span, "numeric property name could not be represented");
            }
        default:
            abort(key.span, "unsupported static object property key");
        }
    }

    [[nodiscard]] RegisterIndex compile_object_literal(
        const frontend::SyntaxNode& node) {
        const auto properties = children(node, ChildRole::property);
        if (properties.size() > options_.maximum_object_literal_properties ||
            properties.size() > std::numeric_limits<std::uint32_t>::max()) {
            abort(node.span, "object literal property limit exceeded");
        }

        const auto object = new_register(node.span);
        emit(Opcode::new_object, object,
             static_cast<std::uint32_t>(properties.size()), 0, 0, node.span);
        for (const auto property_id : properties) {
            const auto& property = tree_.node(property_id);
            if (property.kind == SyntaxKind::property_assignment) {
                const auto key_id = child(property, ChildRole::key);
                const auto value_id = child(property, ChildRole::value);
                if (!key_id.valid() || !value_id.valid()) {
                    abort(property.span, "object property is missing a key or value");
                }
                const auto& key = tree_.node(key_id);
                if (key.kind == SyntaxKind::computed_property_name) {
                    const auto raw_key = compile_expression(
                        child(key, ChildRole::expression));
                    const auto key_value = new_register(key.span);
                    emit(Opcode::to_property_key, key_value, raw_key, 0, 0,
                         key.span);
                    const auto value = compile_expression(value_id);
                    emit(Opcode::define_computed_property, object, key_value,
                         value, 0, property.span);
                } else {
                    const auto static_key = add_property_key(
                        literal_property_key(key_id));
                    const auto value = compile_expression(value_id);
                    emit(Opcode::define_property, object, static_key, value, 0,
                         property.span);
                }
                continue;
            }
            if (property.kind == SyntaxKind::shorthand_property_assignment) {
                const auto name = child(property, ChildRole::name);
                if (!name.valid()) {
                    abort(property.span, "shorthand property is missing its name");
                }
                const auto static_key = add_property_key(
                    literal_property_key(name));
                const auto value = compile_expression(name);
                emit(Opcode::define_property, object, static_key, value, 0,
                     property.span);
                continue;
            }
            abort(property.span, "unsupported object literal property reached compiler");
        }
        return object;
    }

    [[nodiscard]] RegisterIndex compile_array_literal(
        const frontend::SyntaxNode& node) {
        const auto elements = children(node, ChildRole::element);
        if (elements.size() > options_.maximum_array_literal_length ||
            elements.size() > std::numeric_limits<std::uint32_t>::max()) {
            abort(node.span, "array literal length limit exceeded");
        }
        const auto array = new_register(node.span);
        emit(Opcode::new_array, array,
             static_cast<std::uint32_t>(elements.size()), 0, 0, node.span);
        for (std::size_t index = 0; index < elements.size(); ++index) {
            const auto element = elements[index];
            if (tree_.node(element).kind == SyntaxKind::omitted_expression) {
                continue;
            }
            const auto value = compile_expression(element);
            emit(Opcode::define_array_element, array,
                 static_cast<std::uint32_t>(index), value, 0,
                 tree_.node(element).span);
        }
        return array;
    }

    [[nodiscard]] NodeId unwrap_reference_target(NodeId target) const {
        for (;;) {
            const auto& node = tree_.node(target);
            switch (node.kind) {
            case SyntaxKind::parenthesized_expression:
            case SyntaxKind::non_null_expression:
            case SyntaxKind::as_expression:
            case SyntaxKind::satisfies_expression:
            case SyntaxKind::type_assertion_expression:
                target = child(node, ChildRole::expression);
                if (!target.valid()) {
                    return {};
                }
                break;
            default:
                return target;
            }
        }
    }

    [[nodiscard]] Reference compile_reference(const NodeId original_target) {
        const auto target = unwrap_reference_target(original_target);
        if (!target.valid()) {
            abort(tree_.node(original_target).span, "assignment target is missing");
        }
        const auto& node = tree_.node(target);
        if (node.kind == SyntaxKind::identifier) {
            const auto symbol = binding_.symbol_for(target);
            if (!symbol) {
                abort(node.span, "binding reference has no binder symbol");
            }
            Reference result;
            result.kind = Reference::Kind::binding;
            result.symbol = *symbol;
            result.span = node.span;
            return result;
        }
        if (node.kind == SyntaxKind::member_expression) {
            const auto object_node = child(node, ChildRole::object);
            const auto property_node = child(node, ChildRole::property);
            if (!object_node.valid() || !property_node.valid()) {
                abort(node.span, "member reference is incomplete");
            }
            Reference result;
            result.kind = Reference::Kind::static_property;
            result.base = compile_expression(object_node);
            result.static_key = add_property_key(tree_.node(property_node).text);
            result.span = node.span;
            return result;
        }
        if (node.kind == SyntaxKind::element_access_expression) {
            const auto object_node = child(node, ChildRole::object);
            const auto index_node = child(node, ChildRole::index);
            if (!object_node.valid() || !index_node.valid()) {
                abort(node.span, "element reference is incomplete");
            }
            Reference result;
            result.kind = Reference::Kind::computed_property;
            result.base = compile_expression(object_node);
            const auto raw_key = compile_expression(index_node);
            result.key = new_register(tree_.node(index_node).span);
            emit(Opcode::to_property_key, result.key, raw_key, 0, 0,
                 tree_.node(index_node).span);
            result.span = node.span;
            return result;
        }
        abort(node.span, "expression is not a binding or property reference");
    }

    [[nodiscard]] RegisterIndex emit_read_reference(const Reference& reference,
                                                    const SourceSpan span) {
        if (reference.kind == Reference::Kind::binding) {
            return emit_load_symbol(reference.symbol, span);
        }
        const auto value = new_register(span);
        if (reference.kind == Reference::Kind::static_property) {
            emit(Opcode::get_property, value, reference.base,
                 reference.static_key, 0, span);
        } else {
            emit(Opcode::get_computed_property, value, reference.base,
                 reference.key, 0, span);
        }
        return value;
    }

    void emit_write_reference(const Reference& reference,
                              const RegisterIndex value,
                              const SourceSpan span) {
        if (reference.kind == Reference::Kind::binding) {
            emit_store_symbol(reference.symbol, value, span);
        } else if (reference.kind == Reference::Kind::static_property) {
            emit(Opcode::set_property, reference.base, reference.static_key,
                 value, 0, span);
        } else {
            emit(Opcode::set_computed_property, reference.base, reference.key,
                 value, 0, span);
        }
    }

    [[nodiscard]] RegisterIndex compile_unary(const frontend::SyntaxNode& node) {
        const auto operand_node = child(node, ChildRole::operand);
        RegisterIndex operand = 0;
        const auto reference_kind = binding_.reference_for(operand_node);
        if (node.operator_token == TokenKind::typeof_keyword &&
            reference_kind == frontend::BoundReferenceKind::unresolved_typeof) {
            operand = emit_load_undefined(tree_.node(operand_node).span);
        } else {
            operand = compile_expression(operand_node);
        }
        Opcode opcode = Opcode::invalid;
        switch (node.operator_token) {
        case TokenKind::plus: opcode = Opcode::unary_plus; break;
        case TokenKind::minus: opcode = Opcode::negate; break;
        case TokenKind::exclamation: opcode = Opcode::logical_not; break;
        case TokenKind::typeof_keyword: opcode = Opcode::type_of; break;
        case TokenKind::void_keyword: opcode = Opcode::void_value; break;
        default: abort(node.span, "unsupported unary operator");
        }
        const auto target = new_register(node.span);
        emit(opcode, target, operand, 0, 0, node.span);
        return target;
    }

    [[nodiscard]] RegisterIndex compile_update(const frontend::SyntaxNode& node) {
        const auto operand_node = child(node, ChildRole::operand);
        const auto reference = compile_reference(operand_node);
        const auto old_value = emit_read_reference(
            reference, tree_.node(operand_node).span);
        const auto numeric_old = new_register(node.span);
        emit(Opcode::unary_plus, numeric_old, old_value, 0, 0, node.span);
        const auto one = emit_load_number(1.0, node.span);
        const auto updated = new_register(node.span);
        emit(node.operator_token == TokenKind::plus_plus ? Opcode::add
                                                         : Opcode::subtract,
             updated, numeric_old, one, 0, node.span);
        emit_write_reference(reference, updated, node.span);
        return node.text == "postfix" ? numeric_old : updated;
    }

    [[nodiscard]] Opcode binary_opcode(const TokenKind operation,
                                       const SourceSpan span) {
        switch (operation) {
        case TokenKind::plus: return Opcode::add;
        case TokenKind::minus: return Opcode::subtract;
        case TokenKind::asterisk: return Opcode::multiply;
        case TokenKind::slash: return Opcode::divide;
        case TokenKind::percent: return Opcode::modulo;
        case TokenKind::asterisk_asterisk: return Opcode::power;
        case TokenKind::less_than: return Opcode::less;
        case TokenKind::less_than_equals: return Opcode::less_equal;
        case TokenKind::greater_than: return Opcode::greater;
        case TokenKind::greater_than_equals: return Opcode::greater_equal;
        case TokenKind::equals_equals: return Opcode::equal;
        case TokenKind::exclamation_equals: return Opcode::not_equal;
        case TokenKind::equals_equals_equals: return Opcode::strict_equal;
        case TokenKind::exclamation_equals_equals: return Opcode::strict_not_equal;
        case TokenKind::instanceof_keyword: return Opcode::instance_of;
        default: abort(span, "unsupported binary operator");
        }
    }

    [[nodiscard]] RegisterIndex compile_binary(const frontend::SyntaxNode& node) {
        const auto left = compile_expression(child(node, ChildRole::left));
        const auto right = compile_expression(child(node, ChildRole::right));
        const auto target = new_register(node.span);
        emit(binary_opcode(node.operator_token, node.span), target, left, right, 0,
             node.span);
        return target;
    }

    [[nodiscard]] RegisterIndex compile_logical(const frontend::SyntaxNode& node) {
        const auto left = compile_expression(child(node, ChildRole::left));
        const auto result = new_register(node.span);
        emit(Opcode::move, result, left, 0, 0, node.span);
        Opcode branch = Opcode::invalid;
        switch (node.operator_token) {
        case TokenKind::ampersand_ampersand: branch = Opcode::jump_if_falsy; break;
        case TokenKind::bar_bar: branch = Opcode::jump_if_truthy; break;
        case TokenKind::question_question: branch = Opcode::jump_if_not_nullish; break;
        default: abort(node.span, "unsupported logical operator");
        }
        const auto end_jump = emit_jump(branch, result, node.span);
        const auto right = compile_expression(child(node, ChildRole::right));
        emit(Opcode::move, result, right, 0, 0, node.span);
        patch_jump(end_jump, pc(node.span));
        return result;
    }

    [[nodiscard]] RegisterIndex compile_conditional(
        const frontend::SyntaxNode& node) {
        const auto condition = compile_expression(child(node, ChildRole::condition));
        const auto result = new_register(node.span);
        const auto false_jump = emit_jump(Opcode::jump_if_falsy, condition, node.span);
        const auto when_true = compile_expression(child(node, ChildRole::when_true));
        emit(Opcode::move, result, when_true, 0, 0, node.span);
        const auto end_jump = emit_jump(Opcode::jump, 0, node.span);
        patch_jump(false_jump, pc(node.span));
        const auto when_false = compile_expression(child(node, ChildRole::when_false));
        emit(Opcode::move, result, when_false, 0, 0, node.span);
        patch_jump(end_jump, pc(node.span));
        return result;
    }

    [[nodiscard]] RegisterIndex compile_assignment(
        const frontend::SyntaxNode& node) {
        const auto target_node = child(node, ChildRole::left);
        const auto reference = compile_reference(target_node);
        if (node.operator_token == TokenKind::equals) {
            const auto value = compile_expression(child(node, ChildRole::right));
            emit_write_reference(reference, value, node.span);
            return value;
        }

        const auto old_value = emit_read_reference(
            reference, tree_.node(target_node).span);
        if (node.operator_token == TokenKind::ampersand_ampersand_equals ||
            node.operator_token == TokenKind::bar_bar_equals ||
            node.operator_token == TokenKind::question_question_equals) {
            const auto result = new_register(node.span);
            emit(Opcode::move, result, old_value, 0, 0, node.span);
            Opcode branch = Opcode::jump_if_falsy;
            if (node.operator_token == TokenKind::bar_bar_equals) {
                branch = Opcode::jump_if_truthy;
            } else if (node.operator_token == TokenKind::question_question_equals) {
                branch = Opcode::jump_if_not_nullish;
            }
            const auto end_jump = emit_jump(branch, result, node.span);
            const auto right = compile_expression(child(node, ChildRole::right));
            emit_write_reference(reference, right, node.span);
            emit(Opcode::move, result, right, 0, 0, node.span);
            patch_jump(end_jump, pc(node.span));
            return result;
        }

        TokenKind binary = TokenKind::unknown;
        switch (node.operator_token) {
        case TokenKind::plus_equals: binary = TokenKind::plus; break;
        case TokenKind::minus_equals: binary = TokenKind::minus; break;
        case TokenKind::asterisk_equals: binary = TokenKind::asterisk; break;
        case TokenKind::slash_equals: binary = TokenKind::slash; break;
        case TokenKind::percent_equals: binary = TokenKind::percent; break;
        case TokenKind::asterisk_asterisk_equals:
            binary = TokenKind::asterisk_asterisk;
            break;
        default: abort(node.span, "unsupported compound assignment operator");
        }
        const auto right = compile_expression(child(node, ChildRole::right));
        const auto value = new_register(node.span);
        emit(binary_opcode(binary, node.span), value, old_value, right, 0, node.span);
        emit_write_reference(reference, value, node.span);
        return value;
    }

    [[nodiscard]] RegisterIndex compile_call(const frontend::SyntaxNode& node) {
        const auto callee_node = child(node, ChildRole::callee);
        const auto unwrapped_callee = unwrap_reference_target(callee_node);
        const auto receiver_call = unwrapped_callee.valid() &&
            (tree_.node(unwrapped_callee).kind == SyntaxKind::member_expression ||
             tree_.node(unwrapped_callee).kind ==
                 SyntaxKind::element_access_expression);
        RegisterIndex receiver = 0;
        RegisterIndex callee = 0;
        if (receiver_call) {
            const auto reference = compile_reference(callee_node);
            receiver = reference.base;
            callee = emit_read_reference(reference, tree_.node(callee_node).span);
        } else {
            callee = compile_expression(callee_node);
        }
        std::vector<RegisterIndex> arguments;
        for (const auto argument : children(node, ChildRole::argument)) {
            arguments.push_back(compile_expression(argument));
        }
        if (arguments.size() > std::numeric_limits<std::uint32_t>::max()) {
            abort(node.span, "call argument count cannot be represented");
        }
        RegisterIndex argument_base = 0;
        if (receiver_call) {
            argument_base = next_register_;
            const auto receiver_slot = new_register(node.span);
            emit(Opcode::move, receiver_slot, receiver, 0, 0, node.span);
            for (const auto argument : arguments) {
                const auto slot = new_register(node.span);
                emit(Opcode::move, slot, argument, 0, 0, node.span);
            }
        } else if (!arguments.empty()) {
            argument_base = next_register_;
            for (const auto argument : arguments) {
                const auto slot = new_register(node.span);
                emit(Opcode::move, slot, argument, 0, 0, node.span);
            }
        }
        const auto result = new_register(node.span);
        emit(receiver_call ? Opcode::call_with_receiver : Opcode::call,
             result, callee, argument_base,
             static_cast<std::uint32_t>(arguments.size()), node.span);
        return result;
    }

    [[nodiscard]] RegisterIndex compile_construct(
        const frontend::SyntaxNode& node) {
        const auto callee_node = child(node, ChildRole::callee);
        if (!callee_node.valid()) {
            abort(node.span, "new expression is missing its constructor");
        }

        // A construct target is always consumed as a plain value. In particular,
        // `new object.member()` must not inherit object as the constructor's this.
        const auto constructor = compile_expression(callee_node);
        std::vector<RegisterIndex> arguments;
        for (const auto argument : children(node, ChildRole::argument)) {
            arguments.push_back(compile_expression(argument));
        }
        if (arguments.size() > std::numeric_limits<std::uint32_t>::max()) {
            abort(node.span, "construct argument count cannot be represented");
        }

        RegisterIndex argument_base = 0;
        if (!arguments.empty()) {
            // Arguments are evaluated before the constructability check performed
            // by the construct opcode, then copied into its verified contiguous
            // layout without re-evaluating any source expression.
            argument_base = next_register_;
            for (const auto argument : arguments) {
                const auto slot = new_register(node.span);
                emit(Opcode::move, slot, argument, 0, 0, node.span);
            }
        }

        const auto result = new_register(node.span);
        emit(Opcode::construct, result, constructor, argument_base,
             static_cast<std::uint32_t>(arguments.size()), node.span);
        return result;
    }

    [[nodiscard]] RegisterIndex emit_load_symbol(const SymbolId symbol_id,
                                                 const SourceSpan span) {
        const auto& symbol = binding_.symbols[symbol_id.value];
        if (symbol.kind == frontend::SymbolKind::builtin) {
            if (symbol.name == "undefined") {
                return emit_load_undefined(span);
            }
            if (symbol.name == "NaN") {
                return emit_load_number(std::numeric_limits<double>::quiet_NaN(), span);
            }
            if (symbol.name == "Infinity") {
                return emit_load_number(std::numeric_limits<double>::infinity(), span);
            }
            abort(span, "unknown runtime builtin: " + symbol.name);
        }
        const auto target = new_register(span);
        if (symbol.function == function_id_) {
            emit(Opcode::load_local, target, symbol.slot.value, 0, 0, span);
            return target;
        }
        const auto capture = bound_function_.capture_index(symbol_id);
        if (!capture) {
            abort(span, "identifier capture is missing from bound function");
        }
        emit(Opcode::load_capture, target, *capture, 0, 0, span);
        return target;
    }

    void emit_initialize_symbol(const SymbolId symbol_id,
                                const RegisterIndex value,
                                const SourceSpan span) {
        const auto& symbol = binding_.symbols[symbol_id.value];
        if (symbol.kind == frontend::SymbolKind::builtin ||
            symbol.function != function_id_ || !symbol.slot.valid()) {
            abort(span, "lexical initialization does not target a local binding");
        }
        emit(Opcode::initialize_local, symbol.slot.value, value, 0, 0, span);
    }

    void emit_store_symbol(const SymbolId symbol_id,
                           const RegisterIndex value,
                           const SourceSpan span) {
        const auto& symbol = binding_.symbols[symbol_id.value];
        if (symbol.kind == frontend::SymbolKind::builtin) {
            abort(span, "cannot store into a runtime builtin");
        }
        if (symbol.function == function_id_) {
            emit(Opcode::store_local, symbol.slot.value, value, 0, 0, span);
            return;
        }
        const auto capture = bound_function_.capture_index(symbol_id);
        if (!capture) {
            abort(span, "assignment capture is missing from bound function");
        }
        emit(Opcode::store_capture, *capture, value, 0, 0, span);
    }

    Module& module_;
    const frontend::LoweringResult& lowering_;
    const BindingResult& binding_;
    const frontend::SyntaxTree& tree_;
    FunctionId function_id_{};
    const frontend::BoundFunction& bound_function_;
    Function& output_;
    CompileOptions options_;
    std::vector<Diagnostic>& diagnostics_;
    bool records_completion_ = false;
    bool records_expression_completion_ = true;
    std::optional<RegisterIndex> completion_register_;
    RegisterIndex next_register_ = 0;
    std::vector<LoopContext> loops_;
};

[[nodiscard]] Diagnostic invalid_input_diagnostic(const SourceSpan span,
                                                  std::string message) {
    return Diagnostic{DiagnosticCode::bytecode_generation_failed,
                      DiagnosticSeverity::error,
                      span,
                      std::move(message)};
}

} // namespace

bool CompileResult::has_errors() const noexcept {
    return !diagnostics.empty() || !lowering || lowering->has_errors() ||
           !lowering->binding || lowering->binding->has_errors() || !module;
}

Compiler::Compiler(const CompileOptions options) : options_(options) {}

CompileResult Compiler::compile(
    std::shared_ptr<const frontend::LoweringResult> lowering) const {
    CompileResult result;
    result.lowering = std::move(lowering);
    if (!result.lowering || !result.lowering->binding ||
        !result.lowering->binding->tree) {
        result.diagnostics.push_back(
            invalid_input_diagnostic({}, "bytecode compiler requires a lowered syntax tree"));
        return result;
    }
    const auto& binding = *result.lowering->binding;
    if (binding.has_errors() || result.lowering->has_errors()) {
        return result;
    }
    if (binding.functions.empty()) {
        result.diagnostics.push_back(invalid_input_diagnostic(
            binding.tree->node(binding.tree->root()).span,
            "binding result does not contain a root function"));
        return result;
    }

    auto module = std::make_shared<Module>();
    module->source = binding.tree->source_ptr();
    module->entry_function = 0;
    module->functions.resize(binding.functions.size());
    try {
        for (std::size_t index = 0; index < binding.functions.size(); ++index) {
            FunctionCompiler compiler(*module, *result.lowering,
                                      FunctionId{static_cast<std::uint32_t>(index)},
                                      options_, result.diagnostics);
            compiler.compile();
        }
    } catch (const CompileAbort&) {
        return result;
    }

    const auto verification = verify(*module);
    if (!verification.ok()) {
        const auto& first = verification.errors.front();
        result.diagnostics.push_back(
            Diagnostic{DiagnosticCode::bytecode_verification_failed,
                       DiagnosticSeverity::error,
                       first.span,
                       "generated bytecode failed verification (" +
                           std::string(verification_code_name(first.code)) +
                           "): " + first.message});
        return result;
    }
    result.module = std::move(module);
    return result;
}

CompileResult compile(std::shared_ptr<const frontend::LoweringResult> lowering,
                      const CompileOptions options) {
    return Compiler{options}.compile(std::move(lowering));
}

} // namespace tsc::bytecode
