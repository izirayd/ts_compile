#include <tsc/bytecode/compiler.hpp>
#include <tsc/bytecode/verifier.hpp>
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
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace tsc;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            throw std::runtime_error(std::string("CHECK failed: ") + #condition); \
        }                                                                       \
    } while (false)

[[nodiscard]] std::string diagnostics_text(
    const frontend::SyntaxTree& tree,
    const std::span<const frontend::Diagnostic> diagnostics) {
    std::string result;
    for (const auto& diagnostic : diagnostics) {
        if (!result.empty()) {
            result.push_back('\n');
        }
        result += frontend::format_diagnostic(tree.source(), diagnostic);
    }
    return result;
}

[[nodiscard]] bytecode::CompileResult compile_source(
    std::string source,
    std::string file_name = "compiler.ts") {
    auto parsed = frontend::parse(std::move(source), std::move(file_name));
    if (parsed.has_errors()) {
        throw std::runtime_error("parse failed:\n" +
                                 diagnostics_text(parsed, parsed.diagnostics()));
    }
    auto tree = std::make_shared<const frontend::SyntaxTree>(std::move(parsed));

    auto binding = std::make_shared<const frontend::BindingResult>(
        frontend::bind(tree));
    if (binding->has_errors()) {
        throw std::runtime_error(
            "binding failed:\n" +
            diagnostics_text(*tree, std::span<const frontend::Diagnostic>{
                                        binding->diagnostics}));
    }

    auto lowering = std::make_shared<const frontend::LoweringResult>(
        frontend::lower(binding));
    if (lowering->has_errors()) {
        throw std::runtime_error(
            "lowering failed:\n" +
            diagnostics_text(*tree, std::span<const frontend::Diagnostic>{
                                        lowering->diagnostics}));
    }

    auto compilation = bytecode::compile(std::move(lowering));
    if (compilation.has_errors() || !compilation.module) {
        throw std::runtime_error(
            "bytecode compilation failed:\n" +
            diagnostics_text(*tree, std::span<const frontend::Diagnostic>{
                                        compilation.diagnostics}));
    }
    return compilation;
}

[[nodiscard]] bytecode::CompileResult compile_source_with_options(
    std::string source,
    const bytecode::CompileOptions options,
    std::string file_name = "compiler-options.ts") {
    auto parsed = frontend::parse(std::move(source), std::move(file_name));
    if (parsed.has_errors()) {
        throw std::runtime_error("parse failed:\n" +
                                 diagnostics_text(parsed, parsed.diagnostics()));
    }
    auto tree = std::make_shared<const frontend::SyntaxTree>(std::move(parsed));

    auto binding = std::make_shared<const frontend::BindingResult>(
        frontend::bind(tree));
    if (binding->has_errors()) {
        throw std::runtime_error(
            "binding failed:\n" +
            diagnostics_text(*tree, std::span<const frontend::Diagnostic>{
                                        binding->diagnostics}));
    }

    auto lowering = std::make_shared<const frontend::LoweringResult>(
        frontend::lower(binding));
    if (lowering->has_errors()) {
        throw std::runtime_error(
            "lowering failed:\n" +
            diagnostics_text(*tree, std::span<const frontend::Diagnostic>{
                                        lowering->diagnostics}));
    }
    return bytecode::compile(std::move(lowering), options);
}

[[nodiscard]] std::size_t count_opcode(const bytecode::Function& function,
                                       const bytecode::Opcode opcode) {
    return static_cast<std::size_t>(std::count_if(
        function.code.begin(), function.code.end(),
        [opcode](const bytecode::Instruction& instruction) {
            return instruction.opcode == opcode;
        }));
}

[[nodiscard]] std::size_t count_opcode_a(const bytecode::Function& function,
                                         const bytecode::Opcode opcode,
                                         const std::uint32_t operand) {
    return static_cast<std::size_t>(std::count_if(
        function.code.begin(), function.code.end(),
        [opcode, operand](const bytecode::Instruction& instruction) {
            return instruction.opcode == opcode && instruction.a == operand;
        }));
}

[[nodiscard]] std::size_t count_opcode_b(const bytecode::Function& function,
                                         const bytecode::Opcode opcode,
                                         const std::uint32_t operand) {
    return static_cast<std::size_t>(std::count_if(
        function.code.begin(), function.code.end(),
        [opcode, operand](const bytecode::Instruction& instruction) {
            return instruction.opcode == opcode && instruction.b == operand;
        }));
}

[[nodiscard]] bytecode::LocalIndex find_local(const bytecode::Function& function,
                                              const std::string_view name) {
    for (std::size_t index = 0; index < function.locals.size(); ++index) {
        if (function.locals[index].name == name) {
            return static_cast<bytecode::LocalIndex>(index);
        }
    }
    throw std::runtime_error("local not found in bytecode function: " +
                             std::string{name});
}

[[nodiscard]] std::size_t first_opcode_a(const bytecode::Function& function,
                                         const bytecode::Opcode opcode,
                                         const std::uint32_t operand) {
    for (std::size_t index = 0; index < function.code.size(); ++index) {
        if (function.code[index].opcode == opcode &&
            function.code[index].a == operand) {
            return index;
        }
    }
    throw std::runtime_error("expected bytecode instruction was not found");
}

[[nodiscard]] bool range_contains_opcode(const bytecode::Function& function,
                                         const bytecode::InstructionIndex begin,
                                         const bytecode::InstructionIndex end,
                                         const bytecode::Opcode opcode) {
    if (begin == bytecode::invalid_instruction_index ||
        end == bytecode::invalid_instruction_index || begin > end ||
        end > function.code.size()) {
        return false;
    }
    return std::any_of(function.code.begin() + begin, function.code.begin() + end,
                       [opcode](const bytecode::Instruction& instruction) {
                           return instruction.opcode == opcode;
                       });
}

void check_exception_region_shape(const bytecode::Function& function,
                                  const bytecode::ExceptionRegion& region,
                                  const bool has_catch,
                                  const bool has_finally) {
    CHECK(region.try_start < region.try_end);
    CHECK(region.try_end <= function.code.size());
    CHECK(region.has_catch() == has_catch);
    CHECK(region.has_finally() == has_finally);
    if (has_catch) {
        CHECK(region.catch_start < region.catch_end);
        CHECK(region.catch_end <= function.code.size());
    } else {
        CHECK(region.catch_start == bytecode::invalid_instruction_index);
        CHECK(region.catch_end == bytecode::invalid_instruction_index);
    }
    if (has_finally) {
        CHECK(region.finally_start < region.finally_end);
        CHECK(region.finally_end <= function.code.size());
        CHECK(function.code[region.finally_end - 1U].opcode ==
              bytecode::Opcode::end_finally);
    } else {
        CHECK(region.finally_start == bytecode::invalid_instruction_index);
        CHECK(region.finally_end == bytecode::invalid_instruction_index);
    }
}

[[nodiscard]] std::size_t find_function(const bytecode::Module& module,
                                        const std::string_view name) {
    for (std::size_t index = 0; index < module.functions.size(); ++index) {
        if (module.functions[index].name == name) {
            return index;
        }
    }
    throw std::runtime_error("function not found in bytecode module: " +
                             std::string(name));
}

[[nodiscard]] std::vector<std::size_t> opcode_positions(
    const bytecode::Function& function,
    const bytecode::Opcode opcode) {
    std::vector<std::size_t> positions;
    for (std::size_t index = 0; index < function.code.size(); ++index) {
        if (function.code[index].opcode == opcode) {
            positions.push_back(index);
        }
    }
    return positions;
}

[[nodiscard]] std::size_t register_writer(
    const bytecode::Function& function,
    const bytecode::RegisterIndex target) {
    for (std::size_t index = 0; index < function.code.size(); ++index) {
        const auto& instruction = function.code[index];
        const auto descriptor = bytecode::opcode_descriptor(instruction.opcode);
        const auto destination_kind = descriptor.operands[0];
        if ((destination_kind == bytecode::OperandKind::write_register ||
             destination_kind == bytecode::OperandKind::construct_destination ||
             destination_kind ==
                 bytecode::OperandKind::super_construct_destination ||
             destination_kind ==
                 bytecode::OperandKind::instance_of_destination) &&
            instruction.a == target) {
            return index;
        }
    }
    throw std::runtime_error("register writer was not found");
}

[[nodiscard]] std::string_view string_constant(
    const bytecode::Function& function,
    const bytecode::ConstantIndex index) {
    CHECK(index < function.constants.size());
    CHECK(function.constants[index].is_string());
    return std::get<std::string>(function.constants[index].value);
}

[[nodiscard]] double number_loaded_into(
    const bytecode::Function& function,
    const bytecode::RegisterIndex target) {
    const auto writer = register_writer(function, target);
    const auto& instruction = function.code[writer];
    CHECK(instruction.opcode == bytecode::Opcode::load_constant);
    CHECK(instruction.b < function.constants.size());
    CHECK(function.constants[instruction.b].is_number());
    return std::get<double>(function.constants[instruction.b].value);
}

void test_function_add_call_and_deterministic_dump() {
    constexpr std::string_view source = R"TS(
        function add(a: number, b: number): number {
            return a + b;
        }
        add(20, 22);
    )TS";

    const auto first = compile_source(std::string(source), "add.ts");
    const auto second = compile_source(std::string(source), "add.ts");
    CHECK(first.module);
    CHECK(second.module);
    CHECK(bytecode::verify(*first.module).ok());
    CHECK(first.module->dump() == second.module->dump());
    CHECK(first.module->functions.size() == 2);

    const auto add_index = find_function(*first.module, "add");
    const auto& script = first.module->functions[first.module->entry_function];
    const auto& add = first.module->functions[add_index];
    CHECK(add.parent_function == first.module->entry_function);
    CHECK(add.parameter_slots.size() == 2);
    CHECK(count_opcode(add, bytecode::Opcode::prepare_parameter) == 2);
    CHECK(count_opcode(add, bytecode::Opcode::load_parameter_value) == 2);
    CHECK(count_opcode(add, bytecode::Opcode::initialize_local) == 2);
    CHECK(count_opcode(add, bytecode::Opcode::add) == 1);
    CHECK(count_opcode(add, bytecode::Opcode::return_value) >= 1);
    CHECK(count_opcode(script, bytecode::Opcode::make_closure) == 1);
    CHECK(count_opcode(script, bytecode::Opcode::call) == 1);

    const auto dump = first.module->dump();
    CHECK(dump.find("function f0 \"<script>\"") != std::string::npos);
    CHECK(dump.find("\"add\"") != std::string::npos);
    CHECK(dump.find("add r") != std::string::npos);
    CHECK(dump.find("call r") != std::string::npos);
}

void test_short_circuit_and_conditional_emit_branches() {
    const auto compilation = compile_source(R"TS(
        let value = 0;
        value && 1;
        value || 2;
        value ?? 3;
        value ? 4 : 5;
    )TS", "branches.ts");
    const auto& script =
        compilation.module->functions[compilation.module->entry_function];

    // && and the conditional use falsy branches. || and ?? require their own
    // predicates so the selected operand value can flow through unchanged.
    CHECK(count_opcode(script, bytecode::Opcode::jump_if_falsy) >= 2);
    CHECK(count_opcode(script, bytecode::Opcode::jump_if_truthy) >= 1);
    CHECK(count_opcode(script, bytecode::Opcode::jump_if_not_nullish) >= 1);
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_type_assertions_are_runtime_identity() {
    const auto compilation = compile_source(R"TS(
        const value = ((<number>1) as number satisfies number)!;
        value;
    )TS", "identity.ts");
    const auto& script =
        compilation.module->functions[compilation.module->entry_function];

    CHECK(count_opcode(script, bytecode::Opcode::unary_plus) == 0);
    CHECK(count_opcode(script, bytecode::Opcode::negate) == 0);
    CHECK(count_opcode(script, bytecode::Opcode::logical_not) == 0);
    CHECK(count_opcode(script, bytecode::Opcode::type_of) == 0);
    CHECK(count_opcode(script, bytecode::Opcode::void_value) == 0);
    CHECK(script.constants.size() == 1);
    CHECK(script.constants[0].is_number());
    CHECK(std::get<double>(script.constants[0].value) == 1.0);
}

void test_constants_and_instruction_source_spans() {
    constexpr std::string_view source = "\"left\" + 2;";
    const auto compilation = compile_source(std::string(source), "spans.ts");
    const auto& module = *compilation.module;
    const auto& script = module.functions[module.entry_function];

    CHECK(script.constants.size() == 2);
    CHECK(script.constants[0].is_string());
    CHECK(std::get<std::string>(script.constants[0].value) == "left");
    CHECK(script.constants[1].is_number());
    CHECK(std::get<double>(script.constants[1].value) == 2.0);

    std::size_t literal_loads = 0;
    for (const auto& instruction : script.code) {
        CHECK(instruction.span.begin <= instruction.span.end);
        CHECK(instruction.span.end <= module.source->size());
        if (instruction.opcode != bytecode::Opcode::load_constant) {
            continue;
        }
        ++literal_loads;
        const auto spelling = module.source->slice(instruction.span);
        if (instruction.b == 0) {
            CHECK(spelling == "\"left\"");
        } else if (instruction.b == 1) {
            CHECK(spelling == "2");
        }
    }
    CHECK(literal_loads == 2);
}

void test_closure_capture_descriptors() {
    const auto compilation = compile_source(R"TS(
        function outer(x: number) {
            function inner(y: number) {
                return x + y;
            }
            return inner;
        }
        outer(40)(2);
    )TS", "closure.ts");
    const auto& module = *compilation.module;
    CHECK(module.functions.size() == 3);
    const auto outer_index = find_function(module, "outer");
    const auto inner_index = find_function(module, "inner");
    const auto& outer = module.functions[outer_index];
    const auto& inner = module.functions[inner_index];

    CHECK(outer.parent_function == module.entry_function);
    CHECK(inner.parent_function == outer_index);
    CHECK(inner.captures.size() == 1);
    CHECK(inner.captures[0].source == bytecode::CaptureSource::local);
    CHECK(inner.captures[0].index < outer.local_count);
    CHECK(count_opcode(outer, bytecode::Opcode::make_closure) == 1);

    const auto creates_inner = std::any_of(
        outer.code.begin(), outer.code.end(),
        [inner_index](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::make_closure &&
                   instruction.b == inner_index;
        });
    CHECK(creates_inner);
    CHECK(bytecode::verify(module).ok());
}

void test_lexical_initialization_and_store_opcodes() {
    const auto compilation = compile_source(R"TS(
        let change = 1;
        change = 2;
        const fixed = 3;
        var legacy = 4;
        legacy = 5;
        change + fixed + legacy;
    )TS", "lexical-opcodes.ts");
    const auto& module = *compilation.module;
    const auto& script = module.functions[module.entry_function];
    const auto change = find_local(script, "change");
    const auto fixed = find_local(script, "fixed");
    const auto legacy = find_local(script, "legacy");

    CHECK(script.locals[change].kind == bytecode::LocalKind::let_binding);
    CHECK(script.locals[fixed].kind == bytecode::LocalKind::const_binding);
    CHECK(script.locals[legacy].kind == bytecode::LocalKind::var_binding);
    CHECK(count_opcode_a(script, bytecode::Opcode::initialize_local, change) == 1U);
    CHECK(count_opcode_a(script, bytecode::Opcode::store_local, change) == 1U);
    CHECK(count_opcode_a(script, bytecode::Opcode::initialize_local, fixed) == 1U);
    CHECK(count_opcode_a(script, bytecode::Opcode::store_local, fixed) == 0U);
    CHECK(count_opcode_a(script, bytecode::Opcode::initialize_local, legacy) == 0U);
    CHECK(count_opcode_a(script, bytecode::Opcode::store_local, legacy) == 2U);
    CHECK(bytecode::verify(module).ok());
}

void test_block_activation_bytecode() {
    const auto compilation = compile_source(R"TS(
        let result = 0;
        {
            let inner = 1;
            result = inner;
        }
        result;
    )TS", "block-activation.ts");
    const auto& module = *compilation.module;
    const auto& script = module.functions[module.entry_function];
    const auto inner = find_local(script, "inner");

    CHECK(script.locals[inner].kind == bytecode::LocalKind::let_binding);
    CHECK(count_opcode_a(script, bytecode::Opcode::activate_lexical, inner) == 1U);
    CHECK(count_opcode_a(script, bytecode::Opcode::initialize_local, inner) == 1U);
    CHECK(first_opcode_a(script, bytecode::Opcode::activate_lexical, inner) <
          first_opcode_a(script, bytecode::Opcode::initialize_local, inner));
    CHECK(bytecode::verify(module).ok());
}

void test_for_iteration_clone_and_continue_completion() {
    const auto compilation = compile_source(R"TS(
        let total = 0;
        for (let index = 0; index < 2; index++) {
            if (index === 0) continue;
            total += index;
        }
        total;
    )TS", "for-iteration.ts");
    const auto& module = *compilation.module;
    const auto& script = module.functions[module.entry_function];
    const auto index = find_local(script, "index");

    CHECK(script.locals[index].kind == bytecode::LocalKind::let_binding);
    CHECK(count_opcode_a(script, bytecode::Opcode::activate_lexical, index) == 1U);
    CHECK(count_opcode_a(script, bytecode::Opcode::clone_lexical, index) == 2U);
    CHECK(count_opcode(script, bytecode::Opcode::complete_continue) == 1U);

    const auto completion = std::find_if(
        script.code.begin(), script.code.end(), [](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::complete_continue;
        });
    CHECK(completion != script.code.end());
    CHECK(completion->a < script.code.size());
    CHECK(script.code[completion->a].opcode == bytecode::Opcode::clone_lexical);
    CHECK(script.code[completion->a].a == index);
    CHECK(std::any_of(
        script.code.begin() + completion->a, script.code.end(),
        [index](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::store_local &&
                   instruction.a == index;
        }));
    CHECK(bytecode::verify(module).ok());

    const auto const_compilation = compile_source(R"TS(
        let step = 0;
        for (const stable = 9; step < 2; step++) {
            stable;
        }
        step;
    )TS", "for-const-iteration.ts");
    const auto& const_script =
        const_compilation.module->functions[const_compilation.module->entry_function];
    const auto stable = find_local(const_script, "stable");
    CHECK(const_script.locals[stable].kind == bytecode::LocalKind::const_binding);
    CHECK(count_opcode_a(const_script, bytecode::Opcode::activate_lexical,
                         stable) == 1U);
    CHECK(count_opcode_a(const_script, bytecode::Opcode::clone_lexical,
                         stable) == 2U);
    CHECK(bytecode::verify(*const_compilation.module).ok());
}

void test_named_function_self_slot() {
    const auto compilation = compile_source(R"TS(
        const factorial = function inner(n: number): number {
            return n <= 1 ? 1 : n * inner(n - 1);
        };
        factorial(5);
    )TS", "named-self.ts");
    const auto& module = *compilation.module;
    const auto function_index = find_function(module, "inner");
    const auto& function = module.functions[function_index];

    CHECK(function.self_slot != bytecode::invalid_local_index);
    CHECK(function.self_slot < function.locals.size());
    CHECK(function.locals[function.self_slot].kind ==
          bytecode::LocalKind::function_self);
    CHECK(function.locals[function.self_slot].name == "inner");
    CHECK(count_opcode_b(function, bytecode::Opcode::load_local,
                         function.self_slot) >= 1U);
    CHECK(count_opcode_a(function, bytecode::Opcode::initialize_local,
                         function.self_slot) == 0U);
    CHECK(count_opcode_a(function, bytecode::Opcode::store_local,
                         function.self_slot) == 0U);
    CHECK(bytecode::verify(module).ok());
}

void test_exception_region_shapes_and_completion_opcodes() {
    constexpr std::string_view source = R"TS(
        function catchOnly() {
            try { throw 1; } catch (error) { return error; }
        }
        function finallyOnly() {
            try { return 2; } finally { 3; }
        }
        function combined() {
            try { throw 4; } catch (error) { return error; } finally { 5; }
        }
        function breaks() {
            while (true) {
                try { break; } finally { 6; }
            }
            return 7;
        }
    )TS";
    const auto compilation = compile_source(std::string{source}, "regions.ts");
    const auto& module = *compilation.module;
    const auto& catch_only = module.functions[find_function(module, "catchOnly")];
    const auto& finally_only = module.functions[find_function(module, "finallyOnly")];
    const auto& combined = module.functions[find_function(module, "combined")];
    const auto& breaks = module.functions[find_function(module, "breaks")];

    CHECK(catch_only.exception_regions.size() == 1U);
    CHECK(finally_only.exception_regions.size() == 1U);
    CHECK(combined.exception_regions.size() == 1U);
    CHECK(breaks.exception_regions.size() == 1U);
    const auto& catch_region = catch_only.exception_regions.front();
    const auto& finally_region = finally_only.exception_regions.front();
    const auto& combined_region = combined.exception_regions.front();
    const auto& break_region = breaks.exception_regions.front();
    check_exception_region_shape(catch_only, catch_region, true, false);
    check_exception_region_shape(finally_only, finally_region, false, true);
    check_exception_region_shape(combined, combined_region, true, true);
    check_exception_region_shape(breaks, break_region, false, true);

    CHECK(range_contains_opcode(catch_only, catch_region.try_start,
                                catch_region.try_end,
                                bytecode::Opcode::throw_value));
    CHECK(range_contains_opcode(catch_only, catch_region.catch_start,
                                catch_region.catch_end,
                                bytecode::Opcode::load_exception));
    CHECK(range_contains_opcode(catch_only, catch_region.catch_start,
                                catch_region.catch_end,
                                bytecode::Opcode::initialize_local));
    CHECK(range_contains_opcode(finally_only, finally_region.try_start,
                                finally_region.try_end,
                                bytecode::Opcode::return_value));
    CHECK(count_opcode(finally_only, bytecode::Opcode::complete_normal) == 1U);
    CHECK(count_opcode(combined, bytecode::Opcode::complete_normal) == 2U);
    CHECK(count_opcode(breaks, bytecode::Opcode::complete_break) == 1U);
    CHECK(count_opcode(breaks, bytecode::Opcode::end_finally) == 1U);

    for (const auto& function : {&catch_only, &finally_only, &combined, &breaks}) {
        const auto& region = function->exception_regions.front();
        CHECK(region.span.end <= module.source->size());
        CHECK(module.source->slice(region.span).starts_with("try"));
    }
    CHECK(bytecode::verify(module).ok());
}

void test_environment_and_handler_dump_is_deterministic() {
    constexpr std::string_view source = R"TS(
        const worker = function self(value: number) {
            { let local = value; }
            try { return value; } finally { value; }
        };
    )TS";
    const auto first = compile_source(std::string{source}, "metadata-dump.ts");
    const auto second = compile_source(std::string{source}, "metadata-dump.ts");
    CHECK(first.module);
    CHECK(second.module);
    const auto first_dump = first.module->dump();
    CHECK(first_dump == second.module->dump());

    const auto function_index = find_function(*first.module, "self");
    const auto& function = first.module->functions[function_index];
    CHECK(function.exception_regions.size() == 1U);
    const auto& region = function.exception_regions.front();
    check_exception_region_shape(function, region, false, true);
    const auto local = find_local(function, "local");

    const auto header = "bytecode_module source=\"metadata-dump.ts\" entry=0 functions=2\n";
    CHECK(first_dump.starts_with(header));
    CHECK(first_dump.find("function f" + std::to_string(function_index) +
                          " \"self\" flavor=ordinary_constructor "
                          "constructor_kind=base parent=f0 span=") !=
          std::string::npos);
    CHECK(first_dump.find(" self=l" + std::to_string(function.self_slot) +
                          " registers=") != std::string::npos);
    CHECK(first_dump.find("  l" + std::to_string(function.self_slot) +
                          " = function_self \"self\"\n") != std::string::npos);
    CHECK(first_dump.find("  l" + std::to_string(local) +
                          " = let \"local\"\n") != std::string::npos);

    const auto region_line =
        "  region0 try=[" + std::to_string(region.try_start) + ',' +
        std::to_string(region.try_end) + ") catch=none finally=[" +
        std::to_string(region.finally_start) + ',' +
        std::to_string(region.finally_end) + ") span=[" +
        std::to_string(region.span.begin) + ',' + std::to_string(region.span.end) +
        ")\n";
    CHECK(first_dump.find(region_line) != std::string::npos);
    CHECK(first_dump.find("activate_lexical l" + std::to_string(local)) !=
          std::string::npos);
    CHECK(first_dump.find("initialize_local l" + std::to_string(local) + ", r") !=
          std::string::npos);
    CHECK(first_dump.find("complete_normal @") != std::string::npos);
    CHECK(first_dump.find("end_finally") != std::string::npos);
    CHECK(bytecode::verify(*first.module).ok());
}

void test_object_and_array_literal_bytecode_is_ordered() {
    constexpr std::string_view source = R"TS(
        const key = "computed";
        const object = {
            value: 10,
            "value": 20,
            3: 30,
            [key]: 40,
            key
        };
        const values = [1, , undefined, 4];
        object;
    )TS";

    const auto first = compile_source(std::string{source}, "object-array-dump.ts");
    const auto second = compile_source(std::string{source}, "object-array-dump.ts");
    CHECK(first.module);
    CHECK(second.module);
    CHECK(first.module->dump() == second.module->dump());

    const auto& script = first.module->functions[0];
    const auto objects = opcode_positions(script, bytecode::Opcode::new_object);
    const auto arrays = opcode_positions(script, bytecode::Opcode::new_array);
    const auto static_definitions =
        opcode_positions(script, bytecode::Opcode::define_property);
    const auto computed_definitions =
        opcode_positions(script, bytecode::Opcode::define_computed_property);
    const auto key_conversions =
        opcode_positions(script, bytecode::Opcode::to_property_key);
    const auto elements =
        opcode_positions(script, bytecode::Opcode::define_array_element);

    CHECK(objects.size() == 1U);
    CHECK(arrays.size() == 1U);
    CHECK(static_definitions.size() == 4U);
    CHECK(computed_definitions.size() == 1U);
    CHECK(key_conversions.size() == 1U);
    CHECK(elements.size() == 3U);

    const auto& new_object = script.code[objects[0]];
    CHECK(new_object.b == 5U);
    for (const auto position : static_definitions) {
        CHECK(script.code[position].a == new_object.a);
    }
    CHECK(script.code[computed_definitions[0]].a == new_object.a);

    CHECK(string_constant(script, script.code[static_definitions[0]].b) == "value");
    CHECK(string_constant(script, script.code[static_definitions[1]].b) == "value");
    CHECK(string_constant(script, script.code[static_definitions[2]].b) == "3");
    CHECK(string_constant(script, script.code[static_definitions[3]].b) == "key");
    CHECK(number_loaded_into(script, script.code[static_definitions[0]].c) == 10.0);
    CHECK(number_loaded_into(script, script.code[static_definitions[1]].c) == 20.0);
    CHECK(number_loaded_into(script, script.code[static_definitions[2]].c) == 30.0);

    const auto computed = computed_definitions[0];
    const auto converted_key = key_conversions[0];
    const auto& computed_instruction = script.code[computed];
    const auto computed_value = register_writer(script, computed_instruction.c);
    CHECK(static_definitions[0] < static_definitions[1]);
    CHECK(static_definitions[1] < static_definitions[2]);
    CHECK(static_definitions[2] < converted_key);
    CHECK(converted_key < computed_value);
    CHECK(computed_value < computed);
    CHECK(computed < static_definitions[3]);
    CHECK(script.code[converted_key].a == computed_instruction.b);
    CHECK(number_loaded_into(script, computed_instruction.c) == 40.0);

    const auto& new_array = script.code[arrays[0]];
    CHECK(new_array.b == 4U);
    CHECK(script.code[elements[0]].a == new_array.a);
    CHECK(script.code[elements[1]].a == new_array.a);
    CHECK(script.code[elements[2]].a == new_array.a);
    CHECK(script.code[elements[0]].b == 0U);
    CHECK(script.code[elements[1]].b == 2U);
    CHECK(script.code[elements[2]].b == 3U);
    CHECK(elements[0] < elements[1]);
    CHECK(elements[1] < elements[2]);
    CHECK(script.code[register_writer(script, script.code[elements[1]].c)].opcode ==
          bytecode::Opcode::load_undefined);

    const auto dump = first.module->dump();
    CHECK(dump.find("new_object r" + std::to_string(new_object.a) +
                    ", properties=5") != std::string::npos);
    std::size_t dump_cursor = 0;
    for (const auto position : {static_definitions[0], static_definitions[1],
                                static_definitions[2]}) {
        const auto& definition = script.code[position];
        const auto fragment =
            "define_property r" + std::to_string(definition.a) + ", key=k" +
            std::to_string(definition.b) + ", r" + std::to_string(definition.c);
        dump_cursor = dump.find(fragment, dump_cursor);
        CHECK(dump_cursor != std::string::npos);
        dump_cursor += fragment.size();
    }
    const auto computed_fragment =
        "define_computed_property r" + std::to_string(computed_instruction.a) +
        ", key=r" + std::to_string(computed_instruction.b) + ", r" +
        std::to_string(computed_instruction.c);
    dump_cursor = dump.find(computed_fragment, dump_cursor);
    CHECK(dump_cursor != std::string::npos);
    const auto& shorthand = script.code[static_definitions[3]];
    const auto shorthand_fragment =
        "define_property r" + std::to_string(shorthand.a) + ", key=k" +
        std::to_string(shorthand.b) + ", r" + std::to_string(shorthand.c);
    CHECK(dump.find(shorthand_fragment, dump_cursor + computed_fragment.size()) !=
          std::string::npos);

    CHECK(dump.find("new_array r" + std::to_string(new_array.a) + ", length=4") !=
          std::string::npos);
    CHECK(dump.find("define_array_element r" + std::to_string(new_array.a) +
                    ", index=0") != std::string::npos);
    CHECK(dump.find("define_array_element r" + std::to_string(new_array.a) +
                    ", index=1") == std::string::npos);
    CHECK(dump.find("define_array_element r" + std::to_string(new_array.a) +
                    ", index=2") != std::string::npos);
    CHECK(dump.find("define_array_element r" + std::to_string(new_array.a) +
                    ", index=3") != std::string::npos);
    CHECK(bytecode::verify(*first.module).ok());
}

void test_object_reference_dump_golden() {
    constexpr std::string_view source = R"TS(const key = "read";
const object = {
    value: 1,
    [key]: function () { return this.value; }
};
const values = [object, , undefined];
values[0][key]();
)TS";
    const auto compilation =
        compile_source(std::string{source}, "object-reference-golden.ts");
    CHECK(compilation.module);
    constexpr std::string_view expected = R"DUMP(bytecode_module source="object-reference-golden.ts" entry=0 functions=2
function f0 "<script>" flavor=script constructor_kind=none parent=invalid span=[0,156) params=[] locals=3 self=none registers=19
  l0 = const "key"
  l1 = const "object"
  l2 = const "values"
  k0 = string "read"
  k1 = string "value"
  k2 = number 1
  k3 = number 0
  0000  [0,156)  load_undefined r0
  0001  [12,18)  load_constant r1, k0
  0002  [6,18)  initialize_local l0, r1
  0003  [35,98)  new_object r2, properties=2
  0004  [48,49)  load_constant r3, k2
  0005  [41,49)  define_property r2, key=k1, r3
  0006  [56,59)  load_local r4, l0
  0007  [55,60)  to_property_key r5, r4
  0008  [62,96)  make_closure r6, f1
  0009  [55,96)  define_computed_property r2, key=r5, r6
  0010  [26,98)  initialize_local l1, r2
  0011  [115,136)  new_array r7, length=3
  0012  [116,122)  load_local r8, l1
  0013  [116,122)  define_array_element r7, index=0, r8
  0014  [126,135)  load_undefined r9
  0015  [126,135)  define_array_element r7, index=2, r9
  0016  [106,136)  initialize_local l2, r7
  0017  [138,144)  load_local r10, l2
  0018  [145,146)  load_constant r11, k3
  0019  [145,146)  to_property_key r12, r11
  0020  [138,147)  get_computed_property r13, r10, key=r12
  0021  [148,151)  load_local r14, l0
  0022  [148,151)  to_property_key r15, r14
  0023  [138,152)  get_computed_property r16, r13, key=r15
  0024  [138,154)  move r17, r13
  0025  [138,154)  call_with_receiver r18, r16, receiver=r17, arguments=0
  0026  [138,155)  move r0, r18
  0027  [0,156)  return_value r0
function f1 "<anonymous>" flavor=ordinary_constructor constructor_kind=base parent=f0 span=[62,96) params=[] locals=0 self=none registers=3
  k0 = string "value"
  0000  [83,87)  load_this r0
  0001  [83,93)  get_property r1, r0, key=k0
  0002  [76,94)  return_value r1
  0003  [62,96)  load_undefined r2
  0004  [62,96)  return_value r2
)DUMP";
    CHECK(compilation.module->dump() == expected);
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_member_and_computed_reference_bytecode() {
    constexpr std::string_view source = R"TS(
        const key = "value";
        const object = { value: 1 };
        object.value;
        object[key];
        object.value = 2;
        object[key] = 3;
    )TS";
    const auto compilation = compile_source(std::string{source}, "references.ts");
    CHECK(compilation.module);
    const auto& script = compilation.module->functions[0];

    const auto static_gets =
        opcode_positions(script, bytecode::Opcode::get_property);
    const auto computed_gets =
        opcode_positions(script, bytecode::Opcode::get_computed_property);
    const auto static_sets =
        opcode_positions(script, bytecode::Opcode::set_property);
    const auto computed_sets =
        opcode_positions(script, bytecode::Opcode::set_computed_property);
    const auto conversions =
        opcode_positions(script, bytecode::Opcode::to_property_key);

    CHECK(static_gets.size() == 1U);
    CHECK(computed_gets.size() == 1U);
    CHECK(static_sets.size() == 1U);
    CHECK(computed_sets.size() == 1U);
    CHECK(conversions.size() == 2U);
    CHECK(string_constant(script, script.code[static_gets[0]].c) == "value");
    CHECK(string_constant(script, script.code[static_sets[0]].b) == "value");
    CHECK(conversions[0] < computed_gets[0]);
    CHECK(script.code[conversions[0]].a == script.code[computed_gets[0]].c);
    CHECK(computed_gets[0] < conversions[1]);
    CHECK(conversions[1] < computed_sets[0]);
    CHECK(script.code[conversions[1]].a == script.code[computed_sets[0]].b);
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_property_compound_and_update_evaluate_references_once() {
    constexpr std::string_view source = R"TS(
        function base() { return target; }
        function key() { return "value"; }
        const target = { value: 40 };
        base()[key()] += 2;
        base()[key()]++;
        ++base()[key()];
        base()[key()] &&= 3;
        base()[key()] ||= 4;
        base()[key()] ??= 5;
    )TS";
    const auto compilation = compile_source(std::string{source}, "evaluate-once.ts");
    CHECK(compilation.module);
    const auto& script = compilation.module->functions[0];
    const auto base = find_local(script, "base");
    const auto key = find_local(script, "key");
    const auto gets =
        opcode_positions(script, bytecode::Opcode::get_computed_property);
    const auto sets =
        opcode_positions(script, bytecode::Opcode::set_computed_property);

    CHECK(count_opcode(script, bytecode::Opcode::call) == 12U);
    CHECK(count_opcode_b(script, bytecode::Opcode::load_local, base) == 6U);
    CHECK(count_opcode_b(script, bytecode::Opcode::load_local, key) == 6U);
    CHECK(count_opcode(script, bytecode::Opcode::to_property_key) == 6U);
    CHECK(gets.size() == 6U);
    CHECK(sets.size() == 6U);
    for (std::size_t index = 0; index < gets.size(); ++index) {
        const auto& get = script.code[gets[index]];
        const auto& set = script.code[sets[index]];
        CHECK(gets[index] < sets[index]);
        CHECK(get.b == set.a);
        CHECK(get.c == set.b);
        if (index + 1U < gets.size()) {
            CHECK(sets[index] < gets[index + 1U]);
        }
    }
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_receiver_calls_and_this_bytecode() {
    constexpr std::string_view source = R"TS(
        const object = {
            value: 42,
            read: function () { return this.value; }
        };
        object.read();
        object["read"](1);
    )TS";
    const auto compilation = compile_source(std::string{source}, "receiver-call.ts");
    CHECK(compilation.module);
    CHECK(compilation.module->functions.size() == 2U);
    const auto& script = compilation.module->functions[0];
    const auto calls =
        opcode_positions(script, bytecode::Opcode::call_with_receiver);
    CHECK(calls.size() == 2U);
    CHECK(count_opcode(script, bytecode::Opcode::call) == 0U);
    CHECK(script.code[calls[0]].d == 0U);
    CHECK(script.code[calls[1]].d == 1U);

    for (const auto call_position : calls) {
        const auto& call = script.code[call_position];
        CHECK(static_cast<std::uint64_t>(call.c) + call.d <
              script.register_count);
        const auto callee_writer = register_writer(script, call.b);
        const auto& get = script.code[callee_writer];
        CHECK(get.opcode == bytecode::Opcode::get_property ||
              get.opcode == bytecode::Opcode::get_computed_property);
        const auto layout_size = static_cast<std::size_t>(call.d) + 1U;
        CHECK(call_position >= layout_size);
        const auto& receiver_move = script.code[call_position - layout_size];
        CHECK(receiver_move.opcode == bytecode::Opcode::move);
        CHECK(receiver_move.a == call.c);
        CHECK(receiver_move.b == get.b);
        for (std::uint32_t argument = 0; argument < call.d; ++argument) {
            const auto& argument_move =
                script.code[call_position - static_cast<std::size_t>(call.d) +
                            argument];
            CHECK(argument_move.opcode == bytecode::Opcode::move);
            CHECK(argument_move.a == call.c + argument + 1U);
        }
    }
    CHECK(script.code[register_writer(script, script.code[calls[0]].b)].opcode ==
          bytecode::Opcode::get_property);
    CHECK(script.code[register_writer(script, script.code[calls[1]].b)].opcode ==
          bytecode::Opcode::get_computed_property);

    const auto& method = compilation.module->functions[1];
    const auto this_loads = opcode_positions(method, bytecode::Opcode::load_this);
    const auto property_reads =
        opcode_positions(method, bytecode::Opcode::get_property);
    CHECK(this_loads.size() == 1U);
    CHECK(property_reads.size() == 1U);
    CHECK(method.code[this_loads[0]].a == method.code[property_reads[0]].b);
    CHECK(string_constant(method, method.code[property_reads[0]].c) == "value");
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_construct_and_instanceof_layout_order_and_spans() {
    const std::string source =
        "function Box(value) { this.value = value; }\n"
        "function constructor() { return Box; }\n"
        "function argument(value) { return value; }\n"
        "const first = new (constructor())(argument(1), argument(2));\n"
        "const second = new Box;\n"
        "const registry = { Box: Box };\n"
        "const third = new registry.Box(3);\n"
        "first instanceof Box;";
    const auto compilation = compile_source(source, "construct-layout.ts");
    const auto& script = compilation.module->functions[0];
    const auto constructs = opcode_positions(script, bytecode::Opcode::construct);
    const auto instances = opcode_positions(script, bytecode::Opcode::instance_of);
    CHECK(constructs.size() == 3U);
    CHECK(instances.size() == 1U);

    const auto& ordered = script.code[constructs[0]];
    CHECK(ordered.d == 2U);
    CHECK(ordered.c != 0U);
    CHECK(constructs[0] >= 2U);
    for (std::uint32_t offset = 0; offset < ordered.d; ++offset) {
        const auto& move = script.code[constructs[0] - ordered.d + offset];
        CHECK(move.opcode == bytecode::Opcode::move);
        CHECK(move.a == ordered.c + offset);
    }
    const auto constructor_writer = register_writer(script, ordered.b);
    CHECK(script.code[constructor_writer].opcode == bytecode::Opcode::call);
    CHECK(constructor_writer < constructs[0] - ordered.d);
    for (std::uint32_t offset = 0; offset < ordered.d; ++offset) {
        const auto argument_writer = register_writer(
            script, script.code[constructs[0] - ordered.d + offset].b);
        CHECK(script.code[argument_writer].opcode == bytecode::Opcode::call);
        CHECK(constructor_writer < argument_writer);
        if (offset != 0U) {
            const auto previous_writer = register_writer(
                script, script.code[constructs[0] - ordered.d + offset - 1U].b);
            CHECK(previous_writer < argument_writer);
        }
    }

    const auto ordered_begin = source.find("new (constructor())");
    const auto ordered_end = source.find(';', ordered_begin);
    CHECK(ordered.span.begin == ordered_begin);
    CHECK(ordered.span.end == ordered_end);

    const auto& without_arguments = script.code[constructs[1]];
    CHECK(without_arguments.c == 0U);
    CHECK(without_arguments.d == 0U);

    const auto& member_construct = script.code[constructs[2]];
    CHECK(script.code[register_writer(script, member_construct.b)].opcode ==
          bytecode::Opcode::get_property);
    CHECK(count_opcode(script, bytecode::Opcode::call_with_receiver) == 0U);

    const auto& instance = script.code[instances[0]];
    const auto instance_begin = source.find("first instanceof Box");
    const auto instance_end = source.find(';', instance_begin);
    CHECK(instance.span.begin == instance_begin);
    CHECK(instance.span.end == instance_end);
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_construct_and_instanceof_dump_golden() {
    const std::string source =
        "function Box(value) { this.value = value; }\n"
        "const box = new Box<number>(42);\n"
        "box instanceof Box;";
    const auto compilation = compile_source(source, "construct-golden.ts");
    constexpr std::string_view expected = R"DUMP(bytecode_module source="construct-golden.ts" entry=0 functions=2
function f0 "<script>" flavor=script constructor_kind=none parent=invalid span=[0,96) params=[] locals=2 self=none registers=9
  l0 = function "Box"
  l1 = const "box"
  k0 = number 42
  0000  [0,96)  load_undefined r0
  0001  [0,43)  make_closure r1, f1
  0002  [0,43)  store_local l0, r1
  0003  [60,63)  load_local r2, l0
  0004  [72,74)  load_constant r3, k0
  0005  [56,75)  move r4, r3
  0006  [56,75)  construct destination=r5, constructor=r2, argument_base=r4, argument_count=1
  0007  [50,75)  initialize_local l1, r5
  0008  [77,80)  load_local r6, l1
  0009  [92,95)  load_local r7, l0
  0010  [77,95)  instance_of destination=r8, value=r6, constructor=r7
  0011  [77,96)  move r0, r8
  0012  [0,96)  return_value r0
function f1 "Box" flavor=ordinary_constructor constructor_kind=base parent=f0 span=[0,43) params=[l0] locals=1 self=none registers=4
  l0 = parameter "value"
  k0 = string "value"
  0000  [13,18)  prepare_parameter l0
  0001  [13,18)  load_parameter_value r0, l0
  0002  [13,18)  initialize_local l0, r0
  0003  [22,26)  load_this r1
  0004  [35,40)  load_local r2, l0
  0005  [22,40)  set_property r1, key=k0, r2
  0006  [0,43)  load_undefined r3
  0007  [0,43)  return_value r3
)DUMP";
    CHECK(compilation.module->dump() == expected);
    const auto second = compile_source(source, "construct-golden.ts");
    CHECK(second.module->dump() == expected);
}

void test_instanceof_evaluates_operands_once_left_to_right() {
    const std::string source =
        "function Box() {}\n"
        "function left() { return {}; }\n"
        "function right() { return Box; }\n"
        "left() instanceof right();";
    const auto compilation = compile_source(source, "instance-order.ts");
    const auto& script = compilation.module->functions[0];
    const auto instances = opcode_positions(script, bytecode::Opcode::instance_of);
    CHECK(instances.size() == 1U);
    const auto instance_position = instances.front();
    const auto& instance = script.code[instance_position];
    const auto left_writer = register_writer(script, instance.b);
    const auto right_writer = register_writer(script, instance.c);
    CHECK(script.code[left_writer].opcode == bytecode::Opcode::call);
    CHECK(script.code[right_writer].opcode == bytecode::Opcode::call);
    CHECK(left_writer < right_writer);
    CHECK(right_writer < instance_position);
    CHECK(count_opcode(script, bytecode::Opcode::call) == 2U);
    const auto expression_begin = source.find("left() instanceof right()");
    const auto expression_end = source.find(';', expression_begin);
    CHECK(instance.span.begin == expression_begin);
    CHECK(instance.span.end == expression_end);
    CHECK(bytecode::verify(*compilation.module).ok());
}

void test_base_class_instruction_sequence_and_metadata() {
    const std::string source =
        "class Box {\n"
        "  constructor(value: number = 0) { this.value = value; }\n"
        "  read() { return this.value; }\n"
        "  static create(value: number) { return new Box<number>(value); }\n"
        "}\n"
        "Box;";
    const auto compilation = compile_source(source, "class-sequence.ts");
    const auto& module = *compilation.module;
    const auto& script = module.functions[module.entry_function];
    const auto constructor_index = find_function(module, "Box");
    const auto read_index = find_function(module, "read");
    const auto create_index = find_function(module, "create");
    const auto& constructor = module.functions[constructor_index];
    const auto& read = module.functions[read_index];
    const auto& create = module.functions[create_index];

    CHECK(constructor.flavor == bytecode::FunctionFlavor::class_constructor);
    CHECK(constructor.constructor_kind == bytecode::ConstructorKind::base);
    CHECK(!constructor.synthetic_default_constructor);
    CHECK(read.flavor == bytecode::FunctionFlavor::method);
    CHECK(read.constructor_kind == bytecode::ConstructorKind::none);
    CHECK(create.flavor == bytecode::FunctionFlavor::method);
    CHECK(create.constructor_kind == bytecode::ConstructorKind::none);
    CHECK(constructor.parent_function == module.entry_function);
    CHECK(read.parent_function == module.entry_function);
    CHECK(create.parent_function == module.entry_function);

    const auto find_instruction = [&script](const auto predicate) {
        const auto found = std::find_if(script.code.begin(), script.code.end(),
                                        predicate);
        CHECK(found != script.code.end());
        return static_cast<std::size_t>(found - script.code.begin());
    };
    const auto make_class = find_instruction(
        [constructor_index](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::make_class_constructor &&
                   instruction.b == constructor_index;
        });
    const auto& class_instruction = script.code[make_class];
    const auto class_begin = source.find("class Box");
    const auto class_end = source.find("\nBox;");
    CHECK(class_instruction.span.begin == class_begin);
    CHECK(class_instruction.span.end == class_end);

    const auto get_prototype = find_instruction(
        [&script, &class_instruction](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::get_property &&
                   instruction.b == class_instruction.a &&
                   string_constant(script, instruction.c) == "prototype";
        });
    const auto prototype = script.code[get_prototype].a;
    const auto make_read = find_instruction(
        [read_index, prototype](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::make_method &&
                   instruction.b == read_index && instruction.c == prototype;
        });
    const auto read_closure = script.code[make_read].a;
    const auto define_read = find_instruction(
        [&script, prototype, read_closure](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::define_property &&
                   instruction.a == prototype && instruction.c == read_closure &&
                   string_constant(script, instruction.b) == "read";
        });
    const auto make_create = find_instruction(
        [create_index, &class_instruction](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::make_method &&
                   instruction.b == create_index &&
                   instruction.c == class_instruction.a;
        });
    const auto create_closure = script.code[make_create].a;
    const auto define_create = find_instruction(
        [&script, &class_instruction,
         create_closure](const bytecode::Instruction& instruction) {
            return instruction.opcode == bytecode::Opcode::define_property &&
                   instruction.a == class_instruction.a &&
                   instruction.c == create_closure &&
                   string_constant(script, instruction.b) == "create";
        });
    const auto outer_local = std::find_if(
        script.locals.begin(), script.locals.end(),
        [](const bytecode::LocalDescriptor& descriptor) {
            return descriptor.name == "Box" &&
                   descriptor.kind == bytecode::LocalKind::class_binding;
        });
    CHECK(outer_local != script.locals.end());
    const auto box_local = static_cast<bytecode::LocalIndex>(
        outer_local - script.locals.begin());
    const auto initialize_outer = first_opcode_a(
        script, bytecode::Opcode::initialize_local, box_local);

    CHECK(make_class < get_prototype);
    CHECK(get_prototype < make_read);
    CHECK(make_read < define_read);
    CHECK(define_read < make_create);
    CHECK(make_create < define_create);
    CHECK(define_create < initialize_outer);
    CHECK(script.code[make_read].span == script.code[define_read].span);
    CHECK(script.code[make_create].span == script.code[define_create].span);
    CHECK(script.code[make_read].span.begin >= class_instruction.span.begin);
    CHECK(script.code[make_create].span.end <= class_instruction.span.end);
    CHECK(bytecode::verify(module).ok());
}

void test_default_class_constructor_metadata_and_dump() {
    const std::string source = "class Empty {}\nEmpty;";
    const auto first = compile_source(source, "class-default.ts");
    const auto second = compile_source(source, "class-default.ts");
    const auto& module = *first.module;
    const auto constructor_index = find_function(module, "Empty");
    const auto& constructor = module.functions[constructor_index];

    CHECK(constructor.flavor == bytecode::FunctionFlavor::class_constructor);
    CHECK(constructor.constructor_kind == bytecode::ConstructorKind::base);
    CHECK(constructor.synthetic_default_constructor);
    CHECK(constructor.parameter_slots.empty());
    CHECK(constructor.local_count == 0U);
    CHECK(constructor.register_count == 1U);
    CHECK(constructor.code.size() == 2U);
    CHECK(constructor.code[0].opcode == bytecode::Opcode::load_undefined);
    CHECK(constructor.code[0].a == 0U);
    CHECK(constructor.code[1].opcode == bytecode::Opcode::return_value);
    CHECK(constructor.code[1].a == 0U);
    CHECK(constructor.code[0].span == constructor.span);
    CHECK(constructor.code[1].span == constructor.span);
    CHECK(bytecode::verify(module).ok());

    const auto dump = module.dump();
    constexpr std::string_view expected = R"DUMP(bytecode_module source="class-default.ts" entry=0 functions=2
function f0 "<script>" flavor=script constructor_kind=none parent=invalid span=[0,21) params=[] locals=2 self=none registers=4
  l0 = class "Empty"
  l1 = class_self "Empty"
  k0 = string "prototype"
  0000  [0,21)  load_undefined r0
  0001  [0,14)  activate_lexical l1
  0002  [0,14)  make_class_constructor r1, f1
  0003  [0,14)  get_property r2, r1, key=k0
  0004  [0,14)  initialize_local l1, r1
  0005  [0,14)  initialize_local l0, r1
  0006  [15,20)  load_local r3, l0
  0007  [15,21)  move r0, r3
  0008  [0,21)  return_value r0
function f1 "Empty" flavor=class_constructor constructor_kind=base synthetic_default_constructor parent=f0 span=[0,14) params=[] locals=0 self=none registers=1
  0000  [0,14)  load_undefined r0
  0001  [0,14)  return_value r0
)DUMP";
    CHECK(dump == expected);
    CHECK(dump == second.module->dump());
    CHECK(dump.find("flavor=class_constructor constructor_kind=base "
                    "synthetic_default_constructor") !=
          std::string::npos);
    CHECK(dump.find("make_class_constructor r") != std::string::npos);
    CHECK(dump.find("get_property r") != std::string::npos);
}

void test_class_method_dump_and_source_spans() {
    const std::string source =
        "class Box {\n"
        "  read() {}\n"
        "  static create() {}\n"
        "}\n";
    const auto first = compile_source(source, "class-dump.ts");
    const auto second = compile_source(source, "class-dump.ts");
    const auto& module = *first.module;
    const auto& script = module.functions[module.entry_function];
    const auto dump = module.dump();
    const auto method_instructions =
        opcode_positions(script, bytecode::Opcode::make_method);

    CHECK(method_instructions.size() == 2U);
    CHECK(dump == second.module->dump());
    CHECK(dump.find("flavor=class_constructor") != std::string::npos);
    CHECK(dump.find("flavor=method") != std::string::npos);
    CHECK(dump.find("make_method r") != std::string::npos);
    CHECK(dump.find("home=r") != std::string::npos);
    for (const auto instruction_index : method_instructions) {
        const auto& instruction = script.code[instruction_index];
        CHECK(instruction.span.begin < instruction.span.end);
        CHECK(instruction.span.end <= source.size());
        CHECK(script.code[instruction_index + 1U].opcode ==
              bytecode::Opcode::define_property);
        CHECK(script.code[instruction_index + 1U].span == instruction.span);
    }
}

void test_derived_class_heritage_order_metadata_and_publication() {
    const std::string source =
        "class Base {}\n"
        "function selectBase() { return Base; }\n"
        "class Derived extends selectBase() {\n"
        "  read() { return super.value; }\n"
        "  static kind() { return super.kind(); }\n"
        "}\n"
        "Derived;";
    const auto first = compile_source(source, "derived-order.ts");
    const auto second = compile_source(source, "derived-order.ts");
    const auto& module = *first.module;
    const auto& script = module.functions[module.entry_function];
    const auto derived_index = find_function(module, "Derived");
    const auto read_index = find_function(module, "read");
    const auto kind_index = find_function(module, "kind");
    const auto& derived = module.functions[derived_index];

    CHECK(module.functions[module.entry_function].constructor_kind ==
          bytecode::ConstructorKind::none);
    CHECK(derived.flavor == bytecode::FunctionFlavor::class_constructor);
    CHECK(derived.constructor_kind == bytecode::ConstructorKind::derived);
    CHECK(derived.synthetic_default_constructor);
    CHECK(module.functions[read_index].constructor_kind ==
          bytecode::ConstructorKind::none);
    CHECK(module.functions[kind_index].constructor_kind ==
          bytecode::ConstructorKind::none);

    const auto make_positions =
        opcode_positions(script, bytecode::Opcode::make_derived_class_constructor);
    CHECK(make_positions.size() == 1U);
    const auto make_derived = make_positions.front();
    const auto& make = script.code[make_derived];
    CHECK(make.b == derived_index);
    const auto heritage_writer = register_writer(script, make.c);
    CHECK(script.code[heritage_writer].opcode == bytecode::Opcode::call);
    CHECK(heritage_writer < make_derived);
    CHECK(count_opcode(script, bytecode::Opcode::call) == 1U);
    CHECK(module.source->slice(make.span) == "selectBase()");

    const auto derived_outer = std::find_if(
        script.locals.begin(), script.locals.end(),
        [](const bytecode::LocalDescriptor& descriptor) {
            return descriptor.name == "Derived" &&
                   descriptor.kind == bytecode::LocalKind::class_binding;
        });
    CHECK(derived_outer != script.locals.end());
    const auto outer_slot = static_cast<bytecode::LocalIndex>(
        derived_outer - script.locals.begin());
    const auto publish_outer = first_opcode_a(
        script, bytecode::Opcode::initialize_local, outer_slot);
    CHECK(make_derived < publish_outer);
    for (const auto define :
         opcode_positions(script, bytecode::Opcode::define_property)) {
        if (define > make_derived) {
            CHECK(define < publish_outer);
        }
    }
    const auto methods = opcode_positions(script, bytecode::Opcode::make_method);
    CHECK(methods.size() == 2U);
    CHECK(methods[0] < methods[1]);
    CHECK(methods[1] < publish_outer);

    CHECK(bytecode::verify(module).ok());
    CHECK(module.dump() == second.module->dump());
    CHECK(module.dump().find("constructor_kind=derived") != std::string::npos);
    CHECK(module.dump().find(
              "make_derived_class_constructor r") != std::string::npos);
    CHECK(module.dump().find("superclass=r") != std::string::npos);
}

void test_explicit_super_arguments_are_ordered_and_contiguous() {
    const std::string source =
        "class Base {}\n"
        "function left() { return 1; }\n"
        "function right() { return 2; }\n"
        "class Derived extends Base {\n"
        "  constructor() { super(left(), right()); }\n"
        "}\n";
    const auto compilation = compile_source(source, "super-arguments.ts");
    const auto& module = *compilation.module;
    const auto derived_index = find_function(module, "Derived");
    const auto& derived = module.functions[derived_index];
    CHECK(derived.constructor_kind == bytecode::ConstructorKind::derived);
    CHECK(!derived.synthetic_default_constructor);

    const auto supers =
        opcode_positions(derived, bytecode::Opcode::super_construct);
    CHECK(supers.size() == 1U);
    const auto super_position = supers.front();
    const auto& super = derived.code[super_position];
    CHECK(super.c == 2U);
    CHECK(super.b + super.c <= derived.register_count);
    const auto first_argument_move = register_writer(derived, super.b);
    const auto second_argument_move = register_writer(derived, super.b + 1U);
    CHECK(derived.code[first_argument_move].opcode == bytecode::Opcode::move);
    CHECK(derived.code[second_argument_move].opcode == bytecode::Opcode::move);
    const auto left_call =
        register_writer(derived, derived.code[first_argument_move].b);
    const auto right_call =
        register_writer(derived, derived.code[second_argument_move].b);
    CHECK(derived.code[left_call].opcode == bytecode::Opcode::call);
    CHECK(derived.code[right_call].opcode == bytecode::Opcode::call);
    CHECK(left_call < right_call);
    CHECK(right_call < first_argument_move);
    CHECK(first_argument_move < second_argument_move);
    CHECK(second_argument_move < super_position);
    CHECK(count_opcode(derived, bytecode::Opcode::call) == 2U);
    CHECK(module.source->slice(super.span) == "super(left(), right())");
    CHECK(bytecode::verify(module).ok());
}

void test_super_property_read_write_and_receiver_calls() {
    const std::string source =
        "class Base {}\n"
        "class Derived extends Base {\n"
        "  constructor() { super(); super.value = 1; super.value += 2; }\n"
        "  read() { return super.value; }\n"
        "  call(value) { return super.method(value); }\n"
        "  computed(key) { super[key] = 3; return super[key](); }\n"
        "  static kind() { return super.kind(); }\n"
        "}\n";
    const auto compilation = compile_source(source, "super-properties.ts");
    const auto& module = *compilation.module;
    const auto& constructor = module.functions[find_function(module, "Derived")];
    const auto& read = module.functions[find_function(module, "read")];
    const auto& call = module.functions[find_function(module, "call")];
    const auto& computed = module.functions[find_function(module, "computed")];
    const auto& kind = module.functions[find_function(module, "kind")];

    CHECK(count_opcode(constructor, bytecode::Opcode::super_construct) == 1U);
    CHECK(count_opcode(constructor, bytecode::Opcode::set_super_property) == 2U);
    CHECK(count_opcode(constructor, bytecode::Opcode::get_super_property) == 1U);
    CHECK(count_opcode(read, bytecode::Opcode::get_super_property) == 1U);
    CHECK(count_opcode(computed,
                       bytecode::Opcode::set_computed_super_property) == 1U);
    CHECK(count_opcode(computed,
                       bytecode::Opcode::get_computed_super_property) == 1U);
    CHECK(count_opcode(computed, bytecode::Opcode::to_property_key) == 2U);

    for (const auto* function : {&call, &computed, &kind}) {
        const auto receiver_calls =
            opcode_positions(*function, bytecode::Opcode::call_with_receiver);
        CHECK(receiver_calls.size() == 1U);
        const auto& receiver_call = function->code[receiver_calls.front()];
        const auto get_writer = register_writer(*function, receiver_call.b);
        CHECK(function->code[get_writer].opcode ==
                  bytecode::Opcode::get_super_property ||
              function->code[get_writer].opcode ==
                  bytecode::Opcode::get_computed_super_property);
        const auto semantic_receiver = function->code[get_writer].b;
        const auto receiver_slot_writer =
            register_writer(*function, receiver_call.c);
        CHECK(function->code[receiver_slot_writer].opcode ==
              bytecode::Opcode::move);
        CHECK(function->code[receiver_slot_writer].b == semantic_receiver);
        CHECK(function->code[register_writer(*function, semantic_receiver)].opcode ==
              bytecode::Opcode::load_this);
        CHECK(get_writer < receiver_slot_writer);
        CHECK(receiver_slot_writer < receiver_calls.front());
    }

    CHECK(bytecode::verify(module).ok());
    const auto dump = module.dump();
    CHECK(dump.find("get_super_property r") != std::string::npos);
    CHECK(dump.find("set_super_property receiver=r") != std::string::npos);
    CHECK(dump.find("get_computed_super_property r") != std::string::npos);
    CHECK(dump.find("set_computed_super_property receiver=r") !=
          std::string::npos);
}

void test_new_target_loads_and_exact_spans() {
    const std::string source =
        "function Ordinary(value = new.target) { return new.target; }\n"
        "class Base {\n"
        "  constructor(value = new.target) { this.value = new.target; }\n"
        "  method() { return new.target; }\n"
        "  static staticMethod() { return new.target; }\n"
        "}\n";
    const auto compilation = compile_source(source, "new-target.ts");
    const auto& module = *compilation.module;
    const auto& ordinary = module.functions[find_function(module, "Ordinary")];
    const auto& base = module.functions[find_function(module, "Base")];
    const auto& method = module.functions[find_function(module, "method")];
    const auto& static_method =
        module.functions[find_function(module, "staticMethod")];

    CHECK(ordinary.constructor_kind == bytecode::ConstructorKind::base);
    CHECK(base.constructor_kind == bytecode::ConstructorKind::base);
    CHECK(method.constructor_kind == bytecode::ConstructorKind::none);
    CHECK(static_method.constructor_kind == bytecode::ConstructorKind::none);
    CHECK(count_opcode(ordinary, bytecode::Opcode::load_new_target) == 2U);
    CHECK(count_opcode(base, bytecode::Opcode::load_new_target) == 2U);
    CHECK(count_opcode(method, bytecode::Opcode::load_new_target) == 1U);
    CHECK(count_opcode(static_method, bytecode::Opcode::load_new_target) == 1U);
    for (const auto* function : {&ordinary, &base, &method, &static_method}) {
        for (const auto position :
             opcode_positions(*function, bytecode::Opcode::load_new_target)) {
            CHECK(module.source->slice(function->code[position].span) ==
                  "new.target");
        }
    }
    CHECK(count_opcode(module.functions[module.entry_function],
                       bytecode::Opcode::load_new_target) == 0U);
    CHECK(bytecode::verify(module).ok());
    CHECK(module.dump().find("load_new_target r") != std::string::npos);
}

void test_default_derived_constructor_canonical_dump() {
    const std::string source =
        "class Base {}\n"
        "class Derived extends Base {}\n"
        "Derived;";
    const auto first = compile_source(source, "derived-default.ts");
    const auto second = compile_source(source, "derived-default.ts");
    const auto& module = *first.module;
    const auto& base = module.functions[find_function(module, "Base")];
    const auto& derived = module.functions[find_function(module, "Derived")];

    CHECK(base.constructor_kind == bytecode::ConstructorKind::base);
    CHECK(base.synthetic_default_constructor);
    CHECK(base.code.size() == 2U);
    CHECK(base.code[0].opcode == bytecode::Opcode::load_undefined);
    CHECK(derived.flavor == bytecode::FunctionFlavor::class_constructor);
    CHECK(derived.constructor_kind == bytecode::ConstructorKind::derived);
    CHECK(derived.synthetic_default_constructor);
    CHECK(derived.parameter_slots.empty());
    CHECK(derived.local_count == 0U);
    CHECK(derived.captures.empty());
    CHECK(derived.constants.empty());
    CHECK(derived.exception_regions.empty());
    CHECK(derived.register_count == 1U);
    CHECK(derived.code.size() == 2U);
    CHECK(derived.code[0].opcode ==
          bytecode::Opcode::super_construct_forward);
    CHECK(derived.code[0].a == 0U);
    CHECK(derived.code[0].b == 0U);
    CHECK(derived.code[0].c == 0U);
    CHECK(derived.code[0].d == 0U);
    CHECK(derived.code[1].opcode == bytecode::Opcode::return_value);
    CHECK(derived.code[1].a == 0U);
    CHECK(derived.code[0].span == derived.span);
    CHECK(derived.code[1].span == derived.span);
    CHECK(bytecode::verify(module).ok());

    const auto dump = module.dump();
    CHECK(dump == second.module->dump());
    CHECK(dump.find("flavor=class_constructor constructor_kind=derived "
                    "synthetic_default_constructor") != std::string::npos);
    CHECK(dump.find("super_construct_forward destination=r0") !=
          std::string::npos);
    CHECK(dump.find("make_derived_class_constructor r") != std::string::npos);
}

void test_class_element_limit_diagnostic() {
    constexpr std::string_view source = "class Limited { method() {} }";
    bytecode::CompileOptions options;
    options.maximum_class_elements = 1;
    const auto result = compile_source_with_options(std::string(source), options,
                                                    "class-limit.ts");

    CHECK(result.has_errors());
    CHECK(!result.module);
    CHECK(result.diagnostics.size() == 1U);
    CHECK(result.diagnostics[0].code ==
          frontend::DiagnosticCode::bytecode_generation_failed);
    CHECK(result.diagnostics[0].message == "class element limit exceeded");
    CHECK(result.diagnostics[0].span.begin == 0U);
    CHECK(result.diagnostics[0].span.end == source.size());
}

void run_test(const std::string_view name, void (*const test)()) {
    test();
    std::cout << "[pass] " << name << '\n';
}

} // namespace

int main() {
    try {
        run_test("function_add_call_and_deterministic_dump",
                 test_function_add_call_and_deterministic_dump);
        run_test("short_circuit_and_conditional_emit_branches",
                 test_short_circuit_and_conditional_emit_branches);
        run_test("type_assertions_are_runtime_identity",
                 test_type_assertions_are_runtime_identity);
        run_test("constants_and_instruction_source_spans",
                 test_constants_and_instruction_source_spans);
        run_test("closure_capture_descriptors",
                 test_closure_capture_descriptors);
        run_test("lexical_initialization_and_store_opcodes",
                 test_lexical_initialization_and_store_opcodes);
        run_test("block_activation_bytecode", test_block_activation_bytecode);
        run_test("for_iteration_clone_and_continue_completion",
                 test_for_iteration_clone_and_continue_completion);
        run_test("named_function_self_slot", test_named_function_self_slot);
        run_test("exception_region_shapes_and_completion_opcodes",
                 test_exception_region_shapes_and_completion_opcodes);
        run_test("environment_and_handler_dump_is_deterministic",
                 test_environment_and_handler_dump_is_deterministic);
        run_test("object_and_array_literal_bytecode_is_ordered",
                 test_object_and_array_literal_bytecode_is_ordered);
        run_test("object_reference_dump_golden",
                 test_object_reference_dump_golden);
        run_test("member_and_computed_reference_bytecode",
                 test_member_and_computed_reference_bytecode);
        run_test("property_compound_and_update_evaluate_references_once",
                 test_property_compound_and_update_evaluate_references_once);
        run_test("receiver_calls_and_this_bytecode",
                 test_receiver_calls_and_this_bytecode);
        run_test("construct_and_instanceof_layout_order_and_spans",
                 test_construct_and_instanceof_layout_order_and_spans);
        run_test("construct_and_instanceof_dump_golden",
                 test_construct_and_instanceof_dump_golden);
        run_test("instanceof_evaluates_operands_once_left_to_right",
                 test_instanceof_evaluates_operands_once_left_to_right);
        run_test("base_class_instruction_sequence_and_metadata",
                 test_base_class_instruction_sequence_and_metadata);
        run_test("default_class_constructor_metadata_and_dump",
                 test_default_class_constructor_metadata_and_dump);
        run_test("class_method_dump_and_source_spans",
                 test_class_method_dump_and_source_spans);
        run_test("derived_class_heritage_order_metadata_and_publication",
                 test_derived_class_heritage_order_metadata_and_publication);
        run_test("explicit_super_arguments_are_ordered_and_contiguous",
                 test_explicit_super_arguments_are_ordered_and_contiguous);
        run_test("super_property_read_write_and_receiver_calls",
                 test_super_property_read_write_and_receiver_calls);
        run_test("new_target_loads_and_exact_spans",
                 test_new_target_loads_and_exact_spans);
        run_test("default_derived_constructor_canonical_dump",
                 test_default_derived_constructor_canonical_dump);
        run_test("class_element_limit_diagnostic",
                 test_class_element_limit_diagnostic);
    } catch (const std::exception& error) {
        std::cerr << "[fail] " << error.what() << '\n';
        return 1;
    }
    return 0;
}
