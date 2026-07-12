#include <tsc/bytecode/verifier.hpp>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace tsc::bytecode;
using tsc::frontend::SourceSpan;
using tsc::frontend::SourceText;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            throw std::runtime_error(std::string("CHECK failed: ") + #condition); \
        }                                                                       \
    } while (false)

[[nodiscard]] Instruction instruction(const Opcode opcode,
                                      const std::uint32_t a = 0,
                                      const std::uint32_t b = 0,
                                      const std::uint32_t c = 0,
                                      const std::uint32_t d = 0,
                                      const SourceSpan span = {0, 1}) {
    return {opcode, a, b, c, d, span};
}

[[nodiscard]] Module valid_module() {
    Module module;
    module.source = SourceText::from("0123456789", "verify.ts");
    module.entry_function = 0;

    Function entry;
    entry.name = "<script>";
    entry.span = {0, 10};
    entry.flavor = FunctionFlavor::script;
    entry.constructor_kind = ConstructorKind::none;
    entry.parent_function = invalid_function_index;
    entry.register_count = 1;
    entry.constants.push_back(Constant::number(42.0));
    entry.code.push_back(instruction(Opcode::load_constant, 0, 0));
    entry.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(entry));
    return module;
}

[[nodiscard]] Function child_function(const std::string_view name,
                                      const FunctionFlavor flavor) {
    Function child;
    child.name = name;
    child.span = {0, 10};
    child.flavor = flavor;
    switch (flavor) {
    case FunctionFlavor::ordinary_constructor:
        child.constructor_kind = ConstructorKind::base;
        break;
    case FunctionFlavor::class_constructor:
        child.constructor_kind = ConstructorKind::base;
        break;
    case FunctionFlavor::method:
    case FunctionFlavor::script:
        child.constructor_kind = ConstructorKind::none;
        break;
    }
    child.parent_function = 0;
    child.register_count = 1;
    child.code.push_back(
        instruction(Opcode::load_undefined, 0, 0, 0, 0, {0, 10}));
    child.code.push_back(
        instruction(Opcode::return_value, 0, 0, 0, 0, {0, 10}));
    return child;
}

[[nodiscard]] Module valid_class_module() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.register_count = 2;
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
    entry.code.push_back(instruction(Opcode::make_method, 1, 2, 0));
    entry.code.push_back(instruction(Opcode::return_value, 1));
    module.functions.push_back(
        child_function("Box", FunctionFlavor::class_constructor));
    module.functions.push_back(child_function("read", FunctionFlavor::method));
    return module;
}

[[nodiscard]] Module valid_derived_class_module() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.register_count = 2;
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::load_undefined, 0));
    entry.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 1, 1, 0));
    entry.code.push_back(instruction(Opcode::return_value, 1));

    auto constructor =
        child_function("Derived", FunctionFlavor::class_constructor);
    constructor.constructor_kind = ConstructorKind::derived;
    constructor.code.clear();
    constructor.code.push_back(instruction(Opcode::super_construct, 0, 0, 0));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(constructor));
    return module;
}

[[nodiscard]] bool has_code(const VerificationResult& result,
                            const VerificationCode code) {
    return std::any_of(result.errors.begin(), result.errors.end(),
                       [code](const VerificationError& error) {
                           return error.code == code;
                       });
}

[[nodiscard]] std::size_t count_code(const VerificationResult& result,
                                     const VerificationCode code) {
    return static_cast<std::size_t>(std::count_if(
        result.errors.begin(), result.errors.end(),
        [code](const VerificationError& error) { return error.code == code; }));
}

[[nodiscard]] bool has_code_at(const VerificationResult& result,
                               const VerificationCode code,
                               const InstructionIndex instruction_index) {
    return std::any_of(result.errors.begin(), result.errors.end(),
                       [code, instruction_index](const VerificationError& error) {
                           return error.code == code &&
                                  error.instruction_index == instruction_index;
                       });
}

[[nodiscard]] Module valid_catch_module() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.register_count = 2;
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_constant, 0, 0)); // 0
    function.code.push_back(instruction(Opcode::throw_value, 0));       // 1
    function.code.push_back(instruction(Opcode::complete_normal, 6));  // 2
    function.code.push_back(instruction(Opcode::load_exception, 1));   // 3
    function.code.push_back(instruction(Opcode::move, 0, 1));          // 4
    function.code.push_back(instruction(Opcode::complete_normal, 6));  // 5
    function.code.push_back(instruction(Opcode::return_value, 0));     // 6
    function.exception_regions.push_back(ExceptionRegion{
        0, 3, 3, 6, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    return module;
}

[[nodiscard]] Module valid_finally_module() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.register_count = 2;
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_constant, 0, 0)); // 0
    function.code.push_back(instruction(Opcode::complete_normal, 4));  // 1
    function.code.push_back(instruction(Opcode::load_true, 1));        // 2
    function.code.push_back(instruction(Opcode::end_finally));         // 3
    function.code.push_back(instruction(Opcode::return_value, 0));     // 4
    function.exception_regions.push_back(ExceptionRegion{
        0, 2, invalid_instruction_index, invalid_instruction_index, 2, 4,
        {0, 10}});
    return module;
}

[[nodiscard]] Module valid_nested_exception_module() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.register_count = 3;
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_constant, 0, 0)); // 0
    function.code.push_back(instruction(Opcode::throw_value, 0));       // 1
    function.code.push_back(instruction(Opcode::complete_normal, 6));  // 2
    function.code.push_back(instruction(Opcode::load_exception, 1));   // 3
    function.code.push_back(instruction(Opcode::move, 2, 1));          // 4
    function.code.push_back(instruction(Opcode::complete_normal, 6));  // 5
    function.code.push_back(instruction(Opcode::complete_normal, 9));  // 6
    function.code.push_back(instruction(Opcode::load_true, 2));        // 7
    function.code.push_back(instruction(Opcode::end_finally));         // 8
    function.code.push_back(instruction(Opcode::return_value, 0));     // 9

    // Canonical order is outer-before-inner, including when try_start is equal.
    function.exception_regions.push_back(ExceptionRegion{
        0, 7, invalid_instruction_index, invalid_instruction_index, 7, 9,
        {0, 10}});
    function.exception_regions.push_back(ExceptionRegion{
        0, 3, 3, 6, invalid_instruction_index, invalid_instruction_index,
        {0, 6}});
    return module;
}

void test_valid_small_module_and_dump() {
    auto module = valid_module();
    const auto result = verify(module);
    CHECK(result.ok());
    CHECK(static_cast<bool>(result));

    const auto first = module.dump();
    const auto second = module.dump();
    CHECK(first == second);
    CHECK(first.find("bytecode_module source=\"verify.ts\" entry=0") !=
          std::string::npos);
    CHECK(first.find("load_constant r0, k0") != std::string::npos);
    CHECK(first.find("return_value r0") != std::string::npos);
}

void test_valid_closure_capture() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"captured", LocalKind::var_binding});
    entry.register_count = 2;
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::load_undefined, 0));
    entry.code.push_back(instruction(Opcode::store_local, 0, 0));
    entry.code.push_back(instruction(Opcode::make_closure, 1, 1));
    entry.code.push_back(instruction(Opcode::return_value, 1));

    Function child;
    child.name = "read";
    child.span = {0, 10};
    child.parent_function = 0;
    child.register_count = 1;
    child.captures.push_back({CaptureSource::local, 0});
    child.code.push_back(instruction(Opcode::load_capture, 0, 0));
    child.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(child));

    CHECK(verify(module).ok());
}

void test_invalid_function_flavor() {
    auto module = valid_module();
    module.functions[0].flavor = static_cast<FunctionFlavor>(0xFFU);

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_flavor));
}

void test_constructor_kind_validity_and_compatibility() {
    auto module = valid_module();
    module.functions[0].constructor_kind = static_cast<ConstructorKind>(0xFFU);
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_constructor_kind));
    CHECK(verification_code_name(VerificationCode::invalid_constructor_kind) ==
          "invalid_constructor_kind");

    const auto incompatible = [](const FunctionFlavor flavor,
                                 const ConstructorKind kind) {
        auto candidate = valid_module();
        candidate.functions[0].flavor = flavor;
        candidate.functions[0].constructor_kind = kind;
        return candidate;
    };
    for (auto candidate : {
             incompatible(FunctionFlavor::ordinary_constructor,
                          ConstructorKind::none),
             incompatible(FunctionFlavor::ordinary_constructor,
                          ConstructorKind::derived),
             incompatible(FunctionFlavor::class_constructor,
                          ConstructorKind::none),
             incompatible(FunctionFlavor::method, ConstructorKind::base),
             incompatible(FunctionFlavor::script, ConstructorKind::base)}) {
        result = verify(candidate);
        CHECK(has_code(result, VerificationCode::invalid_constructor_metadata));
    }
    CHECK(verification_code_name(
              VerificationCode::invalid_constructor_metadata) ==
          "invalid_constructor_metadata");
}

void test_make_closure_rejects_method_target() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
    entry.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(child_function("method", FunctionFlavor::method));

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_creation));
    CHECK(has_code_at(result, VerificationCode::invalid_function_creation, 0));
}

void test_make_class_constructor_contract() {
    auto module = valid_class_module();
    CHECK(verify(module).ok());

    module.functions[1].flavor = FunctionFlavor::ordinary_constructor;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_creation));
    CHECK(has_code_at(result, VerificationCode::invalid_function_creation, 0));

    module = valid_class_module();
    module.functions[0].code[0].b = 99;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::function_out_of_bounds));
    CHECK(has_code_at(result, VerificationCode::function_out_of_bounds, 0));

    module = valid_class_module();
    module.functions[1].parent_function = invalid_function_index;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::closure_parent_mismatch));
    CHECK(has_code_at(result, VerificationCode::closure_parent_mismatch, 0));
}

void test_make_derived_class_constructor_contract() {
    auto module = valid_derived_class_module();
    CHECK(verify(module).ok());
    const auto dump = module.dump();
    CHECK(dump.find("constructor_kind=derived") != std::string::npos);
    CHECK(dump.find("make_derived_class_constructor r1, f1, superclass=r0") !=
          std::string::npos);
    CHECK(dump.find("super_construct destination=r0, argument_base=r0, "
                    "argument_count=0") != std::string::npos);

    module = valid_derived_class_module();
    module.functions[1].constructor_kind = ConstructorKind::base;
    auto result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_function_creation, 1));

    module = valid_derived_class_module();
    module.functions[0].code[1].c = 2;
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::register_out_of_bounds, 1));

    module = valid_derived_class_module();
    module.functions[0].code[0] = instruction(Opcode::nop);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 1));

    module = valid_derived_class_module();
    module.functions[1].parent_function = invalid_function_index;
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::closure_parent_mismatch, 1));

    module = valid_derived_class_module();
    module.functions[0].code[1].opcode = Opcode::make_class_constructor;
    module.functions[0].code[1].c = 0;
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_function_creation, 1));
}

void test_make_method_contract_and_home_object() {
    auto module = valid_class_module();
    module.functions[2].flavor = FunctionFlavor::ordinary_constructor;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_creation));
    CHECK(has_code_at(result, VerificationCode::invalid_function_creation, 1));

    module = valid_class_module();
    module.functions[0].code[1].b = 99;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::function_out_of_bounds));
    CHECK(has_code_at(result, VerificationCode::function_out_of_bounds, 1));

    module = valid_class_module();
    module.functions[0].code[1].c = 2;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_home_object));
    CHECK(has_code_at(result, VerificationCode::invalid_home_object, 1));

    module = valid_class_module();
    module.functions[0].code[1].c = 1;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_home_object));
    CHECK(has_code_at(result, VerificationCode::invalid_home_object, 1));
}

void test_synthetic_default_constructor_metadata() {
    auto module = valid_module();
    auto constructor =
        child_function("<default constructor>", FunctionFlavor::class_constructor);
    constructor.synthetic_default_constructor = true;
    module.functions.push_back(std::move(constructor));
    CHECK(verify(module).ok());

    module.functions[1].code[0] = instruction(Opcode::load_null, 0);
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_synthetic_default_constructor));

    module.functions[1] =
        child_function("<default constructor>", FunctionFlavor::class_constructor);
    module.functions[1].synthetic_default_constructor = true;
    module.functions[1].code[0].span = {0, 9};
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_synthetic_default_constructor));

    module = valid_module();
    constructor =
        child_function("<default derived>", FunctionFlavor::class_constructor);
    constructor.constructor_kind = ConstructorKind::derived;
    constructor.synthetic_default_constructor = true;
    constructor.code[0] =
        instruction(Opcode::super_construct_forward, 0, 0, 0, 0, {0, 10});
    module.functions.push_back(std::move(constructor));
    CHECK(verify(module).ok());
    CHECK(module.dump().find("constructor_kind=derived "
                             "synthetic_default_constructor") !=
          std::string::npos);
    CHECK(module.dump().find("super_construct_forward destination=r0") !=
          std::string::npos);

    module.functions[1].code[0] = instruction(
        Opcode::super_construct, 0, 0, 0, 0, {0, 10});
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_synthetic_default_constructor));
}

void test_super_construct_context_and_argument_layout() {
    auto module = valid_derived_class_module();
    auto& constructor = module.functions[1];
    constructor.register_count = 2;
    constructor.code.clear();
    constructor.code.push_back(instruction(Opcode::load_undefined, 1));
    constructor.code.push_back(instruction(Opcode::super_construct, 0, 1, 1));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    CHECK(verify(module).ok());

    module.functions[1].code[1] =
        instruction(Opcode::super_construct, 0, 1, 0);
    auto result = verify(module);
    CHECK(has_code_at(
        result,
        VerificationCode::invalid_empty_super_construct_argument_base, 1));
    CHECK(verification_code_name(
              VerificationCode::invalid_empty_super_construct_argument_base) ==
          "invalid_empty_super_construct_argument_base");

    module = valid_derived_class_module();
    module.functions[1].register_count = 2;
    module.functions[1].code[0] =
        instruction(Opcode::super_construct, 0, 1, 2);
    result = verify(module);
    CHECK(has_code_at(result,
                      VerificationCode::super_construct_arguments_out_of_bounds,
                      0));

    module = valid_derived_class_module();
    module.functions[1].register_count = 2;
    module.functions[1].code[0] =
        instruction(Opcode::super_construct, 0, 1, 1);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 0));

    module = valid_derived_class_module();
    module.functions[1].code[0] =
        instruction(Opcode::super_construct_forward, 0);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_super_operation, 0));

    module = valid_derived_class_module();
    module.functions[0].code[1] =
        instruction(Opcode::make_class_constructor, 1, 1);
    module.functions[1].constructor_kind = ConstructorKind::base;
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_super_operation, 0));

    module = valid_class_module();
    module.functions[2].code[0] =
        instruction(Opcode::super_construct, 0, 0, 0);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_super_operation, 0));
}

void test_super_property_and_new_target_context_contracts() {
    auto module = valid_class_module();
    auto& method = module.functions[2];
    method.constants = {Constant::string("value")};
    method.register_count = 2;
    method.code.clear();
    method.code.push_back(instruction(Opcode::load_undefined, 0));
    method.code.push_back(instruction(Opcode::get_super_property, 1, 0, 0));
    method.code.push_back(instruction(Opcode::return_value, 1));
    CHECK(verify(module).ok());
    CHECK(module.dump().find(
              "get_super_property r1, receiver=r0, key=k0") !=
          std::string::npos);

    module.functions[2].code[0] = instruction(Opcode::nop);
    auto result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 1));

    module = valid_class_module();
    auto& computed = module.functions[2];
    computed.register_count = 4;
    computed.code.clear();
    computed.code.push_back(instruction(Opcode::load_undefined, 0));
    computed.code.push_back(instruction(Opcode::load_undefined, 1));
    computed.code.push_back(
        instruction(Opcode::get_computed_super_property, 2, 0, 1));
    computed.code.push_back(instruction(Opcode::return_value, 2));
    result = verify(module);
    CHECK(has_code_at(
        result, VerificationCode::unnormalized_property_key_register, 2));
    computed.code.insert(computed.code.begin() + 2,
                         instruction(Opcode::to_property_key, 3, 1));
    computed.code[3] =
        instruction(Opcode::get_computed_super_property, 2, 0, 3);
    CHECK(verify(module).ok());

    module = valid_module();
    auto& script = module.functions[0];
    script.constants = {Constant::string("value")};
    script.register_count = 2;
    script.code.clear();
    script.code.push_back(instruction(Opcode::load_undefined, 0));
    script.code.push_back(instruction(Opcode::get_super_property, 1, 0, 0));
    script.code.push_back(instruction(Opcode::return_value, 1));
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_super_operation, 1));

    module = valid_module();
    module.functions[0].register_count = 1;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(
        instruction(Opcode::load_new_target, 0));
    module.functions[0].code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::invalid_new_target_operation, 0));
    CHECK(verification_code_name(
              VerificationCode::invalid_new_target_operation) ==
          "invalid_new_target_operation");

    module = valid_class_module();
    module.functions[2].code[0] = instruction(Opcode::load_new_target, 0);
    CHECK(verify(module).ok());
}

void test_class_creation_exceptional_edges_preserve_incoming_registers() {
    auto module = valid_class_module();
    auto& constructor = module.functions[0];
    constructor.register_count = 2;
    constructor.code.clear();
    constructor.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
    constructor.code.push_back(instruction(Opcode::jump, 4));
    constructor.code.push_back(instruction(Opcode::load_exception, 1));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    constructor.code.push_back(instruction(Opcode::return_value, 0));
    constructor.exception_regions.push_back(ExceptionRegion{
        0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    auto result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 3));

    module = valid_class_module();
    auto& method = module.functions[0];
    method.register_count = 3;
    method.code.clear();
    method.code.push_back(instruction(Opcode::make_class_constructor, 0, 1));
    method.code.push_back(instruction(Opcode::make_method, 1, 2, 0));
    method.code.push_back(instruction(Opcode::jump, 5));
    method.code.push_back(instruction(Opcode::load_exception, 2));
    method.code.push_back(instruction(Opcode::return_value, 1));
    method.code.push_back(instruction(Opcode::return_value, 1));
    method.exception_regions.push_back(ExceptionRegion{
        1, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 4));

    module = valid_derived_class_module();
    auto& derived_creation = module.functions[0];
    derived_creation.register_count = 3;
    derived_creation.code.clear();
    derived_creation.code.push_back(instruction(Opcode::load_undefined, 0));
    derived_creation.code.push_back(
        instruction(Opcode::make_derived_class_constructor, 1, 1, 0));
    derived_creation.code.push_back(instruction(Opcode::jump, 5));
    derived_creation.code.push_back(instruction(Opcode::load_exception, 2));
    derived_creation.code.push_back(instruction(Opcode::return_value, 1));
    derived_creation.code.push_back(instruction(Opcode::return_value, 1));
    derived_creation.exception_regions.push_back(ExceptionRegion{
        1, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 4));

    module = valid_derived_class_module();
    auto& super_constructor = module.functions[1];
    super_constructor.register_count = 2;
    super_constructor.code.clear();
    super_constructor.code.push_back(
        instruction(Opcode::super_construct, 0, 0, 0));
    super_constructor.code.push_back(instruction(Opcode::jump, 4));
    super_constructor.code.push_back(instruction(Opcode::load_exception, 1));
    super_constructor.code.push_back(instruction(Opcode::return_value, 0));
    super_constructor.code.push_back(instruction(Opcode::return_value, 0));
    super_constructor.exception_regions.push_back(ExceptionRegion{
        0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 3));

    module = valid_class_module();
    auto& super_read = module.functions[2];
    super_read.constants = {Constant::string("value")};
    super_read.register_count = 3;
    super_read.code.clear();
    super_read.code.push_back(instruction(Opcode::load_undefined, 0));
    super_read.code.push_back(
        instruction(Opcode::get_super_property, 1, 0, 0));
    super_read.code.push_back(instruction(Opcode::jump, 5));
    super_read.code.push_back(instruction(Opcode::load_exception, 2));
    super_read.code.push_back(instruction(Opcode::return_value, 1));
    super_read.code.push_back(instruction(Opcode::return_value, 1));
    super_read.exception_regions.push_back(ExceptionRegion{
        1, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 4));

    module = valid_derived_class_module();
    auto& this_load = module.functions[1];
    this_load.register_count = 2;
    this_load.code.clear();
    this_load.code.push_back(instruction(Opcode::load_this, 0));
    this_load.code.push_back(instruction(Opcode::jump, 4));
    this_load.code.push_back(instruction(Opcode::load_exception, 1));
    this_load.code.push_back(instruction(Opcode::return_value, 0));
    this_load.code.push_back(instruction(Opcode::return_value, 0));
    this_load.exception_regions.push_back(ExceptionRegion{
        0, 2, 2, 4, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 3));
}

void test_invalid_opcode() {
    auto module = valid_module();
    module.functions[0].code[0].opcode = static_cast<Opcode>(0xFFU);
    const auto result = verify(module);
    CHECK(!result.ok());
    CHECK(has_code(result, VerificationCode::invalid_opcode));
}

void test_invalid_register() {
    auto module = valid_module();
    module.functions[0].code[0].a = 1;
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::register_out_of_bounds));
}

void test_invalid_constant() {
    auto module = valid_module();
    module.functions[0].code[0].b = 1;
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::constant_out_of_bounds));
}

void test_invalid_function_and_parent_relation() {
    auto module = valid_module();
    module.functions[0].code[0] = instruction(Opcode::make_closure, 0, 4);
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::function_out_of_bounds));

    module = valid_module();
    module.functions[0].register_count = 1;
    module.functions[0].code[0] = instruction(Opcode::make_closure, 0, 1);
    Function child;
    child.name = "detached";
    child.span = {0, 1};
    child.parent_function = invalid_function_index;
    child.register_count = 1;
    child.code.push_back(instruction(Opcode::load_undefined, 0));
    child.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(child));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_parent));
    CHECK(has_code(result, VerificationCode::closure_parent_mismatch));
}

void test_invalid_jump() {
    auto module = valid_module();
    module.functions[0].code[0] = instruction(Opcode::jump, 99);
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::jump_out_of_bounds));
}

void test_nonzero_unused_operand() {
    auto module = valid_module();
    module.functions[0].code[0] = instruction(Opcode::load_undefined, 0, 7);
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::nonzero_unused_operand));
}

void test_fallthrough_and_missing_terminal() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.constants.clear();
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_undefined, 0));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::control_flow_fallthrough));
    CHECK(has_code(result, VerificationCode::no_reachable_terminal));

    function.code.clear();
    function.code.push_back(instruction(Opcode::jump, 0));
    function.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::no_reachable_terminal));
    CHECK(!has_code(result, VerificationCode::control_flow_fallthrough));
}

void test_invalid_capture_metadata_and_operand() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"captured", LocalKind::var_binding});
    entry.register_count = 2;
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
    entry.code.push_back(instruction(Opcode::return_value, 0));

    Function child;
    child.name = "bad_capture";
    child.span = {0, 1};
    child.parent_function = 0;
    child.register_count = 1;
    child.captures.push_back({CaptureSource::local, 2});
    child.code.push_back(instruction(Opcode::load_capture, 0, 1));
    child.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(child));

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::capture_source_out_of_bounds));
    CHECK(has_code(result, VerificationCode::capture_out_of_bounds));
}

void test_call_argument_range_and_unused_base() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.register_count = 2;
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_undefined, 0));
    function.code.push_back(instruction(Opcode::call, 1, 0, 1, 2));
    function.code.push_back(instruction(Opcode::return_value, 1));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::call_arguments_out_of_bounds));

    function.code[1] = instruction(Opcode::call, 1, 0, 1, 0);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_empty_call_argument_base));
}

void test_definite_register_initialization() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.constants.clear();
    function.code.clear();
    function.code.push_back(instruction(Opcode::return_value, 0));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::uninitialized_register));

    function.register_count = 2;
    function.constants.push_back(Constant::number(1.0));
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_true, 0));
    function.code.push_back(instruction(Opcode::jump_if_truthy, 0, 4));
    function.code.push_back(instruction(Opcode::load_constant, 1, 0));
    function.code.push_back(instruction(Opcode::jump, 5));
    function.code.push_back(instruction(Opcode::nop));
    function.code.push_back(instruction(Opcode::return_value, 1));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::uninitialized_register));

    function.code[4] = instruction(Opcode::load_constant, 1, 0);
    CHECK(verify(module).ok());
}

void test_source_spans() {
    auto module = valid_module();
    module.functions[0].code[0].span = {0, 100};
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_instruction_span));
}

void test_module_header_and_slot_metadata() {
    auto module = valid_module();
    module.source.reset();
    module.entry_function = 9;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::missing_source));
    CHECK(has_code(result, VerificationCode::invalid_entry_function));

    module = valid_module();
    auto& function = module.functions[0];
    function.parameter_slots.push_back(1);
    function.code[0] = instruction(Opcode::load_local, 0, 0);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_parameter_slot));
    CHECK(has_code(result, VerificationCode::local_out_of_bounds));
}

void test_invalid_capture_source_and_parent_cycle() {
    auto module = valid_module();
    Function first;
    first.name = "first";
    first.span = {0, 1};
    first.parent_function = 2;
    first.register_count = 1;
    first.captures.push_back(
        {static_cast<CaptureSource>(0xFFU), 0});
    first.code.push_back(instruction(Opcode::load_undefined, 0));
    first.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(first);

    Function second = first;
    second.name = "second";
    second.parent_function = 1;
    second.captures.clear();
    module.functions.push_back(std::move(second));

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_function_parent));
    CHECK(has_code(result, VerificationCode::invalid_capture_source));
}

void test_runtime_allocation_limits() {
    auto module = valid_module();
    module.functions[0].local_count = std::numeric_limits<std::uint32_t>::max();
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));

    module = valid_module();
    module.functions[0].register_count =
        std::numeric_limits<std::uint32_t>::max();
    result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));
}

void test_lexical_opcode_kinds_and_missing_metadata() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.local_count = 3;
    function.locals = {
        LocalDescriptor{"varLocal", LocalKind::var_binding},
        LocalDescriptor{"catchLocal", LocalKind::catch_binding},
        LocalDescriptor{"parameterLocal", LocalKind::parameter},
    };
    function.parameter_slots = {2};
    function.register_count = 2;
    function.code.clear();
    function.code.push_back(instruction(Opcode::prepare_parameter, 0));
    function.code.push_back(instruction(Opcode::load_parameter_value, 1, 1));
    function.code.push_back(instruction(Opcode::activate_lexical, 0));
    function.code.push_back(instruction(Opcode::clone_lexical, 1));
    function.code.push_back(instruction(Opcode::load_undefined, 0));
    function.code.push_back(instruction(Opcode::initialize_local, 0, 0));
    function.code.push_back(instruction(Opcode::return_value, 0));
    auto result = verify(module);
    CHECK(count_code(result, VerificationCode::invalid_lexical_operation) == 5U);

    module = valid_module();
    auto& legacy = module.functions[0];
    legacy.local_count = 1;
    legacy.code.insert(legacy.code.begin(),
                       instruction(Opcode::activate_lexical, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_local_metadata));
}

void test_self_slot_and_read_only_self() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.local_count = 1;
    function.locals.push_back(
        LocalDescriptor{"notSelf", LocalKind::var_binding});
    function.self_slot = 0;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_self_slot));

    module = valid_module();
    auto& self_function = module.functions[0];
    self_function.local_count = 1;
    self_function.locals.push_back(
        LocalDescriptor{"self", LocalKind::function_self});
    self_function.self_slot = 0;
    self_function.code.insert(self_function.code.begin() + 1,
                              instruction(Opcode::store_local, 0, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_lexical_operation));
}

void test_static_lexical_initialization_errors() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.local_count = 1;
    function.locals.push_back(
        LocalDescriptor{"value", LocalKind::let_binding});
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_undefined, 0));
    function.code.push_back(instruction(Opcode::activate_lexical, 0));
    function.code.push_back(instruction(Opcode::initialize_local, 0, 0));
    function.code.push_back(instruction(Opcode::initialize_local, 0, 0));
    function.code.push_back(instruction(Opcode::return_value, 0));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_lexical_operation));

    module = valid_module();
    auto& clone = module.functions[0];
    clone.local_count = 1;
    clone.locals.push_back(
        LocalDescriptor{"value", LocalKind::let_binding});
    clone.code.insert(clone.code.begin(),
                      instruction(Opcode::clone_lexical, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_lexical_operation));
}

void test_immutable_capture_store() {
    auto module = valid_module();
    auto& entry = module.functions[0];
    entry.local_count = 1;
    entry.locals.push_back(LocalDescriptor{"fixed", LocalKind::const_binding});
    entry.register_count = 1;
    entry.code.clear();
    entry.code.push_back(instruction(Opcode::make_closure, 0, 1));
    entry.code.push_back(instruction(Opcode::return_value, 0));

    Function child;
    child.name = "writeFixed";
    child.span = {0, 10};
    child.parent_function = 0;
    child.register_count = 1;
    child.captures.push_back({CaptureSource::local, 0, "fixed"});
    child.code.push_back(instruction(Opcode::load_undefined, 0));
    child.code.push_back(instruction(Opcode::store_capture, 0, 0));
    child.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(child));

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_lexical_operation));
}

void test_valid_exception_regions() {
    const auto catch_module = valid_catch_module();
    CHECK(verify(catch_module).ok());

    const auto finally_module = valid_finally_module();
    CHECK(verify(finally_module).ok());

    const auto nested_module = valid_nested_exception_module();
    CHECK(verify(nested_module).ok());
}

void test_invalid_exception_region_ranges() {
    auto module = valid_finally_module();
    module.functions[0].exception_regions[0].try_start = 2;
    module.functions[0].exception_regions[0].try_end = 1;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_finally_module();
    module.functions[0].exception_regions[0].try_end = 99;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_finally_module();
    module.functions[0].exception_regions[0].try_end =
        module.functions[0].exception_regions[0].try_start;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));
}

void test_missing_exception_handler_pairs() {
    auto module = valid_catch_module();
    module.functions[0].exception_regions[0].catch_end =
        invalid_instruction_index;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_finally_module();
    module.functions[0].exception_regions[0].finally_end =
        invalid_instruction_index;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_finally_module();
    auto& region = module.functions[0].exception_regions[0];
    region.finally_start = invalid_instruction_index;
    region.finally_end = invalid_instruction_index;
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));
}

void test_invalid_handler_entry_and_terminator() {
    auto module = valid_catch_module();
    module.functions[0].code[3] = instruction(Opcode::nop);
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_handler_instruction));

    module = valid_finally_module();
    module.functions[0].code[3] = instruction(Opcode::nop);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_handler_instruction));

    module = valid_module();
    module.functions[0].register_count = 2;
    module.functions[0].code.insert(module.functions[0].code.begin(),
                                    instruction(Opcode::load_exception, 1));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_handler_instruction));
}

void test_crossing_duplicate_and_noncanonical_regions() {
    auto module = valid_nested_exception_module();
    auto& crossing = module.functions[0].exception_regions[1];
    crossing.try_start = 1;
    crossing.catch_end = 10;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::crossing_exception_regions));

    module = valid_nested_exception_module();
    module.functions[0].exception_regions.push_back(
        module.functions[0].exception_regions[0]);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_nested_exception_module();
    std::swap(module.functions[0].exception_regions[0],
              module.functions[0].exception_regions[1]);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));
}

void test_ordinary_jump_into_exception_handler() {
    auto module = valid_catch_module();
    module.functions[0].code[2] = instruction(Opcode::jump, 3);
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));
}

void test_completion_jump_into_exception_handler() {
    auto module = valid_catch_module();
    module.functions[0].code[2] = instruction(Opcode::complete_normal, 3);
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));

    module = valid_finally_module();
    module.functions[0].code[1] = instruction(Opcode::complete_normal, 2);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));
}

void test_ordinary_jump_cannot_bypass_finally() {
    auto module = valid_finally_module();
    module.functions[0].code[1] = instruction(Opcode::jump, 4);
    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));
}

void test_handler_edge_integrity() {
    auto module = valid_finally_module();
    module.functions[0].exception_regions[0].finally_start = 3;
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_exception_region));

    module = valid_finally_module();
    module.functions[0].code[2] = instruction(Opcode::jump, 4);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));

    module = valid_catch_module();
    module.functions[0].code[4] = instruction(Opcode::jump, 3);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::illegal_handler_jump));
}

void test_property_keys_and_literal_resource_operands() {
    for (const auto opcode : {Opcode::define_property, Opcode::get_property,
                              Opcode::set_property}) {
        auto make_module = [opcode](const std::uint32_t key) {
            auto module = valid_module();
            auto& function = module.functions[0];
            function.register_count = 3;
            function.constants = {Constant::number(42.0)};
            function.code.clear();
            function.code.push_back(instruction(Opcode::load_undefined, 0));
            function.code.push_back(instruction(Opcode::load_undefined, 1));
            if (opcode == Opcode::get_property) {
                function.code.push_back(
                    instruction(opcode, 2, 0, key));
                function.code.push_back(instruction(Opcode::return_value, 2));
            } else {
                function.code.push_back(
                    instruction(opcode, 0, key, 1));
                function.code.push_back(instruction(Opcode::return_value, 0));
            }
            return module;
        };

        auto result = verify(make_module(0));
        CHECK(has_code(result, VerificationCode::invalid_property_key));
        CHECK(has_code_at(result, VerificationCode::invalid_property_key, 2));

        result = verify(make_module(1));
        CHECK(has_code(result, VerificationCode::constant_out_of_bounds));
        CHECK(has_code_at(result, VerificationCode::constant_out_of_bounds, 2));
    }

    auto module = valid_module();
    auto& object_function = module.functions[0];
    object_function.register_count = 1;
    object_function.code.clear();
    object_function.code.push_back(instruction(
        Opcode::new_object, 0, std::numeric_limits<std::uint32_t>::max()));
    object_function.code.push_back(instruction(Opcode::return_value, 0));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));
    CHECK(has_code_at(result, VerificationCode::resource_limit_exceeded, 0));

    module = valid_module();
    auto& array_function = module.functions[0];
    array_function.register_count = 1;
    array_function.code.clear();
    array_function.code.push_back(instruction(
        Opcode::new_array, 0, std::numeric_limits<std::uint32_t>::max()));
    array_function.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));
    CHECK(has_code_at(result, VerificationCode::resource_limit_exceeded, 0));

    module = valid_module();
    auto& element_function = module.functions[0];
    element_function.register_count = 2;
    element_function.code.clear();
    element_function.code.push_back(instruction(Opcode::new_array, 0, 0));
    element_function.code.push_back(instruction(Opcode::load_undefined, 1));
    element_function.code.push_back(instruction(
        Opcode::define_array_element, 0,
        std::numeric_limits<std::uint32_t>::max(), 1));
    element_function.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));
    CHECK(has_code_at(result, VerificationCode::resource_limit_exceeded, 2));

    module = valid_module();
    auto& boundary_element_function = module.functions[0];
    boundary_element_function.register_count = 2;
    boundary_element_function.code.clear();
    boundary_element_function.code.push_back(
        instruction(Opcode::new_array, 0, 0));
    boundary_element_function.code.push_back(
        instruction(Opcode::load_undefined, 1));
    boundary_element_function.code.push_back(instruction(
        Opcode::define_array_element, 0, 1'000'000U, 1));
    boundary_element_function.code.push_back(
        instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));
    CHECK(has_code_at(result, VerificationCode::resource_limit_exceeded, 2));
}

void test_computed_property_key_register_provenance() {
    for (const auto opcode : {Opcode::define_computed_property,
                              Opcode::get_computed_property,
                              Opcode::set_computed_property}) {
        auto module = valid_module();
        auto& function = module.functions[0];
        function.register_count = 4;
        function.code.clear();
        function.code.push_back(instruction(Opcode::new_object, 0, 0));
        function.code.push_back(instruction(Opcode::load_undefined, 1));
        function.code.push_back(instruction(Opcode::load_undefined, 2));
        if (opcode == Opcode::get_computed_property) {
            function.code.push_back(instruction(opcode, 3, 0, 1));
            function.code.push_back(instruction(Opcode::return_value, 3));
        } else {
            function.code.push_back(instruction(opcode, 0, 1, 2));
            function.code.push_back(instruction(Opcode::return_value, 0));
        }

        const auto result = verify(module);
        CHECK(has_code(
            result, VerificationCode::unnormalized_property_key_register));
        CHECK(has_code_at(
            result, VerificationCode::unnormalized_property_key_register, 3));
    }

    auto module = valid_module();
    auto& normalized = module.functions[0];
    normalized.register_count = 4;
    normalized.code.clear();
    normalized.code.push_back(instruction(Opcode::new_object, 0, 0));
    normalized.code.push_back(instruction(Opcode::load_undefined, 1));
    normalized.code.push_back(instruction(Opcode::to_property_key, 2, 1));
    normalized.code.push_back(
        instruction(Opcode::get_computed_property, 3, 0, 2));
    normalized.code.push_back(instruction(Opcode::return_value, 3));
    CHECK(verify(module).ok());

    module = valid_module();
    auto& moved = module.functions[0];
    moved.register_count = 5;
    moved.code.clear();
    moved.code.push_back(instruction(Opcode::new_object, 0, 0));
    moved.code.push_back(instruction(Opcode::load_undefined, 1));
    moved.code.push_back(instruction(Opcode::to_property_key, 2, 1));
    moved.code.push_back(instruction(Opcode::move, 3, 2));
    moved.code.push_back(
        instruction(Opcode::get_computed_property, 4, 0, 3));
    moved.code.push_back(instruction(Opcode::return_value, 4));
    CHECK(verify(module).ok());

    module = valid_module();
    auto& joined = module.functions[0];
    joined.register_count = 5;
    joined.code.clear();
    joined.code.push_back(instruction(Opcode::new_object, 0, 0));       // 0
    joined.code.push_back(instruction(Opcode::load_true, 1));           // 1
    joined.code.push_back(instruction(Opcode::jump_if_truthy, 1, 5));  // 2
    joined.code.push_back(instruction(Opcode::load_undefined, 2));      // 3
    joined.code.push_back(instruction(Opcode::jump, 7));                // 4
    joined.code.push_back(instruction(Opcode::load_undefined, 3));      // 5
    joined.code.push_back(instruction(Opcode::to_property_key, 2, 3)); // 6
    joined.code.push_back(
        instruction(Opcode::get_computed_property, 4, 0, 2));          // 7
    joined.code.push_back(instruction(Opcode::return_value, 4));        // 8

    const auto joined_result = verify(module);
    CHECK(has_code(
        joined_result, VerificationCode::unnormalized_property_key_register));
    CHECK(has_code_at(
        joined_result, VerificationCode::unnormalized_property_key_register, 7));
    CHECK(!has_code(joined_result, VerificationCode::uninitialized_register));
}

void test_receiver_call_layout_and_initialization() {
    auto module = valid_module();
    auto& valid = module.functions[0];
    valid.register_count = 3;
    valid.code.clear();
    valid.code.push_back(instruction(Opcode::load_constant, 0, 0));
    valid.code.push_back(instruction(Opcode::load_undefined, 1));
    valid.code.push_back(instruction(Opcode::call_with_receiver, 2, 0, 1, 0));
    valid.code.push_back(instruction(Opcode::return_value, 2));
    CHECK(verify(module).ok());

    module = valid_module();
    auto& empty_layout = module.functions[0];
    empty_layout.register_count = 3;
    empty_layout.code.clear();
    empty_layout.code.push_back(instruction(Opcode::load_constant, 0, 0));
    empty_layout.code.push_back(
        instruction(Opcode::call_with_receiver, 2, 0, 3, 0));
    empty_layout.code.push_back(instruction(Opcode::return_value, 2));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_receiver_call_layout));
    CHECK(has_code_at(result, VerificationCode::invalid_receiver_call_layout, 1));

    module = valid_module();
    auto& overflowing_layout = module.functions[0];
    overflowing_layout.register_count = 4;
    overflowing_layout.code.clear();
    overflowing_layout.code.push_back(instruction(Opcode::load_constant, 0, 0));
    overflowing_layout.code.push_back(instruction(Opcode::load_undefined, 2));
    overflowing_layout.code.push_back(instruction(Opcode::load_undefined, 3));
    overflowing_layout.code.push_back(
        instruction(Opcode::call_with_receiver, 1, 0, 2, 2));
    overflowing_layout.code.push_back(instruction(Opcode::return_value, 1));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::invalid_receiver_call_layout));
    CHECK(has_code_at(result, VerificationCode::invalid_receiver_call_layout, 3));

    module = valid_module();
    auto& missing_receiver = module.functions[0];
    missing_receiver.register_count = 3;
    missing_receiver.code.clear();
    missing_receiver.code.push_back(instruction(Opcode::load_constant, 0, 0));
    missing_receiver.code.push_back(
        instruction(Opcode::call_with_receiver, 2, 0, 1, 0));
    missing_receiver.code.push_back(instruction(Opcode::return_value, 2));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::uninitialized_register));
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 1));

    module = valid_module();
    auto& missing_argument = module.functions[0];
    missing_argument.register_count = 4;
    missing_argument.code.clear();
    missing_argument.code.push_back(instruction(Opcode::load_constant, 0, 0));
    missing_argument.code.push_back(instruction(Opcode::load_undefined, 1));
    missing_argument.code.push_back(
        instruction(Opcode::call_with_receiver, 3, 0, 1, 1));
    missing_argument.code.push_back(instruction(Opcode::return_value, 3));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::uninitialized_register));
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 2));
}

void test_construct_and_instanceof_operands_layout_and_initialization() {
    auto valid_construct_module = [] {
        auto module = valid_module();
        auto& function = module.functions[0];
        function.register_count = 5;
        function.code.clear();
        function.code.push_back(instruction(Opcode::load_constant, 0, 0));
        function.code.push_back(instruction(Opcode::load_undefined, 1));
        function.code.push_back(instruction(Opcode::load_undefined, 2));
        function.code.push_back(instruction(Opcode::construct, 3, 0, 2, 1));
        function.code.push_back(instruction(Opcode::instance_of, 4, 3, 0));
        function.code.push_back(instruction(Opcode::return_value, 4));
        return module;
    };

    auto module = valid_construct_module();
    CHECK(verify(module).ok());
    const auto dump = module.dump();
    CHECK(dump.find("construct destination=r3, constructor=r0, "
                    "argument_base=r2, argument_count=1") != std::string::npos);
    CHECK(dump.find("instance_of destination=r4, value=r3, constructor=r0") !=
          std::string::npos);

    module = valid_construct_module();
    module.functions[0].code[3] = instruction(Opcode::construct, 3, 0, 2, 0);
    auto result = verify(module);
    CHECK(has_code(result,
                   VerificationCode::invalid_empty_construct_argument_base));
    CHECK(verification_code_name(
              VerificationCode::invalid_empty_construct_argument_base) ==
          "invalid_empty_construct_argument_base");

    module = valid_construct_module();
    module.functions[0].code[3] = instruction(Opcode::construct, 3, 0, 4, 2);
    result = verify(module);
    CHECK(has_code(result, VerificationCode::construct_arguments_out_of_bounds));
    CHECK(has_code_at(result, VerificationCode::construct_arguments_out_of_bounds,
                      3));
    CHECK(verification_code_name(
              VerificationCode::construct_arguments_out_of_bounds) ==
          "construct_arguments_out_of_bounds");

    module = valid_construct_module();
    module.functions[0].code[3] = instruction(
        Opcode::construct, 3, 0, 1,
        std::numeric_limits<std::uint32_t>::max());
    result = verify(module);
    CHECK(has_code(result, VerificationCode::construct_arguments_out_of_bounds));
    CHECK(has_code(result, VerificationCode::resource_limit_exceeded));

    for (const auto malformed : {
             instruction(Opcode::construct, 5, 0, 0, 0),
             instruction(Opcode::construct, 3, 5, 0, 0),
             instruction(Opcode::instance_of, 5, 3, 0),
             instruction(Opcode::instance_of, 4, 5, 0),
             instruction(Opcode::instance_of, 4, 3, 5)}) {
        module = valid_construct_module();
        const auto index = malformed.opcode == Opcode::construct ? 3U : 4U;
        module.functions[0].code[index] = malformed;
        result = verify(module);
        CHECK(has_code(result, VerificationCode::register_out_of_bounds));
        CHECK(has_code_at(result, VerificationCode::register_out_of_bounds,
                          index));
    }

    module = valid_construct_module();
    module.functions[0].code[2] = instruction(Opcode::nop);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 3));

    module = valid_construct_module();
    module.functions[0].code[4] = instruction(Opcode::instance_of, 4, 1, 2);
    module.functions[0].code[2] = instruction(Opcode::nop);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::uninitialized_register, 4));

    module = valid_construct_module();
    module.functions[0].code[4] = instruction(Opcode::instance_of, 4, 3, 0, 1);
    result = verify(module);
    CHECK(has_code_at(result, VerificationCode::nonzero_unused_operand, 4));
}

void test_throwing_opcodes_preserve_exceptional_register_state() {
    const auto check_destination = [](Module module,
                                      const Instruction throwing,
                                      const RegisterIndex destination,
                                      const RegisterIndex exception_register) {
        auto& function = module.functions[0];
        const auto try_start = static_cast<InstructionIndex>(function.code.size());
        function.code.push_back(throwing);
        const auto normal_jump = static_cast<InstructionIndex>(function.code.size());
        function.code.push_back(instruction(Opcode::jump, 0));
        const auto catch_start = static_cast<InstructionIndex>(function.code.size());
        function.code.push_back(
            instruction(Opcode::load_exception, exception_register));
        const auto handler_read =
            static_cast<InstructionIndex>(function.code.size());
        function.code.push_back(instruction(Opcode::return_value, destination));
        const auto catch_end = static_cast<InstructionIndex>(function.code.size());
        const auto normal_target = catch_end;
        function.code[normal_jump].a = normal_target;
        function.code.push_back(instruction(Opcode::return_value, destination));
        function.exception_regions.push_back(ExceptionRegion{
            try_start, catch_start, catch_start, catch_end,
            invalid_instruction_index, invalid_instruction_index, {0, 10}});

        const auto result = verify(module);
        CHECK(has_code(result, VerificationCode::uninitialized_register));
        CHECK(has_code_at(result, VerificationCode::uninitialized_register,
                          handler_read));
    };

    auto module = valid_module();
    module.functions[0].register_count = 3;
    module.functions[0].code.clear();
    check_destination(std::move(module), instruction(Opcode::new_object, 1, 0),
                      1, 2);

    module = valid_module();
    module.functions[0].register_count = 3;
    module.functions[0].code.clear();
    check_destination(std::move(module), instruction(Opcode::new_array, 1, 0),
                      1, 2);

    module = valid_module();
    module.functions[0].register_count = 4;
    module.functions[0].constants = {Constant::string("value")};
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 0));
    check_destination(std::move(module),
                      instruction(Opcode::get_property, 2, 0, 0), 2, 3);

    module = valid_module();
    module.functions[0].register_count = 5;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 0));
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 1));
    module.functions[0].code.push_back(instruction(Opcode::to_property_key, 1, 1));
    check_destination(std::move(module),
                      instruction(Opcode::get_computed_property, 3, 0, 1), 3, 4);

    module = valid_module();
    module.functions[0].register_count = 3;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 0));
    check_destination(std::move(module),
                      instruction(Opcode::to_property_key, 1, 0), 1, 2);

    module = valid_module();
    module.functions[0].register_count = 5;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_constant, 0, 0));
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 1));
    check_destination(std::move(module),
                      instruction(Opcode::call_with_receiver, 3, 0, 1, 0), 3, 4);

    module = valid_module();
    module.functions[0].register_count = 3;
    module.functions[0].code.clear();
    Function child;
    child.name = "allocated_closure";
    child.span = {0, 10};
    child.parent_function = 0;
    child.register_count = 1;
    child.code.push_back(instruction(Opcode::load_undefined, 0));
    child.code.push_back(instruction(Opcode::return_value, 0));
    module.functions.push_back(std::move(child));
    check_destination(std::move(module),
                      instruction(Opcode::make_closure, 1, 1), 1, 2);

    module = valid_module();
    module.functions[0].register_count = 4;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_constant, 0, 0));
    check_destination(std::move(module),
                      instruction(Opcode::construct, 2, 0, 0, 0), 2, 3);

    module = valid_module();
    module.functions[0].register_count = 5;
    module.functions[0].code.clear();
    module.functions[0].code.push_back(instruction(Opcode::load_constant, 0, 0));
    module.functions[0].code.push_back(instruction(Opcode::load_undefined, 1));
    check_destination(std::move(module),
                      instruction(Opcode::instance_of, 3, 1, 0), 3, 4);
}

void test_corrupted_object_array_property_operands_are_rejected() {
    auto module = valid_module();
    auto& object = module.functions[0];
    object.register_count = 1;
    object.code.clear();
    object.code.push_back(instruction(Opcode::new_object, 0, 0, 1));
    object.code.push_back(instruction(Opcode::return_value, 0));
    auto result = verify(module);
    CHECK(has_code(result, VerificationCode::nonzero_unused_operand));
    CHECK(has_code_at(result, VerificationCode::nonzero_unused_operand, 0));

    module = valid_module();
    auto& property = module.functions[0];
    property.register_count = 2;
    property.constants = {Constant::string("value")};
    property.code.clear();
    property.code.push_back(instruction(Opcode::new_object, 0, 1));
    property.code.push_back(instruction(Opcode::load_undefined, 1));
    property.code.push_back(instruction(Opcode::define_property, 0, 0, 1, 1));
    property.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::nonzero_unused_operand));
    CHECK(has_code_at(result, VerificationCode::nonzero_unused_operand, 2));

    module = valid_module();
    auto& conversion = module.functions[0];
    conversion.register_count = 2;
    conversion.code.clear();
    conversion.code.push_back(instruction(Opcode::load_undefined, 0));
    conversion.code.push_back(instruction(Opcode::to_property_key, 1, 0, 1));
    conversion.code.push_back(instruction(Opcode::return_value, 1));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::nonzero_unused_operand));
    CHECK(has_code_at(result, VerificationCode::nonzero_unused_operand, 1));

    module = valid_module();
    auto& computed = module.functions[0];
    computed.register_count = 2;
    computed.code.clear();
    computed.code.push_back(instruction(Opcode::load_undefined, 0));
    computed.code.push_back(instruction(Opcode::load_undefined, 1));
    computed.code.push_back(
        instruction(Opcode::define_computed_property, 0, 1, 2));
    computed.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::register_out_of_bounds));
    CHECK(has_code_at(result, VerificationCode::register_out_of_bounds, 2));

    module = valid_module();
    auto& array = module.functions[0];
    array.register_count = 2;
    array.code.clear();
    array.code.push_back(instruction(Opcode::new_array, 0, 1));
    array.code.push_back(instruction(Opcode::load_undefined, 1));
    array.code.push_back(instruction(Opcode::define_array_element, 2, 0, 1));
    array.code.push_back(instruction(Opcode::return_value, 0));
    result = verify(module);
    CHECK(has_code(result, VerificationCode::register_out_of_bounds));
    CHECK(has_code_at(result, VerificationCode::register_out_of_bounds, 2));
}

void test_exceptional_cfg_uses_incoming_register_state() {
    auto module = valid_module();
    auto& function = module.functions[0];
    function.register_count = 2;
    function.code.clear();
    function.code.push_back(instruction(Opcode::load_constant, 0, 0)); // 0
    function.code.push_back(instruction(Opcode::call, 1, 0, 0, 0));    // 1
    function.code.push_back(instruction(Opcode::jump, 5));             // 2
    function.code.push_back(instruction(Opcode::load_exception, 0));   // 3
    function.code.push_back(instruction(Opcode::return_value, 1));     // 4
    function.code.push_back(instruction(Opcode::return_value, 1));     // 5
    function.exception_regions.push_back(ExceptionRegion{
        0, 3, 3, 5, invalid_instruction_index, invalid_instruction_index,
        {0, 10}});

    const auto result = verify(module);
    CHECK(has_code(result, VerificationCode::uninitialized_register));
    const auto at_handler = std::any_of(
        result.errors.begin(), result.errors.end(),
        [](const VerificationError& error) {
            return error.code == VerificationCode::uninitialized_register &&
                   error.instruction_index == 4;
        });
    CHECK(at_handler);
}

void run_test(const std::string_view name, void (*const test)()) {
    test();
    std::cout << "[pass] " << name << '\n';
}

} // namespace

int main() {
    try {
        run_test("valid_small_module_and_dump", test_valid_small_module_and_dump);
        run_test("valid_closure_capture", test_valid_closure_capture);
        run_test("invalid_function_flavor", test_invalid_function_flavor);
        run_test("constructor_kind_validity_and_compatibility",
                 test_constructor_kind_validity_and_compatibility);
        run_test("make_closure_rejects_method_target",
                 test_make_closure_rejects_method_target);
        run_test("make_class_constructor_contract",
                 test_make_class_constructor_contract);
        run_test("make_derived_class_constructor_contract",
                 test_make_derived_class_constructor_contract);
        run_test("make_method_contract_and_home_object",
                 test_make_method_contract_and_home_object);
        run_test("synthetic_default_constructor_metadata",
                 test_synthetic_default_constructor_metadata);
        run_test("super_construct_context_and_argument_layout",
                 test_super_construct_context_and_argument_layout);
        run_test("super_property_and_new_target_context_contracts",
                 test_super_property_and_new_target_context_contracts);
        run_test("class_creation_exceptional_edges_preserve_incoming_registers",
                 test_class_creation_exceptional_edges_preserve_incoming_registers);
        run_test("invalid_opcode", test_invalid_opcode);
        run_test("invalid_register", test_invalid_register);
        run_test("invalid_constant", test_invalid_constant);
        run_test("invalid_function_and_parent_relation",
                 test_invalid_function_and_parent_relation);
        run_test("invalid_jump", test_invalid_jump);
        run_test("nonzero_unused_operand", test_nonzero_unused_operand);
        run_test("fallthrough_and_missing_terminal",
                 test_fallthrough_and_missing_terminal);
        run_test("invalid_capture_metadata_and_operand",
                 test_invalid_capture_metadata_and_operand);
        run_test("call_argument_range_and_unused_base",
                 test_call_argument_range_and_unused_base);
        run_test("definite_register_initialization",
                 test_definite_register_initialization);
        run_test("source_spans", test_source_spans);
        run_test("module_header_and_slot_metadata",
                 test_module_header_and_slot_metadata);
        run_test("invalid_capture_source_and_parent_cycle",
                 test_invalid_capture_source_and_parent_cycle);
        run_test("runtime_allocation_limits", test_runtime_allocation_limits);
        run_test("lexical_opcode_kinds_and_missing_metadata",
                 test_lexical_opcode_kinds_and_missing_metadata);
        run_test("self_slot_and_read_only_self",
                 test_self_slot_and_read_only_self);
        run_test("static_lexical_initialization_errors",
                 test_static_lexical_initialization_errors);
        run_test("immutable_capture_store", test_immutable_capture_store);
        run_test("valid_exception_regions", test_valid_exception_regions);
        run_test("invalid_exception_region_ranges",
                 test_invalid_exception_region_ranges);
        run_test("missing_exception_handler_pairs",
                 test_missing_exception_handler_pairs);
        run_test("invalid_handler_entry_and_terminator",
                 test_invalid_handler_entry_and_terminator);
        run_test("crossing_duplicate_and_noncanonical_regions",
                 test_crossing_duplicate_and_noncanonical_regions);
        run_test("ordinary_jump_into_exception_handler",
                 test_ordinary_jump_into_exception_handler);
        run_test("completion_jump_into_exception_handler",
                 test_completion_jump_into_exception_handler);
        run_test("ordinary_jump_cannot_bypass_finally",
                 test_ordinary_jump_cannot_bypass_finally);
        run_test("handler_edge_integrity", test_handler_edge_integrity);
        run_test("property_keys_and_literal_resource_operands",
                 test_property_keys_and_literal_resource_operands);
        run_test("computed_property_key_register_provenance",
                 test_computed_property_key_register_provenance);
        run_test("receiver_call_layout_and_initialization",
                 test_receiver_call_layout_and_initialization);
        run_test("construct_and_instanceof_operands_layout_and_initialization",
                 test_construct_and_instanceof_operands_layout_and_initialization);
        run_test("throwing_opcodes_preserve_exceptional_register_state",
                 test_throwing_opcodes_preserve_exceptional_register_state);
        run_test("corrupted_object_array_property_operands_are_rejected",
                 test_corrupted_object_array_property_operands_are_rejected);
        run_test("exceptional_cfg_uses_incoming_register_state",
                 test_exceptional_cfg_uses_incoming_register_state);
    } catch (const std::exception& error) {
        std::cerr << "[fail] " << error.what() << '\n';
        return 1;
    }
    return 0;
}
