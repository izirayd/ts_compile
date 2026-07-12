#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace tsc::bytecode {

// Instructions use four fixed-width operands.  The descriptor returned by
// opcode_descriptor() is the single source of truth for their interpretation;
// both the verifier and the deterministic dump consume it.
enum class Opcode : std::uint8_t {
    invalid,
    nop,

    load_constant,
    load_undefined,
    load_null,
    load_true,
    load_false,
    move,
    prepare_parameter,
    load_parameter_value,
    activate_lexical,
    clone_lexical,
    initialize_local,
    load_local,
    store_local,
    load_capture,
    store_capture,
    make_closure,
    make_class_constructor,
    make_derived_class_constructor,
    make_method,
    load_this,
    load_new_target,
    to_property_key,

    new_object,
    new_array,
    define_property,
    define_computed_property,
    define_array_element,
    get_property,
    get_computed_property,
    get_super_property,
    get_computed_super_property,
    set_property,
    set_computed_property,
    set_super_property,
    set_computed_super_property,

    unary_plus,
    negate,
    logical_not,
    type_of,
    void_value,

    add,
    subtract,
    multiply,
    divide,
    modulo,
    power,

    less,
    less_equal,
    greater,
    greater_equal,
    equal,
    not_equal,
    strict_equal,
    strict_not_equal,

    jump,
    jump_if_truthy,
    jump_if_falsy,
    jump_if_nullish,
    jump_if_not_nullish,

    complete_normal,
    complete_break,
    complete_continue,
    load_exception,
    end_finally,

    call,
    call_with_receiver,
    super_construct,
    super_construct_forward,
    construct,
    instance_of,
    return_value,
    throw_value,

    count,
};

enum class OperandKind : std::uint8_t {
    unused,
    write_register,
    read_register,
    constant_index,
    local_index,
    capture_index,
    function_index,
    home_object_register,
    superclass_register,
    super_receiver_register,
    jump_target,
    argument_base,
    receiver_argument_base,
    argument_count,
    construct_destination,
    constructor_register,
    construct_argument_base,
    construct_argument_count,
    super_construct_destination,
    super_construct_argument_base,
    super_construct_argument_count,
    instance_of_destination,
    instance_of_value_register,
    property_key_index,
    property_key_register,
    property_count,
    array_length,
    element_index,
};

// new_object's property_count operand is an allocation-capacity hint. The
// compiler records the literal's syntactic property count (including
// duplicates), but correctness never depends on a matching number of later
// definitions; hand-authored control flow may define properties conditionally.

struct OpcodeDescriptor final {
    std::string_view name;
    std::array<OperandKind, 4> operands{};
    bool terminal = false;
    bool unconditional_jump = false;
    bool conditional_jump = false;
};

namespace detail {

inline constexpr auto unused = OperandKind::unused;
inline constexpr auto write_register = OperandKind::write_register;
inline constexpr auto read_register = OperandKind::read_register;
inline constexpr auto constant_index = OperandKind::constant_index;
inline constexpr auto local_index = OperandKind::local_index;
inline constexpr auto capture_index = OperandKind::capture_index;
inline constexpr auto function_index = OperandKind::function_index;
inline constexpr auto home_object_register = OperandKind::home_object_register;
inline constexpr auto superclass_register = OperandKind::superclass_register;
inline constexpr auto super_receiver_register =
    OperandKind::super_receiver_register;
inline constexpr auto jump_target = OperandKind::jump_target;
inline constexpr auto argument_base = OperandKind::argument_base;
inline constexpr auto receiver_argument_base = OperandKind::receiver_argument_base;
inline constexpr auto argument_count = OperandKind::argument_count;
inline constexpr auto construct_destination = OperandKind::construct_destination;
inline constexpr auto constructor_register = OperandKind::constructor_register;
inline constexpr auto construct_argument_base = OperandKind::construct_argument_base;
inline constexpr auto construct_argument_count = OperandKind::construct_argument_count;
inline constexpr auto super_construct_destination =
    OperandKind::super_construct_destination;
inline constexpr auto super_construct_argument_base =
    OperandKind::super_construct_argument_base;
inline constexpr auto super_construct_argument_count =
    OperandKind::super_construct_argument_count;
inline constexpr auto instance_of_destination = OperandKind::instance_of_destination;
inline constexpr auto instance_of_value_register =
    OperandKind::instance_of_value_register;
inline constexpr auto property_key_index = OperandKind::property_key_index;
inline constexpr auto property_key_register = OperandKind::property_key_register;
inline constexpr auto property_count = OperandKind::property_count;
inline constexpr auto array_length = OperandKind::array_length;
inline constexpr auto element_index = OperandKind::element_index;

[[nodiscard]] constexpr OpcodeDescriptor descriptor(
    const std::string_view name,
    const OperandKind a = unused,
    const OperandKind b = unused,
    const OperandKind c = unused,
    const OperandKind d = unused,
    const bool terminal = false,
    const bool unconditional_jump = false,
    const bool conditional_jump = false) noexcept {
    return {name, {a, b, c, d}, terminal, unconditional_jump, conditional_jump};
}

} // namespace detail

[[nodiscard]] constexpr OpcodeDescriptor opcode_descriptor(
    const Opcode opcode) noexcept {
    using namespace detail;
    switch (opcode) {
    case Opcode::nop:
        return descriptor("nop");
    case Opcode::load_constant:
        return descriptor("load_constant", write_register, constant_index);
    case Opcode::load_undefined:
        return descriptor("load_undefined", write_register);
    case Opcode::load_null:
        return descriptor("load_null", write_register);
    case Opcode::load_true:
        return descriptor("load_true", write_register);
    case Opcode::load_false:
        return descriptor("load_false", write_register);
    case Opcode::move:
        return descriptor("move", write_register, read_register);
    case Opcode::prepare_parameter:
        return descriptor("prepare_parameter", local_index);
    case Opcode::load_parameter_value:
        return descriptor("load_parameter_value", write_register, local_index);
    case Opcode::activate_lexical:
        return descriptor("activate_lexical", local_index);
    case Opcode::clone_lexical:
        return descriptor("clone_lexical", local_index);
    case Opcode::initialize_local:
        return descriptor("initialize_local", local_index, read_register);
    case Opcode::load_local:
        return descriptor("load_local", write_register, local_index);
    case Opcode::store_local:
        return descriptor("store_local", local_index, read_register);
    case Opcode::load_capture:
        return descriptor("load_capture", write_register, capture_index);
    case Opcode::store_capture:
        return descriptor("store_capture", capture_index, read_register);
    case Opcode::make_closure:
        return descriptor("make_closure", write_register, function_index);
    case Opcode::make_class_constructor:
        return descriptor("make_class_constructor", write_register,
                          function_index);
    case Opcode::make_derived_class_constructor:
        return descriptor("make_derived_class_constructor", write_register,
                          function_index, superclass_register);
    case Opcode::make_method:
        return descriptor("make_method", write_register, function_index,
                          home_object_register);
    case Opcode::load_this:
        return descriptor("load_this", write_register);
    case Opcode::load_new_target:
        return descriptor("load_new_target", write_register);
    case Opcode::to_property_key:
        return descriptor("to_property_key", write_register, read_register);
    case Opcode::new_object:
        return descriptor("new_object", write_register, property_count);
    case Opcode::new_array:
        return descriptor("new_array", write_register, array_length);
    case Opcode::define_property:
        return descriptor("define_property", read_register, property_key_index,
                          read_register);
    case Opcode::define_computed_property:
        return descriptor("define_computed_property", read_register,
                          property_key_register,
                          read_register);
    case Opcode::define_array_element:
        return descriptor("define_array_element", read_register, element_index,
                          read_register);
    case Opcode::get_property:
        return descriptor("get_property", write_register, read_register,
                          property_key_index);
    case Opcode::get_computed_property:
        return descriptor("get_computed_property", write_register, read_register,
                          property_key_register);
    case Opcode::get_super_property:
        return descriptor("get_super_property", write_register,
                          super_receiver_register, property_key_index);
    case Opcode::get_computed_super_property:
        return descriptor("get_computed_super_property", write_register,
                          super_receiver_register, property_key_register);
    case Opcode::set_property:
        return descriptor("set_property", read_register, property_key_index,
                          read_register);
    case Opcode::set_computed_property:
        return descriptor("set_computed_property", read_register,
                          property_key_register,
                          read_register);
    case Opcode::set_super_property:
        return descriptor("set_super_property", super_receiver_register,
                          property_key_index, read_register);
    case Opcode::set_computed_super_property:
        return descriptor("set_computed_super_property", super_receiver_register,
                          property_key_register, read_register);
    case Opcode::unary_plus:
        return descriptor("unary_plus", write_register, read_register);
    case Opcode::negate:
        return descriptor("negate", write_register, read_register);
    case Opcode::logical_not:
        return descriptor("logical_not", write_register, read_register);
    case Opcode::type_of:
        return descriptor("type_of", write_register, read_register);
    case Opcode::void_value:
        return descriptor("void_value", write_register, read_register);
    case Opcode::add:
        return descriptor("add", write_register, read_register, read_register);
    case Opcode::subtract:
        return descriptor("subtract", write_register, read_register, read_register);
    case Opcode::multiply:
        return descriptor("multiply", write_register, read_register, read_register);
    case Opcode::divide:
        return descriptor("divide", write_register, read_register, read_register);
    case Opcode::modulo:
        return descriptor("modulo", write_register, read_register, read_register);
    case Opcode::power:
        return descriptor("power", write_register, read_register, read_register);
    case Opcode::less:
        return descriptor("less", write_register, read_register, read_register);
    case Opcode::less_equal:
        return descriptor("less_equal", write_register, read_register, read_register);
    case Opcode::greater:
        return descriptor("greater", write_register, read_register, read_register);
    case Opcode::greater_equal:
        return descriptor("greater_equal", write_register, read_register, read_register);
    case Opcode::equal:
        return descriptor("equal", write_register, read_register, read_register);
    case Opcode::not_equal:
        return descriptor("not_equal", write_register, read_register, read_register);
    case Opcode::strict_equal:
        return descriptor("strict_equal", write_register, read_register, read_register);
    case Opcode::strict_not_equal:
        return descriptor("strict_not_equal", write_register, read_register,
                          read_register);
    case Opcode::jump:
        return descriptor("jump", jump_target, unused, unused, unused, false, true);
    case Opcode::jump_if_truthy:
        return descriptor("jump_if_truthy", read_register, jump_target, unused,
                          unused, false, false, true);
    case Opcode::jump_if_falsy:
        return descriptor("jump_if_falsy", read_register, jump_target, unused,
                          unused, false, false, true);
    case Opcode::jump_if_nullish:
        return descriptor("jump_if_nullish", read_register, jump_target, unused,
                          unused, false, false, true);
    case Opcode::jump_if_not_nullish:
        return descriptor("jump_if_not_nullish", read_register, jump_target,
                          unused, unused, false, false, true);
    case Opcode::complete_normal:
        return descriptor("complete_normal", jump_target, unused, unused, unused,
                          false, true);
    case Opcode::complete_break:
        return descriptor("complete_break", jump_target, unused, unused, unused,
                          false, true);
    case Opcode::complete_continue:
        return descriptor("complete_continue", jump_target, unused, unused, unused,
                          false, true);
    case Opcode::load_exception:
        return descriptor("load_exception", write_register);
    case Opcode::end_finally:
        return descriptor("end_finally", unused, unused, unused, unused, true);
    case Opcode::call:
        return descriptor("call", write_register, read_register, argument_base,
                          argument_count);
    case Opcode::call_with_receiver:
        return descriptor("call_with_receiver", write_register, read_register,
                          receiver_argument_base, argument_count);
    case Opcode::super_construct:
        return descriptor("super_construct", super_construct_destination,
                          super_construct_argument_base,
                          super_construct_argument_count);
    case Opcode::super_construct_forward:
        return descriptor("super_construct_forward",
                          super_construct_destination);
    case Opcode::construct:
        return descriptor("construct", construct_destination,
                          constructor_register, construct_argument_base,
                          construct_argument_count);
    case Opcode::instance_of:
        return descriptor("instance_of", instance_of_destination,
                          instance_of_value_register, constructor_register);
    case Opcode::return_value:
        return descriptor("return_value", read_register, unused, unused, unused,
                          true);
    case Opcode::throw_value:
        return descriptor("throw_value", read_register, unused, unused, unused,
                          true);
    case Opcode::invalid:
    case Opcode::count:
        break;
    }
    return descriptor("invalid");
}

[[nodiscard]] constexpr std::string_view opcode_name(const Opcode opcode) noexcept {
    return opcode_descriptor(opcode).name;
}

[[nodiscard]] constexpr bool is_valid_opcode(const Opcode opcode) noexcept {
    const auto raw = static_cast<std::uint8_t>(opcode);
    return raw > static_cast<std::uint8_t>(Opcode::invalid) &&
           raw < static_cast<std::uint8_t>(Opcode::count);
}

} // namespace tsc::bytecode
