#include <tsc/bytecode/function.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

namespace tsc::bytecode {
namespace {

[[nodiscard]] std::string escape(const std::string_view value) {
    constexpr char hexadecimal[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(value.size() + 2U);
    result.push_back('"');
    for (const unsigned char byte : value) {
        switch (byte) {
        case '\\': result += "\\\\"; break;
        case '"': result += "\\\""; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        default:
            if (byte >= 0x20U && byte <= 0x7EU) {
                result.push_back(static_cast<char>(byte));
            } else {
                result += "\\x";
                result.push_back(hexadecimal[(byte >> 4U) & 0x0FU]);
                result.push_back(hexadecimal[byte & 0x0FU]);
            }
            break;
        }
    }
    result.push_back('"');
    return result;
}

[[nodiscard]] std::string format_number(const double value) {
    if (std::isnan(value)) {
        return "nan";
    }
    if (std::isinf(value)) {
        return std::signbit(value) ? "-infinity" : "infinity";
    }
    if (value == 0.0 && std::signbit(value)) {
        return "-0";
    }

    std::array<char, 128> buffer{};
    const auto conversion = std::to_chars(
        buffer.data(), buffer.data() + buffer.size(), value,
        std::chars_format::general, std::numeric_limits<double>::max_digits10);
    if (conversion.ec == std::errc{}) {
        return std::string(buffer.data(), conversion.ptr);
    }

    std::ostringstream fallback;
    fallback.imbue(std::locale::classic());
    fallback << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return fallback.str();
}

void append_span(std::ostringstream& output, const frontend::SourceSpan span) {
    output << '[' << span.begin << ',' << span.end << ')';
}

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

void append_operand(std::ostringstream& output,
                    const OperandKind kind,
                    const std::uint32_t value) {
    switch (kind) {
    case OperandKind::write_register:
    case OperandKind::read_register:
    case OperandKind::argument_base:
        output << 'r' << value;
        break;
    case OperandKind::receiver_argument_base:
        output << "receiver=r" << value;
        break;
    case OperandKind::constant_index:
        output << 'k' << value;
        break;
    case OperandKind::property_key_index:
        output << "key=k" << value;
        break;
    case OperandKind::property_key_register:
        output << "key=r" << value;
        break;
    case OperandKind::local_index:
        output << 'l' << value;
        break;
    case OperandKind::capture_index:
        output << "capture" << value;
        break;
    case OperandKind::function_index:
        output << 'f' << value;
        break;
    case OperandKind::home_object_register:
        output << "home=r" << value;
        break;
    case OperandKind::superclass_register:
        output << "superclass=r" << value;
        break;
    case OperandKind::super_receiver_register:
        output << "receiver=r" << value;
        break;
    case OperandKind::jump_target:
        output << '@' << value;
        break;
    case OperandKind::argument_count:
        output << "arguments=" << value;
        break;
    case OperandKind::construct_destination:
    case OperandKind::instance_of_destination:
        output << "destination=r" << value;
        break;
    case OperandKind::constructor_register:
        output << "constructor=r" << value;
        break;
    case OperandKind::construct_argument_base:
        output << "argument_base=r" << value;
        break;
    case OperandKind::construct_argument_count:
        output << "argument_count=" << value;
        break;
    case OperandKind::super_construct_destination:
        output << "destination=r" << value;
        break;
    case OperandKind::super_construct_argument_base:
        output << "argument_base=r" << value;
        break;
    case OperandKind::super_construct_argument_count:
        output << "argument_count=" << value;
        break;
    case OperandKind::instance_of_value_register:
        output << "value=r" << value;
        break;
    case OperandKind::property_count:
        output << "properties=" << value;
        break;
    case OperandKind::array_length:
        output << "length=" << value;
        break;
    case OperandKind::element_index:
        output << "index=" << value;
        break;
    case OperandKind::unused:
        break;
    }
}

[[nodiscard]] std::string_view local_kind_name(const LocalKind kind) noexcept {
    switch (kind) {
    case LocalKind::var_binding: return "var";
    case LocalKind::let_binding: return "let";
    case LocalKind::const_binding: return "const";
    case LocalKind::function_binding: return "function";
    case LocalKind::parameter: return "parameter";
    case LocalKind::function_self: return "function_self";
    case LocalKind::catch_binding: return "catch";
    case LocalKind::class_binding: return "class";
    case LocalKind::class_self: return "class_self";
    }
    return "invalid";
}

[[nodiscard]] std::string_view function_flavor_name(
    const FunctionFlavor flavor) noexcept {
    switch (flavor) {
    case FunctionFlavor::ordinary_constructor: return "ordinary_constructor";
    case FunctionFlavor::class_constructor: return "class_constructor";
    case FunctionFlavor::method: return "method";
    case FunctionFlavor::script: return "script";
    }
    return "invalid";
}

[[nodiscard]] std::string_view constructor_kind_name(
    const ConstructorKind kind) noexcept {
    switch (kind) {
    case ConstructorKind::none: return "none";
    case ConstructorKind::base: return "base";
    case ConstructorKind::derived: return "derived";
    }
    return "invalid";
}

void append_instruction_range(std::ostringstream& output,
                              const InstructionIndex start,
                              const InstructionIndex end) {
    if (start == invalid_instruction_index || end == invalid_instruction_index) {
        output << "none";
        return;
    }
    output << '[' << start << ',' << end << ')';
}

} // namespace

std::string Module::dump() const {
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << "bytecode_module source=";
    if (source) {
        output << escape(source->file_name());
    } else {
        output << "<null>";
    }
    output << " entry=";
    if (entry_function == invalid_function_index) {
        output << "invalid";
    } else {
        output << entry_function;
    }
    output << " functions=" << functions.size() << '\n';

    for (std::size_t function_index = 0; function_index < functions.size();
         ++function_index) {
        const auto& function = functions[function_index];
        output << "function f" << function_index << ' ' << escape(function.name)
               << " flavor=" << function_flavor_name(function.flavor)
               << " constructor_kind="
               << constructor_kind_name(function.constructor_kind);
        if (function.synthetic_default_constructor) {
            output << " synthetic_default_constructor";
        }
        output << " parent=";
        if (function.parent_function == invalid_function_index) {
            output << "invalid";
        } else {
            output << 'f' << function.parent_function;
        }
        output << " span=";
        append_span(output, function.span);
        output << " params=[";
        for (std::size_t parameter = 0; parameter < function.parameter_slots.size();
             ++parameter) {
            if (parameter != 0U) {
                output << ',';
            }
            output << 'l' << function.parameter_slots[parameter];
        }
        output << "] locals=" << function.local_count << " self=";
        if (function.self_slot == invalid_local_index) {
            output << "none";
        } else {
            output << 'l' << function.self_slot;
        }
        output << " registers=" << function.register_count << '\n';

        for (std::size_t local = 0; local < function.locals.size(); ++local) {
            const auto& descriptor = function.locals[local];
            output << "  l" << local << " = " << local_kind_name(descriptor.kind)
                   << ' ' << escape(descriptor.name) << '\n';
        }

        for (std::size_t capture = 0; capture < function.captures.size(); ++capture) {
            const auto& descriptor = function.captures[capture];
            output << "  capture" << capture << " = ";
            switch (descriptor.source) {
            case CaptureSource::local:
                output << "local l" << descriptor.index;
                break;
            case CaptureSource::capture:
                output << "capture capture" << descriptor.index;
                break;
            default:
                output << "invalid(" << static_cast<unsigned>(descriptor.source)
                       << ") " << descriptor.index;
                break;
            }
            if (!descriptor.name.empty()) {
                output << ' ' << escape(descriptor.name);
            }
            output << '\n';
        }

        for (std::size_t region = 0; region < function.exception_regions.size();
             ++region) {
            const auto& descriptor = function.exception_regions[region];
            output << "  region" << region << " try=";
            append_instruction_range(output, descriptor.try_start,
                                     descriptor.try_end);
            output << " catch=";
            append_instruction_range(output, descriptor.catch_start,
                                     descriptor.catch_end);
            output << " finally=";
            append_instruction_range(output, descriptor.finally_start,
                                     descriptor.finally_end);
            output << " span=";
            append_span(output, descriptor.span);
            output << '\n';
        }

        for (std::size_t constant = 0; constant < function.constants.size(); ++constant) {
            const auto& descriptor = function.constants[constant];
            output << "  k" << constant << " = ";
            if (descriptor.value.valueless_by_exception()) {
                output << "<invalid>";
            } else if (descriptor.is_number()) {
                output << "number "
                       << format_number(std::get<double>(descriptor.value));
            } else {
                output << "string "
                       << escape(std::get<std::string>(descriptor.value));
            }
            output << '\n';
        }

        for (std::size_t instruction_index = 0;
             instruction_index < function.code.size(); ++instruction_index) {
            const auto& instruction = function.code[instruction_index];
            output << "  " << std::setw(4) << std::setfill('0') << instruction_index
                   << std::setfill(' ') << "  ";
            append_span(output, instruction.span);
            output << "  ";
            if (!is_valid_opcode(instruction.opcode)) {
                output << "invalid_opcode("
                       << static_cast<unsigned>(instruction.opcode) << ") "
                       << instruction.a << ',' << instruction.b << ','
                       << instruction.c << ',' << instruction.d << '\n';
                continue;
            }

            const auto description = opcode_descriptor(instruction.opcode);
            output << description.name;
            bool first = true;
            for (std::size_t operand = 0; operand < description.operands.size();
                 ++operand) {
                const auto kind = description.operands[operand];
                if (kind == OperandKind::unused) {
                    continue;
                }
                output << (first ? " " : ", ");
                append_operand(output, kind, operand_at(instruction, operand));
                first = false;
            }
            output << '\n';
        }
    }
    return output.str();
}

} // namespace tsc::bytecode
