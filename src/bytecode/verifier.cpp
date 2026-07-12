#include <tsc/bytecode/verifier.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tsc::bytecode {
namespace {

constexpr std::size_t maximum_dataflow_words = 8U * 1024U * 1024U;
constexpr std::size_t maximum_functions = 65'536U;
constexpr std::uint32_t maximum_runtime_locals = 65'536U;
constexpr std::uint32_t maximum_runtime_registers = 65'536U;
constexpr std::size_t maximum_runtime_captures = 65'536U;
constexpr std::size_t maximum_constants = 1'000'000U;
constexpr std::uint32_t maximum_literal_properties = 65'536U;
constexpr std::uint32_t maximum_array_literal_length = 1'000'000U;
constexpr std::uint32_t maximum_construct_arguments = 65'536U;
constexpr std::size_t maximum_class_elements = 65'536U;
constexpr std::size_t maximum_instructions = 1'000'000U;
constexpr std::size_t maximum_exception_regions = 1'000'000U;
constexpr std::size_t maximum_exception_flow_checks = 64U * 1024U * 1024U;
constexpr std::size_t maximum_verification_errors = 1'024U;

enum class AbruptFlowKind : std::uint8_t {
    throw_completion,
    return_completion,
    targeted_completion,
};

struct HandlerTarget final {
    InstructionIndex instruction = invalid_instruction_index;
    std::size_t region_index = 0;
    bool catch_handler = false;
};

[[nodiscard]] std::uint32_t operand_at(const Instruction& instruction,
                                       const std::size_t index) noexcept {
    switch (index) {
    case 0: return instruction.a;
    case 1: return instruction.b;
    case 2: return instruction.c;
    case 3: return instruction.d;
    default: return 0;
    }
}

[[nodiscard]] bool span_shape_is_valid(const frontend::SourceSpan span) noexcept {
    return span.begin <= span.end;
}

[[nodiscard]] bool span_is_valid(const frontend::SourceSpan span,
                                 const frontend::SourceText* const source) noexcept {
    return span_shape_is_valid(span) && (source == nullptr || span.end <= source->size());
}

[[nodiscard]] std::string indexed_message(const char* const category,
                                          const std::uint32_t index,
                                          const std::size_t size) {
    return std::string(category) + " index " + std::to_string(index) +
           " is outside [0, " + std::to_string(size) + ")";
}

[[nodiscard]] bool valid_local_kind(const LocalKind kind) noexcept {
    return static_cast<std::uint8_t>(kind) <=
           static_cast<std::uint8_t>(LocalKind::class_self);
}

[[nodiscard]] bool valid_function_flavor(const FunctionFlavor flavor) noexcept {
    return static_cast<std::uint8_t>(flavor) <=
           static_cast<std::uint8_t>(FunctionFlavor::script);
}

[[nodiscard]] bool valid_constructor_kind(const ConstructorKind kind) noexcept {
    return static_cast<std::uint8_t>(kind) <=
           static_cast<std::uint8_t>(ConstructorKind::derived);
}

[[nodiscard]] bool compatible_constructor_metadata(
    const FunctionFlavor flavor,
    const ConstructorKind kind) noexcept {
    switch (flavor) {
    case FunctionFlavor::ordinary_constructor:
        return kind == ConstructorKind::base;
    case FunctionFlavor::class_constructor:
        return kind == ConstructorKind::base ||
               kind == ConstructorKind::derived;
    case FunctionFlavor::method:
    case FunctionFlavor::script:
        return kind == ConstructorKind::none;
    }
    return false;
}

[[nodiscard]] bool lexical_local_kind(const LocalKind kind) noexcept {
    return kind == LocalKind::let_binding || kind == LocalKind::const_binding ||
           kind == LocalKind::catch_binding || kind == LocalKind::class_binding ||
           kind == LocalKind::class_self;
}

[[nodiscard]] bool initializable_local_kind(const LocalKind kind) noexcept {
    return lexical_local_kind(kind) || kind == LocalKind::parameter;
}

[[nodiscard]] bool cloneable_local_kind(const LocalKind kind) noexcept {
    return kind == LocalKind::let_binding || kind == LocalKind::const_binding;
}

[[nodiscard]] bool read_only_local_kind(const LocalKind kind) noexcept {
    // Class self bindings deliberately reach the interpreter's immutable-cell
    // check so assignment produces the required catchable language TypeError.
    // const/function-self assignments are rejected earlier by the binder.
    return kind == LocalKind::const_binding || kind == LocalKind::function_self;
}

[[nodiscard]] bool in_range(const std::size_t instruction,
                            const InstructionIndex start,
                            const InstructionIndex end) noexcept {
    return start != invalid_instruction_index &&
           end != invalid_instruction_index && instruction >= start &&
           instruction < end;
}

[[nodiscard]] bool range_contains(const InstructionIndex outer_start,
                                  const InstructionIndex outer_end,
                                  const InstructionIndex inner_start,
                                  const InstructionIndex inner_end) noexcept {
    return outer_start != invalid_instruction_index &&
           outer_end != invalid_instruction_index &&
           inner_start != invalid_instruction_index &&
           inner_end != invalid_instruction_index && outer_start <= inner_start &&
           inner_end <= outer_end;
}

[[nodiscard]] InstructionIndex region_end(
    const ExceptionRegion& region) noexcept {
    if (region.has_finally()) {
        return region.finally_end;
    }
    if (region.has_catch()) {
        return region.catch_end;
    }
    return region.try_end;
}

[[nodiscard]] std::size_t region_extent(
    const ExceptionRegion& region) noexcept {
    const auto end = region_end(region);
    if (region.try_start == invalid_instruction_index ||
        end == invalid_instruction_index || end < region.try_start) {
        return std::numeric_limits<std::size_t>::max();
    }
    return static_cast<std::size_t>(end - region.try_start);
}

[[nodiscard]] bool region_protects(
    const ExceptionRegion& region,
    const std::size_t instruction) noexcept {
    return in_range(instruction, region.try_start, region.try_end) ||
           in_range(instruction, region.catch_start, region.catch_end);
}

[[nodiscard]] bool potentially_throws(const Opcode opcode) noexcept {
    switch (opcode) {
    case Opcode::clone_lexical:
    case Opcode::load_local:
    case Opcode::store_local:
    case Opcode::load_capture:
    case Opcode::store_capture:
    case Opcode::make_closure:
    case Opcode::make_class_constructor:
    case Opcode::make_derived_class_constructor:
    case Opcode::make_method:
    case Opcode::load_this:
    case Opcode::new_object:
    case Opcode::new_array:
    case Opcode::define_property:
    case Opcode::define_computed_property:
    case Opcode::define_array_element:
    case Opcode::get_property:
    case Opcode::get_computed_property:
    case Opcode::get_super_property:
    case Opcode::get_computed_super_property:
    case Opcode::set_property:
    case Opcode::set_computed_property:
    case Opcode::set_super_property:
    case Opcode::set_computed_super_property:
    case Opcode::to_property_key:
    case Opcode::unary_plus:
    case Opcode::negate:
    case Opcode::add:
    case Opcode::subtract:
    case Opcode::multiply:
    case Opcode::divide:
    case Opcode::modulo:
    case Opcode::power:
    case Opcode::less:
    case Opcode::less_equal:
    case Opcode::greater:
    case Opcode::greater_equal:
    case Opcode::equal:
    case Opcode::not_equal:
    case Opcode::call:
    case Opcode::call_with_receiver:
    case Opcode::super_construct:
    case Opcode::super_construct_forward:
    case Opcode::construct:
    case Opcode::instance_of:
    case Opcode::throw_value:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool is_completion_opcode(const Opcode opcode) noexcept {
    return opcode == Opcode::complete_normal ||
           opcode == Opcode::complete_break ||
           opcode == Opcode::complete_continue;
}

[[nodiscard]] bool is_ordinary_jump(const Opcode opcode) noexcept {
    return opcode == Opcode::jump || opcode == Opcode::jump_if_truthy ||
           opcode == Opcode::jump_if_falsy ||
           opcode == Opcode::jump_if_nullish ||
           opcode == Opcode::jump_if_not_nullish;
}

class ModuleVerifier final {
public:
    explicit ModuleVerifier(const Module& module) : module_(module) {}

    [[nodiscard]] VerificationResult run() {
        verify_module_header();
        if (module_.functions.size() > maximum_functions) {
            return std::move(result_);
        }
        verify_function_parents();
        for (std::size_t index = 0; index < module_.functions.size(); ++index) {
            verify_function(index);
        }
        return std::move(result_);
    }

private:
    using RegisterBits = std::vector<std::uint64_t>;

    const Module& module_;
    VerificationResult result_;

    void add_error(const VerificationCode code,
                   const FunctionIndex function_index,
                   const InstructionIndex instruction_index,
                   const frontend::SourceSpan span,
                   std::string message) {
        if (result_.errors.size() >= maximum_verification_errors) {
            return;
        }
        result_.errors.push_back(
            {code, function_index, instruction_index, span, std::move(message)});
    }

    void add_function_error(const VerificationCode code,
                            const std::size_t function_index,
                            std::string message) {
        const auto span = function_index < module_.functions.size()
                              ? module_.functions[function_index].span
                              : frontend::SourceSpan{};
        add_error(code, static_cast<FunctionIndex>(function_index),
                  invalid_instruction_index, span, std::move(message));
    }

    void add_instruction_error(const VerificationCode code,
                               const std::size_t function_index,
                               const std::size_t instruction_index,
                               std::string message) {
        const auto& instruction =
            module_.functions[function_index].code[instruction_index];
        add_error(code, static_cast<FunctionIndex>(function_index),
                  static_cast<InstructionIndex>(instruction_index), instruction.span,
                  std::move(message));
    }

    void add_region_error(const VerificationCode code,
                          const std::size_t function_index,
                          const std::size_t region_index,
                          std::string message) {
        const auto& region =
            module_.functions[function_index].exception_regions[region_index];
        add_error(code, static_cast<FunctionIndex>(function_index),
                  invalid_instruction_index, region.span,
                  "exception region " + std::to_string(region_index) + ": " +
                      std::move(message));
    }

    void verify_module_header() {
        if (!module_.source) {
            add_error(VerificationCode::missing_source, invalid_function_index,
                      invalid_instruction_index, {},
                      "bytecode module does not own source text");
        }
        if (module_.functions.size() >
            static_cast<std::size_t>(std::numeric_limits<FunctionIndex>::max())) {
            add_error(VerificationCode::resource_limit_exceeded,
                      invalid_function_index, invalid_instruction_index, {},
                      "function table cannot be addressed by FunctionIndex");
        }
        if (module_.functions.size() > maximum_functions) {
            add_error(VerificationCode::resource_limit_exceeded,
                      invalid_function_index, invalid_instruction_index, {},
                      "function table exceeds the runtime safety limit of " +
                          std::to_string(maximum_functions));
        }
        if (static_cast<std::size_t>(module_.entry_function) >=
            module_.functions.size()) {
            add_error(VerificationCode::invalid_entry_function,
                      invalid_function_index, invalid_instruction_index, {},
                      indexed_message("entry function", module_.entry_function,
                                      module_.functions.size()));
        }
    }

    void verify_function_parents() {
        const auto entry_is_valid =
            static_cast<std::size_t>(module_.entry_function) < module_.functions.size();

        for (std::size_t index = 0; index < module_.functions.size(); ++index) {
            const auto parent = module_.functions[index].parent_function;
            if (entry_is_valid && index == module_.entry_function) {
                if (parent != invalid_function_index) {
                    add_function_error(
                        VerificationCode::invalid_function_parent, index,
                        "entry function must not have a parent function");
                }
                continue;
            }

            if (parent == invalid_function_index ||
                static_cast<std::size_t>(parent) >= module_.functions.size() ||
                static_cast<std::size_t>(parent) == index) {
                add_function_error(
                    VerificationCode::invalid_function_parent, index,
                    "non-entry function must name a distinct, valid parent function");
            }
        }

        if (!entry_is_valid) {
            return;
        }

        // Each function has one parent, so memoized path coloring proves all
        // chains in O(function_count) rather than walking a deep chain once
        // for every function.
        std::vector<std::uint8_t> state(module_.functions.size(), 0U);
        state[module_.entry_function] = 2U; // known to reach the entry
        for (std::size_t start = 0; start < module_.functions.size(); ++start) {
            if (state[start] != 0U) {
                continue;
            }
            std::vector<std::size_t> path;
            auto current = start;
            while (state[current] == 0U) {
                state[current] = 1U; // active in this path
                path.push_back(current);
                const auto parent = module_.functions[current].parent_function;
                if (parent == invalid_function_index ||
                    static_cast<std::size_t>(parent) >= module_.functions.size() ||
                    static_cast<std::size_t>(parent) == current) {
                    break;
                }
                current = static_cast<std::size_t>(parent);
            }

            const bool reaches_entry = state[current] == 2U;
            for (const auto function : path) {
                state[function] = reaches_entry ? 2U : 3U;
                if (!reaches_entry) {
                    add_function_error(
                        VerificationCode::invalid_function_parent, function,
                        "function parent chain does not reach the entry function");
                }
            }
        }
    }

    void verify_function(const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        const auto* const source = module_.source.get();
        if (!valid_function_flavor(function.flavor)) {
            add_function_error(VerificationCode::invalid_function_flavor,
                               function_index,
                               "function has an invalid FunctionFlavor value");
        }
        if (!valid_constructor_kind(function.constructor_kind)) {
            add_function_error(VerificationCode::invalid_constructor_kind,
                               function_index,
                               "function has an invalid ConstructorKind value");
        } else if (valid_function_flavor(function.flavor) &&
                   !compatible_constructor_metadata(function.flavor,
                                                    function.constructor_kind)) {
            add_function_error(
                VerificationCode::invalid_constructor_metadata, function_index,
                "FunctionFlavor and ConstructorKind are not semantically compatible");
        }
        if (!span_is_valid(function.span, source)) {
            add_function_error(VerificationCode::invalid_function_span,
                               function_index,
                               "function source span is outside the source text");
        }

        if (function.local_count > maximum_runtime_locals ||
            function.register_count > maximum_runtime_registers ||
            function.parameter_slots.size() > maximum_runtime_locals ||
            function.locals.size() > maximum_runtime_locals ||
            function.captures.size() > maximum_runtime_captures ||
            function.constants.size() > maximum_constants ||
            function.code.size() > maximum_instructions ||
            function.exception_regions.size() > maximum_exception_regions) {
            add_function_error(
                VerificationCode::resource_limit_exceeded, function_index,
                "function exceeds a runtime allocation safety limit");
            return;
        }

        verify_locals(function_index);
        verify_parameters(function_index);
        verify_captures(function_index);
        for (std::size_t constant = 0; constant < function.constants.size(); ++constant) {
            if (function.constants[constant].value.valueless_by_exception()) {
                add_function_error(
                    VerificationCode::invalid_constant, function_index,
                    "constant k" + std::to_string(constant) +
                        " has a valueless descriptor");
            }
        }
        const auto valid_regions = verify_exception_regions(function_index);
        verify_instructions_and_flow(function_index, valid_regions);

        if (function.synthetic_default_constructor) {
            const bool common_metadata =
                function.flavor == FunctionFlavor::class_constructor &&
                (function.constructor_kind == ConstructorKind::base ||
                 function.constructor_kind == ConstructorKind::derived) &&
                function.parameter_slots.empty() && function.local_count == 0U &&
                function.self_slot == invalid_local_index &&
                function.captures.empty() && function.constants.empty() &&
                function.exception_regions.empty() &&
                function.register_count == 1U && function.code.size() == 2U &&
                function.code[1].opcode == Opcode::return_value &&
                function.code[1].a == 0U &&
                function.code[1].b == 0U && function.code[1].c == 0U &&
                function.code[1].d == 0U &&
                function.code[0].span == function.span &&
                function.code[1].span == function.span;
            const bool canonical_base =
                function.constructor_kind == ConstructorKind::base &&
                function.code.size() == 2U &&
                function.code[0].opcode == Opcode::load_undefined &&
                function.code[0].a == 0U && function.code[0].b == 0U &&
                function.code[0].c == 0U && function.code[0].d == 0U;
            const bool canonical_derived =
                function.constructor_kind == ConstructorKind::derived &&
                function.code.size() == 2U &&
                function.code[0].opcode == Opcode::super_construct_forward &&
                function.code[0].a == 0U && function.code[0].b == 0U &&
                function.code[0].c == 0U && function.code[0].d == 0U;
            const bool exact_body =
                common_metadata && (canonical_base || canonical_derived);
            if (!exact_body) {
                add_function_error(
                    VerificationCode::invalid_synthetic_default_constructor,
                    function_index,
                    "synthetic default constructor metadata does not describe "
                    "the canonical base or derived constructor bytecode body");
            }
        }
    }

    void verify_locals(const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        // An empty table is the legacy all-var representation used by existing
        // embedders and hand-authored bytecode tests. Once metadata is present
        // it must describe every local so the interpreter never has a partial
        // view of lexical mutability or initialization.
        if (!function.locals.empty() &&
            function.locals.size() != function.local_count) {
            add_function_error(
                VerificationCode::invalid_local_metadata, function_index,
                "local descriptor count " +
                    std::to_string(function.locals.size()) +
                    " does not match local count " +
                    std::to_string(function.local_count));
        }
        if (function.locals.empty()) {
            const auto requires_metadata = std::any_of(
                function.code.begin(), function.code.end(),
                [](const Instruction& instruction) {
                    return instruction.opcode == Opcode::prepare_parameter ||
                           instruction.opcode == Opcode::load_parameter_value ||
                           instruction.opcode == Opcode::activate_lexical ||
                           instruction.opcode == Opcode::clone_lexical ||
                           instruction.opcode == Opcode::initialize_local;
                });
            if (requires_metadata) {
                add_function_error(
                    VerificationCode::invalid_local_metadata, function_index,
                    "lexical operations require a complete local descriptor "
                    "table");
            }
        }

        std::size_t self_descriptor_count = 0U;
        LocalIndex described_self = invalid_local_index;
        const auto described_count = std::min<std::size_t>(
            function.locals.size(), function.local_count);
        for (std::size_t index = 0; index < described_count; ++index) {
            const auto& local = function.locals[index];
            if (!valid_local_kind(local.kind)) {
                add_function_error(
                    VerificationCode::invalid_local_metadata, function_index,
                    "local l" + std::to_string(index) +
                        " has an invalid local kind");
                continue;
            }
            if (local.name.empty()) {
                add_function_error(
                    VerificationCode::invalid_local_metadata, function_index,
                    "local l" + std::to_string(index) +
                        " has an empty binding name");
            }
            if (local.kind == LocalKind::function_self) {
                ++self_descriptor_count;
                described_self = static_cast<LocalIndex>(index);
            }
        }

        if (function.self_slot == invalid_local_index) {
            if (self_descriptor_count != 0U) {
                add_function_error(
                    VerificationCode::invalid_self_slot, function_index,
                    "function has a function_self local but no self slot");
            }
            return;
        }

        if (function_index == module_.entry_function) {
            add_function_error(
                VerificationCode::invalid_self_slot, function_index,
                "entry function cannot expose a language function self slot");
            return;
        }

        if (function.self_slot >= function.local_count ||
            static_cast<std::size_t>(function.self_slot) >= function.locals.size()) {
            add_function_error(
                VerificationCode::invalid_self_slot, function_index,
                indexed_message("self local", function.self_slot,
                                function.local_count));
            return;
        }
        if (self_descriptor_count != 1U || described_self != function.self_slot ||
            function.locals[function.self_slot].kind != LocalKind::function_self) {
            add_function_error(
                VerificationCode::invalid_self_slot, function_index,
                "self slot must name the function's unique function_self local");
        }
    }

    void verify_parameters(const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        std::unordered_set<LocalIndex> seen;
        for (const auto slot : function.parameter_slots) {
            if (slot >= function.local_count) {
                add_function_error(
                    VerificationCode::invalid_parameter_slot, function_index,
                    indexed_message("parameter local", slot, function.local_count));
                continue;
            }
            if (!seen.insert(slot).second) {
                add_function_error(
                    VerificationCode::duplicate_parameter_slot, function_index,
                    "parameter local l" + std::to_string(slot) +
                        " appears more than once");
            }
            if (static_cast<std::size_t>(slot) < function.locals.size() &&
                valid_local_kind(function.locals[slot].kind) &&
                function.locals[slot].kind != LocalKind::parameter) {
                add_function_error(
                    VerificationCode::invalid_local_metadata, function_index,
                    "parameter slot l" + std::to_string(slot) +
                        " does not have parameter local metadata");
            }
        }

        const auto described_count = std::min<std::size_t>(
            function.locals.size(), function.local_count);
        for (std::size_t slot = 0; slot < described_count; ++slot) {
            if (valid_local_kind(function.locals[slot].kind) &&
                function.locals[slot].kind == LocalKind::parameter &&
                !seen.contains(static_cast<LocalIndex>(slot))) {
                add_function_error(
                    VerificationCode::invalid_local_metadata, function_index,
                    "parameter local l" + std::to_string(slot) +
                        " is absent from the parameter slot table");
            }
        }
    }

    void verify_captures(const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        const Function* parent = nullptr;
        if (function.parent_function != invalid_function_index &&
            static_cast<std::size_t>(function.parent_function) <
                module_.functions.size() &&
            static_cast<std::size_t>(function.parent_function) != function_index) {
            parent = &module_.functions[function.parent_function];
        }

        for (std::size_t capture_index = 0;
             capture_index < function.captures.size(); ++capture_index) {
            const auto& capture = function.captures[capture_index];
            const auto raw_source = static_cast<std::uint8_t>(capture.source);
            if (raw_source > static_cast<std::uint8_t>(CaptureSource::capture)) {
                add_function_error(
                    VerificationCode::invalid_capture_source, function_index,
                    "capture" + std::to_string(capture_index) +
                        " has an invalid source kind");
                continue;
            }
            if (parent == nullptr) {
                add_function_error(
                    VerificationCode::capture_source_out_of_bounds, function_index,
                    "a function without a valid parent cannot capture values");
                continue;
            }
            const auto available = capture.source == CaptureSource::local
                                       ? static_cast<std::size_t>(parent->local_count)
                                       : parent->captures.size();
            if (static_cast<std::size_t>(capture.index) >= available) {
                add_function_error(
                    VerificationCode::capture_source_out_of_bounds, function_index,
                    std::string(capture.source == CaptureSource::local
                                    ? "parent local"
                                    : "parent capture") +
                        " index " + std::to_string(capture.index) +
                        " is outside [0, " + std::to_string(available) + ")");
            }
        }
    }

    [[nodiscard]] std::vector<std::uint8_t> verify_exception_regions(
        const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        const auto instruction_count = function.code.size();
        std::vector<std::uint8_t> valid(function.exception_regions.size(), 1U);

        const auto valid_interval = [instruction_count](
                                        const InstructionIndex start,
                                        const InstructionIndex end) noexcept {
            return start != invalid_instruction_index &&
                   end != invalid_instruction_index && start < end &&
                   static_cast<std::size_t>(end) <= instruction_count;
        };

        for (std::size_t index = 0; index < function.exception_regions.size();
             ++index) {
            const auto& region = function.exception_regions[index];
            bool region_valid = true;
            const auto reject = [&](std::string message) {
                add_region_error(VerificationCode::invalid_exception_region,
                                 function_index, index, std::move(message));
                region_valid = false;
            };

            if (!span_is_valid(region.span, module_.source.get())) {
                reject("source span is outside the source text");
            }
            if (!valid_interval(region.try_start, region.try_end)) {
                reject("try interval must be a non-empty range within the "
                       "instruction stream");
            }

            const bool catch_start_present =
                region.catch_start != invalid_instruction_index;
            const bool catch_end_present =
                region.catch_end != invalid_instruction_index;
            if (catch_start_present != catch_end_present) {
                reject("catch interval must provide both start and end");
            } else if (catch_start_present &&
                       !valid_interval(region.catch_start, region.catch_end)) {
                reject("catch interval must be a non-empty range within the "
                       "instruction stream");
            }

            const bool finally_start_present =
                region.finally_start != invalid_instruction_index;
            const bool finally_end_present =
                region.finally_end != invalid_instruction_index;
            if (finally_start_present != finally_end_present) {
                reject("finally interval must provide both start and end");
            } else if (finally_start_present &&
                       !valid_interval(region.finally_start,
                                       region.finally_end)) {
                reject("finally interval must be a non-empty range within the "
                       "instruction stream");
            }

            if (!catch_start_present && !finally_start_present) {
                reject("try region must have a catch or finally handler");
            }
            if (valid_interval(region.try_start, region.try_end)) {
                if (catch_start_present && catch_end_present &&
                    valid_interval(region.catch_start, region.catch_end) &&
                    region.try_end != region.catch_start) {
                    reject("catch handler must immediately follow the try interval");
                }
                const auto protected_end =
                    catch_start_present && catch_end_present &&
                            valid_interval(region.catch_start, region.catch_end)
                        ? region.catch_end
                        : region.try_end;
                if (finally_start_present && finally_end_present &&
                    valid_interval(region.finally_start, region.finally_end) &&
                    protected_end != region.finally_start) {
                    reject("finally handler must immediately follow the protected "
                           "try/catch intervals");
                }
            }

            valid[index] = region_valid ? 1U : 0U;
        }

        std::vector<std::size_t> ordered;
        ordered.reserve(function.exception_regions.size());
        for (std::size_t index = 0; index < valid.size(); ++index) {
            if (valid[index] != 0U) {
                ordered.push_back(index);
            }
        }
        auto canonical = ordered;
        std::stable_sort(canonical.begin(), canonical.end(),
                         [&function](const std::size_t left,
                                     const std::size_t right) {
                             const auto& left_region =
                                 function.exception_regions[left];
                             const auto& right_region =
                                 function.exception_regions[right];
                             if (left_region.try_start != right_region.try_start) {
                                 return left_region.try_start <
                                        right_region.try_start;
                             }
                             const auto left_end = region_end(left_region);
                             const auto right_end = region_end(right_region);
                             if (left_end != right_end) {
                                 return left_end > right_end;
                             }
                             return left < right;
                         });
        if (ordered != canonical && !ordered.empty()) {
            std::size_t mismatch = 0U;
            while (mismatch < ordered.size() &&
                   ordered[mismatch] == canonical[mismatch]) {
                ++mismatch;
            }
            if (mismatch < ordered.size()) {
                add_region_error(
                    VerificationCode::invalid_exception_region, function_index,
                    ordered[mismatch],
                    "regions are not in canonical source/nesting order");
                valid[ordered[mismatch]] = 0U;
            }
        }

        std::vector<std::size_t> nesting;
        for (const auto index : canonical) {
            if (valid[index] == 0U) {
                continue;
            }
            const auto& region = function.exception_regions[index];
            const auto end = region_end(region);
            while (!nesting.empty() &&
                   region.try_start >=
                       region_end(function.exception_regions[nesting.back()])) {
                nesting.pop_back();
            }
            if (!nesting.empty()) {
                const auto outer_index = nesting.back();
                const auto& outer = function.exception_regions[outer_index];
                const auto outer_end = region_end(outer);
                const bool duplicate =
                    region.try_start == outer.try_start && end == outer_end;
                const bool crosses_envelope = end > outer_end;
                const bool contained_in_component =
                    range_contains(outer.try_start, outer.try_end,
                                   region.try_start, end) ||
                    range_contains(outer.catch_start, outer.catch_end,
                                   region.try_start, end) ||
                    range_contains(outer.finally_start, outer.finally_end,
                                   region.try_start, end);
                if (duplicate || crosses_envelope || !contained_in_component) {
                    add_region_error(
                        duplicate ? VerificationCode::invalid_exception_region
                                  : VerificationCode::crossing_exception_regions,
                        function_index, index,
                        duplicate
                            ? "duplicates the envelope of enclosing region " +
                                  std::to_string(outer_index)
                            : "partially crosses exception region " +
                                  std::to_string(outer_index));
                    valid[index] = 0U;
                    continue;
                }
            }
            nesting.push_back(index);
        }

        std::vector<std::uint8_t> catch_entries(instruction_count, 0U);
        std::vector<std::uint8_t> finally_ends(instruction_count, 0U);
        for (std::size_t index = 0; index < valid.size(); ++index) {
            if (valid[index] == 0U) {
                continue;
            }
            const auto& region = function.exception_regions[index];
            if (region.has_catch()) {
                if (catch_entries[region.catch_start] != 0U) {
                    add_region_error(
                        VerificationCode::invalid_exception_region,
                        function_index, index,
                        "catch handler entry is shared by another region");
                    valid[index] = 0U;
                    continue;
                }
                catch_entries[region.catch_start] = 1U;
                if (function.code[region.catch_start].opcode !=
                    Opcode::load_exception) {
                    add_instruction_error(
                        VerificationCode::invalid_handler_instruction,
                        function_index, region.catch_start,
                        "catch handler must begin with load_exception");
                }
            }
            if (region.has_finally()) {
                const auto final_instruction = region.finally_end - 1U;
                if (finally_ends[final_instruction] != 0U) {
                    add_region_error(
                        VerificationCode::invalid_exception_region,
                        function_index, index,
                        "finally terminator is shared by another region");
                    valid[index] = 0U;
                    continue;
                }
                finally_ends[final_instruction] = 1U;
                if (function.code[final_instruction].opcode !=
                    Opcode::end_finally) {
                    add_instruction_error(
                        VerificationCode::invalid_handler_instruction,
                        function_index, final_instruction,
                        "finally handler must end with end_finally");
                }
            }
        }

        for (std::size_t instruction = 0; instruction < instruction_count;
             ++instruction) {
            const auto opcode = function.code[instruction].opcode;
            if (opcode == Opcode::load_exception &&
                catch_entries[instruction] == 0U) {
                add_instruction_error(
                    VerificationCode::invalid_handler_instruction,
                    function_index, instruction,
                    "load_exception is only valid at a catch handler entry");
            }
            if (opcode == Opcode::end_finally &&
                finally_ends[instruction] == 0U) {
                add_instruction_error(
                    VerificationCode::invalid_handler_instruction,
                    function_index, instruction,
                    "end_finally is only valid at a finally handler end");
            }
        }

        return valid;
    }

    [[nodiscard]] std::optional<LocalKind> resolve_capture_kind(
        std::size_t function_index,
        std::uint32_t capture_index) const noexcept {
        for (std::size_t depth = 0; depth < module_.functions.size(); ++depth) {
            if (function_index >= module_.functions.size()) {
                return std::nullopt;
            }
            const auto& function = module_.functions[function_index];
            if (static_cast<std::size_t>(capture_index) >=
                function.captures.size()) {
                return std::nullopt;
            }
            const auto& capture = function.captures[capture_index];
            if (function.parent_function == invalid_function_index ||
                static_cast<std::size_t>(function.parent_function) >=
                    module_.functions.size()) {
                return std::nullopt;
            }
            function_index = function.parent_function;
            const auto& parent = module_.functions[function_index];
            if (capture.source == CaptureSource::local) {
                if (capture.index >= parent.local_count ||
                    static_cast<std::size_t>(capture.index) >=
                        parent.locals.size() ||
                    !valid_local_kind(parent.locals[capture.index].kind)) {
                    return std::nullopt;
                }
                return parent.locals[capture.index].kind;
            }
            if (capture.source != CaptureSource::capture) {
                return std::nullopt;
            }
            capture_index = capture.index;
        }
        return std::nullopt;
    }

    void verify_lexical_instruction(const std::size_t function_index,
                                    const std::size_t instruction_index) {
        const auto& function = module_.functions[function_index];
        const auto& instruction = function.code[instruction_index];
        const auto reject = [&](std::string message) {
            add_instruction_error(VerificationCode::invalid_lexical_operation,
                                  function_index, instruction_index,
                                  std::move(message));
        };

        if (instruction.opcode == Opcode::store_capture) {
            if (static_cast<std::size_t>(instruction.a) >=
                function.captures.size()) {
                return;
            }
            const auto captured_kind = resolve_capture_kind(
                function_index, instruction.a);
            if (captured_kind && read_only_local_kind(*captured_kind)) {
                reject("store_capture cannot assign to an immutable captured "
                       "binding");
            }
            return;
        }

        LocalIndex slot = invalid_local_index;
        switch (instruction.opcode) {
        case Opcode::prepare_parameter:
        case Opcode::activate_lexical:
        case Opcode::clone_lexical:
        case Opcode::initialize_local:
        case Opcode::store_local:
            slot = instruction.a;
            break;
        case Opcode::load_parameter_value:
            slot = instruction.b;
            break;
        default:
            return;
        }
        if (slot >= function.local_count ||
            static_cast<std::size_t>(slot) >= function.locals.size()) {
            return;
        }
        const auto kind = function.locals[slot].kind;
        if (!valid_local_kind(kind)) {
            return;
        }

        switch (instruction.opcode) {
        case Opcode::prepare_parameter:
        case Opcode::load_parameter_value:
            if (kind != LocalKind::parameter) {
                reject("parameter staging operations require a parameter local");
            }
            break;
        case Opcode::activate_lexical:
            if (!lexical_local_kind(kind)) {
                reject("activate_lexical requires a let, const, or catch local");
            }
            break;
        case Opcode::clone_lexical:
            if (!cloneable_local_kind(kind)) {
                reject("clone_lexical requires a let or const local");
            }
            break;
        case Opcode::initialize_local:
            if (!initializable_local_kind(kind)) {
                reject("initialize_local requires a lexical, catch, or parameter local");
            }
            break;
        case Opcode::store_local:
            if (read_only_local_kind(kind)) {
                reject("store_local cannot assign to a const or function self "
                       "binding");
            }
            break;
        default:
            break;
        }
    }

    void verify_straight_line_lexical_initialization(
        const std::size_t function_index) {
        const auto& function = module_.functions[function_index];
        if (function.locals.size() != function.local_count ||
            function.code.empty()) {
            return;
        }

        enum class State : std::uint8_t {
            unknown,
            uninitialized,
            initialized,
        };
        std::vector<State> state(function.local_count, State::initialized);
        for (std::size_t slot = 0; slot < function.locals.size(); ++slot) {
            const auto kind = function.locals[slot].kind;
            if (kind == LocalKind::let_binding ||
                kind == LocalKind::const_binding ||
                kind == LocalKind::catch_binding ||
                kind == LocalKind::class_binding ||
                kind == LocalKind::class_self) {
                state[slot] = State::uninitialized;
            }
        }

        std::vector<std::uint8_t> join_target(function.code.size(), 0U);
        for (const auto& instruction : function.code) {
            if (!is_valid_opcode(instruction.opcode)) {
                continue;
            }
            const auto description = opcode_descriptor(instruction.opcode);
            for (std::size_t operand_index = 0;
                 operand_index < description.operands.size(); ++operand_index) {
                if (description.operands[operand_index] !=
                    OperandKind::jump_target) {
                    continue;
                }
                const auto target = operand_at(instruction, operand_index);
                if (target < join_target.size()) {
                    join_target[target] = 1U;
                }
            }
        }
        for (const auto& region : function.exception_regions) {
            if (region.has_catch() && region.catch_start < join_target.size()) {
                join_target[region.catch_start] = 1U;
            }
            if (region.has_finally() &&
                region.finally_start < join_target.size()) {
                join_target[region.finally_start] = 1U;
            }
        }

        for (std::size_t instruction_index = 0;
             instruction_index < function.code.size(); ++instruction_index) {
            if (instruction_index != 0U && join_target[instruction_index] != 0U) {
                std::fill(state.begin(), state.end(), State::unknown);
            }
            const auto& instruction = function.code[instruction_index];
            if (!is_valid_opcode(instruction.opcode)) {
                std::fill(state.begin(), state.end(), State::unknown);
                continue;
            }

            LocalIndex slot = invalid_local_index;
            if (instruction.opcode == Opcode::prepare_parameter ||
                instruction.opcode == Opcode::activate_lexical ||
                instruction.opcode == Opcode::clone_lexical ||
                instruction.opcode == Opcode::initialize_local) {
                slot = instruction.a;
            }
            if (slot < state.size()) {
                const auto kind = function.locals[slot].kind;
                if (instruction.opcode == Opcode::prepare_parameter &&
                    kind == LocalKind::parameter) {
                    state[slot] = State::uninitialized;
                } else if (instruction.opcode == Opcode::activate_lexical &&
                           lexical_local_kind(kind)) {
                    state[slot] = State::uninitialized;
                } else if (instruction.opcode == Opcode::clone_lexical &&
                           cloneable_local_kind(kind)) {
                    if (state[slot] == State::uninitialized) {
                        add_instruction_error(
                            VerificationCode::invalid_lexical_operation,
                            function_index, instruction_index,
                            "clone_lexical is statically reachable before binding "
                            "initialization");
                    }
                } else if (instruction.opcode == Opcode::initialize_local &&
                           initializable_local_kind(kind)) {
                    if (state[slot] == State::initialized) {
                        add_instruction_error(
                            VerificationCode::invalid_lexical_operation,
                            function_index, instruction_index,
                            "binding is deterministically initialized more than once");
                    }
                    state[slot] = State::initialized;
                }
            }

            const auto description = opcode_descriptor(instruction.opcode);
            if (description.terminal || description.unconditional_jump) {
                std::fill(state.begin(), state.end(), State::unknown);
            }
        }
    }

    void verify_instructions_and_flow(
        const std::size_t function_index,
        const std::vector<std::uint8_t>& valid_regions) {
        const auto& function = module_.functions[function_index];
        if (function.code.size() >
            static_cast<std::size_t>(std::numeric_limits<InstructionIndex>::max())) {
            add_function_error(
                VerificationCode::resource_limit_exceeded, function_index,
                "instruction stream cannot be addressed by InstructionIndex");
            return;
        }

        const auto instruction_count = function.code.size();
        std::vector<std::uint8_t> opcode_valid(instruction_count, 0U);
        std::vector<std::uint8_t> jump_valid(instruction_count, 1U);
        bool register_operands_valid = true;
        std::size_t class_element_creations = 0U;

        for (std::size_t instruction_index = 0;
             instruction_index < instruction_count; ++instruction_index) {
            const auto& instruction = function.code[instruction_index];
            if (!span_is_valid(instruction.span, module_.source.get())) {
                add_instruction_error(
                    VerificationCode::invalid_instruction_span, function_index,
                    instruction_index,
                    "instruction source span is outside the source text");
            }
            if (!is_valid_opcode(instruction.opcode)) {
                add_instruction_error(
                    VerificationCode::invalid_opcode, function_index,
                    instruction_index,
                    "opcode value " +
                        std::to_string(static_cast<unsigned>(instruction.opcode)) +
                        " is not executable");
                jump_valid[instruction_index] = 0U;
                register_operands_valid = false;
                continue;
            }

            opcode_valid[instruction_index] = 1U;
            const auto description = opcode_descriptor(instruction.opcode);
            for (std::size_t operand_index = 0;
                 operand_index < description.operands.size(); ++operand_index) {
                const auto kind = description.operands[operand_index];
                const auto operand = operand_at(instruction, operand_index);
                switch (kind) {
                case OperandKind::unused:
                    if (operand != 0U) {
                        add_instruction_error(
                            VerificationCode::nonzero_unused_operand,
                            function_index, instruction_index,
                            "unused operand " + std::to_string(operand_index) +
                                " must be zero");
                    }
                    break;
                case OperandKind::write_register:
                case OperandKind::read_register:
                case OperandKind::construct_destination:
                case OperandKind::super_construct_destination:
                case OperandKind::constructor_register:
                case OperandKind::instance_of_destination:
                case OperandKind::instance_of_value_register:
                case OperandKind::property_key_register:
                    if (operand >= function.register_count) {
                        add_instruction_error(
                            VerificationCode::register_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("register", operand,
                                            function.register_count));
                        register_operands_valid = false;
                    }
                    break;
                case OperandKind::superclass_register:
                    if (operand >= function.register_count) {
                        add_instruction_error(
                            VerificationCode::register_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("superclass register", operand,
                                            function.register_count));
                        register_operands_valid = false;
                    }
                    break;
                case OperandKind::super_receiver_register:
                    if (operand >= function.register_count) {
                        add_instruction_error(
                            VerificationCode::register_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("super receiver register", operand,
                                            function.register_count));
                        register_operands_valid = false;
                    }
                    break;
                case OperandKind::home_object_register:
                    if (operand >= function.register_count) {
                        add_instruction_error(
                            VerificationCode::invalid_home_object,
                            function_index, instruction_index,
                            indexed_message("HomeObject register", operand,
                                            function.register_count));
                        register_operands_valid = false;
                    }
                    break;
                case OperandKind::constant_index:
                    if (static_cast<std::size_t>(operand) >=
                        function.constants.size()) {
                        add_instruction_error(
                            VerificationCode::constant_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("constant", operand,
                                            function.constants.size()));
                    }
                    break;
                case OperandKind::property_key_index:
                    if (static_cast<std::size_t>(operand) >=
                        function.constants.size()) {
                        add_instruction_error(
                            VerificationCode::constant_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("property key constant", operand,
                                            function.constants.size()));
                    } else if (!function.constants[operand].is_string()) {
                        add_instruction_error(
                            VerificationCode::invalid_property_key,
                            function_index, instruction_index,
                            "static property key k" + std::to_string(operand) +
                                " is not a string constant");
                    }
                    break;
                case OperandKind::function_index:
                    if (static_cast<std::size_t>(operand) >=
                        module_.functions.size()) {
                        add_instruction_error(
                            VerificationCode::function_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("function", operand,
                                            module_.functions.size()));
                    }
                    break;
                case OperandKind::local_index:
                    if (operand >= function.local_count) {
                        add_instruction_error(
                            VerificationCode::local_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("local", operand,
                                            function.local_count));
                    }
                    break;
                case OperandKind::capture_index:
                    if (static_cast<std::size_t>(operand) >=
                        function.captures.size()) {
                        add_instruction_error(
                            VerificationCode::capture_out_of_bounds,
                            function_index, instruction_index,
                            indexed_message("capture", operand,
                                            function.captures.size()));
                    }
                    break;
                case OperandKind::jump_target:
                    if (static_cast<std::size_t>(operand) >= instruction_count) {
                        add_instruction_error(
                            VerificationCode::jump_out_of_bounds, function_index,
                            instruction_index,
                            indexed_message("jump target", operand,
                                            instruction_count));
                        jump_valid[instruction_index] = 0U;
                    }
                    break;
                case OperandKind::argument_base:
                case OperandKind::receiver_argument_base:
                case OperandKind::argument_count:
                    // The two call operands are checked together below so the
                    // addition cannot wrap.
                    break;
                case OperandKind::construct_argument_base:
                    // construct_argument_count is checked with this base below.
                    break;
                case OperandKind::construct_argument_count:
                    if (operand > maximum_construct_arguments) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "construct argument count exceeds the verifier limit");
                    }
                    break;
                case OperandKind::super_construct_argument_base:
                    // super_construct_argument_count is checked with this base
                    // below.
                    break;
                case OperandKind::super_construct_argument_count:
                    if (operand > maximum_construct_arguments) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "super construct argument count exceeds the verifier "
                            "limit");
                    }
                    break;
                case OperandKind::property_count:
                    if (operand > maximum_literal_properties) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "object allocation property hint exceeds the verifier limit");
                    }
                    break;
                case OperandKind::array_length:
                    if (operand > maximum_array_literal_length) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "array literal index or length exceeds the verifier limit");
                    }
                    break;
                case OperandKind::element_index:
                    if (operand >= maximum_array_literal_length) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "array literal element index exceeds the verifier limit");
                    }
                    break;
                }
            }

            if (instruction.opcode == Opcode::call) {
                if (instruction.d == 0U) {
                    if (instruction.c != 0U) {
                        add_instruction_error(
                            VerificationCode::invalid_empty_call_argument_base,
                            function_index, instruction_index,
                            "a call without arguments must use argument base zero");
                    }
                } else if (instruction.c >= function.register_count ||
                           instruction.d >
                               function.register_count - instruction.c) {
                    add_instruction_error(
                        VerificationCode::call_arguments_out_of_bounds,
                        function_index, instruction_index,
                        "call argument range [r" + std::to_string(instruction.c) +
                            ", r" +
                            std::to_string(static_cast<std::uint64_t>(instruction.c) +
                                           instruction.d) +
                            ") exceeds register count " +
                            std::to_string(function.register_count));
                    register_operands_valid = false;
                }
            } else if (instruction.opcode == Opcode::call_with_receiver) {
                const auto required = static_cast<std::uint64_t>(instruction.d) + 1U;
                if (instruction.c >= function.register_count ||
                    required > static_cast<std::uint64_t>(function.register_count -
                                                          instruction.c)) {
                    add_instruction_error(
                        VerificationCode::invalid_receiver_call_layout,
                        function_index, instruction_index,
                        "receiver call range beginning at r" +
                            std::to_string(instruction.c) +
                            " does not contain one receiver followed by " +
                            std::to_string(instruction.d) + " arguments");
                    register_operands_valid = false;
                }
            } else if (instruction.opcode == Opcode::construct) {
                if (instruction.d == 0U) {
                    if (instruction.c != 0U) {
                        add_instruction_error(
                            VerificationCode::invalid_empty_construct_argument_base,
                            function_index, instruction_index,
                            "a construct without arguments must use argument base zero");
                    }
                } else if (instruction.c >= function.register_count ||
                           instruction.d >
                               function.register_count - instruction.c) {
                    add_instruction_error(
                        VerificationCode::construct_arguments_out_of_bounds,
                        function_index, instruction_index,
                        "construct argument range [r" +
                            std::to_string(instruction.c) + ", r" +
                            std::to_string(static_cast<std::uint64_t>(
                                               instruction.c) +
                                           instruction.d) +
                            ") exceeds register count " +
                            std::to_string(function.register_count));
                    register_operands_valid = false;
                }
            } else if (instruction.opcode == Opcode::super_construct) {
                if (instruction.c == 0U) {
                    if (instruction.b != 0U) {
                        add_instruction_error(
                            VerificationCode::
                                invalid_empty_super_construct_argument_base,
                            function_index, instruction_index,
                            "a super construct without arguments must use "
                            "argument base zero");
                    }
                } else if (instruction.b >= function.register_count ||
                           instruction.c >
                               function.register_count - instruction.b) {
                    add_instruction_error(
                        VerificationCode::super_construct_arguments_out_of_bounds,
                        function_index, instruction_index,
                        "super construct argument range [r" +
                            std::to_string(instruction.b) + ", r" +
                            std::to_string(static_cast<std::uint64_t>(
                                               instruction.b) +
                                           instruction.c) +
                            ") exceeds register count " +
                            std::to_string(function.register_count));
                    register_operands_valid = false;
                }
            }

            verify_lexical_instruction(function_index, instruction_index);

            if (instruction.opcode == Opcode::make_closure ||
                instruction.opcode == Opcode::make_class_constructor ||
                instruction.opcode == Opcode::make_derived_class_constructor ||
                instruction.opcode == Opcode::make_method) {
                if (instruction.opcode != Opcode::make_closure) {
                    ++class_element_creations;
                    if (class_element_creations > maximum_class_elements) {
                        add_instruction_error(
                            VerificationCode::resource_limit_exceeded,
                            function_index, instruction_index,
                            "class constructor/method creation count exceeds the "
                            "verifier safety limit");
                    }
                }
                if (static_cast<std::size_t>(instruction.b) <
                    module_.functions.size()) {
                    const auto& target = module_.functions[instruction.b];
                    if (target.parent_function != function_index) {
                        add_instruction_error(
                            VerificationCode::closure_parent_mismatch,
                            function_index, instruction_index,
                            std::string(opcode_name(instruction.opcode)) +
                                " target f" + std::to_string(instruction.b) +
                                " is not a direct child of f" +
                                std::to_string(function_index));
                    }
                    const auto expected =
                        instruction.opcode == Opcode::make_closure
                            ? FunctionFlavor::ordinary_constructor
                        : instruction.opcode == Opcode::make_class_constructor ||
                                  instruction.opcode ==
                                      Opcode::make_derived_class_constructor
                            ? FunctionFlavor::class_constructor
                            : FunctionFlavor::method;
                    if (target.flavor != expected) {
                        add_instruction_error(
                            VerificationCode::invalid_function_creation,
                            function_index, instruction_index,
                            std::string(opcode_name(instruction.opcode)) +
                                " cannot create f" +
                                std::to_string(instruction.b) +
                                " with a mismatched FunctionFlavor");
                    }
                    const auto expected_constructor_kind =
                        instruction.opcode == Opcode::make_closure
                            ? ConstructorKind::base
                        : instruction.opcode == Opcode::make_class_constructor
                            ? ConstructorKind::base
                        : instruction.opcode ==
                                  Opcode::make_derived_class_constructor
                            ? ConstructorKind::derived
                            : ConstructorKind::none;
                    if (target.constructor_kind != expected_constructor_kind) {
                        add_instruction_error(
                            VerificationCode::invalid_function_creation,
                            function_index, instruction_index,
                            std::string(opcode_name(instruction.opcode)) +
                                " cannot create f" +
                                std::to_string(instruction.b) +
                                " with a mismatched ConstructorKind");
                    }
                }
            }

            if (instruction.opcode == Opcode::super_construct ||
                instruction.opcode == Opcode::super_construct_forward) {
                if (function.flavor != FunctionFlavor::class_constructor ||
                    function.constructor_kind != ConstructorKind::derived) {
                    add_instruction_error(
                        VerificationCode::invalid_super_operation,
                        function_index, instruction_index,
                        std::string(opcode_name(instruction.opcode)) +
                            " is only valid in a derived class constructor");
                }
                if (instruction.opcode == Opcode::super_construct_forward &&
                    !function.synthetic_default_constructor) {
                    add_instruction_error(
                        VerificationCode::invalid_super_operation,
                        function_index, instruction_index,
                        "super_construct_forward is only valid in a synthetic "
                        "derived default constructor");
                }
            }

            if (instruction.opcode == Opcode::get_super_property ||
                instruction.opcode == Opcode::get_computed_super_property ||
                instruction.opcode == Opcode::set_super_property ||
                instruction.opcode == Opcode::set_computed_super_property) {
                if (function.flavor != FunctionFlavor::class_constructor &&
                    function.flavor != FunctionFlavor::method) {
                    add_instruction_error(
                        VerificationCode::invalid_super_operation,
                        function_index, instruction_index,
                        std::string(opcode_name(instruction.opcode)) +
                            " requires a class constructor or method HomeObject "
                            "contract");
                }
            }

            if (instruction.opcode == Opcode::load_new_target &&
                function.flavor == FunctionFlavor::script) {
                add_instruction_error(
                    VerificationCode::invalid_new_target_operation,
                    function_index, instruction_index,
                    "load_new_target is not valid in a script function");
            }
        }

        verify_straight_line_lexical_initialization(function_index);

        verify_handler_entries_and_jumps(function_index, opcode_valid,
                                         jump_valid, valid_regions);

        const auto valid_region_count = static_cast<std::size_t>(std::count_if(
            valid_regions.begin(), valid_regions.end(),
            [](const std::uint8_t valid) { return valid != 0U; }));
        if (valid_region_count != 0U &&
            function.code.size() >
                maximum_exception_flow_checks / valid_region_count) {
            add_function_error(
                VerificationCode::resource_limit_exceeded, function_index,
                "exceptional control-flow analysis exceeds its safety budget");
            return;
        }

        const auto reachable = verify_control_flow(
            function_index, opcode_valid, jump_valid, valid_regions);
        if (register_operands_valid &&
            std::all_of(opcode_valid.begin(), opcode_valid.end(),
                        [](const std::uint8_t valid) { return valid != 0U; })) {
            verify_register_initialization(function_index, reachable, jump_valid,
                                           valid_regions);
        }
    }

    [[nodiscard]] static std::optional<HandlerTarget> select_handler(
        const Function& function,
        const std::vector<std::uint8_t>& valid_regions,
        const std::size_t source_instruction,
        const AbruptFlowKind kind,
        const InstructionIndex target = invalid_instruction_index) {
        std::optional<HandlerTarget> selected;
        auto selected_extent = std::numeric_limits<std::size_t>::max();
        for (std::size_t region_index = 0;
             region_index < function.exception_regions.size(); ++region_index) {
            if (valid_regions[region_index] == 0U) {
                continue;
            }
            const auto& region = function.exception_regions[region_index];
            const bool in_try = in_range(source_instruction, region.try_start,
                                         region.try_end);
            const bool in_catch = in_range(source_instruction, region.catch_start,
                                           region.catch_end);
            if (!in_try && !in_catch) {
                continue;
            }

            bool handles = false;
            bool catch_handler = false;
            switch (kind) {
            case AbruptFlowKind::throw_completion:
                if (in_try && region.has_catch()) {
                    handles = true;
                    catch_handler = true;
                } else if (region.has_finally()) {
                    handles = true;
                }
                break;
            case AbruptFlowKind::return_completion:
                handles = region.has_finally();
                break;
            case AbruptFlowKind::targeted_completion:
                handles = region.has_finally() &&
                          !region_protects(region, target);
                break;
            }
            if (!handles) {
                continue;
            }

            const auto extent = region_extent(region);
            if (!selected || extent < selected_extent) {
                selected = HandlerTarget{
                    catch_handler ? region.catch_start : region.finally_start,
                    region_index, catch_handler};
                selected_extent = extent;
            }
        }
        return selected;
    }

    template <typename Callback>
    static void for_each_end_finally_successor(
        const Function& function,
        const std::size_t instruction_index,
        const std::vector<std::uint8_t>& jump_valid,
        const std::vector<std::uint8_t>& valid_regions,
        Callback&& callback) {
        for (std::size_t region_index = 0;
             region_index < function.exception_regions.size(); ++region_index) {
            if (valid_regions[region_index] == 0U) {
                continue;
            }
            const auto& region = function.exception_regions[region_index];
            if (!region.has_finally() ||
                region.finally_end - 1U != instruction_index) {
                continue;
            }

            bool may_resume_throw = false;
            bool may_resume_return = false;
            for (std::size_t source = 0; source < function.code.size(); ++source) {
                if (!region_protects(region, source)) {
                    continue;
                }
                const auto& source_instruction = function.code[source];
                if (potentially_throws(source_instruction.opcode)) {
                    may_resume_throw = true;
                }
                if (source_instruction.opcode == Opcode::return_value) {
                    may_resume_return = true;
                }
                if (!is_completion_opcode(source_instruction.opcode) ||
                    jump_valid[source] == 0U ||
                    region_protects(region, source_instruction.a)) {
                    continue;
                }
                const auto handler = select_handler(
                    function, valid_regions, instruction_index,
                    AbruptFlowKind::targeted_completion,
                    source_instruction.a);
                callback(handler ? handler->instruction : source_instruction.a,
                         false);
            }

            if (may_resume_throw) {
                const auto handler = select_handler(
                    function, valid_regions, instruction_index,
                    AbruptFlowKind::throw_completion);
                if (handler) {
                    callback(handler->instruction, false);
                }
            }
            if (may_resume_return) {
                const auto handler = select_handler(
                    function, valid_regions, instruction_index,
                    AbruptFlowKind::return_completion);
                if (handler) {
                    callback(handler->instruction, false);
                }
            }
        }
    }

    template <typename Callback>
    static void for_each_successor(
        const Function& function,
        const std::size_t instruction_index,
        const std::vector<std::uint8_t>& jump_valid,
        const std::vector<std::uint8_t>& valid_regions,
        Callback&& callback) {
        const auto& instruction = function.code[instruction_index];
        if (instruction.opcode == Opcode::end_finally) {
            for_each_end_finally_successor(
                function, instruction_index, jump_valid, valid_regions,
                std::forward<Callback>(callback));
            return;
        }

        if (is_completion_opcode(instruction.opcode)) {
            if (jump_valid[instruction_index] != 0U) {
                const auto handler = select_handler(
                    function, valid_regions, instruction_index,
                    AbruptFlowKind::targeted_completion, instruction.a);
                callback(handler ? handler->instruction : instruction.a, false);
            }
            return;
        }

        if (instruction.opcode == Opcode::return_value) {
            const auto handler = select_handler(
                function, valid_regions, instruction_index,
                AbruptFlowKind::return_completion);
            if (handler) {
                callback(handler->instruction, false);
            }
            return;
        }

        if (potentially_throws(instruction.opcode)) {
            const auto handler = select_handler(
                function, valid_regions, instruction_index,
                AbruptFlowKind::throw_completion);
            if (handler) {
                callback(handler->instruction, true);
            }
            if (instruction.opcode == Opcode::throw_value) {
                return;
            }
        }

        const auto description = opcode_descriptor(instruction.opcode);
        if (description.terminal) {
            return;
        }
        if (description.unconditional_jump) {
            if (jump_valid[instruction_index] != 0U) {
                callback(static_cast<std::size_t>(instruction.a), false);
            }
            return;
        }
        if (description.conditional_jump &&
            jump_valid[instruction_index] != 0U) {
            callback(static_cast<std::size_t>(instruction.b), false);
        }
        if (instruction_index + 1U < function.code.size()) {
            callback(instruction_index + 1U, false);
        }
    }

    void verify_handler_entries_and_jumps(
        const std::size_t function_index,
        const std::vector<std::uint8_t>& opcode_valid,
        const std::vector<std::uint8_t>& jump_valid,
        const std::vector<std::uint8_t>& valid_regions) {
        const auto& function = module_.functions[function_index];
        const auto enters_handler_from_outside =
            [&function, &valid_regions](const std::size_t source,
                                        const std::size_t target) {
                for (std::size_t region_index = 0;
                     region_index < function.exception_regions.size();
                     ++region_index) {
                    if (valid_regions[region_index] == 0U) {
                        continue;
                    }
                    const auto& region =
                        function.exception_regions[region_index];
                    if (in_range(target, region.catch_start,
                                 region.catch_end) &&
                        !in_range(source, region.catch_start,
                                  region.catch_end)) {
                        return true;
                    }
                    if (in_range(target, region.finally_start,
                                 region.finally_end) &&
                        !in_range(source, region.finally_start,
                                  region.finally_end)) {
                        return true;
                    }
                }
                return false;
            };
        const auto bypasses_finally =
            [&function, &valid_regions](const std::size_t source,
                                        const std::size_t target) {
                for (std::size_t region_index = 0;
                     region_index < function.exception_regions.size();
                     ++region_index) {
                    if (valid_regions[region_index] == 0U) {
                        continue;
                    }
                    const auto& region =
                        function.exception_regions[region_index];
                    if (region.has_finally() &&
                        region_protects(region, source) &&
                        !region_protects(region, target)) {
                        return true;
                    }
                }
                return false;
            };
        const auto escapes_finally_handler =
            [&function, &valid_regions](const std::size_t source,
                                        const std::size_t target) {
                for (std::size_t region_index = 0;
                     region_index < function.exception_regions.size();
                     ++region_index) {
                    if (valid_regions[region_index] == 0U) {
                        continue;
                    }
                    const auto& region =
                        function.exception_regions[region_index];
                    if (in_range(source, region.finally_start,
                                 region.finally_end) &&
                        !in_range(target, region.finally_start,
                                  region.finally_end)) {
                        return true;
                    }
                }
                return false;
            };
        const auto reenters_catch_entry =
            [&function, &valid_regions](const std::size_t source,
                                        const std::size_t target) {
                for (std::size_t region_index = 0;
                     region_index < function.exception_regions.size();
                     ++region_index) {
                    if (valid_regions[region_index] == 0U) {
                        continue;
                    }
                    const auto& region =
                        function.exception_regions[region_index];
                    if (region.has_catch() && target == region.catch_start &&
                        in_range(source, region.catch_start, region.catch_end)) {
                        return true;
                    }
                }
                return false;
            };

        for (std::size_t instruction_index = 0;
             instruction_index < function.code.size(); ++instruction_index) {
            if (opcode_valid[instruction_index] == 0U) {
                continue;
            }
            const auto& instruction = function.code[instruction_index];
            if ((is_ordinary_jump(instruction.opcode) ||
                 is_completion_opcode(instruction.opcode)) &&
                jump_valid[instruction_index] != 0U) {
                const auto target =
                    opcode_descriptor(instruction.opcode).unconditional_jump
                        ? instruction.a
                        : instruction.b;
                if (enters_handler_from_outside(instruction_index, target)) {
                    add_instruction_error(
                        VerificationCode::illegal_handler_jump,
                        function_index, instruction_index,
                        "control transfer enters a catch or finally handler "
                        "from outside that handler");
                }
                if (is_ordinary_jump(instruction.opcode) &&
                    bypasses_finally(instruction_index, target)) {
                    add_instruction_error(
                        VerificationCode::illegal_handler_jump,
                        function_index, instruction_index,
                        "ordinary jump exits a protected interval without "
                        "executing its finally handler");
                }
                if (is_ordinary_jump(instruction.opcode) &&
                    escapes_finally_handler(instruction_index, target)) {
                    add_instruction_error(
                        VerificationCode::illegal_handler_jump,
                        function_index, instruction_index,
                        "ordinary jump exits a finally handler without "
                        "executing end_finally");
                }
                if (is_ordinary_jump(instruction.opcode) &&
                    reenters_catch_entry(instruction_index, target)) {
                    add_instruction_error(
                        VerificationCode::illegal_handler_jump,
                        function_index, instruction_index,
                        "ordinary jump re-enters a consumed catch handler entry");
                }
            }

            if (instruction_index + 1U >= function.code.size()) {
                continue;
            }
            const auto description = opcode_descriptor(instruction.opcode);
            if (!description.terminal && !description.unconditional_jump &&
                enters_handler_from_outside(instruction_index,
                                            instruction_index + 1U)) {
                add_instruction_error(
                    VerificationCode::illegal_handler_jump, function_index,
                    instruction_index,
                    "ordinary fallthrough enters a catch or finally handler "
                    "from outside that handler");
            }
        }
    }

    [[nodiscard]] std::vector<std::uint8_t> verify_control_flow(
        const std::size_t function_index,
        const std::vector<std::uint8_t>& opcode_valid,
        const std::vector<std::uint8_t>& jump_valid,
        const std::vector<std::uint8_t>& valid_regions) {
        const auto& function = module_.functions[function_index];
        const auto instruction_count = function.code.size();
        std::vector<std::uint8_t> reachable(instruction_count, 0U);
        if (instruction_count == 0U) {
            add_function_error(VerificationCode::control_flow_fallthrough,
                               function_index,
                               "empty instruction stream falls off the function");
            add_function_error(VerificationCode::no_reachable_terminal,
                               function_index,
                               "function has no reachable return or throw");
            return reachable;
        }

        std::deque<std::size_t> pending;
        reachable[0] = 1U;
        pending.push_back(0U);
        bool saw_terminal = false;
        bool reported_fallthrough = false;

        const auto enqueue = [&](const std::size_t successor) {
            if (successor < instruction_count && reachable[successor] == 0U) {
                reachable[successor] = 1U;
                pending.push_back(successor);
            }
        };

        while (!pending.empty()) {
            const auto instruction_index = pending.front();
            pending.pop_front();
            if (opcode_valid[instruction_index] == 0U) {
                continue;
            }
            const auto& instruction = function.code[instruction_index];
            const auto description = opcode_descriptor(instruction.opcode);
            if (description.terminal) {
                saw_terminal = true;
            }
            for_each_successor(
                function, instruction_index, jump_valid, valid_regions,
                [&](const std::size_t successor, const bool) {
                    enqueue(successor);
                });

            const bool can_fall_through =
                !description.terminal && !description.unconditional_jump &&
                !is_completion_opcode(instruction.opcode);
            if (instruction_index + 1U == instruction_count &&
                can_fall_through && !reported_fallthrough) {
                add_instruction_error(
                    VerificationCode::control_flow_fallthrough, function_index,
                    instruction_index,
                    "reachable control flow falls off the instruction stream");
                reported_fallthrough = true;
            }
        }

        if (!saw_terminal) {
            add_function_error(VerificationCode::no_reachable_terminal,
                               function_index,
                               "function has no reachable return or throw");
        }
        return reachable;
    }

    [[nodiscard]] static bool bit_is_set(const RegisterBits& bits,
                                         const std::uint32_t index) noexcept {
        return (bits[index / 64U] & (std::uint64_t{1} << (index % 64U))) != 0U;
    }

    static void set_bit(RegisterBits& bits, const std::uint32_t index) noexcept {
        bits[index / 64U] |= std::uint64_t{1} << (index % 64U);
    }

    static void clear_bit(RegisterBits& bits, const std::uint32_t index) noexcept {
        bits[index / 64U] &= ~(std::uint64_t{1} << (index % 64U));
    }

    [[nodiscard]] static bool intersect_into(RegisterBits& destination,
                                             const RegisterBits& source) noexcept {
        bool changed = false;
        for (std::size_t index = 0; index < destination.size(); ++index) {
            const auto intersection = destination[index] & source[index];
            if (intersection != destination[index]) {
                destination[index] = intersection;
                changed = true;
            }
        }
        return changed;
    }

    void verify_register_initialization(
        const std::size_t function_index,
        const std::vector<std::uint8_t>& reachable,
        const std::vector<std::uint8_t>& jump_valid,
        const std::vector<std::uint8_t>& valid_regions) {
        const auto& function = module_.functions[function_index];
        if (function.code.empty()) {
            return;
        }
        const auto word_count =
            static_cast<std::size_t>(function.register_count / 64U) +
            (function.register_count % 64U == 0U ? 0U : 1U);
        if (word_count != 0U &&
            (word_count > maximum_dataflow_words / 2U ||
             function.code.size() >
                 maximum_dataflow_words / (word_count * 2U))) {
            add_function_error(
                VerificationCode::resource_limit_exceeded, function_index,
                "definite-initialization analysis exceeds its safety budget");
            return;
        }

        std::vector<std::optional<RegisterBits>> incoming(function.code.size());
        std::vector<std::optional<RegisterBits>> incoming_property_keys(
            function.code.size());
        incoming[0] = RegisterBits(word_count, 0U);
        incoming_property_keys[0] = RegisterBits(word_count, 0U);
        std::deque<std::size_t> pending;
        std::vector<std::uint8_t> queued(function.code.size(), 0U);
        pending.push_back(0U);
        queued[0] = 1U;

        while (!pending.empty()) {
            const auto instruction_index = pending.front();
            pending.pop_front();
            queued[instruction_index] = 0U;
            if (reachable[instruction_index] == 0U ||
                !incoming[instruction_index].has_value() ||
                !incoming_property_keys[instruction_index].has_value()) {
                continue;
            }
            auto outgoing = *incoming[instruction_index];
            auto outgoing_property_keys =
                *incoming_property_keys[instruction_index];
            const auto& instruction = function.code[instruction_index];
            const auto description = opcode_descriptor(instruction.opcode);
            for (std::size_t operand_index = 0;
                 operand_index < description.operands.size(); ++operand_index) {
                if (description.operands[operand_index] ==
                        OperandKind::write_register ||
                    description.operands[operand_index] ==
                        OperandKind::construct_destination ||
                    description.operands[operand_index] ==
                        OperandKind::super_construct_destination ||
                    description.operands[operand_index] ==
                        OperandKind::instance_of_destination) {
                    const auto destination =
                        operand_at(instruction, operand_index);
                    set_bit(outgoing, destination);
                    clear_bit(outgoing_property_keys, destination);
                }
            }
            if (instruction.opcode == Opcode::to_property_key) {
                set_bit(outgoing_property_keys, instruction.a);
            } else if (instruction.opcode == Opcode::move &&
                       bit_is_set(*incoming_property_keys[instruction_index],
                                  instruction.b)) {
                set_bit(outgoing_property_keys, instruction.a);
            }

            for_each_successor(
                function, instruction_index, jump_valid, valid_regions,
                [&](const std::size_t successor, const bool exceptional) {
                    if (successor >= function.code.size() ||
                        reachable[successor] == 0U || successor == 0U) {
                        // Function entry always has the empty initialization
                        // state, even when malformed/reducible CFG has a backedge.
                        return;
                    }
                    const auto& propagated =
                        exceptional ? *incoming[instruction_index] : outgoing;
                    const auto& propagated_property_keys =
                        exceptional
                            ? *incoming_property_keys[instruction_index]
                            : outgoing_property_keys;
                    bool changed = false;
                    if (!incoming[successor].has_value()) {
                        incoming[successor] = propagated;
                        incoming_property_keys[successor] =
                            propagated_property_keys;
                        changed = true;
                    } else {
                        changed = intersect_into(*incoming[successor], propagated);
                        if (!incoming_property_keys[successor].has_value()) {
                            incoming_property_keys[successor] =
                                propagated_property_keys;
                            changed = true;
                        } else {
                            changed = intersect_into(
                                          *incoming_property_keys[successor],
                                          propagated_property_keys) ||
                                      changed;
                        }
                    }
                    if (changed && queued[successor] == 0U) {
                        queued[successor] = 1U;
                        pending.push_back(successor);
                    }
                });
        }

        for (std::size_t instruction_index = 0;
             instruction_index < function.code.size(); ++instruction_index) {
            if (reachable[instruction_index] == 0U ||
                !incoming[instruction_index].has_value() ||
                !incoming_property_keys[instruction_index].has_value()) {
                continue;
            }
            const auto& initialized = *incoming[instruction_index];
            const auto& normalized_property_keys =
                *incoming_property_keys[instruction_index];
            const auto& instruction = function.code[instruction_index];
            const auto description = opcode_descriptor(instruction.opcode);
            for (std::size_t operand_index = 0;
                 operand_index < description.operands.size(); ++operand_index) {
                if (description.operands[operand_index] !=
                        OperandKind::read_register &&
                    description.operands[operand_index] !=
                        OperandKind::constructor_register &&
                    description.operands[operand_index] !=
                        OperandKind::instance_of_value_register &&
                    description.operands[operand_index] !=
                        OperandKind::property_key_register &&
                    description.operands[operand_index] !=
                        OperandKind::home_object_register &&
                    description.operands[operand_index] !=
                        OperandKind::superclass_register &&
                    description.operands[operand_index] !=
                        OperandKind::super_receiver_register) {
                    continue;
                }
                const auto source = operand_at(instruction, operand_index);
                if (!bit_is_set(initialized, source)) {
                    add_instruction_error(
                        description.operands[operand_index] ==
                                OperandKind::home_object_register
                            ? VerificationCode::invalid_home_object
                            : VerificationCode::uninitialized_register,
                        function_index, instruction_index,
                        (description.operands[operand_index] ==
                                 OperandKind::home_object_register
                             ? "HomeObject register r"
                         : description.operands[operand_index] ==
                                   OperandKind::superclass_register
                             ? "superclass register r"
                         : description.operands[operand_index] ==
                                   OperandKind::super_receiver_register
                             ? "super receiver register r"
                             : "register r") +
                            std::to_string(source) +
                            " may be read before initialization");
                }
                if (description.operands[operand_index] ==
                        OperandKind::property_key_register &&
                    bit_is_set(initialized, source) &&
                    !bit_is_set(normalized_property_keys, source)) {
                    add_instruction_error(
                        VerificationCode::unnormalized_property_key_register,
                        function_index, instruction_index,
                        "property key register r" + std::to_string(source) +
                            " was not produced by to_property_key");
                }
            }
            if (instruction.opcode == Opcode::call) {
                for (std::uint32_t offset = 0; offset < instruction.d; ++offset) {
                    const auto source = instruction.c + offset;
                    if (!bit_is_set(initialized, source)) {
                        add_instruction_error(
                            VerificationCode::uninitialized_register,
                            function_index, instruction_index,
                            "call argument register r" + std::to_string(source) +
                                " may be read before initialization");
                    }
                }
            } else if (instruction.opcode == Opcode::call_with_receiver) {
                const auto total = static_cast<std::uint64_t>(instruction.d) + 1U;
                for (std::uint64_t offset = 0; offset < total; ++offset) {
                    const auto source = static_cast<std::uint32_t>(
                        static_cast<std::uint64_t>(instruction.c) + offset);
                    if (!bit_is_set(initialized, source)) {
                        add_instruction_error(
                            VerificationCode::uninitialized_register,
                            function_index, instruction_index,
                            "receiver call layout register r" +
                                std::to_string(source) +
                                " may be read before initialization");
                    }
                }
            } else if (instruction.opcode == Opcode::construct) {
                for (std::uint32_t offset = 0; offset < instruction.d; ++offset) {
                    const auto source = instruction.c + offset;
                    if (!bit_is_set(initialized, source)) {
                        add_instruction_error(
                            VerificationCode::uninitialized_register,
                            function_index, instruction_index,
                            "construct argument register r" +
                                std::to_string(source) +
                            " may be read before initialization");
                    }
                }
            } else if (instruction.opcode == Opcode::super_construct) {
                for (std::uint32_t offset = 0; offset < instruction.c; ++offset) {
                    const auto source = instruction.b + offset;
                    if (!bit_is_set(initialized, source)) {
                        add_instruction_error(
                            VerificationCode::uninitialized_register,
                            function_index, instruction_index,
                            "super construct argument register r" +
                                std::to_string(source) +
                                " may be read before initialization");
                    }
                }
            }
        }
    }
};

} // namespace

std::string_view verification_code_name(const VerificationCode code) noexcept {
    switch (code) {
    case VerificationCode::missing_source: return "missing_source";
    case VerificationCode::invalid_entry_function: return "invalid_entry_function";
    case VerificationCode::invalid_function_parent: return "invalid_function_parent";
    case VerificationCode::invalid_function_flavor: return "invalid_function_flavor";
    case VerificationCode::invalid_constructor_kind:
        return "invalid_constructor_kind";
    case VerificationCode::invalid_constructor_metadata:
        return "invalid_constructor_metadata";
    case VerificationCode::invalid_function_creation:
        return "invalid_function_creation";
    case VerificationCode::invalid_synthetic_default_constructor:
        return "invalid_synthetic_default_constructor";
    case VerificationCode::invalid_function_span: return "invalid_function_span";
    case VerificationCode::invalid_instruction_span: return "invalid_instruction_span";
    case VerificationCode::invalid_parameter_slot: return "invalid_parameter_slot";
    case VerificationCode::duplicate_parameter_slot: return "duplicate_parameter_slot";
    case VerificationCode::invalid_local_metadata: return "invalid_local_metadata";
    case VerificationCode::invalid_self_slot: return "invalid_self_slot";
    case VerificationCode::invalid_capture_source: return "invalid_capture_source";
    case VerificationCode::capture_source_out_of_bounds:
        return "capture_source_out_of_bounds";
    case VerificationCode::invalid_constant: return "invalid_constant";
    case VerificationCode::invalid_property_key: return "invalid_property_key";
    case VerificationCode::unnormalized_property_key_register:
        return "unnormalized_property_key_register";
    case VerificationCode::invalid_opcode: return "invalid_opcode";
    case VerificationCode::nonzero_unused_operand: return "nonzero_unused_operand";
    case VerificationCode::register_out_of_bounds: return "register_out_of_bounds";
    case VerificationCode::constant_out_of_bounds: return "constant_out_of_bounds";
    case VerificationCode::function_out_of_bounds: return "function_out_of_bounds";
    case VerificationCode::local_out_of_bounds: return "local_out_of_bounds";
    case VerificationCode::capture_out_of_bounds: return "capture_out_of_bounds";
    case VerificationCode::jump_out_of_bounds: return "jump_out_of_bounds";
    case VerificationCode::invalid_empty_call_argument_base:
        return "invalid_empty_call_argument_base";
    case VerificationCode::call_arguments_out_of_bounds:
        return "call_arguments_out_of_bounds";
    case VerificationCode::invalid_receiver_call_layout:
        return "invalid_receiver_call_layout";
    case VerificationCode::invalid_empty_construct_argument_base:
        return "invalid_empty_construct_argument_base";
    case VerificationCode::construct_arguments_out_of_bounds:
        return "construct_arguments_out_of_bounds";
    case VerificationCode::invalid_empty_super_construct_argument_base:
        return "invalid_empty_super_construct_argument_base";
    case VerificationCode::super_construct_arguments_out_of_bounds:
        return "super_construct_arguments_out_of_bounds";
    case VerificationCode::invalid_super_operation:
        return "invalid_super_operation";
    case VerificationCode::invalid_new_target_operation:
        return "invalid_new_target_operation";
    case VerificationCode::closure_parent_mismatch: return "closure_parent_mismatch";
    case VerificationCode::invalid_home_object: return "invalid_home_object";
    case VerificationCode::invalid_lexical_operation:
        return "invalid_lexical_operation";
    case VerificationCode::invalid_exception_region:
        return "invalid_exception_region";
    case VerificationCode::crossing_exception_regions:
        return "crossing_exception_regions";
    case VerificationCode::invalid_handler_instruction:
        return "invalid_handler_instruction";
    case VerificationCode::illegal_handler_jump: return "illegal_handler_jump";
    case VerificationCode::control_flow_fallthrough: return "control_flow_fallthrough";
    case VerificationCode::no_reachable_terminal: return "no_reachable_terminal";
    case VerificationCode::uninitialized_register: return "uninitialized_register";
    case VerificationCode::resource_limit_exceeded: return "resource_limit_exceeded";
    }
    return "unknown_verification_code";
}

VerificationResult verify(const Module& module) {
    return ModuleVerifier{module}.run();
}

} // namespace tsc::bytecode
