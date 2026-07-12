#include <tsc/vm/interpreter.hpp>

#include <tsc/bytecode/verifier.hpp>
#include <tsc/runtime/heap.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>

namespace tsc::vm {
namespace {

using bytecode::CaptureSource;
using bytecode::FunctionIndex;
using bytecode::Instruction;
using bytecode::Module;
using bytecode::Opcode;
using runtime::Value;

struct Cell final {
    Value value = Value::undefined();
    bool initialized = true;
    bool mutable_binding = true;
};

class BytecodeClosure final : public runtime::Callable {
public:
    BytecodeClosure(std::shared_ptr<const Module> image,
                    const FunctionIndex function,
                    std::vector<std::shared_ptr<Cell>> captures)
        : image(std::move(image)), function(function), captures(std::move(captures)) {}

    std::shared_ptr<const Module> image;
    FunctionIndex function = bytecode::invalid_function_index;
    std::vector<std::shared_ptr<Cell>> captures;
};

struct Completion final {
    Value value = Value::undefined();
    std::optional<RuntimeError> error;
};

enum class CompletionKind : std::uint8_t {
    normal,
    return_value,
    throw_value,
    break_statement,
    continue_statement,
};

struct ControlCompletion final {
    CompletionKind kind = CompletionKind::normal;
    bytecode::InstructionIndex target = bytecode::invalid_instruction_index;
    Value value = Value::undefined();
    std::optional<RuntimeError> exception;
    frontend::SourceSpan origin_span{};
};

struct PendingFinally final {
    std::size_t region_index = 0;
    ControlCompletion completion;
};

enum class ConstructCompletionPolicy : std::uint8_t {
    none,
    base,
    derived,
};

struct CallFrame final {
    std::shared_ptr<BytecodeClosure> closure;
    const bytecode::Function* function = nullptr;
    std::vector<std::shared_ptr<Cell>> locals;
    std::vector<Value> registers;
    std::vector<Value> original_arguments;
    Value current_function = Value::undefined();
    Value new_target = Value::undefined();
    Value this_value = Value::undefined();
    bool this_initialized = true;
    std::optional<Value> construct_receiver;
    ConstructCompletionPolicy construct_policy =
        ConstructCompletionPolicy::none;
    bool initialize_caller_this_on_return = false;
    std::size_t ip = 0;
    std::optional<bytecode::RegisterIndex> return_destination;
    frontend::SourceSpan call_site_span{};
    std::optional<RuntimeError> current_exception;
    std::vector<PendingFinally> pending_finally;
};

[[nodiscard]] std::string function_name(const bytecode::Function& function,
                                        const FunctionIndex index) {
    if (!function.name.empty()) {
        return function.name;
    }
    return index == 0 ? "<script>" : "<anonymous>";
}

[[nodiscard]] double ecmascript_power(const double base,
                                      const double exponent) noexcept {
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    if (std::isnan(exponent)) {
        return nan;
    }
    if (exponent == 0.0) {
        return 1.0;
    }
    if (std::isnan(base)) {
        return nan;
    }
    if (std::isinf(exponent)) {
        const double magnitude = std::abs(base);
        if (magnitude == 1.0) {
            return nan;
        }
        if (exponent > 0.0) {
            return magnitude > 1.0
                       ? std::numeric_limits<double>::infinity()
                       : 0.0;
        }
        return magnitude > 1.0 ? 0.0
                               : std::numeric_limits<double>::infinity();
    }
    return std::pow(base, exponent);
}

class Execution final {
public:
    Execution(std::shared_ptr<const Module> module, const InterpreterOptions options)
        : module_(std::move(module)),
          options_(options),
          heap_(runtime::Heap::create(runtime::HeapOptions{
              options.heap_allocation_limit,
              options.emergency_error_object_limit,
              options.maximum_prototype_depth})) {}

    [[nodiscard]] Completion run(const std::shared_ptr<BytecodeClosure>& root) {
        std::vector<CallFrame> frames;
        frames.reserve(std::min<std::size_t>(options_.maximum_call_depth, 1'024U));
        frames.push_back(make_frame(root, Value::undefined(), {},
                                    Value::undefined(), Value::undefined(),
                                    ConstructCompletionPolicy::none,
                                    std::nullopt, {}, std::nullopt, false));
        if (frames.size() > options_.maximum_call_depth) {
            return failure(RuntimeErrorKind::stack_overflow,
                           "maximum call depth exceeded",
                           root->image->functions[root->function].span, frames);
        }
        while (!frames.empty()) {
            auto& frame = frames.back();
            const auto& closure = frame.closure;
            const auto& function = *frame.function;
            auto& locals = frame.locals;
            auto& registers = frame.registers;
            auto& ip = frame.ip;
            if (ip >= function.code.size()) {
                return failure(
                    RuntimeErrorKind::invalid_bytecode,
                    "bytecode function fell through without a terminal instruction",
                    function.span, frames);
            }
            const auto instruction_index = ip;
            const auto& instruction = function.code[ip];
            if (instructions_executed_ >= options_.instruction_limit) {
                return failure(RuntimeErrorKind::instruction_limit,
                               "instruction limit exceeded", instruction.span, frames);
            }
            ++instructions_executed_;
            ++ip;

            switch (instruction.opcode) {
            case Opcode::nop:
                break;
            case Opcode::load_constant: {
                const auto& constant = function.constants[instruction.b].value;
                if (std::holds_alternative<double>(constant)) {
                    registers[instruction.a] =
                        Value::number(std::get<double>(constant));
                } else {
                    registers[instruction.a] =
                        Value::string(std::get<std::string>(constant));
                }
                break;
            }
            case Opcode::load_undefined:
                registers[instruction.a] = Value::undefined();
                break;
            case Opcode::load_null:
                registers[instruction.a] = Value::null();
                break;
            case Opcode::load_true:
                registers[instruction.a] = Value::boolean(true);
                break;
            case Opcode::load_false:
                registers[instruction.a] = Value::boolean(false);
                break;
            case Opcode::move:
                registers[instruction.a] = registers[instruction.b];
                break;
            case Opcode::prepare_parameter:
                locals[instruction.a]->initialized = false;
                break;
            case Opcode::load_parameter_value:
                registers[instruction.a] = locals[instruction.b]->value;
                break;
            case Opcode::activate_lexical: {
                const auto mutable_binding = local_is_mutable(function, instruction.a);
                locals[instruction.a] = std::make_shared<Cell>(
                    Cell{Value::undefined(), false, mutable_binding});
                break;
            }
            case Opcode::clone_lexical: {
                const auto& previous = locals[instruction.a];
                if (!previous->initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            lexical_tdz_message(function, instruction.a),
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                locals[instruction.a] = std::make_shared<Cell>(*previous);
                break;
            }
            case Opcode::initialize_local: {
                auto& cell = *locals[instruction.a];
                if (cell.initialized) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "lexical binding initialized more than once",
                                   instruction.span, frames);
                }
                cell.value = registers[instruction.b];
                cell.initialized = true;
                break;
            }
            case Opcode::load_local:
                if (!locals[instruction.b]->initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            lexical_tdz_message(function, instruction.b),
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = locals[instruction.b]->value;
                break;
            case Opcode::store_local:
                if (!locals[instruction.a]->initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            lexical_tdz_message(function, instruction.a),
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!locals[instruction.a]->mutable_binding) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "assignment to immutable binding '" +
                                local_name(function, instruction.a) + "'",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                locals[instruction.a]->value = registers[instruction.b];
                break;
            case Opcode::load_capture:
                if (!closure->captures[instruction.b]->initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            capture_tdz_message(function, instruction.b),
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = closure->captures[instruction.b]->value;
                break;
            case Opcode::store_capture:
                if (!closure->captures[instruction.a]->initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            capture_tdz_message(function, instruction.a),
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!closure->captures[instruction.a]->mutable_binding) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "assignment to immutable captured binding '" +
                                capture_name(function, instruction.a) + "'",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                closure->captures[instruction.a]->value = registers[instruction.b];
                break;
            case Opcode::make_closure:
            case Opcode::make_class_constructor:
            case Opcode::make_derived_class_constructor:
            case Opcode::make_method: {
                const auto& child = module_->functions[instruction.b];
                runtime::HeapValueResult allocated;
                try {
                    std::vector<std::shared_ptr<Cell>> captures;
                    captures.reserve(child.captures.size());
                    for (const auto descriptor : child.captures) {
                        captures.push_back(
                            descriptor.source == CaptureSource::local
                                ? locals[descriptor.index]
                                : closure->captures[descriptor.index]);
                    }
                    auto created = std::make_shared<BytecodeClosure>(
                        module_, instruction.b, std::move(captures));
                    switch (instruction.opcode) {
                    case Opcode::make_closure:
                        allocated = heap_->allocate_function(std::move(created));
                        break;
                    case Opcode::make_class_constructor:
                        allocated = heap_->allocate_class_constructor(
                            std::move(created));
                        break;
                    case Opcode::make_derived_class_constructor:
                        allocated = heap_->allocate_derived_class_constructor(
                            std::move(created), registers[instruction.c]);
                        break;
                    case Opcode::make_method:
                        allocated = heap_->allocate_method(
                            std::move(created), registers[instruction.c]);
                        break;
                    default:
                        break;
                    }
                } catch (const std::bad_alloc&) {
                    allocated.error = {
                        runtime::HeapErrorCode::allocation_limit,
                        "function closure allocation failed safely"};
                } catch (const std::length_error&) {
                    allocated.error = {
                        runtime::HeapErrorCode::allocation_limit,
                        "function closure allocation size is not representable"};
                }
                if (!allocated.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, allocated.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = std::move(allocated.value);
                break;
            }
            case Opcode::load_this:
                if (!frame.this_initialized) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            "Must call super constructor before accessing 'this'",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = frame.this_value;
                break;
            case Opcode::load_new_target:
                registers[instruction.a] = frame.new_target;
                break;
            case Opcode::to_property_key: {
                auto converted =
                    heap_->to_property_key(registers[instruction.b]);
                if (!converted.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, converted.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = Value::string(std::move(converted.key));
                break;
            }
            case Opcode::new_object: {
                const auto allocated = heap_->allocate_object(instruction.b);
                if (!allocated.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, allocated.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = allocated.value;
                break;
            }
            case Opcode::new_array: {
                const auto allocated = heap_->allocate_array(instruction.b);
                if (!allocated.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, allocated.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = allocated.value;
                break;
            }
            case Opcode::define_property:
            case Opcode::define_computed_property:
            case Opcode::define_array_element: {
                runtime::HeapError heap_error;
                if (instruction.opcode == Opcode::define_array_element) {
                    heap_error = heap_->define_array_element(
                        registers[instruction.a], instruction.b,
                        registers[instruction.c]);
                } else {
                    std::string_view key;
                    if (instruction.opcode == Opcode::define_property) {
                        key = std::get<std::string>(
                            function.constants[instruction.b].value);
                    } else if (!registers[instruction.b].is_string()) {
                        return failure(
                            RuntimeErrorKind::invalid_bytecode,
                            "computed property opcode received a non-normalized key",
                            instruction.span, frames);
                    } else {
                        key = registers[instruction.b].as_string();
                    }
                    if (heap_error.ok()) {
                        heap_error = heap_->define_property(
                            registers[instruction.a], key,
                            registers[instruction.c]);
                    }
                }
                if (!heap_error.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, heap_error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                }
                break;
            }
            case Opcode::get_property:
            case Opcode::get_computed_property: {
                std::string_view key;
                runtime::HeapError heap_error;
                if (instruction.opcode == Opcode::get_property) {
                    key = std::get<std::string>(
                        function.constants[instruction.c].value);
                } else if (!registers[instruction.c].is_string()) {
                    return failure(
                        RuntimeErrorKind::invalid_bytecode,
                        "computed property opcode received a non-normalized key",
                        instruction.span, frames);
                } else {
                    key = registers[instruction.c].as_string();
                }
                if (!heap_error.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, heap_error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                auto property =
                    heap_->get_property(registers[instruction.b], key);
                if (!property.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, property.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = std::move(property.value);
                break;
            }
            case Opcode::get_super_property:
            case Opcode::get_computed_super_property: {
                std::string_view key;
                if (instruction.opcode == Opcode::get_super_property) {
                    key = std::get<std::string>(
                        function.constants[instruction.c].value);
                } else if (!registers[instruction.c].is_string()) {
                    return failure(
                        RuntimeErrorKind::invalid_bytecode,
                        "computed super property received a non-normalized key",
                        instruction.span, frames);
                } else {
                    key = registers[instruction.c].as_string();
                }
                const auto home = heap_->home_object_of(frame.current_function);
                if (!home.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, home.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!home.found) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "super property function has no HomeObject",
                                   instruction.span, frames);
                }
                const auto base = heap_->internal_prototype_of(home.value);
                if (!base.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, base.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!base.found) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "super property base is null", instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto property = heap_->get_property_with_receiver(
                    base.value, key, registers[instruction.b]);
                if (!property.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, property.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] = property.value;
                break;
            }
            case Opcode::set_property:
            case Opcode::set_computed_property: {
                std::string_view key;
                runtime::HeapError heap_error;
                if (instruction.opcode == Opcode::set_property) {
                    key = std::get<std::string>(
                        function.constants[instruction.b].value);
                } else if (!registers[instruction.b].is_string()) {
                    return failure(
                        RuntimeErrorKind::invalid_bytecode,
                        "computed property opcode received a non-normalized key",
                        instruction.span, frames);
                } else {
                    key = registers[instruction.b].as_string();
                }
                if (heap_error.ok()) {
                    heap_error = heap_->set_property(
                        registers[instruction.a], key,
                        registers[instruction.c]);
                }
                if (!heap_error.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, heap_error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                }
                break;
            }
            case Opcode::set_super_property:
            case Opcode::set_computed_super_property: {
                std::string_view key;
                if (instruction.opcode == Opcode::set_super_property) {
                    key = std::get<std::string>(
                        function.constants[instruction.b].value);
                } else if (!registers[instruction.b].is_string()) {
                    return failure(
                        RuntimeErrorKind::invalid_bytecode,
                        "computed super property received a non-normalized key",
                        instruction.span, frames);
                } else {
                    key = registers[instruction.b].as_string();
                }
                const auto home = heap_->home_object_of(frame.current_function);
                if (!home.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, home.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!home.found) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "super property function has no HomeObject",
                                   instruction.span, frames);
                }
                const auto base = heap_->internal_prototype_of(home.value);
                if (!base.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, base.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!base.found) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "super property base is null", instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto heap_error = heap_->set_property_with_receiver(
                    base.value, key, registers[instruction.a],
                    registers[instruction.c]);
                if (!heap_error.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, heap_error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                }
                break;
            }
            case Opcode::unary_plus:
                if (runtime::requires_object_to_primitive(
                        registers[instruction.b])) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-number conversion is not supported",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] =
                    Value::number(runtime::to_number(registers[instruction.b]));
                break;
            case Opcode::negate:
                if (runtime::requires_object_to_primitive(
                        registers[instruction.b])) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-number conversion is not supported",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                registers[instruction.a] =
                    Value::number(-runtime::to_number(registers[instruction.b]));
                break;
            case Opcode::logical_not:
                registers[instruction.a] =
                    Value::boolean(!runtime::to_boolean(registers[instruction.b]));
                break;
            case Opcode::type_of:
                registers[instruction.a] =
                    Value::string(std::string(runtime::type_of(registers[instruction.b])));
                break;
            case Opcode::void_value:
                registers[instruction.a] = Value::undefined();
                break;
            case Opcode::add: {
                const auto& left = registers[instruction.b];
                const auto& right = registers[instruction.c];
                if (runtime::requires_object_to_primitive(left) ||
                    runtime::requires_object_to_primitive(right)) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-primitive conversion is not supported for +",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (left.is_string() || right.is_string()) {
                    registers[instruction.a] = Value::string(
                        runtime::to_string(left) + runtime::to_string(right));
                } else {
                    registers[instruction.a] = Value::number(
                        runtime::to_number(left) + runtime::to_number(right));
                }
                break;
            }
            case Opcode::subtract:
            case Opcode::multiply:
            case Opcode::divide:
            case Opcode::modulo:
            case Opcode::power: {
                const auto& left = registers[instruction.b];
                const auto& right = registers[instruction.c];
                if (runtime::requires_object_to_primitive(left) ||
                    runtime::requires_object_to_primitive(right)) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-number conversion is not supported",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto left_number = runtime::to_number(left);
                const auto right_number = runtime::to_number(right);
                double result = 0.0;
                switch (instruction.opcode) {
                case Opcode::subtract: result = left_number - right_number; break;
                case Opcode::multiply: result = left_number * right_number; break;
                case Opcode::divide: result = left_number / right_number; break;
                case Opcode::modulo: result = std::fmod(left_number, right_number); break;
                case Opcode::power:
                    result = ecmascript_power(left_number, right_number);
                    break;
                default: break;
                }
                registers[instruction.a] = Value::number(result);
                break;
            }
            case Opcode::less:
            case Opcode::less_equal:
            case Opcode::greater:
            case Opcode::greater_equal: {
                const auto& left = registers[instruction.b];
                const auto& right = registers[instruction.c];
                if (runtime::requires_object_to_primitive(left) ||
                    runtime::requires_object_to_primitive(right)) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-primitive conversion is not supported for comparison",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                bool result = false;
                switch (instruction.opcode) {
                case Opcode::less:
                    result = runtime::relational_less(left, right);
                    break;
                case Opcode::less_equal:
                    result = runtime::relational_less_equal(left, right);
                    break;
                case Opcode::greater:
                    result = runtime::relational_greater(left, right);
                    break;
                case Opcode::greater_equal:
                    result = runtime::relational_greater_equal(left, right);
                    break;
                default: break;
                }
                registers[instruction.a] = Value::boolean(result);
                break;
            }
            case Opcode::equal:
            case Opcode::not_equal: {
                const auto& left = registers[instruction.b];
                const auto& right = registers[instruction.c];
                const bool left_object =
                    runtime::requires_object_to_primitive(left);
                const bool right_object =
                    runtime::requires_object_to_primitive(right);
                const bool conversion_required =
                    left_object != right_object &&
                    !((left_object && runtime::is_nullish(right)) ||
                      (right_object && runtime::is_nullish(left)));
                if (conversion_required) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "object-to-primitive conversion is not supported for loose equality",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto equal = runtime::loose_equal(left, right);
                registers[instruction.a] = Value::boolean(
                    instruction.opcode == Opcode::equal ? equal : !equal);
                break;
            }
            case Opcode::strict_equal:
                registers[instruction.a] = Value::boolean(runtime::strict_equal(
                    registers[instruction.b], registers[instruction.c]));
                break;
            case Opcode::strict_not_equal:
                registers[instruction.a] = Value::boolean(!runtime::strict_equal(
                    registers[instruction.b], registers[instruction.c]));
                break;
            case Opcode::jump:
                ip = instruction.a;
                break;
            case Opcode::jump_if_truthy:
                if (runtime::to_boolean(registers[instruction.a])) {
                    ip = instruction.b;
                }
                break;
            case Opcode::jump_if_falsy:
                if (!runtime::to_boolean(registers[instruction.a])) {
                    ip = instruction.b;
                }
                break;
            case Opcode::jump_if_nullish:
                if (runtime::is_nullish(registers[instruction.a])) {
                    ip = instruction.b;
                }
                break;
            case Opcode::jump_if_not_nullish:
                if (!runtime::is_nullish(registers[instruction.a])) {
                    ip = instruction.b;
                }
                break;
            case Opcode::complete_normal:
            case Opcode::complete_break:
            case Opcode::complete_continue: {
                CompletionKind kind = CompletionKind::normal;
                if (instruction.opcode == Opcode::complete_break) {
                    kind = CompletionKind::break_statement;
                } else if (instruction.opcode == Opcode::complete_continue) {
                    kind = CompletionKind::continue_statement;
                }
                ControlCompletion completion;
                completion.kind = kind;
                completion.target = instruction.a;
                if (auto result = dispatch_completion(
                        frames, std::move(completion), instruction_index)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::load_exception: {
                if (!frame.current_exception) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "catch handler entered without an exception",
                                   instruction.span, frames);
                }
                if (!frame.current_exception->thrown_value) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "catchable exception has no thrown Value",
                                   instruction.span, frames);
                }
                registers[instruction.a] =
                    *frame.current_exception->thrown_value;
                frame.current_exception.reset();
                break;
            }
            case Opcode::end_finally: {
                if (frame.pending_finally.empty()) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "end_finally executed without a pending completion",
                                   instruction.span, frames);
                }
                auto completion =
                    std::move(frame.pending_finally.back().completion);
                frame.pending_finally.pop_back();
                if (auto result = dispatch_completion(
                        frames, std::move(completion), instruction_index)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::call:
            case Opcode::call_with_receiver: {
                const auto& callee = registers[instruction.b];
                if (!callee.is_callable()) {
                    const auto description = callee.is_heap_object()
                                                 ? std::string("object")
                                                 : runtime::to_string(callee);
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            description + " is not callable",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (heap_->is_class_constructor(callee)) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "class constructor cannot be invoked without 'new'",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto bytecode_closure =
                    std::dynamic_pointer_cast<BytecodeClosure>(
                        heap_->callable_of(callee));
                if (!bytecode_closure || bytecode_closure->image.get() != module_.get()) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "callable does not belong to this bytecode module",
                            instruction.span, instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                std::vector<Value> call_arguments;
                call_arguments.reserve(instruction.d);
                const auto receiver_call =
                    instruction.opcode == Opcode::call_with_receiver;
                const auto first_argument =
                    instruction.c + (receiver_call ? 1U : 0U);
                for (std::uint32_t index = 0; index < instruction.d; ++index) {
                    call_arguments.push_back(registers[first_argument + index]);
                }
                if (frames.size() >= options_.maximum_call_depth) {
                    return failure(RuntimeErrorKind::stack_overflow,
                                   "maximum call depth exceeded", instruction.span,
                                   frames);
                }
                const auto receiver = receiver_call
                                          ? registers[instruction.c]
                                          : Value::undefined();
                frames.push_back(make_frame(bytecode_closure, callee,
                                            call_arguments, receiver,
                                            Value::undefined(),
                                            ConstructCompletionPolicy::none,
                                            instruction.a, instruction.span,
                                            std::nullopt, false));
                break;
            }
            case Opcode::super_construct:
            case Opcode::super_construct_forward: {
                std::vector<Value> construct_arguments;
                if (instruction.opcode == Opcode::super_construct_forward) {
                    construct_arguments = frame.original_arguments;
                } else {
                    construct_arguments.reserve(instruction.c);
                    for (std::uint32_t index = 0; index < instruction.c; ++index) {
                        construct_arguments.push_back(
                            registers[instruction.b + index]);
                    }
                }
                const auto parent =
                    heap_->constructor_parent_of(frame.current_function);
                if (!parent.ok()) {
                    if (auto result = dispatch_heap_error(
                            frames, parent.error, instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                if (!parent.found) {
                    if (auto result = dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "super constructor is null", instruction.span,
                            instruction_index)) {
                        return std::move(*result);
                    }
                    break;
                }
                const auto new_target = frame.new_target;
                if (auto result = start_construct(
                        frames, parent.value, construct_arguments, new_target,
                        instruction.a, instruction.span, instruction_index,
                        true)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::construct: {
                std::vector<Value> construct_arguments;
                construct_arguments.reserve(instruction.d);
                for (std::uint32_t index = 0; index < instruction.d; ++index) {
                    construct_arguments.push_back(
                        registers[instruction.c + index]);
                }
                const auto constructor = registers[instruction.b];
                if (auto result = start_construct(
                        frames, constructor, construct_arguments, constructor,
                        instruction.a, instruction.span, instruction_index,
                        false)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::instance_of: {
                const auto result = heap_->instance_of(
                    registers[instruction.b], registers[instruction.c]);
                if (!result.ok()) {
                    if (auto completion = dispatch_heap_error(
                            frames, result.error, instruction.span,
                            instruction_index)) {
                        return std::move(*completion);
                    }
                    break;
                }
                registers[instruction.a] = Value::boolean(result.value);
                break;
            }
            case Opcode::return_value: {
                ControlCompletion completion;
                completion.kind = CompletionKind::return_value;
                completion.value = registers[instruction.a];
                completion.origin_span = instruction.span;
                if (auto result = dispatch_completion(
                        frames, std::move(completion), instruction_index)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::throw_value: {
                ControlCompletion completion;
                completion.kind = CompletionKind::throw_value;
                const auto thrown = registers[instruction.a];
                completion.origin_span = instruction.span;
                if (thrown.is_heap_object()) {
                    const auto metadata =
                        error_metadata_.find(thrown.as_object().index);
                    if (metadata != error_metadata_.end()) {
                        completion.exception = metadata->second;
                        completion.exception->thrown_value = thrown;
                    }
                }
                if (!completion.exception) {
                    std::string message = "uncaught exception";
                    if (!thrown.is_heap_object()) {
                        message += ": " + runtime::to_string(thrown);
                    }
                    completion.exception = make_error(
                        RuntimeErrorKind::uncaught_exception,
                        std::move(message), instruction.span, frames);
                    completion.exception->thrown_value = thrown;
                }
                if (auto result = dispatch_completion(
                        frames, std::move(completion), instruction_index)) {
                    return std::move(*result);
                }
                break;
            }
            case Opcode::invalid:
            case Opcode::count:
                // Mandatory verification above makes this unreachable.
                return failure(RuntimeErrorKind::invalid_bytecode,
                               "invalid opcode reached interpreter dispatch",
                               instruction.span, frames);
            }
        }
        return Completion{};
    }

    [[nodiscard]] std::uint64_t instructions_executed() const noexcept {
        return instructions_executed_;
    }

    [[nodiscard]] Value anchor(Value value) {
        return heap_->anchor(std::move(value));
    }

    void anchor(RuntimeError& error) {
        if (error.thrown_value) {
            error.thrown_value = heap_->anchor(std::move(*error.thrown_value));
        }
    }

private:
    [[nodiscard]] std::optional<Completion> start_construct(
        std::vector<CallFrame>& frames,
        const Value& constructor,
        const std::vector<Value>& arguments,
        const Value& new_target,
        const std::optional<bytecode::RegisterIndex> return_destination,
        const frontend::SourceSpan call_site_span,
        const std::size_t source_instruction,
        const bool initialize_caller_this) {
        if (!heap_->is_constructable(constructor)) {
            const auto description = constructor.is_heap_object()
                                         ? std::string("object")
                                         : runtime::to_string(constructor);
            return dispatch_runtime_error(
                frames, RuntimeErrorKind::type_error,
                description + " is not a constructor", call_site_span,
                source_instruction);
        }

        const auto bytecode_closure =
            std::dynamic_pointer_cast<BytecodeClosure>(
                heap_->callable_of(constructor));
        if (!bytecode_closure || bytecode_closure->image.get() != module_.get()) {
            return dispatch_runtime_error(
                frames, RuntimeErrorKind::type_error,
                "constructor does not belong to this bytecode module",
                call_site_span, source_instruction);
        }
        const auto constructor_kind = heap_->constructor_kind_of(constructor);
        if (!constructor_kind ||
            *constructor_kind == runtime::ConstructorKind::none) {
            return failure(RuntimeErrorKind::invalid_bytecode,
                           "constructable function has invalid ConstructorKind",
                           call_site_span, frames);
        }
        if (frames.size() >= options_.maximum_call_depth) {
            return failure(RuntimeErrorKind::stack_overflow,
                           "maximum call depth exceeded", call_site_span,
                           frames);
        }

        Value receiver = Value::undefined();
        std::optional<Value> construct_receiver;
        ConstructCompletionPolicy policy = ConstructCompletionPolicy::derived;
        if (*constructor_kind == runtime::ConstructorKind::base) {
            const auto prototype = heap_->get_property(new_target, "prototype");
            if (!prototype.ok()) {
                return dispatch_heap_error(frames, prototype.error,
                                           call_site_span,
                                           source_instruction);
            }
            const auto selected_prototype =
                prototype.value.is_heap_object()
                    ? prototype.value
                    : heap_->object_prototype();
            const auto allocated =
                heap_->allocate_object_with_prototype(selected_prototype);
            if (!allocated.ok()) {
                return dispatch_heap_error(frames, allocated.error,
                                           call_site_span,
                                           source_instruction);
            }
            receiver = allocated.value;
            construct_receiver = allocated.value;
            policy = ConstructCompletionPolicy::base;
        }

        frames.push_back(make_frame(
            bytecode_closure, constructor, arguments, receiver, new_target,
            policy, return_destination, call_site_span, construct_receiver,
            initialize_caller_this));
        return std::nullopt;
    }

    enum class HandlerAction : std::uint8_t {
        catch_exception,
        run_finally,
    };

    struct HandlerSelection final {
        std::size_t region_index = 0;
        HandlerAction action = HandlerAction::run_finally;
    };

    [[nodiscard]] static bool in_range(
        const std::size_t instruction,
        const bytecode::InstructionIndex start,
        const bytecode::InstructionIndex end) noexcept {
        return start != bytecode::invalid_instruction_index &&
               end != bytecode::invalid_instruction_index &&
               instruction >= start && instruction < end;
    }

    [[nodiscard]] static bool in_protected_part(
        const bytecode::ExceptionRegion& region,
        const std::size_t instruction) noexcept {
        return in_range(instruction, region.try_start, region.try_end) ||
               in_range(instruction, region.catch_start, region.catch_end);
    }

    [[nodiscard]] static std::size_t region_extent(
        const bytecode::ExceptionRegion& region) noexcept {
        const auto end = region.has_finally()
                             ? region.finally_end
                             : (region.has_catch() ? region.catch_end
                                                   : region.try_end);
        return end >= region.try_start
                   ? static_cast<std::size_t>(end - region.try_start)
                   : std::numeric_limits<std::size_t>::max();
    }

    [[nodiscard]] std::optional<HandlerSelection> select_handler(
        const CallFrame& frame,
        const ControlCompletion& completion,
        const std::size_t source_instruction) const {
        std::optional<HandlerSelection> selected;
        auto selected_extent = std::numeric_limits<std::size_t>::max();
        for (std::size_t index = 0;
             index < frame.function->exception_regions.size(); ++index) {
            const auto& region = frame.function->exception_regions[index];
            const bool in_try =
                in_range(source_instruction, region.try_start, region.try_end);
            const bool in_catch =
                in_range(source_instruction, region.catch_start, region.catch_end);
            if (!in_try && !in_catch) {
                continue;
            }

            HandlerAction action = HandlerAction::run_finally;
            bool handles = false;
            if (completion.kind == CompletionKind::throw_value) {
                if (in_try && region.has_catch()) {
                    action = HandlerAction::catch_exception;
                    handles = true;
                } else if (region.has_finally()) {
                    handles = true;
                }
            } else if (region.has_finally()) {
                const bool targeted =
                    completion.kind == CompletionKind::normal ||
                    completion.kind == CompletionKind::break_statement ||
                    completion.kind == CompletionKind::continue_statement;
                const bool target_stays_inside =
                    targeted &&
                    in_protected_part(region, completion.target);
                handles = !target_stays_inside;
            }
            if (!handles) {
                continue;
            }

            const auto extent = region_extent(region);
            if (!selected || extent < selected_extent) {
                selected = HandlerSelection{index, action};
                selected_extent = extent;
            }
        }
        return selected;
    }

    void discard_replaced_finally_completions(
        CallFrame& frame,
        const std::size_t source_instruction) const {
        while (!frame.pending_finally.empty()) {
            const auto region_index = frame.pending_finally.back().region_index;
            if (region_index >= frame.function->exception_regions.size()) {
                break;
            }
            const auto& region = frame.function->exception_regions[region_index];
            if (!in_range(source_instruction, region.finally_start,
                          region.finally_end)) {
                break;
            }
            frame.pending_finally.pop_back();
        }
    }

    [[nodiscard]] std::optional<Completion> dispatch_completion(
        std::vector<CallFrame>& frames,
        ControlCompletion completion,
        std::size_t source_instruction) {
        while (!frames.empty()) {
            auto& frame = frames.back();
            if (completion.kind != CompletionKind::normal) {
                discard_replaced_finally_completions(frame, source_instruction);
            }

            if (const auto handler =
                    select_handler(frame, completion, source_instruction)) {
                const auto& region =
                    frame.function->exception_regions[handler->region_index];
                if (handler->action == HandlerAction::catch_exception) {
                    frame.current_exception = std::move(completion.exception);
                    frame.ip = region.catch_start;
                } else {
                    frame.pending_finally.push_back(
                        PendingFinally{handler->region_index,
                                       std::move(completion)});
                    frame.ip = region.finally_start;
                }
                return std::nullopt;
            }

            switch (completion.kind) {
            case CompletionKind::normal:
            case CompletionKind::break_statement:
            case CompletionKind::continue_statement:
                frame.ip = completion.target;
                return std::nullopt;
            case CompletionKind::return_value: {
                auto returned = std::move(completion.value);
                const auto destination = frame.return_destination;
                const auto initialize_caller_this =
                    frame.initialize_caller_this_on_return;
                const auto call_site_span = frame.call_site_span;
                if (frame.construct_policy ==
                    ConstructCompletionPolicy::base) {
                    if (!frame.construct_receiver) {
                        return failure(
                            RuntimeErrorKind::invalid_bytecode,
                            "base construction frame has no receiver",
                            completion.origin_span, frames);
                    }
                    if (!returned.is_heap_object()) {
                        returned = *frame.construct_receiver;
                    }
                } else if (frame.construct_policy ==
                           ConstructCompletionPolicy::derived) {
                    if (returned.is_heap_object()) {
                        // An explicit object return replaces either initialized
                        // or uninitialized this.
                    } else if (returned.is_undefined()) {
                        if (!frame.this_initialized) {
                            return dispatch_runtime_error(
                                frames, RuntimeErrorKind::reference_error,
                                "Derived constructor must call super before returning",
                                completion.origin_span,
                                frame.function->code.size());
                        }
                        returned = frame.this_value;
                    } else {
                        return dispatch_runtime_error(
                            frames, RuntimeErrorKind::type_error,
                            "Derived constructor may only return an object or undefined",
                            completion.origin_span,
                            frame.function->code.size());
                    }
                }
                frames.pop_back();
                if (frames.empty()) {
                    if (initialize_caller_this) {
                        return failure(
                            RuntimeErrorKind::invalid_bytecode,
                            "super construction returned without a caller",
                            call_site_span, frames);
                    }
                    return Completion{std::move(returned), std::nullopt};
                }
                if (!destination) {
                    return failure(RuntimeErrorKind::invalid_bytecode,
                                   "non-root frame has no return destination",
                                   frames.back().function->span, frames);
                }
                if (initialize_caller_this) {
                    if (!returned.is_heap_object()) {
                        return failure(
                            RuntimeErrorKind::invalid_bytecode,
                            "super construction returned a non-object",
                            call_site_span, frames);
                    }
                    if (frames.back().this_initialized) {
                        return dispatch_runtime_error(
                            frames, RuntimeErrorKind::reference_error,
                            "Super constructor may only be called once",
                            call_site_span, frames.back().ip - 1U);
                    }
                    frames.back().this_value = returned;
                    frames.back().this_initialized = true;
                }
                frames.back().registers[*destination] = std::move(returned);
                return std::nullopt;
            }
            case CompletionKind::throw_value:
                frames.pop_back();
                if (frames.empty()) {
                    return Completion{Value::undefined(),
                                      std::move(completion.exception)};
                }
                source_instruction = frames.back().ip - 1U;
                break;
            }
        }
        return Completion{};
    }

    [[nodiscard]] std::optional<Completion> dispatch_heap_error(
        std::vector<CallFrame>& frames,
        const runtime::HeapError& heap_error,
        const frontend::SourceSpan span,
        const std::size_t source_instruction) {
        if (heap_error.code == runtime::HeapErrorCode::invalid_handle) {
            return failure(RuntimeErrorKind::invalid_bytecode,
                           heap_error.message, span, frames);
        }
        if (heap_error.code == runtime::HeapErrorCode::emergency_error_limit) {
            return failure(RuntimeErrorKind::heap_limit,
                           heap_error.message, span, frames);
        }
        return dispatch_runtime_error(frames, RuntimeErrorKind::type_error,
                                      heap_error.message, span,
                                      source_instruction);
    }

    [[nodiscard]] static std::string_view error_name(
        const RuntimeErrorKind kind) noexcept {
        switch (kind) {
        case RuntimeErrorKind::reference_error: return "ReferenceError";
        case RuntimeErrorKind::type_error: return "TypeError";
        default: return "Error";
        }
    }

    [[nodiscard]] std::optional<Completion> dispatch_runtime_error(
        std::vector<CallFrame>& frames,
        const RuntimeErrorKind kind,
        std::string message,
        const frontend::SourceSpan span,
        const std::size_t source_instruction) {
        ControlCompletion completion;
        completion.kind = CompletionKind::throw_value;
        auto structured = make_error(kind, std::move(message), span, frames);
        const auto name = std::string(error_name(kind));
        const auto stack = language_error_stack(name, structured);
        auto allocated = heap_->allocate_error_object(
            name, structured.message, stack);
        if (!allocated.ok()) {
            return failure(RuntimeErrorKind::heap_limit,
                           allocated.error.message, span, frames);
        }
        structured.thrown_value = allocated.value;
        try {
            error_metadata_[allocated.value.as_object().index] = structured;
        } catch (const std::bad_alloc&) {
            return failure(RuntimeErrorKind::heap_limit,
                           "Error metadata allocation failed safely", span,
                           frames);
        }
        completion.exception = std::move(structured);
        return dispatch_completion(frames, std::move(completion),
                                   source_instruction);
    }

    [[nodiscard]] static bytecode::LocalKind local_kind(
        const bytecode::Function& function,
        const bytecode::LocalIndex index) noexcept {
        if (function.locals.size() == function.local_count &&
            index < function.locals.size()) {
            return function.locals[index].kind;
        }
        return bytecode::LocalKind::var_binding;
    }

    [[nodiscard]] static bool local_is_mutable(
        const bytecode::Function& function,
        const bytecode::LocalIndex index) noexcept {
        const auto kind = local_kind(function, index);
        return kind != bytecode::LocalKind::const_binding &&
               kind != bytecode::LocalKind::function_self &&
               kind != bytecode::LocalKind::class_self;
    }

    [[nodiscard]] static bool local_starts_initialized(
        const bytecode::Function& function,
        const bytecode::LocalIndex index) noexcept {
        const auto kind = local_kind(function, index);
        return kind != bytecode::LocalKind::let_binding &&
               kind != bytecode::LocalKind::const_binding &&
               kind != bytecode::LocalKind::catch_binding &&
               kind != bytecode::LocalKind::class_binding &&
               kind != bytecode::LocalKind::class_self;
    }

    [[nodiscard]] static std::string local_name(
        const bytecode::Function& function,
        const bytecode::LocalIndex index) {
        if (function.locals.size() == function.local_count &&
            index < function.locals.size() &&
            !function.locals[index].name.empty()) {
            return function.locals[index].name;
        }
        return "l" + std::to_string(index);
    }

    [[nodiscard]] static std::string capture_name(
        const bytecode::Function& function,
        const bytecode::CaptureIndex index) {
        if (index < function.captures.size() &&
            !function.captures[index].name.empty()) {
            return function.captures[index].name;
        }
        return "capture" + std::to_string(index);
    }

    [[nodiscard]] static std::string lexical_tdz_message(
        const bytecode::Function& function,
        const bytecode::LocalIndex index) {
        return "Cannot access '" + local_name(function, index) +
               "' before initialization";
    }

    [[nodiscard]] static std::string capture_tdz_message(
        const bytecode::Function& function,
        const bytecode::CaptureIndex index) {
        return "Cannot access '" + capture_name(function, index) +
               "' before initialization";
    }

    [[nodiscard]] CallFrame make_frame(
        std::shared_ptr<BytecodeClosure> closure,
        Value function_value,
        const std::vector<Value>& arguments,
        Value this_value,
        Value new_target,
        const ConstructCompletionPolicy construct_policy,
        const std::optional<bytecode::RegisterIndex> return_destination,
        const frontend::SourceSpan call_site_span,
        std::optional<Value> construct_receiver,
        const bool initialize_caller_this_on_return) const {
        CallFrame frame;
        frame.closure = std::move(closure);
        frame.function = &module_->functions[frame.closure->function];
        frame.return_destination = return_destination;
        frame.call_site_span = call_site_span;
        frame.original_arguments = arguments;
        frame.current_function = function_value;
        frame.new_target = std::move(new_target);
        frame.this_value = std::move(this_value);
        frame.this_initialized =
            construct_policy != ConstructCompletionPolicy::derived;
        frame.construct_receiver = std::move(construct_receiver);
        frame.construct_policy = construct_policy;
        frame.initialize_caller_this_on_return =
            initialize_caller_this_on_return;
        frame.locals.reserve(frame.function->local_count);
        for (std::uint32_t index = 0; index < frame.function->local_count; ++index) {
            frame.locals.push_back(std::make_shared<Cell>(Cell{
                Value::undefined(), local_starts_initialized(*frame.function, index),
                local_is_mutable(*frame.function, index)}));
        }
        for (std::size_t index = 0;
             index < frame.function->parameter_slots.size(); ++index) {
            if (index < arguments.size()) {
                frame.locals[frame.function->parameter_slots[index]]->value =
                    arguments[index];
            }
        }
        if (frame.function->self_slot != bytecode::invalid_local_index) {
            auto& self = *frame.locals[frame.function->self_slot];
            if (!function_value.is_function()) {
                throw std::logic_error(
                    "named function frame has no heap function identity");
            }
            self.value = std::move(function_value);
            self.initialized = true;
            self.mutable_binding = false;
        }
        frame.registers.assign(frame.function->register_count, Value::undefined());
        return frame;
    }

    [[nodiscard]] RuntimeStackFrame stack_frame(const FunctionIndex function_index,
                                                const frontend::SourceSpan span) const {
        const auto& function = module_->functions[function_index];
        RuntimeStackFrame frame;
        frame.function_name = function_name(function, function_index);
        frame.file_name = std::string(module_->source->file_name());
        frame.span = span;
        frame.position = module_->source->position_at(span.begin);
        return frame;
    }

    void append_frame(RuntimeError& error,
                      const FunctionIndex function_index,
                      const frontend::SourceSpan span) const {
        error.stack_trace.push_back(stack_frame(function_index, span));
    }

    [[nodiscard]] RuntimeError make_error(
        const RuntimeErrorKind kind,
        std::string message,
        const frontend::SourceSpan span,
        const std::vector<CallFrame>& frames) const {
        RuntimeError error;
        error.kind = kind;
        error.message = std::move(message);
        error.file_name = std::string(module_->source->file_name());
        error.span = span;
        error.position = module_->source->position_at(span.begin);
        for (std::size_t index = frames.size(); index-- > 0U;) {
            const auto frame_span = index + 1U == frames.size()
                                        ? span
                                        : frames[index + 1U].call_site_span;
            append_frame(error, frames[index].closure->function, frame_span);
        }
        return error;
    }

    [[nodiscard]] static std::string language_error_stack(
        const std::string_view name,
        const RuntimeError& error) {
        std::ostringstream stream;
        stream << name << ": " << error.message;
        for (const auto& frame : error.stack_trace) {
            stream << "\n  at " << frame.function_name;
            if (!frame.file_name.empty()) {
                stream << " (" << frame.file_name << ':'
                       << frame.position.line + 1 << ':'
                       << frame.position.column_utf16 + 1 << ')';
            }
        }
        return stream.str();
    }

    [[nodiscard]] Completion failure(const RuntimeErrorKind kind,
                                     std::string message,
                                     const frontend::SourceSpan span,
                                     const std::vector<CallFrame>& frames) const {
        return Completion{Value::undefined(),
                          make_error(kind, std::move(message), span, frames)};
    }

    std::shared_ptr<const Module> module_;
    InterpreterOptions options_;
    std::shared_ptr<runtime::Heap> heap_;
    std::unordered_map<std::uint32_t, RuntimeError> error_metadata_;
    std::uint64_t instructions_executed_ = 0;
};

[[nodiscard]] RuntimeError verification_failure(
    const std::shared_ptr<const Module>& module,
    const bytecode::VerificationResult& verification) {
    RuntimeError error;
    error.kind = RuntimeErrorKind::invalid_bytecode;
    const auto& first = verification.errors.front();
    error.message = "bytecode verification failed (" +
                    std::string(bytecode::verification_code_name(first.code)) +
                    "): " + first.message;
    error.span = first.span;
    if (module && module->source) {
        error.file_name = std::string(module->source->file_name());
        const auto offset = std::min(first.span.begin, module->source->size());
        error.position = module->source->position_at(offset);
    }
    return error;
}

} // namespace

std::string RuntimeError::format() const {
    std::ostringstream stream;
    if (!file_name.empty()) {
        stream << file_name << ':' << position.line + 1 << ':'
               << position.column_utf16 + 1 << ": ";
    }
    stream << message;
    for (const auto& frame : stack_trace) {
        stream << "\n  at " << frame.function_name;
        if (!frame.file_name.empty()) {
            stream << " (" << frame.file_name << ':' << frame.position.line + 1
                   << ':' << frame.position.column_utf16 + 1 << ')';
        }
    }
    return stream.str();
}

Interpreter::Interpreter(const InterpreterOptions options) : options_(options) {}

InterpreterResult Interpreter::execute(
    std::shared_ptr<const bytecode::Module> module) const {
    InterpreterResult result;
    if (!module) {
        RuntimeError error;
        error.kind = RuntimeErrorKind::invalid_bytecode;
        error.message = "cannot execute a null bytecode module";
        result.error = std::move(error);
        return result;
    }

    try {
        const auto input_verification = bytecode::verify(*module);
        if (!input_verification.ok()) {
            result.error = verification_failure(module, input_verification);
            return result;
        }

        // Seal dispatch against later sequential mutation through a non-const
        // alias held by an embedding caller. As with any C++ object, concurrent
        // mutation during this copy requires external synchronization.
        auto snapshot = std::make_shared<const bytecode::Module>(*module);
        const auto verification = bytecode::verify(*snapshot);
        if (!verification.ok()) {
            result.error = verification_failure(snapshot, verification);
            return result;
        }

        auto root = std::make_shared<BytecodeClosure>(
            snapshot, snapshot->entry_function,
            std::vector<std::shared_ptr<Cell>>{});
        Execution execution(snapshot, options_);
        auto completion = execution.run(root);
        result.instructions_executed = execution.instructions_executed();
        if (completion.error) {
            execution.anchor(*completion.error);
            result.error = std::move(completion.error);
        } else {
            result.value = execution.anchor(std::move(completion.value));
        }
    } catch (const std::bad_alloc&) {
        RuntimeError error;
        error.kind = RuntimeErrorKind::heap_limit;
        error.message = "VM allocation failed safely";
        if (module->source) {
            error.file_name = std::string(module->source->file_name());
            if (static_cast<std::size_t>(module->entry_function) <
                module->functions.size()) {
                error.span = module->functions[module->entry_function].span;
                error.position = module->source->position_at(error.span.begin);
            }
        }
        result.error = std::move(error);
    } catch (const std::length_error&) {
        RuntimeError error;
        error.kind = RuntimeErrorKind::heap_limit;
        error.message = "VM allocation size is not representable";
        if (module->source) {
            error.file_name = std::string(module->source->file_name());
            if (static_cast<std::size_t>(module->entry_function) <
                module->functions.size()) {
                error.span = module->functions[module->entry_function].span;
                error.position = module->source->position_at(error.span.begin);
            }
        }
        result.error = std::move(error);
    }
    return result;
}

} // namespace tsc::vm
