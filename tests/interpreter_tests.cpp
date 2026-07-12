#include <tsc/bytecode/verifier.hpp>
#include <tsc/vm/interpreter.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace tsc::bytecode;
using namespace tsc::frontend;
using namespace tsc::runtime;
using namespace tsc::vm;

void check(const bool condition, const std::string_view expression, const int line) {
    if (!condition) {
        throw std::runtime_error("check failed at line " + std::to_string(line) + ": " +
                                 std::string(expression));
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

[[nodiscard]] Instruction instruction(const Opcode opcode,
                                      const std::uint32_t a = 0,
                                      const std::uint32_t b = 0,
                                      const std::uint32_t c = 0,
                                      const std::uint32_t d = 0,
                                      const SourceSpan span = {0, 1}) {
    return {opcode, a, b, c, d, span};
}

[[nodiscard]] std::shared_ptr<Module> module_with_source(std::string source,
                                                         std::string file_name) {
    auto module = std::make_shared<Module>();
    module->source = SourceText::from(std::move(source), std::move(file_name));
    module->entry_function = 0;
    return module;
}

[[nodiscard]] Function entry_function(const Module& module,
                                      const std::uint32_t register_count) {
    Function function;
    function.name = "<script>";
    function.span = {0, module.source->size()};
    function.flavor = FunctionFlavor::script;
    function.constructor_kind = ConstructorKind::none;
    function.parent_function = invalid_function_index;
    function.register_count = register_count;
    return function;
}

void require_valid(const Module& module) {
    const auto verification = verify(module);
    if (!verification.ok()) {
        const auto& first = verification.errors.front();
        throw std::runtime_error(
            "test constructed invalid bytecode (" +
            std::string(verification_code_name(first.code)) + "): " + first.message);
    }
}

[[nodiscard]] Function child_function(const Module& module,
                                      std::string name,
                                      const FunctionFlavor flavor,
                                      const ConstructorKind constructor_kind,
                                      const std::uint32_t register_count) {
    Function function;
    function.name = std::move(name);
    function.span = {0, module.source->size()};
    function.flavor = flavor;
    function.constructor_kind = constructor_kind;
    function.parent_function = 0;
    function.register_count = register_count;
    return function;
}

void check_caught_error_name(const InterpreterResult& result,
                             const std::string_view expected) {
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_object());
    const auto name = result.value->get_own_property("name");
    CHECK(name.has_value() && name->is_string());
    CHECK(name->as_string() == expected);
}

void check_number_value(const InterpreterResult& result, const double expected) {
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_number());
    CHECK(result.value->as_number() == expected);
}

void test_arithmetic_and_string_add() {
    auto module = module_with_source("20 + 22; 'answer=' + 42;", "arithmetic.ts");
    auto entry = entry_function(*module, 5);
    entry.constants.push_back(Constant::number(20.0));
    entry.constants.push_back(Constant::number(22.0));
    entry.constants.push_back(Constant::string("answer="));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 1, 1));
    entry.code.push_back(instruction(Opcode::add, 2, 0, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 3, 2));
    entry.code.push_back(instruction(Opcode::add, 4, 3, 2));
    entry.code.push_back(instruction(Opcode::return_value, 4));
    module->functions.push_back(std::move(entry));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(!result.error.has_value());
    CHECK(result.value.has_value());
    CHECK(result.value->is_string());
    CHECK(result.value->as_string() == "answer=42");
    CHECK(result.instructions_executed == 6);
}

void test_call_closure_with_captured_local() {
    auto module = module_with_source("makeAdder(40)(2);", "closure.ts");
    auto entry = entry_function(*module, 4);
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"captured", LocalKind::var_binding});
    entry.constants.push_back(Constant::number(40.0));
    entry.constants.push_back(Constant::number(2.0));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::store_local, 0, 0));
    entry.code.push_back(instruction(Opcode::make_closure, 1, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 2, 1));
    entry.code.push_back(instruction(Opcode::call, 3, 1, 2, 1));
    entry.code.push_back(instruction(Opcode::return_value, 3));
    module->functions.push_back(std::move(entry));

    Function child;
    child.name = "addCaptured";
    child.span = {0, module->source->size()};
    child.parent_function = 0;
    child.parameter_slots.push_back(0);
    child.local_count = 1;
    child.locals.push_back(LocalDescriptor{"value", LocalKind::parameter});
    child.register_count = 3;
    child.captures.push_back({CaptureSource::local, 0});
    child.code.push_back(instruction(Opcode::load_capture, 0, 0));
    child.code.push_back(instruction(Opcode::load_local, 1, 0));
    child.code.push_back(instruction(Opcode::add, 2, 0, 1));
    child.code.push_back(instruction(Opcode::return_value, 2));
    module->functions.push_back(std::move(child));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_number());
    CHECK(result.value->as_number() == 42.0);
    CHECK(result.instructions_executed == 10);
}

void test_uninitialized_lexical_load_and_typeof_reference_error() {
    {
        auto module = module_with_source("value;\n", "tdz-load.ts");
        auto entry = entry_function(*module, 1);
        entry.local_count = 1;
        entry.locals.push_back(LocalDescriptor{"value", LocalKind::let_binding});
        entry.code.push_back(
            instruction(Opcode::load_local, 0, 0, 0, 0, {0, 5}));
        entry.code.push_back(
            instruction(Opcode::return_value, 0, 0, 0, 0, {0, 5}));
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(!result.succeeded());
        CHECK(!result.value.has_value());
        CHECK(result.error.has_value());
        CHECK(result.error->kind == RuntimeErrorKind::reference_error);
        CHECK(result.error->message == "Cannot access 'value' before initialization");
        CHECK(result.error->file_name == "tdz-load.ts");
        CHECK(result.error->span.begin == 0U);
        CHECK(result.error->span.end == 5U);
        CHECK(result.error->position.line == 0U);
        CHECK(result.error->position.column_utf16 == 0U);
        CHECK(result.error->stack_trace.size() == 1U);
        CHECK(result.error->stack_trace.front().function_name == "<script>");
        CHECK(result.error->stack_trace.front().span.begin == 0U);
        CHECK(result.error->stack_trace.front().span.end == 5U);
        CHECK(result.instructions_executed == 1U);
    }

    {
        auto module = module_with_source("typeof value;\n", "tdz-typeof.ts");
        auto entry = entry_function(*module, 2);
        entry.local_count = 1;
        entry.locals.push_back(LocalDescriptor{"value", LocalKind::const_binding});
        entry.code.push_back(
            instruction(Opcode::load_local, 0, 0, 0, 0, {7, 12}));
        entry.code.push_back(
            instruction(Opcode::type_of, 1, 0, 0, 0, {0, 12}));
        entry.code.push_back(
            instruction(Opcode::return_value, 1, 0, 0, 0, {0, 12}));
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(!result.succeeded());
        CHECK(result.error.has_value());
        CHECK(result.error->kind == RuntimeErrorKind::reference_error);
        CHECK(result.error->message == "Cannot access 'value' before initialization");
        CHECK(result.error->file_name == "tdz-typeof.ts");
        CHECK(result.error->span.begin == 7U);
        CHECK(result.error->span.end == 12U);
        CHECK(result.error->position.line == 0U);
        CHECK(result.error->position.column_utf16 == 7U);
        CHECK(result.error->stack_trace.size() == 1U);
        CHECK(result.instructions_executed == 1U);
    }
}

void test_activate_initialize_and_clone_create_distinct_captured_cells() {
    auto module = module_with_source("two iteration closures", "clone-cells.ts");
    auto entry = entry_function(*module, 9);
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"iteration", LocalKind::let_binding});
    entry.constants.push_back(Constant::number(10.0));
    entry.constants.push_back(Constant::number(11.0));
    entry.constants.push_back(Constant::number(100.0));
    entry.code.push_back(instruction(Opcode::activate_lexical, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::initialize_local, 0, 0));
    entry.code.push_back(instruction(Opcode::make_closure, 1, 1));
    entry.code.push_back(instruction(Opcode::clone_lexical, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 2, 1));
    entry.code.push_back(instruction(Opcode::store_local, 0, 2));
    entry.code.push_back(instruction(Opcode::make_closure, 3, 1));
    entry.code.push_back(instruction(Opcode::call, 4, 1, 0, 0));
    entry.code.push_back(instruction(Opcode::call, 5, 3, 0, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 6, 2));
    entry.code.push_back(instruction(Opcode::multiply, 7, 4, 6));
    entry.code.push_back(instruction(Opcode::add, 8, 7, 5));
    entry.code.push_back(instruction(Opcode::return_value, 8));
    module->functions.push_back(std::move(entry));

    Function reader;
    reader.name = "readIteration";
    reader.span = {0, module->source->size()};
    reader.parent_function = 0;
    reader.register_count = 1;
    reader.captures.push_back(
        CaptureDescriptor{CaptureSource::local, 0, "iteration"});
    reader.code.push_back(instruction(Opcode::load_capture, 0, 0));
    reader.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(reader));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_number());
    CHECK(result.value->as_number() == 1011.0);
}

void test_named_self_slot_is_initialized_with_current_callable() {
    auto module = module_with_source("self identity", "self-slot.ts");
    auto entry = entry_function(*module, 3);
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
    entry.code.push_back(instruction(Opcode::call, 1, 0, 0, 0));
    entry.code.push_back(instruction(Opcode::strict_equal, 2, 0, 1));
    entry.code.push_back(instruction(Opcode::return_value, 2));
    module->functions.push_back(std::move(entry));

    Function self_reader;
    self_reader.name = "inner";
    self_reader.span = {0, module->source->size()};
    self_reader.parent_function = 0;
    self_reader.local_count = 1;
    self_reader.locals.push_back(
        LocalDescriptor{"inner", LocalKind::function_self});
    self_reader.self_slot = 0;
    self_reader.register_count = 1;
    self_reader.code.push_back(instruction(Opcode::load_local, 0, 0));
    self_reader.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(self_reader));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_boolean());
    CHECK(result.value->as_boolean());
}

void test_catch_region_preserves_thrown_number_and_function_values() {
    {
        auto module = module_with_source("throw 42", "catch-number.ts");
        auto entry = entry_function(*module, 2);
        entry.constants.push_back(Constant::number(42.0));
        entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
        entry.code.push_back(instruction(Opcode::throw_value, 0));
        entry.code.push_back(instruction(Opcode::load_exception, 1));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_number());
        CHECK(result.value->as_number() == 42.0);
    }

    {
        auto module = module_with_source("throw function", "catch-function.ts");
        auto entry = entry_function(*module, 3);
        entry.code.push_back(instruction(Opcode::load_undefined, 0));
        entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
        entry.code.push_back(instruction(Opcode::throw_value, 0));
        entry.code.push_back(instruction(Opcode::load_exception, 1));
        entry.code.push_back(instruction(Opcode::strict_equal, 2, 0, 1));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 3, 3, 6, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function callable;
        callable.name = "thrownFunction";
        callable.span = {0, module->source->size()};
        callable.parent_function = 0;
        callable.register_count = 1;
        callable.constants.push_back(Constant::number(1.0));
        callable.code.push_back(instruction(Opcode::load_constant, 0, 0));
        callable.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(callable));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_boolean());
        CHECK(result.value->as_boolean());
    }
}

void check_object_property_operations_and_identity() {
    auto module = module_with_source("object properties", "object-bytecode.ts");
    auto entry = entry_function(*module, 6);
    entry.constants.push_back(Constant::string("value"));
    entry.constants.push_back(Constant::string("self"));
    entry.constants.push_back(Constant::string("identity"));
    entry.constants.push_back(Constant::number(40.0));
    entry.constants.push_back(Constant::number(42.0));
    entry.code.push_back(instruction(Opcode::new_object, 0, 3));
    entry.code.push_back(instruction(Opcode::load_constant, 1, 3));
    entry.code.push_back(instruction(Opcode::define_property, 0, 0, 1));
    entry.code.push_back(instruction(Opcode::define_property, 0, 1, 0));
    entry.code.push_back(instruction(Opcode::get_property, 2, 0, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 3, 4));
    entry.code.push_back(instruction(Opcode::set_property, 0, 0, 3));
    entry.code.push_back(instruction(Opcode::get_property, 4, 0, 1));
    entry.code.push_back(instruction(Opcode::strict_equal, 5, 0, 4));
    entry.code.push_back(instruction(Opcode::define_property, 0, 2, 5));
    entry.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(entry));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_object());
    CHECK(result.value->has_lifetime_anchor());

    const auto value = result.value->get_own_property("value");
    CHECK(value.has_value());
    CHECK(value->is_number());
    CHECK(value->as_number() == 42.0);

    const auto self = result.value->get_own_property("self");
    CHECK(self.has_value());
    CHECK(self->is_object());
    CHECK(*self == *result.value);

    const auto identity = result.value->get_own_property("identity");
    CHECK(identity.has_value());
    CHECK(identity->is_boolean());
    CHECK(identity->as_boolean());
}

void check_array_holes_growth_and_computed_property_keys() {
    auto module = module_with_source("array properties", "array-bytecode.ts");
    auto entry = entry_function(*module, 10);
    entry.constants.push_back(Constant::string("length"));
    entry.constants.push_back(Constant::string("readZero"));
    entry.constants.push_back(Constant::string("observedLength"));
    entry.constants.push_back(Constant::number(0.0));
    entry.constants.push_back(Constant::number(10.0));
    entry.constants.push_back(Constant::number(5.0));
    entry.constants.push_back(Constant::number(7.0));
    entry.code.push_back(instruction(Opcode::new_array, 0, 3));
    entry.code.push_back(instruction(Opcode::load_undefined, 1));
    entry.code.push_back(instruction(Opcode::define_array_element, 0, 1, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 2, 3));
    entry.code.push_back(instruction(Opcode::to_property_key, 3, 2));
    entry.code.push_back(instruction(Opcode::load_constant, 4, 4));
    entry.code.push_back(instruction(Opcode::set_computed_property, 0, 3, 4));
    entry.code.push_back(instruction(Opcode::get_computed_property, 5, 0, 3));
    entry.code.push_back(instruction(Opcode::define_property, 0, 1, 5));
    entry.code.push_back(instruction(Opcode::load_constant, 6, 5));
    entry.code.push_back(instruction(Opcode::to_property_key, 7, 6));
    entry.code.push_back(instruction(Opcode::load_constant, 8, 6));
    entry.code.push_back(instruction(Opcode::set_computed_property, 0, 7, 8));
    entry.code.push_back(instruction(Opcode::get_property, 9, 0, 0));
    entry.code.push_back(instruction(Opcode::define_property, 0, 2, 9));
    entry.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(entry));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_array());
    CHECK(result.value->has_lifetime_anchor());
    CHECK(result.value->array_length() == 6U);
    CHECK(result.value->array_has_element(0U));
    CHECK(result.value->array_has_element(1U));
    CHECK(!result.value->array_has_element(2U));
    CHECK(!result.value->array_has_element(3U));
    CHECK(!result.value->array_has_element(4U));
    CHECK(result.value->array_has_element(5U));

    const auto zero = result.value->get_own_property("0");
    CHECK(zero.has_value());
    CHECK(zero->is_number());
    CHECK(zero->as_number() == 10.0);
    const auto explicit_undefined = result.value->get_own_property("1");
    CHECK(explicit_undefined.has_value());
    CHECK(explicit_undefined->is_undefined());
    CHECK(!result.value->get_own_property("2").has_value());

    const auto read_zero = result.value->get_own_property("readZero");
    CHECK(read_zero.has_value());
    CHECK(read_zero->is_number());
    CHECK(read_zero->as_number() == 10.0);
    const auto observed_length =
        result.value->get_own_property("observedLength");
    CHECK(observed_length.has_value());
    CHECK(observed_length->is_number());
    CHECK(observed_length->as_number() == 6.0);
}

void test_object_array_property_bytecode() {
    check_object_property_operations_and_identity();
    check_array_holes_growth_and_computed_property_keys();
}

void check_load_this_and_receiver_call_layout() {
    auto module = module_with_source("receiver call", "receiver-bytecode.ts");
    auto entry = entry_function(*module, 4);
    entry.constants.push_back(Constant::string("callable"));
    entry.constants.push_back(Constant::number(7.0));
    entry.code.push_back(instruction(Opcode::new_object, 0, 3));
    entry.code.push_back(instruction(Opcode::load_constant, 1, 1));
    entry.code.push_back(instruction(Opcode::make_closure, 2, 1));
    entry.code.push_back(instruction(Opcode::define_property, 0, 0, 2));
    entry.code.push_back(instruction(Opcode::get_property, 2, 0, 0));
    entry.code.push_back(instruction(Opcode::call_with_receiver, 3, 2, 0, 1));
    entry.code.push_back(instruction(Opcode::return_value, 3));
    module->functions.push_back(std::move(entry));

    Function callee;
    callee.name = "receiver";
    callee.span = {0, module->source->size()};
    callee.parent_function = 0;
    callee.parameter_slots.push_back(0);
    callee.local_count = 1;
    callee.locals.push_back(LocalDescriptor{"argument", LocalKind::parameter});
    callee.register_count = 2;
    callee.constants.push_back(Constant::string("argument"));
    callee.constants.push_back(Constant::string("self"));
    callee.code.push_back(instruction(Opcode::load_this, 0));
    callee.code.push_back(instruction(Opcode::load_local, 1, 0));
    callee.code.push_back(instruction(Opcode::set_property, 0, 0, 1));
    callee.code.push_back(instruction(Opcode::set_property, 0, 1, 0));
    callee.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(callee));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_object());
    const auto argument = result.value->get_own_property("argument");
    CHECK(argument.has_value());
    CHECK(argument->is_number());
    CHECK(argument->as_number() == 7.0);
    const auto self = result.value->get_own_property("self");
    CHECK(self.has_value());
    CHECK(*self == *result.value);
}

void check_null_property_fault_is_caught_as_structured_error_object() {
    auto module = module_with_source("null.value", "property-fault.ts");
    auto entry = entry_function(*module, 3);
    entry.constants.push_back(Constant::string("value"));
    entry.code.push_back(
        instruction(Opcode::load_null, 0, 0, 0, 0, {0, 4}));
    entry.code.push_back(
        instruction(Opcode::get_property, 1, 0, 0, 0, {0, 10}));
    entry.code.push_back(instruction(Opcode::jump, 5, 0, 0, 0, {0, 10}));
    entry.code.push_back(
        instruction(Opcode::load_exception, 2, 0, 0, 0, {0, 10}));
    entry.code.push_back(
        instruction(Opcode::return_value, 2, 0, 0, 0, {0, 10}));
    entry.code.push_back(
        instruction(Opcode::return_value, 1, 0, 0, 0, {0, 10}));
    entry.exception_regions.push_back(ExceptionRegion{
        0, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    module->functions.push_back(std::move(entry));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_object());
    const auto name = result.value->get_own_property("name");
    const auto message = result.value->get_own_property("message");
    const auto stack = result.value->get_own_property("stack");
    CHECK(name.has_value() && name->is_string());
    CHECK(name->as_string() == "TypeError");
    CHECK(message.has_value() && message->is_string());
    CHECK(message->as_string() ==
          "property access requires an object, array, or function");
    CHECK(stack.has_value() && stack->is_string());
    CHECK(stack->as_string().find(
              "TypeError: property access requires an object, array, or function") !=
          std::string::npos);
    CHECK(stack->as_string().find("property-fault.ts:1:1") != std::string::npos);
}

void check_thrown_object_catch_and_rethrow_preserve_identity() {
    auto module = module_with_source("throw object twice", "rethrow-object.ts");
    auto entry = entry_function(*module, 5);
    entry.code.push_back(instruction(Opcode::new_object, 0, 0));       // 0
    entry.code.push_back(instruction(Opcode::throw_value, 0));         // 1
    entry.code.push_back(instruction(Opcode::jump, 6));                // 2
    entry.code.push_back(instruction(Opcode::load_exception, 1));      // 3
    entry.code.push_back(instruction(Opcode::throw_value, 1));         // 4
    entry.code.push_back(instruction(Opcode::jump, 6));                // 5
    entry.code.push_back(instruction(Opcode::jump, 10));               // 6
    entry.code.push_back(instruction(Opcode::load_exception, 2));      // 7
    entry.code.push_back(instruction(Opcode::strict_equal, 3, 0, 2));  // 8
    entry.code.push_back(instruction(Opcode::return_value, 3));        // 9
    entry.code.push_back(instruction(Opcode::load_false, 4));          // 10
    entry.code.push_back(instruction(Opcode::return_value, 4));        // 11
    entry.exception_regions.push_back(ExceptionRegion{
        1, 7, 7, 10, invalid_instruction_index, invalid_instruction_index,
        {0, module->source->size()}});
    entry.exception_regions.push_back(ExceptionRegion{
        1, 3, 3, 6, invalid_instruction_index, invalid_instruction_index,
        {0, module->source->size()}});
    module->functions.push_back(std::move(entry));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_boolean());
    CHECK(result.value->as_boolean());
}

void test_receiver_errors_and_throw_identity_bytecode() {
    check_load_this_and_receiver_call_layout();
    check_null_property_fault_is_caught_as_structured_error_object();
    check_thrown_object_catch_and_rethrow_preserve_identity();
}

void test_construct_and_instanceof_bytecode() {
    auto module = module_with_source(
        "new Box(42) instanceof Box", "construct-bytecode.ts");
    auto entry = entry_function(*module, 5);
    entry.constants.push_back(Constant::number(42.0));
    entry.constants.push_back(Constant::string("instance"));
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 1, 0));
    entry.code.push_back(instruction(Opcode::move, 2, 1));
    entry.code.push_back(instruction(Opcode::construct, 3, 0, 2, 1));
    entry.code.push_back(instruction(Opcode::instance_of, 4, 3, 0));
    entry.code.push_back(instruction(Opcode::set_property, 3, 1, 4));
    entry.code.push_back(instruction(Opcode::return_value, 3));
    module->functions.push_back(std::move(entry));

    Function constructor;
    constructor.name = "Box";
    constructor.span = {0, module->source->size()};
    constructor.parent_function = 0;
    constructor.parameter_slots.push_back(0);
    constructor.local_count = 1;
    constructor.locals.push_back(
        LocalDescriptor{"value", LocalKind::parameter});
    constructor.register_count = 3;
    constructor.constants.push_back(Constant::string("value"));
    constructor.code.push_back(instruction(Opcode::load_this, 0));
    constructor.code.push_back(instruction(Opcode::load_local, 1, 0));
    constructor.code.push_back(instruction(Opcode::set_property, 0, 0, 1));
    constructor.code.push_back(instruction(Opcode::load_undefined, 2));
    constructor.code.push_back(instruction(Opcode::return_value, 2));
    module->functions.push_back(std::move(constructor));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_object());
    const auto value = result.value->get_own_property("value");
    const auto instance = result.value->get_own_property("instance");
    CHECK(value.has_value() && value->is_number());
    CHECK(value->as_number() == 42.0);
    CHECK(instance.has_value() && instance->is_boolean());
    CHECK(instance->as_boolean());
}

void test_class_constructor_default_construct_and_instanceof_bytecode() {
    auto module = module_with_source("new Empty() instanceof Empty",
                                     "class-default-bytecode.ts");
    auto entry = entry_function(*module, 3);
    entry.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(instruction(Opcode::construct, 1, 0, 0, 0));
    entry.code.push_back(instruction(Opcode::instance_of, 2, 1, 0));
    entry.code.push_back(instruction(Opcode::return_value, 2));
    module->functions.push_back(std::move(entry));

    Function constructor;
    constructor.name = "Empty";
    constructor.span = {0, module->source->size()};
    constructor.flavor = FunctionFlavor::class_constructor;
    constructor.synthetic_default_constructor = true;
    constructor.parent_function = 0;
    constructor.register_count = 1;
    constructor.code.push_back(instruction(Opcode::load_undefined, 0));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    constructor.code[0].span = constructor.span;
    constructor.code[1].span = constructor.span;
    module->functions.push_back(std::move(constructor));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_boolean());
    CHECK(result.value->as_boolean());
}

void test_method_home_object_and_receiver_call_bytecode() {
    auto module = module_with_source("new Box().identity()",
                                     "class-method-receiver.ts");
    auto entry = entry_function(*module, 7);
    entry.constants.push_back(Constant::string("prototype"));
    entry.constants.push_back(Constant::string("identity"));
    entry.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(instruction(Opcode::get_property, 1, 0, 0));
    entry.code.push_back(instruction(Opcode::make_method, 2, 2, 1));
    entry.code.push_back(instruction(Opcode::define_property, 1, 1, 2));
    entry.code.push_back(instruction(Opcode::construct, 3, 0, 0, 0));
    entry.code.push_back(instruction(Opcode::get_property, 4, 3, 1));
    entry.code.push_back(instruction(Opcode::call_with_receiver, 5, 4, 3, 0));
    entry.code.push_back(instruction(Opcode::strict_equal, 6, 3, 5));
    entry.code.push_back(instruction(Opcode::return_value, 6));
    module->functions.push_back(std::move(entry));

    Function constructor;
    constructor.name = "Box";
    constructor.span = {0, module->source->size()};
    constructor.flavor = FunctionFlavor::class_constructor;
    constructor.parent_function = 0;
    constructor.register_count = 1;
    constructor.code.push_back(instruction(Opcode::load_undefined, 0));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(constructor));

    Function method;
    method.name = "identity";
    method.span = {0, module->source->size()};
    method.flavor = FunctionFlavor::method;
    method.constructor_kind = ConstructorKind::none;
    method.parent_function = 0;
    method.register_count = 1;
    method.code.push_back(instruction(Opcode::load_this, 0));
    method.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(method));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_boolean());
    CHECK(result.value->as_boolean());
}

void test_bare_class_call_evaluates_prepared_argument_before_type_error() {
    auto module = module_with_source("Box(argument())", "class-bare-call.ts");
    auto entry = entry_function(*module, 8);
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"state", LocalKind::var_binding});
    entry.constants.push_back(Constant::string("called"));
    entry.constants.push_back(Constant::string("name"));
    entry.constants.push_back(Constant::string("TypeError"));
    entry.code.push_back(instruction(Opcode::new_object, 0, 0));             // 0
    entry.code.push_back(instruction(Opcode::store_local, 0, 0));            // 1
    entry.code.push_back(instruction(Opcode::make_closure, 1, 2));           // 2
    entry.code.push_back(instruction(Opcode::call, 2, 1, 0, 0));             // 3
    entry.code.push_back(instruction(Opcode::make_class_constructor, 3, 1)); // 4
    entry.code.push_back(instruction(Opcode::call, 4, 3, 2, 1));             // 5
    entry.code.push_back(instruction(Opcode::load_false, 5));                // 6
    entry.code.push_back(instruction(Opcode::return_value, 5));              // 7
    entry.code.push_back(instruction(Opcode::load_exception, 4));            // 8
    entry.code.push_back(instruction(Opcode::get_property, 5, 0, 0));        // 9
    entry.code.push_back(instruction(Opcode::get_property, 6, 4, 1));        // 10
    entry.code.push_back(instruction(Opcode::load_constant, 7, 2));          // 11
    entry.code.push_back(instruction(Opcode::strict_equal, 6, 6, 7));        // 12
    entry.code.push_back(instruction(Opcode::jump_if_falsy, 6, 15));         // 13
    entry.code.push_back(instruction(Opcode::return_value, 5));              // 14
    entry.code.push_back(instruction(Opcode::load_false, 5));                // 15
    entry.code.push_back(instruction(Opcode::return_value, 5));              // 16
    entry.exception_regions.push_back(ExceptionRegion{
        5, 8, 8, 17, invalid_instruction_index, invalid_instruction_index,
        {0, module->source->size()}});
    module->functions.push_back(std::move(entry));

    Function constructor;
    constructor.name = "Box";
    constructor.span = {0, module->source->size()};
    constructor.flavor = FunctionFlavor::class_constructor;
    constructor.parent_function = 0;
    constructor.register_count = 1;
    constructor.code.push_back(instruction(Opcode::load_undefined, 0));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(constructor));

    Function argument;
    argument.name = "argument";
    argument.span = {0, module->source->size()};
    argument.flavor = FunctionFlavor::ordinary_constructor;
    argument.parent_function = 0;
    argument.register_count = 2;
    argument.captures.push_back({CaptureSource::local, 0, "state"});
    argument.constants.push_back(Constant::string("called"));
    argument.code.push_back(instruction(Opcode::load_capture, 0, 0));
    argument.code.push_back(instruction(Opcode::load_true, 1));
    argument.code.push_back(instruction(Opcode::set_property, 0, 0, 1));
    argument.code.push_back(instruction(Opcode::return_value, 1));
    module->functions.push_back(std::move(argument));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    CHECK(result.value->is_boolean());
    CHECK(result.value->as_boolean());
}

void test_construct_method_and_primitive_home_object_are_catchable() {
    {
        auto module = module_with_source("new method()", "method-new.ts");
        auto entry = entry_function(*module, 4);
        entry.code.push_back(instruction(Opcode::new_object, 0, 0));
        entry.code.push_back(instruction(Opcode::make_method, 1, 1, 0));
        entry.code.push_back(instruction(Opcode::construct, 2, 1, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.code.push_back(instruction(Opcode::load_exception, 3));
        entry.code.push_back(instruction(Opcode::return_value, 3));
        entry.exception_regions.push_back(ExceptionRegion{
            2, 4, 4, 6, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function method;
        method.name = "method";
        method.span = {0, module->source->size()};
        method.flavor = FunctionFlavor::method;
        method.constructor_kind = ConstructorKind::none;
        method.parent_function = 0;
        method.register_count = 1;
        method.code.push_back(instruction(Opcode::load_undefined, 0));
        method.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(method));

        require_valid(*module);
        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_object());
        const auto name = result.value->get_own_property("name");
        CHECK(name.has_value() && name->is_string());
        CHECK(name->as_string() == "TypeError");
    }

    {
        auto module = module_with_source("invalid HomeObject", "home-object.ts");
        auto entry = entry_function(*module, 3);
        entry.constants.push_back(Constant::number(1.0));
        entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
        entry.code.push_back(instruction(Opcode::make_method, 1, 1, 0));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.code.push_back(instruction(Opcode::load_exception, 2));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.exception_regions.push_back(ExceptionRegion{
            1, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function method;
        method.name = "method";
        method.span = {0, module->source->size()};
        method.flavor = FunctionFlavor::method;
        method.constructor_kind = ConstructorKind::none;
        method.parent_function = 0;
        method.register_count = 1;
        method.code.push_back(instruction(Opcode::load_undefined, 0));
        method.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(method));

        require_valid(*module);
        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_object());
        const auto name = result.value->get_own_property("name");
        const auto message = result.value->get_own_property("message");
        CHECK(name.has_value() && name->is_string());
        CHECK(name->as_string() == "TypeError");
        CHECK(message.has_value() && message->is_string());
        CHECK(message->as_string().find("HomeObject") != std::string::npos);
    }
}

void test_class_allocation_faults_are_catchable_at_each_stage() {
    const auto check_error_name = [](const InterpreterResult& result) {
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_object());
        const auto name = result.value->get_own_property("name");
        CHECK(name.has_value() && name->is_string());
        CHECK(name->as_string() == "TypeError");
    };

    {
        auto module = module_with_source("class allocation", "class-limit.ts");
        auto entry = entry_function(*module, 2);
        entry.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
        entry.code.push_back(instruction(Opcode::return_value, 0));
        entry.code.push_back(instruction(Opcode::load_exception, 1));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function constructor;
        constructor.name = "Box";
        constructor.span = {0, module->source->size()};
        constructor.flavor = FunctionFlavor::class_constructor;
        constructor.parent_function = 0;
        constructor.register_count = 1;
        constructor.code.push_back(instruction(Opcode::load_undefined, 0));
        constructor.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(constructor));
        require_valid(*module);

        InterpreterOptions options;
        options.heap_allocation_limit = 3U;
        check_error_name(Interpreter{options}.execute(module));
    }

    const auto class_with_method = [](const std::string_view file_name,
                                      const bool define_method,
                                      const std::size_t allocation_limit) {
        auto module = module_with_source("class method allocation",
                                         std::string(file_name));
        auto entry = entry_function(*module, 4);
        entry.constants.push_back(Constant::string("prototype"));
        entry.constants.push_back(Constant::string("read"));
        entry.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
        entry.code.push_back(instruction(Opcode::get_property, 1, 0, 0));
        entry.code.push_back(instruction(Opcode::make_method, 2, 2, 1));
        if (define_method) {
            entry.code.push_back(instruction(Opcode::define_property, 1, 1, 2));
        }
        entry.code.push_back(instruction(Opcode::return_value, 2));
        const auto catch_start = static_cast<InstructionIndex>(entry.code.size());
        entry.code.push_back(instruction(Opcode::load_exception, 3));
        entry.code.push_back(instruction(Opcode::return_value, 3));
        entry.exception_regions.push_back(ExceptionRegion{
            0, catch_start, catch_start,
            static_cast<InstructionIndex>(entry.code.size()),
            invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function constructor;
        constructor.name = "Box";
        constructor.span = {0, module->source->size()};
        constructor.flavor = FunctionFlavor::class_constructor;
        constructor.parent_function = 0;
        constructor.register_count = 1;
        constructor.code.push_back(instruction(Opcode::load_undefined, 0));
        constructor.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(constructor));

        Function method;
        method.name = "read";
        method.span = {0, module->source->size()};
        method.flavor = FunctionFlavor::method;
        method.constructor_kind = ConstructorKind::none;
        method.parent_function = 0;
        method.register_count = 1;
        method.code.push_back(instruction(Opcode::load_undefined, 0));
        method.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(method));
        require_valid(*module);

        InterpreterOptions options;
        options.heap_allocation_limit = allocation_limit;
        return Interpreter{options}.execute(module);
    };

    check_error_name(class_with_method("method-limit.ts", false, 4U));
    check_error_name(class_with_method("install-limit.ts", true, 5U));
}

void test_default_derived_forward_most_derived_receiver_and_new_target() {
    auto module = module_with_source(
        "new Leaf(42) preserves Leaf new.target through Mid and Base",
        "derived-forward.ts");
    auto entry = entry_function(*module, 16);
    entry.constants.push_back(Constant::string("value"));
    entry.constants.push_back(Constant::string("createdBy"));
    entry.constants.push_back(Constant::number(42.0));
    entry.code.push_back(
        instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 1, 2, 0));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 2, 3, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 3, 2));
    entry.code.push_back(instruction(Opcode::construct, 4, 2, 3, 1));
    entry.code.push_back(instruction(Opcode::get_property, 5, 4, 0));
    entry.code.push_back(instruction(Opcode::strict_equal, 6, 5, 3));
    entry.code.push_back(instruction(Opcode::get_property, 7, 4, 1));
    entry.code.push_back(instruction(Opcode::strict_equal, 8, 7, 2));
    entry.code.push_back(instruction(Opcode::instance_of, 9, 4, 2));
    entry.code.push_back(instruction(Opcode::instance_of, 10, 4, 1));
    entry.code.push_back(instruction(Opcode::instance_of, 11, 4, 0));
    entry.code.push_back(instruction(Opcode::add, 12, 6, 8));
    entry.code.push_back(instruction(Opcode::add, 13, 12, 9));
    entry.code.push_back(instruction(Opcode::add, 14, 13, 10));
    entry.code.push_back(instruction(Opcode::add, 15, 14, 11));
    entry.code.push_back(instruction(Opcode::return_value, 15));
    module->functions.push_back(std::move(entry));

    auto base = child_function(*module, "Base", FunctionFlavor::class_constructor,
                               ConstructorKind::base, 5);
    base.parameter_slots.push_back(0);
    base.local_count = 1;
    base.locals.push_back(LocalDescriptor{"value", LocalKind::parameter});
    base.constants.push_back(Constant::string("value"));
    base.constants.push_back(Constant::string("createdBy"));
    base.code.push_back(instruction(Opcode::prepare_parameter, 0));
    base.code.push_back(instruction(Opcode::load_parameter_value, 0, 0));
    base.code.push_back(instruction(Opcode::initialize_local, 0, 0));
    base.code.push_back(instruction(Opcode::load_this, 1));
    base.code.push_back(instruction(Opcode::load_local, 2, 0));
    base.code.push_back(instruction(Opcode::set_property, 1, 0, 2));
    base.code.push_back(instruction(Opcode::load_new_target, 3));
    base.code.push_back(instruction(Opcode::set_property, 1, 1, 3));
    base.code.push_back(instruction(Opcode::load_undefined, 4));
    base.code.push_back(instruction(Opcode::return_value, 4));
    module->functions.push_back(std::move(base));

    auto middle = child_function(*module, "Mid",
                                 FunctionFlavor::class_constructor,
                                 ConstructorKind::derived, 1);
    middle.synthetic_default_constructor = true;
    middle.code.push_back(instruction(Opcode::super_construct_forward, 0));
    middle.code.push_back(instruction(Opcode::return_value, 0));
    middle.code[0].span = middle.span;
    middle.code[1].span = middle.span;
    module->functions.push_back(std::move(middle));

    auto leaf = child_function(*module, "Leaf",
                               FunctionFlavor::class_constructor,
                               ConstructorKind::derived, 1);
    leaf.synthetic_default_constructor = true;
    leaf.code.push_back(instruction(Opcode::super_construct_forward, 0));
    leaf.code.push_back(instruction(Opcode::return_value, 0));
    leaf.code[0].span = leaf.span;
    leaf.code[1].span = leaf.span;
    module->functions.push_back(std::move(leaf));

    require_valid(*module);
    check_number_value(Interpreter{}.execute(module), 5.0);
}

void test_derived_this_before_super_in_body_and_parameter_default() {
    const auto execute_case = [](const bool parameter_default) {
        auto module = module_with_source(
            parameter_default
                ? "new Derived() evaluates this in a parameter default"
                : "new Derived() reads this before super",
            parameter_default ? "derived-default-this.ts"
                              : "derived-body-this.ts");
        auto entry = entry_function(*module, 3);
        entry.code.push_back(
            instruction(Opcode::make_class_constructor, 0, 1));
        entry.code.push_back(
            instruction(Opcode::make_derived_class_constructor, 1, 2, 0));
        entry.code.push_back(instruction(Opcode::construct, 2, 1, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.code.push_back(instruction(Opcode::load_exception, 2));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.exception_regions.push_back(ExceptionRegion{
            2, 4, 4, 6, invalid_instruction_index,
            invalid_instruction_index, {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        auto base = child_function(*module, "Base",
                                   FunctionFlavor::class_constructor,
                                   ConstructorKind::base, 1);
        base.code.push_back(instruction(Opcode::load_undefined, 0));
        base.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(base));

        auto derived = child_function(*module, "Derived",
                                      FunctionFlavor::class_constructor,
                                      ConstructorKind::derived,
                                      parameter_default ? 6U : 3U);
        if (!parameter_default) {
            derived.code.push_back(instruction(Opcode::load_this, 0));
            derived.code.push_back(
                instruction(Opcode::super_construct, 1, 0, 0));
            derived.code.push_back(instruction(Opcode::load_undefined, 2));
            derived.code.push_back(instruction(Opcode::return_value, 2));
        } else {
            derived.parameter_slots.push_back(0);
            derived.local_count = 1;
            derived.locals.push_back(
                LocalDescriptor{"value", LocalKind::parameter});
            derived.code.push_back(instruction(Opcode::prepare_parameter, 0));
            derived.code.push_back(
                instruction(Opcode::load_parameter_value, 0, 0));
            derived.code.push_back(instruction(Opcode::load_undefined, 1));
            derived.code.push_back(
                instruction(Opcode::strict_equal, 2, 0, 1));
            derived.code.push_back(
                instruction(Opcode::jump_if_falsy, 2, 7));
            derived.code.push_back(instruction(Opcode::load_this, 3));
            derived.code.push_back(instruction(Opcode::move, 0, 3));
            derived.code.push_back(
                instruction(Opcode::initialize_local, 0, 0));
            derived.code.push_back(
                instruction(Opcode::super_construct, 4, 0, 0));
            derived.code.push_back(instruction(Opcode::load_undefined, 5));
            derived.code.push_back(instruction(Opcode::return_value, 5));
        }
        module->functions.push_back(std::move(derived));

        require_valid(*module);
        return Interpreter{}.execute(module);
    };

    check_caught_error_name(execute_case(false), "ReferenceError");
    check_caught_error_name(execute_case(true), "ReferenceError");
}

void test_successful_and_throwing_second_super_continuations() {
    const auto execute_case = [](const bool throw_on_second_super) {
        auto module = module_with_source(
            throw_on_second_super
                ? "the second super construction throws its marker"
                : "the second successful super construction rejects rebinding",
            throw_on_second_super ? "double-super-throw.ts"
                                  : "double-super-success.ts");
        auto entry = entry_function(*module, 9);
        entry.local_count = 1;
        entry.locals.push_back(
            LocalDescriptor{"marker", LocalKind::var_binding});
        entry.constants.push_back(Constant::string("count"));
        entry.constants.push_back(Constant::string("name"));
        entry.constants.push_back(Constant::string("marker"));
        entry.constants.push_back(Constant::string("identity"));
        entry.constants.push_back(Constant::number(0.0));
        entry.code.push_back(instruction(Opcode::new_object, 0, 2));
        entry.code.push_back(instruction(Opcode::load_constant, 1, 4));
        entry.code.push_back(instruction(Opcode::define_property, 0, 0, 1));
        entry.code.push_back(instruction(Opcode::load_constant, 1, 2));
        entry.code.push_back(instruction(Opcode::define_property, 0, 1, 1));
        entry.code.push_back(instruction(Opcode::store_local, 0, 0));
        entry.code.push_back(
            instruction(Opcode::make_class_constructor, 2, 1));
        entry.code.push_back(
            instruction(Opcode::make_derived_class_constructor, 3, 2, 2));
        entry.code.push_back(instruction(Opcode::construct, 4, 3, 0, 0));
        entry.code.push_back(instruction(Opcode::load_false, 5));
        entry.code.push_back(instruction(Opcode::return_value, 5));
        entry.code.push_back(instruction(Opcode::load_exception, 6));
        entry.code.push_back(instruction(Opcode::strict_equal, 7, 6, 0));
        entry.code.push_back(instruction(Opcode::define_property, 6, 3, 7));
        entry.code.push_back(instruction(Opcode::get_property, 8, 0, 0));
        entry.code.push_back(instruction(Opcode::define_property, 6, 0, 8));
        entry.code.push_back(instruction(Opcode::return_value, 6));
        entry.exception_regions.push_back(ExceptionRegion{
            8, 11, 11, 17, invalid_instruction_index,
            invalid_instruction_index, {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        auto base = child_function(*module, "Base",
                                   FunctionFlavor::class_constructor,
                                   ConstructorKind::base,
                                   throw_on_second_super ? 7U : 5U);
        base.captures.push_back({CaptureSource::local, 0, "marker"});
        base.constants.push_back(Constant::string("count"));
        base.constants.push_back(Constant::number(1.0));
        base.constants.push_back(Constant::number(2.0));
        base.code.push_back(instruction(Opcode::load_capture, 0, 0));
        base.code.push_back(instruction(Opcode::get_property, 1, 0, 0));
        base.code.push_back(instruction(Opcode::load_constant, 2, 1));
        base.code.push_back(instruction(Opcode::add, 3, 1, 2));
        base.code.push_back(instruction(Opcode::set_property, 0, 0, 3));
        if (throw_on_second_super) {
            base.code.push_back(instruction(Opcode::load_constant, 4, 2));
            base.code.push_back(instruction(Opcode::strict_equal, 5, 3, 4));
            base.code.push_back(
                instruction(Opcode::jump_if_falsy, 5, 9));
            base.code.push_back(instruction(Opcode::throw_value, 0));
            base.code.push_back(instruction(Opcode::load_undefined, 6));
            base.code.push_back(instruction(Opcode::return_value, 6));
        } else {
            base.code.push_back(instruction(Opcode::load_undefined, 4));
            base.code.push_back(instruction(Opcode::return_value, 4));
        }
        module->functions.push_back(std::move(base));

        auto derived = child_function(*module, "Derived",
                                      FunctionFlavor::class_constructor,
                                      ConstructorKind::derived, 3);
        derived.code.push_back(
            instruction(Opcode::super_construct, 0, 0, 0));
        derived.code.push_back(
            instruction(Opcode::super_construct, 1, 0, 0));
        derived.code.push_back(instruction(Opcode::load_undefined, 2));
        derived.code.push_back(instruction(Opcode::return_value, 2));
        module->functions.push_back(std::move(derived));

        require_valid(*module);
        return Interpreter{}.execute(module);
    };

    const auto successful_second = execute_case(false);
    CHECK(successful_second.succeeded());
    CHECK(successful_second.value.has_value() &&
          successful_second.value->is_object());
    const auto successful_name =
        successful_second.value->get_own_property("name");
    const auto successful_count =
        successful_second.value->get_own_property("count");
    const auto successful_identity =
        successful_second.value->get_own_property("identity");
    CHECK(successful_name.has_value() && successful_name->is_string());
    CHECK(successful_name->as_string() == "ReferenceError");
    CHECK(successful_count.has_value() && successful_count->is_number());
    CHECK(successful_count->as_number() == 2.0);
    CHECK(successful_identity.has_value() && successful_identity->is_boolean());
    CHECK(!successful_identity->as_boolean());

    const auto throwing_second = execute_case(true);
    CHECK(throwing_second.succeeded());
    CHECK(throwing_second.value.has_value() && throwing_second.value->is_object());
    const auto throwing_name = throwing_second.value->get_own_property("name");
    const auto throwing_count = throwing_second.value->get_own_property("count");
    const auto throwing_identity =
        throwing_second.value->get_own_property("identity");
    CHECK(throwing_name.has_value() && throwing_name->is_string());
    CHECK(throwing_name->as_string() == "marker");
    CHECK(throwing_count.has_value() && throwing_count->is_number());
    CHECK(throwing_count->as_number() == 2.0);
    CHECK(throwing_identity.has_value() && throwing_identity->is_boolean());
    CHECK(throwing_identity->as_boolean());
}

void test_derived_return_rules_and_finally_replacement() {
    enum class Scenario : std::uint8_t {
        missing_super,
        object_without_super,
        undefined_after_super,
        primitive_after_super,
        finally_replaces_primitive_with_object,
    };

    const auto execute_case = [](const Scenario scenario) {
        auto module = module_with_source(
            "derived constructor return normalization",
            "derived-return.ts");
        auto entry = entry_function(*module, 3);
        entry.code.push_back(
            instruction(Opcode::make_class_constructor, 0, 1));
        entry.code.push_back(
            instruction(Opcode::make_derived_class_constructor, 1, 2, 0));
        entry.code.push_back(instruction(Opcode::construct, 2, 1, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.code.push_back(instruction(Opcode::load_exception, 2));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.exception_regions.push_back(ExceptionRegion{
            2, 4, 4, 6, invalid_instruction_index,
            invalid_instruction_index, {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        auto base = child_function(*module, "Base",
                                   FunctionFlavor::class_constructor,
                                   ConstructorKind::base, 1);
        base.code.push_back(instruction(Opcode::load_undefined, 0));
        base.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(base));

        auto derived = child_function(*module, "Derived",
                                      FunctionFlavor::class_constructor,
                                      ConstructorKind::derived, 4);
        derived.constants.push_back(Constant::string("value"));
        derived.constants.push_back(Constant::string("initialized"));
        derived.constants.push_back(Constant::number(42.0));
        derived.constants.push_back(Constant::number(7.0));
        switch (scenario) {
        case Scenario::missing_super:
            derived.code.push_back(instruction(Opcode::load_undefined, 0));
            derived.code.push_back(instruction(Opcode::return_value, 0));
            break;
        case Scenario::object_without_super:
            derived.code.push_back(instruction(Opcode::new_object, 0, 1));
            derived.code.push_back(instruction(Opcode::load_constant, 1, 2));
            derived.code.push_back(
                instruction(Opcode::define_property, 0, 0, 1));
            derived.code.push_back(instruction(Opcode::return_value, 0));
            break;
        case Scenario::undefined_after_super:
            derived.code.push_back(
                instruction(Opcode::super_construct, 0, 0, 0));
            derived.code.push_back(instruction(Opcode::load_this, 1));
            derived.code.push_back(instruction(Opcode::load_true, 2));
            derived.code.push_back(
                instruction(Opcode::set_property, 1, 1, 2));
            derived.code.push_back(instruction(Opcode::load_undefined, 3));
            derived.code.push_back(instruction(Opcode::return_value, 3));
            break;
        case Scenario::primitive_after_super:
            derived.code.push_back(
                instruction(Opcode::super_construct, 0, 0, 0));
            derived.code.push_back(instruction(Opcode::load_constant, 1, 2));
            derived.code.push_back(instruction(Opcode::return_value, 1));
            break;
        case Scenario::finally_replaces_primitive_with_object:
            derived.code.push_back(instruction(Opcode::load_constant, 0, 2));
            derived.code.push_back(instruction(Opcode::return_value, 0));
            derived.code.push_back(instruction(Opcode::new_object, 1, 1));
            derived.code.push_back(instruction(Opcode::load_constant, 2, 3));
            derived.code.push_back(
                instruction(Opcode::define_property, 1, 0, 2));
            derived.code.push_back(instruction(Opcode::return_value, 1));
            derived.code.push_back(instruction(Opcode::end_finally));
            derived.exception_regions.push_back(ExceptionRegion{
                0, 2, invalid_instruction_index, invalid_instruction_index,
                2, 7, {0, module->source->size()}});
            break;
        }
        module->functions.push_back(std::move(derived));

        require_valid(*module);
        return Interpreter{}.execute(module);
    };

    check_caught_error_name(execute_case(Scenario::missing_super),
                            "ReferenceError");

    const auto object = execute_case(Scenario::object_without_super);
    CHECK(object.succeeded());
    CHECK(object.value.has_value() && object.value->is_object());
    const auto object_value = object.value->get_own_property("value");
    CHECK(object_value.has_value() && object_value->is_number());
    CHECK(object_value->as_number() == 42.0);

    const auto undefined = execute_case(Scenario::undefined_after_super);
    CHECK(undefined.succeeded());
    CHECK(undefined.value.has_value() && undefined.value->is_object());
    const auto initialized = undefined.value->get_own_property("initialized");
    CHECK(initialized.has_value() && initialized->is_boolean());
    CHECK(initialized->as_boolean());

    check_caught_error_name(execute_case(Scenario::primitive_after_super),
                            "TypeError");

    const auto replaced = execute_case(
        Scenario::finally_replaces_primitive_with_object);
    CHECK(replaced.succeeded());
    CHECK(replaced.value.has_value() && replaced.value->is_object());
    const auto replacement_value = replaced.value->get_own_property("value");
    CHECK(replacement_value.has_value() && replacement_value->is_number());
    CHECK(replacement_value->as_number() == 7.0);
}

void test_instance_super_named_call_and_computed_get_set() {
    auto module = module_with_source(
        "derived.exercise() uses Base.prototype with the derived receiver",
        "instance-super.ts");
    auto entry = entry_function(*module, 12);
    entry.constants.push_back(Constant::string("prototype"));
    entry.constants.push_back(Constant::string("value"));
    entry.constants.push_back(Constant::string("read"));
    entry.constants.push_back(Constant::string("exercise"));
    entry.constants.push_back(Constant::number(1.0));
    entry.code.push_back(
        instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(instruction(Opcode::get_property, 1, 0, 0));
    entry.code.push_back(instruction(Opcode::load_constant, 2, 4));
    entry.code.push_back(instruction(Opcode::define_property, 1, 1, 2));
    entry.code.push_back(instruction(Opcode::make_method, 3, 3, 1));
    entry.code.push_back(instruction(Opcode::define_property, 1, 2, 3));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 4, 2, 0));
    entry.code.push_back(instruction(Opcode::get_property, 5, 4, 0));
    entry.code.push_back(instruction(Opcode::make_method, 6, 4, 5));
    entry.code.push_back(instruction(Opcode::define_property, 5, 3, 6));
    entry.code.push_back(instruction(Opcode::construct, 7, 4, 0, 0));
    entry.code.push_back(instruction(Opcode::get_property, 8, 7, 3));
    entry.code.push_back(
        instruction(Opcode::call_with_receiver, 9, 8, 7, 0));
    entry.code.push_back(instruction(Opcode::get_property, 10, 1, 1));
    entry.code.push_back(instruction(Opcode::add, 11, 9, 10));
    entry.code.push_back(instruction(Opcode::return_value, 11));
    module->functions.push_back(std::move(entry));

    auto base = child_function(*module, "Base",
                               FunctionFlavor::class_constructor,
                               ConstructorKind::base, 1);
    base.code.push_back(instruction(Opcode::load_undefined, 0));
    base.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(base));

    auto derived = child_function(*module, "Derived",
                                  FunctionFlavor::class_constructor,
                                  ConstructorKind::derived, 2);
    derived.code.push_back(instruction(Opcode::super_construct, 0, 0, 0));
    derived.code.push_back(instruction(Opcode::load_undefined, 1));
    derived.code.push_back(instruction(Opcode::return_value, 1));
    module->functions.push_back(std::move(derived));

    auto read = child_function(*module, "read", FunctionFlavor::method,
                               ConstructorKind::none, 2);
    read.constants.push_back(Constant::string("value"));
    read.code.push_back(instruction(Opcode::load_this, 0));
    read.code.push_back(instruction(Opcode::get_property, 1, 0, 0));
    read.code.push_back(instruction(Opcode::return_value, 1));
    module->functions.push_back(std::move(read));

    auto exercise = child_function(*module, "exercise", FunctionFlavor::method,
                                   ConstructorKind::none, 11);
    exercise.constants.push_back(Constant::string("read"));
    exercise.constants.push_back(Constant::string("value"));
    exercise.constants.push_back(Constant::number(42.0));
    exercise.code.push_back(instruction(Opcode::load_this, 0));
    exercise.code.push_back(
        instruction(Opcode::get_super_property, 1, 0, 0));
    exercise.code.push_back(
        instruction(Opcode::call_with_receiver, 2, 1, 0, 0));
    exercise.code.push_back(instruction(Opcode::load_constant, 3, 1));
    exercise.code.push_back(instruction(Opcode::to_property_key, 4, 3));
    exercise.code.push_back(
        instruction(Opcode::get_computed_super_property, 5, 0, 4));
    exercise.code.push_back(instruction(Opcode::load_constant, 6, 2));
    exercise.code.push_back(
        instruction(Opcode::set_computed_super_property, 0, 4, 6));
    exercise.code.push_back(
        instruction(Opcode::get_super_property, 7, 0, 0));
    exercise.code.push_back(
        instruction(Opcode::call_with_receiver, 8, 7, 0, 0));
    exercise.code.push_back(instruction(Opcode::add, 9, 2, 5));
    exercise.code.push_back(instruction(Opcode::add, 10, 9, 8));
    exercise.code.push_back(instruction(Opcode::return_value, 10));
    module->functions.push_back(std::move(exercise));

    require_valid(*module);
    check_number_value(Interpreter{}.execute(module), 45.0);
}

void test_static_super_call_and_computed_receiver_aware_set() {
    auto module = module_with_source(
        "Derived.check() resolves static super through constructor HomeObject",
        "static-super.ts");
    auto entry = entry_function(*module, 9);
    entry.constants.push_back(Constant::string("answer"));
    entry.constants.push_back(Constant::string("identity"));
    entry.constants.push_back(Constant::string("check"));
    entry.constants.push_back(Constant::number(40.0));
    entry.code.push_back(
        instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(instruction(Opcode::load_constant, 1, 3));
    entry.code.push_back(instruction(Opcode::define_property, 0, 0, 1));
    entry.code.push_back(instruction(Opcode::make_method, 2, 3, 0));
    entry.code.push_back(instruction(Opcode::define_property, 0, 1, 2));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 3, 2, 0));
    entry.code.push_back(instruction(Opcode::make_method, 4, 4, 3));
    entry.code.push_back(instruction(Opcode::define_property, 3, 2, 4));
    entry.code.push_back(instruction(Opcode::get_property, 5, 3, 2));
    entry.code.push_back(
        instruction(Opcode::call_with_receiver, 6, 5, 3, 0));
    entry.code.push_back(instruction(Opcode::get_property, 7, 0, 0));
    entry.code.push_back(instruction(Opcode::add, 8, 6, 7));
    entry.code.push_back(instruction(Opcode::return_value, 8));
    module->functions.push_back(std::move(entry));

    auto base = child_function(*module, "Base",
                               FunctionFlavor::class_constructor,
                               ConstructorKind::base, 1);
    base.code.push_back(instruction(Opcode::load_undefined, 0));
    base.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(base));

    auto derived = child_function(*module, "Derived",
                                  FunctionFlavor::class_constructor,
                                  ConstructorKind::derived, 2);
    derived.code.push_back(instruction(Opcode::super_construct, 0, 0, 0));
    derived.code.push_back(instruction(Opcode::load_undefined, 1));
    derived.code.push_back(instruction(Opcode::return_value, 1));
    module->functions.push_back(std::move(derived));

    auto identity = child_function(*module, "identity", FunctionFlavor::method,
                                   ConstructorKind::none, 1);
    identity.code.push_back(instruction(Opcode::load_this, 0));
    identity.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(identity));

    auto check = child_function(*module, "check", FunctionFlavor::method,
                                ConstructorKind::none, 11);
    check.constants.push_back(Constant::string("identity"));
    check.constants.push_back(Constant::string("answer"));
    check.constants.push_back(Constant::number(42.0));
    check.code.push_back(instruction(Opcode::load_this, 0));
    check.code.push_back(
        instruction(Opcode::get_super_property, 1, 0, 0));
    check.code.push_back(
        instruction(Opcode::call_with_receiver, 2, 1, 0, 0));
    check.code.push_back(instruction(Opcode::strict_equal, 3, 2, 0));
    check.code.push_back(instruction(Opcode::load_constant, 4, 1));
    check.code.push_back(instruction(Opcode::to_property_key, 5, 4));
    check.code.push_back(
        instruction(Opcode::get_computed_super_property, 6, 0, 5));
    check.code.push_back(instruction(Opcode::load_constant, 7, 2));
    check.code.push_back(
        instruction(Opcode::set_computed_super_property, 0, 5, 7));
    check.code.push_back(instruction(Opcode::get_property, 8, 0, 1));
    check.code.push_back(instruction(Opcode::add, 9, 3, 6));
    check.code.push_back(instruction(Opcode::add, 10, 9, 8));
    check.code.push_back(instruction(Opcode::return_value, 10));
    module->functions.push_back(std::move(check));

    require_valid(*module);
    check_number_value(Interpreter{}.execute(module), 123.0);
}

void test_extends_null_default_super_forward_is_catchable() {
    auto module = module_with_source(
        "new (class extends null {})() attempts default super forwarding",
        "extends-null-super.ts");
    auto entry = entry_function(*module, 3);
    entry.code.push_back(instruction(Opcode::load_null, 0));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 1, 1, 0));
    entry.code.push_back(instruction(Opcode::construct, 2, 1, 0, 0));
    entry.code.push_back(instruction(Opcode::return_value, 2));
    entry.code.push_back(instruction(Opcode::load_exception, 2));
    entry.code.push_back(instruction(Opcode::return_value, 2));
    entry.exception_regions.push_back(ExceptionRegion{
        2, 4, 4, 6, invalid_instruction_index, invalid_instruction_index,
        {0, module->source->size()}});
    module->functions.push_back(std::move(entry));

    auto derived = child_function(*module, "NullDerived",
                                  FunctionFlavor::class_constructor,
                                  ConstructorKind::derived, 1);
    derived.synthetic_default_constructor = true;
    derived.code.push_back(
        instruction(Opcode::super_construct_forward, 0));
    derived.code.push_back(instruction(Opcode::return_value, 0));
    derived.code[0].span = derived.span;
    derived.code[1].span = derived.span;
    module->functions.push_back(std::move(derived));

    require_valid(*module);
    check_caught_error_name(Interpreter{}.execute(module), "TypeError");
}

void test_heap_allocation_limit_and_emergency_exhaustion() {
    {
        auto module = module_with_source("allocate", "heap-limit-catch.ts");
        auto entry = entry_function(*module, 2);
        entry.code.push_back(instruction(Opcode::new_object, 0, 0));
        entry.code.push_back(instruction(Opcode::jump, 4));
        entry.code.push_back(instruction(Opcode::load_exception, 1));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.code.push_back(instruction(Opcode::return_value, 0));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        InterpreterOptions options;
        options.heap_allocation_limit = 0;
        options.emergency_error_object_limit = 2;
        const auto result = Interpreter{options}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_object());
        const auto name = result.value->get_own_property("name");
        const auto message = result.value->get_own_property("message");
        const auto stack = result.value->get_own_property("stack");
        CHECK(name.has_value() && name->is_string());
        CHECK(name->as_string() == "TypeError");
        CHECK(message.has_value() && message->is_string());
        CHECK(message->as_string() == "heap allocation limit exceeded");
        CHECK(stack.has_value() && stack->is_string());
    }

    {
        auto module = module_with_source(
            "new Constructor()", "construct-heap-limit-catch.ts");
        auto entry = entry_function(*module, 3);
        entry.code.push_back(instruction(Opcode::load_undefined, 0));
        entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
        entry.code.push_back(instruction(Opcode::construct, 1, 0, 0, 0));
        entry.code.push_back(instruction(Opcode::jump, 6));
        entry.code.push_back(instruction(Opcode::load_exception, 2));
        entry.code.push_back(instruction(Opcode::return_value, 2));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 4, 4, 6, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));

        Function constructor;
        constructor.name = "Constructor";
        constructor.span = {0, module->source->size()};
        constructor.parent_function = 0;
        constructor.register_count = 1;
        constructor.code.push_back(instruction(Opcode::load_undefined, 0));
        constructor.code.push_back(instruction(Opcode::return_value, 0));
        module->functions.push_back(std::move(constructor));
        require_valid(*module);

        InterpreterOptions options;
        options.heap_allocation_limit = 4U;
        options.emergency_error_object_limit = 2U;
        const auto result = Interpreter{options}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_object());
        const auto name = result.value->get_own_property("name");
        CHECK(name.has_value() && name->is_string());
        CHECK(name->as_string() == "TypeError");
    }

    {
        auto module = module_with_source("allocate twice", "heap-limit-fatal.ts");
        auto entry = entry_function(*module, 2);
        entry.code.push_back(instruction(Opcode::new_object, 0, 0));  // 0
        entry.code.push_back(instruction(Opcode::jump, 4));           // 1
        entry.code.push_back(instruction(Opcode::load_exception, 1)); // 2
        entry.code.push_back(instruction(Opcode::jump, 4));           // 3
        entry.code.push_back(instruction(Opcode::new_object, 0, 0));  // 4
        entry.code.push_back(instruction(Opcode::return_value, 0));   // 5
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        InterpreterOptions options;
        options.heap_allocation_limit = 0;
        options.emergency_error_object_limit = 1;
        const auto result = Interpreter{options}.execute(module);
        CHECK(!result.succeeded());
        CHECK(!result.value.has_value());
        CHECK(result.error.has_value());
        CHECK(result.error->kind == RuntimeErrorKind::heap_limit);
        CHECK(result.error->message == "emergency Error object limit exceeded");
        CHECK(result.error->file_name == "heap-limit-fatal.ts");
        CHECK(result.error->stack_trace.size() == 1U);
    }
}

void test_finally_preserves_replaces_and_nests_pending_return() {
    {
        auto module = module_with_source("preserved return", "finally-preserve.ts");
        auto entry = entry_function(*module, 2);
        entry.constants.push_back(Constant::number(1.0));
        entry.constants.push_back(Constant::number(9.0));
        entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 0));
        entry.code.push_back(instruction(Opcode::load_constant, 1, 1));
        entry.code.push_back(instruction(Opcode::end_finally));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, invalid_instruction_index, invalid_instruction_index, 2, 4,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_number());
        CHECK(result.value->as_number() == 1.0);
    }

    {
        auto module = module_with_source("replacement return", "finally-replace.ts");
        auto entry = entry_function(*module, 2);
        entry.constants.push_back(Constant::number(1.0));
        entry.constants.push_back(Constant::number(2.0));
        entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 0));
        entry.code.push_back(instruction(Opcode::load_constant, 1, 1));
        entry.code.push_back(instruction(Opcode::return_value, 1));
        entry.code.push_back(instruction(Opcode::end_finally));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, invalid_instruction_index, invalid_instruction_index, 2, 5,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_number());
        CHECK(result.value->as_number() == 2.0);
    }

    {
        auto module = module_with_source("nested finally", "finally-nested.ts");
        auto entry = entry_function(*module, 4);
        entry.constants.push_back(Constant::number(1.0));
        entry.constants.push_back(Constant::number(2.0));
        entry.constants.push_back(Constant::number(3.0));
        entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
        entry.code.push_back(instruction(Opcode::return_value, 0));
        entry.code.push_back(instruction(Opcode::load_constant, 1, 1));
        entry.code.push_back(instruction(Opcode::end_finally));
        entry.code.push_back(instruction(Opcode::complete_normal, 7));
        entry.code.push_back(instruction(Opcode::load_constant, 2, 2));
        entry.code.push_back(instruction(Opcode::end_finally));
        entry.code.push_back(instruction(Opcode::load_undefined, 3));
        entry.code.push_back(instruction(Opcode::return_value, 3));
        entry.exception_regions.push_back(ExceptionRegion{
            0, 5, invalid_instruction_index, invalid_instruction_index, 5, 7,
            {0, module->source->size()}});
        entry.exception_regions.push_back(ExceptionRegion{
            0, 2, invalid_instruction_index, invalid_instruction_index, 2, 4,
            {0, module->source->size()}});
        module->functions.push_back(std::move(entry));
        require_valid(*module);

        const auto result = Interpreter{}.execute(module);
        CHECK(result.succeeded());
        CHECK(result.value.has_value());
        CHECK(result.value->is_number());
        CHECK(result.value->as_number() == 1.0);
    }
}

void test_corrupted_exception_metadata_is_rejected_before_dispatch() {
    auto module = module_with_source("throw 42", "corrupt-region.ts");
    auto entry = entry_function(*module, 2);
    entry.constants.push_back(Constant::number(42.0));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::throw_value, 0));
    entry.code.push_back(instruction(Opcode::load_exception, 1));
    entry.code.push_back(instruction(Opcode::return_value, 1));
    entry.exception_regions.push_back(ExceptionRegion{
        0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
        {0, module->source->size()}});
    module->functions.push_back(std::move(entry));
    require_valid(*module);

    module->functions[0].exception_regions[0].try_end = 99;
    const auto result = Interpreter{}.execute(module);
    CHECK(!result.succeeded());
    CHECK(!result.value.has_value());
    CHECK(result.error.has_value());
    CHECK(result.error->kind == RuntimeErrorKind::invalid_bytecode);
    CHECK(result.error->message.find("invalid_exception_region") !=
          std::string::npos);
    CHECK(result.instructions_executed == 0U);
    CHECK(result.error->stack_trace.empty());
}

void test_corrupted_module_is_rejected_before_dispatch() {
    auto module = module_with_source("42;", "corrupt.ts");
    auto entry = entry_function(*module, 1);
    entry.constants.push_back(Constant::number(42.0));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::return_value, 0));
    module->functions.push_back(std::move(entry));
    require_valid(*module);

    // Dispatching this instruction without mandatory verification would index
    // outside the constant pool. The interpreter must reject the image while
    // the executed-instruction counter is still zero.
    module->functions[0].code[0].b = 999;
    const auto result = Interpreter{}.execute(module);
    CHECK(!result.succeeded());
    CHECK(!result.value.has_value());
    CHECK(result.error.has_value());
    CHECK(result.error->kind == RuntimeErrorKind::invalid_bytecode);
    CHECK(result.error->message.find("constant_out_of_bounds") != std::string::npos);
    CHECK(result.instructions_executed == 0);
    CHECK(result.error->stack_trace.empty());
}

void test_uncaught_throw_has_source_and_stack_trace() {
    constexpr std::string_view source = "call();\nthrow 'boom';\n";
    auto module = module_with_source(std::string(source), "throw.ts");

    auto entry = entry_function(*module, 2);
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1, 0, 0, {0, 4}));
    entry.code.push_back(instruction(Opcode::call, 1, 0, 0, 0, {0, 6}));
    entry.code.push_back(instruction(Opcode::return_value, 1, 0, 0, 0, {6, 7}));
    module->functions.push_back(std::move(entry));

    Function child;
    child.name = "explode";
    child.span = {8, source.size()};
    child.parent_function = 0;
    child.register_count = 1;
    child.constants.push_back(Constant::string("boom"));
    child.code.push_back(instruction(Opcode::load_constant, 0, 0, 0, 0, {8, 20}));
    child.code.push_back(instruction(Opcode::throw_value, 0, 0, 0, 0, {8, 20}));
    module->functions.push_back(std::move(child));

    require_valid(*module);
    const auto result = Interpreter{}.execute(module);
    CHECK(!result.succeeded());
    CHECK(!result.value.has_value());
    CHECK(result.error.has_value());
    const auto& error = *result.error;
    CHECK(error.kind == RuntimeErrorKind::uncaught_exception);
    CHECK(error.file_name == "throw.ts");
    CHECK(error.span.begin == 8);
    CHECK(error.span.end == 20);
    CHECK(error.position.line == 1);
    CHECK(error.position.column_utf16 == 0);
    CHECK(error.thrown_value.has_value());
    CHECK(error.thrown_value->is_string());
    CHECK(error.thrown_value->as_string() == "boom");
    CHECK(error.stack_trace.size() == 2);
    CHECK(error.stack_trace[0].function_name == "explode");
    CHECK(error.stack_trace[0].position.line == 1);
    CHECK(error.stack_trace[1].function_name == "<script>");
    CHECK(error.stack_trace[1].position.line == 0);
    CHECK(error.format().find("throw.ts:2:1: uncaught exception: boom") !=
          std::string::npos);
    CHECK(error.format().find("at explode (throw.ts:2:1)") != std::string::npos);
    CHECK(error.format().find("at <script> (throw.ts:1:1)") != std::string::npos);
}

void test_instruction_limit_on_verified_loop() {
    auto module = module_with_source("while (true) {}", "loop.ts");
    auto entry = entry_function(*module, 1);
    entry.code.push_back(instruction(Opcode::load_true, 0, 0, 0, 0, {7, 11}));
    // The verifier conservatively sees both the backedge and fallthrough to a
    // return, while the runtime truthy value makes the loop actually infinite.
    entry.code.push_back(instruction(Opcode::jump_if_truthy, 0, 1, 0, 0, {0, 15}));
    entry.code.push_back(instruction(Opcode::return_value, 0, 0, 0, 0, {14, 15}));
    module->functions.push_back(std::move(entry));
    require_valid(*module);

    InterpreterOptions options;
    options.instruction_limit = 7;
    const auto result = Interpreter{options}.execute(module);
    CHECK(!result.succeeded());
    CHECK(!result.value.has_value());
    CHECK(result.error.has_value());
    CHECK(result.error->kind == RuntimeErrorKind::instruction_limit);
    CHECK(result.error->file_name == "loop.ts");
    CHECK(result.error->message == "instruction limit exceeded");
    CHECK(result.error->stack_trace.size() == 1);
    CHECK(result.error->stack_trace[0].function_name == "<script>");
    CHECK(result.instructions_executed == options.instruction_limit);
}

template <class FunctionType>
void run_test(const std::string_view name, FunctionType&& function) {
    try {
        std::forward<FunctionType>(function)();
        std::cout << "[pass] " << name << '\n';
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("arithmetic_and_string_add", test_arithmetic_and_string_add);
        run_test("call_closure_with_captured_local", test_call_closure_with_captured_local);
        run_test("uninitialized_lexical_load_and_typeof_reference_error",
                 test_uninitialized_lexical_load_and_typeof_reference_error);
        run_test("activate_initialize_and_clone_create_distinct_captured_cells",
                 test_activate_initialize_and_clone_create_distinct_captured_cells);
        run_test("named_self_slot_is_initialized_with_current_callable",
                 test_named_self_slot_is_initialized_with_current_callable);
        run_test("catch_region_preserves_thrown_number_and_function_values",
                 test_catch_region_preserves_thrown_number_and_function_values);
        run_test("object_array_property_bytecode",
                 test_object_array_property_bytecode);
        run_test("receiver_errors_and_throw_identity_bytecode",
                 test_receiver_errors_and_throw_identity_bytecode);
        run_test("construct_and_instanceof_bytecode",
                 test_construct_and_instanceof_bytecode);
        run_test("class_constructor_default_construct_and_instanceof_bytecode",
                 test_class_constructor_default_construct_and_instanceof_bytecode);
        run_test("method_home_object_and_receiver_call_bytecode",
                 test_method_home_object_and_receiver_call_bytecode);
        run_test("bare_class_call_evaluates_prepared_argument_before_type_error",
                 test_bare_class_call_evaluates_prepared_argument_before_type_error);
        run_test("construct_method_and_primitive_home_object_are_catchable",
                 test_construct_method_and_primitive_home_object_are_catchable);
        run_test("class_allocation_faults_are_catchable_at_each_stage",
                 test_class_allocation_faults_are_catchable_at_each_stage);
        run_test("default_derived_forward_most_derived_receiver_and_new_target",
                 test_default_derived_forward_most_derived_receiver_and_new_target);
        run_test("derived_this_before_super_in_body_and_parameter_default",
                 test_derived_this_before_super_in_body_and_parameter_default);
        run_test("successful_and_throwing_second_super_continuations",
                 test_successful_and_throwing_second_super_continuations);
        run_test("derived_return_rules_and_finally_replacement",
                 test_derived_return_rules_and_finally_replacement);
        run_test("instance_super_named_call_and_computed_get_set",
                 test_instance_super_named_call_and_computed_get_set);
        run_test("static_super_call_and_computed_receiver_aware_set",
                 test_static_super_call_and_computed_receiver_aware_set);
        run_test("extends_null_default_super_forward_is_catchable",
                 test_extends_null_default_super_forward_is_catchable);
        run_test("heap_allocation_limit_and_emergency_exhaustion",
                 test_heap_allocation_limit_and_emergency_exhaustion);
        run_test("finally_preserves_replaces_and_nests_pending_return",
                 test_finally_preserves_replaces_and_nests_pending_return);
        run_test("corrupted_exception_metadata_is_rejected_before_dispatch",
                 test_corrupted_exception_metadata_is_rejected_before_dispatch);
        run_test("corrupted_module_is_rejected_before_dispatch",
                 test_corrupted_module_is_rejected_before_dispatch);
        run_test("uncaught_throw_has_source_and_stack_trace",
                 test_uncaught_throw_has_source_and_stack_trace);
        run_test("instruction_limit_on_verified_loop",
                 test_instruction_limit_on_verified_loop);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[fail] " << error.what() << '\n';
        return 1;
    }
}
