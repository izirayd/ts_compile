#include <tsc/runtime/value.hpp>

#include <tsc/runtime/heap.hpp>

#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace tsc::runtime {
namespace {

using namespace std::literals;

constexpr std::array ecmascript_whitespace{
    "\x09"sv,
    "\x0A"sv,
    "\x0B"sv,
    "\x0C"sv,
    "\x0D"sv,
    "\x20"sv,
    "\xC2\xA0"sv, // U+00A0 NO-BREAK SPACE
    "\xE1\x9A\x80"sv, // U+1680 OGHAM SPACE MARK
    "\xE2\x80\x80"sv, // U+2000 .. U+200A
    "\xE2\x80\x81"sv,
    "\xE2\x80\x82"sv,
    "\xE2\x80\x83"sv,
    "\xE2\x80\x84"sv,
    "\xE2\x80\x85"sv,
    "\xE2\x80\x86"sv,
    "\xE2\x80\x87"sv,
    "\xE2\x80\x88"sv,
    "\xE2\x80\x89"sv,
    "\xE2\x80\x8A"sv,
    "\xE2\x80\xA8"sv, // U+2028 LINE SEPARATOR
    "\xE2\x80\xA9"sv, // U+2029 PARAGRAPH SEPARATOR
    "\xE2\x80\xAF"sv, // U+202F NARROW NO-BREAK SPACE
    "\xE2\x81\x9F"sv, // U+205F MEDIUM MATHEMATICAL SPACE
    "\xE3\x80\x80"sv, // U+3000 IDEOGRAPHIC SPACE
    "\xEF\xBB\xBF"sv, // U+FEFF ZERO WIDTH NO-BREAK SPACE
};

[[nodiscard]] std::string require_string(const char* const value) {
    if (value == nullptr) {
        throw std::invalid_argument("runtime string cannot be constructed from null");
    }
    return value;
}

// ECMAScript relational string comparison is defined over UTF-16 code units,
// not UTF-8 bytes or Unicode scalar values. Frontend strings are UTF-8/WTF-8,
// so this cursor expands astral scalars into surrogate pairs and preserves
// lone surrogate spellings without allocating a converted string.
class Utf16Cursor final {
public:
    explicit Utf16Cursor(const std::string_view value) noexcept : value_(value) {}

    [[nodiscard]] bool next(std::uint16_t& result) noexcept {
        if (pending_low_ != 0U) {
            result = pending_low_;
            pending_low_ = 0U;
            return true;
        }
        if (position_ >= value_.size()) {
            return false;
        }

        const auto first = static_cast<unsigned char>(value_[position_]);
        std::uint32_t scalar = first;
        std::size_t width = 1U;
        if (first >= 0xC2U && first <= 0xDFU) {
            scalar = first & 0x1FU;
            width = 2U;
        } else if (first >= 0xE0U && first <= 0xEFU) {
            scalar = first & 0x0FU;
            width = 3U;
        } else if (first >= 0xF0U && first <= 0xF4U) {
            scalar = first & 0x07U;
            width = 4U;
        }

        if (position_ + width > value_.size()) {
            ++position_;
            result = first;
            return true;
        }
        for (std::size_t index = 1; index < width; ++index) {
            const auto continuation =
                static_cast<unsigned char>(value_[position_ + index]);
            if ((continuation & 0xC0U) != 0x80U) {
                ++position_;
                result = first;
                return true;
            }
            scalar = (scalar << 6U) | (continuation & 0x3FU);
        }

        const bool overlong = (width == 2U && scalar < 0x80U) ||
                              (width == 3U && scalar < 0x800U) ||
                              (width == 4U && scalar < 0x10000U);
        if (overlong || scalar > 0x10FFFFU) {
            ++position_;
            result = first;
            return true;
        }
        position_ += width;
        if (scalar <= 0xFFFFU) {
            result = static_cast<std::uint16_t>(scalar);
            return true;
        }
        scalar -= 0x10000U;
        result = static_cast<std::uint16_t>(0xD800U + (scalar >> 10U));
        pending_low_ = static_cast<std::uint16_t>(0xDC00U + (scalar & 0x3FFU));
        return true;
    }

private:
    std::string_view value_;
    std::size_t position_ = 0;
    std::uint16_t pending_low_ = 0;
};

[[nodiscard]] bool utf16_less(const std::string_view left,
                              const std::string_view right) noexcept {
    Utf16Cursor left_cursor(left);
    Utf16Cursor right_cursor(right);
    for (;;) {
        std::uint16_t left_unit = 0;
        std::uint16_t right_unit = 0;
        const bool has_left = left_cursor.next(left_unit);
        const bool has_right = right_cursor.next(right_unit);
        if (!has_left || !has_right) {
            return !has_left && has_right;
        }
        if (left_unit != right_unit) {
            return left_unit < right_unit;
        }
    }
}

[[nodiscard]] std::string_view trim_ecmascript_whitespace(std::string_view value) noexcept {
    for (;;) {
        bool removed = false;
        for (const auto whitespace : ecmascript_whitespace) {
            if (value.starts_with(whitespace)) {
                value.remove_prefix(whitespace.size());
                removed = true;
                break;
            }
        }
        if (!removed) {
            break;
        }
    }

    for (;;) {
        bool removed = false;
        for (const auto whitespace : ecmascript_whitespace) {
            if (value.ends_with(whitespace)) {
                value.remove_suffix(whitespace.size());
                removed = true;
                break;
            }
        }
        if (!removed) {
            break;
        }
    }
    return value;
}

[[nodiscard]] int digit_value(const char character) noexcept {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

[[nodiscard]] double parse_prefixed_integer(const std::string_view digits,
                                            const int base) noexcept {
    if (digits.empty()) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    double result = 0.0;
    for (const char character : digits) {
        const int digit = digit_value(character);
        if (digit < 0 || digit >= base) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        result = result * static_cast<double>(base) + static_cast<double>(digit);
    }
    return result;
}

[[nodiscard]] bool is_decimal_number(const std::string_view value) noexcept {
    std::size_t index = 0;
    if (index < value.size() && value[index] == '-') {
        ++index;
    }

    std::size_t digit_count = 0;
    while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
        ++index;
        ++digit_count;
    }
    if (index < value.size() && value[index] == '.') {
        ++index;
        while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
            ++index;
            ++digit_count;
        }
    }
    if (digit_count == 0) {
        return false;
    }

    if (index < value.size() && (value[index] == 'e' || value[index] == 'E')) {
        ++index;
        if (index < value.size() && (value[index] == '+' || value[index] == '-')) {
            ++index;
        }
        const std::size_t exponent_begin = index;
        while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
            ++index;
        }
        if (index == exponent_begin) {
            return false;
        }
    }
    return index == value.size();
}

[[nodiscard]] bool out_of_range_is_overflow(const std::string_view value) noexcept {
    std::size_t index = value.starts_with('-') ? 1U : 0U;
    std::size_t digits_before_point = 0;
    std::size_t first_nonzero = std::string_view::npos;
    std::size_t digit_index = 0;

    while (index < value.size() && value[index] != 'e' && value[index] != 'E') {
        if (value[index] == '.') {
            digits_before_point = digit_index;
        } else {
            if (first_nonzero == std::string_view::npos && value[index] != '0') {
                first_nonzero = digit_index;
            }
            ++digit_index;
        }
        ++index;
    }
    if (digits_before_point == 0 && value.find('.') == std::string_view::npos) {
        digits_before_point = digit_index;
    }
    if (first_nonzero == std::string_view::npos) {
        return false;
    }

    long long explicit_exponent = 0;
    if (index < value.size()) {
        ++index;
        bool negative_exponent = false;
        if (index < value.size() && (value[index] == '+' || value[index] == '-')) {
            negative_exponent = value[index] == '-';
            ++index;
        }
        constexpr long long exponent_limit = 1'000'000;
        while (index < value.size()) {
            const int digit = value[index] - '0';
            if (explicit_exponent < exponent_limit) {
                explicit_exponent = explicit_exponent * 10 + digit;
                if (explicit_exponent > exponent_limit) {
                    explicit_exponent = exponent_limit;
                }
            }
            ++index;
        }
        if (negative_exponent) {
            explicit_exponent = -explicit_exponent;
        }
    }

    const auto decimal_exponent = static_cast<long long>(digits_before_point) -
                                  static_cast<long long>(first_nonzero) - 1LL +
                                  explicit_exponent;
    return decimal_exponent >= 308;
}

[[nodiscard]] double parse_string_number(std::string_view value) noexcept {
    value = trim_ecmascript_whitespace(value);
    if (value.empty()) {
        return 0.0;
    }
    if (value == "Infinity" || value == "+Infinity") {
        return std::numeric_limits<double>::infinity();
    }
    if (value == "-Infinity") {
        return -std::numeric_limits<double>::infinity();
    }

    if (value.size() > 2 && value[0] == '0') {
        switch (value[1]) {
        case 'x':
        case 'X': return parse_prefixed_integer(value.substr(2), 16);
        case 'b':
        case 'B': return parse_prefixed_integer(value.substr(2), 2);
        case 'o':
        case 'O': return parse_prefixed_integer(value.substr(2), 8);
        default: break;
        }
    }

    if (value.starts_with('+')) {
        value.remove_prefix(1);
    }
    if (!is_decimal_number(value)) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    double result = 0.0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result,
                                        std::chars_format::general);
    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) {
        return result;
    }
    if (parsed.ec == std::errc::result_out_of_range) {
        const bool negative = value.starts_with('-');
        if (out_of_range_is_overflow(value)) {
            return negative ? -std::numeric_limits<double>::infinity()
                            : std::numeric_limits<double>::infinity();
        }
        return std::copysign(0.0, negative ? -1.0 : 1.0);
    }
    return std::numeric_limits<double>::quiet_NaN();
}

[[nodiscard]] std::string normalize_number_spelling(const std::string_view spelling) {
    const auto exponent_position = spelling.find_first_of("eE");
    if (exponent_position == std::string_view::npos) {
        return std::string(spelling);
    }

    auto exponent_text = spelling.substr(exponent_position + 1);
    bool negative_exponent = false;
    if (exponent_text.starts_with('+') || exponent_text.starts_with('-')) {
        negative_exponent = exponent_text.front() == '-';
        exponent_text.remove_prefix(1);
    }
    unsigned exponent_magnitude = 0;
    const auto parsed = std::from_chars(exponent_text.data(),
                                        exponent_text.data() + exponent_text.size(),
                                        exponent_magnitude);
    if (parsed.ec != std::errc{} || parsed.ptr != exponent_text.data() + exponent_text.size() ||
        exponent_magnitude > static_cast<unsigned>(std::numeric_limits<int>::max())) {
        return std::string(spelling);
    }
    const int exponent = negative_exponent ? -static_cast<int>(exponent_magnitude)
                                           : static_cast<int>(exponent_magnitude);

    const bool negative = spelling.starts_with('-');
    const auto mantissa_begin = negative ? 1U : 0U;
    const auto mantissa = spelling.substr(mantissa_begin,
                                          exponent_position - mantissa_begin);
    const auto point = mantissa.find('.');
    const auto digits_before_point = point == std::string_view::npos ? mantissa.size() : point;

    if (exponent >= -6 && exponent < 21) {
        std::string digits;
        digits.reserve(mantissa.size());
        for (const char character : mantissa) {
            if (character != '.') {
                digits.push_back(character);
            }
        }

        const auto decimal_position = static_cast<long long>(digits_before_point) + exponent;
        std::string result;
        result.reserve((negative ? 1U : 0U) + digits.size() + 24U);
        if (negative) {
            result.push_back('-');
        }
        if (decimal_position <= 0) {
            result.append("0.");
            result.append(static_cast<std::size_t>(-decimal_position), '0');
            result.append(digits);
        } else if (decimal_position >= static_cast<long long>(digits.size())) {
            result.append(digits);
            result.append(static_cast<std::size_t>(decimal_position -
                                                   static_cast<long long>(digits.size())),
                          '0');
        } else {
            const auto split = static_cast<std::size_t>(decimal_position);
            result.append(digits.substr(0, split));
            result.push_back('.');
            result.append(digits.substr(split));
        }
        return result;
    }

    std::string result(spelling.substr(0, exponent_position));
    result.push_back('e');
    if (exponent >= 0) {
        result.push_back('+');
    }
    result.append(std::to_string(exponent));
    return result;
}

[[nodiscard]] std::string number_to_string(const double value) {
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
    const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                         std::chars_format::general);
    if (converted.ec == std::errc{}) {
        return normalize_number_spelling(
            std::string_view(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data())));
    }

    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

} // namespace

Callable::~Callable() = default;

bool ecmascript_string_equal(const std::string_view left,
                             const std::string_view right) noexcept {
    Utf16Cursor left_cursor(left);
    Utf16Cursor right_cursor(right);
    for (;;) {
        std::uint16_t left_unit = 0U;
        std::uint16_t right_unit = 0U;
        const bool has_left = left_cursor.next(left_unit);
        const bool has_right = right_cursor.next(right_unit);
        if (!has_left || !has_right) {
            return has_left == has_right;
        }
        if (left_unit != right_unit) {
            return false;
        }
    }
}

std::size_t ecmascript_string_hash(const std::string_view value) noexcept {
    // A fixed 64-bit FNV-1a step over UTF-16 code units keeps equivalent
    // UTF-8/WTF-8 spellings in the same heterogeneous hash bucket.
    std::uint64_t result = 14'695'981'039'346'656'037ULL;
    Utf16Cursor cursor(value);
    std::uint16_t unit = 0U;
    while (cursor.next(unit)) {
        result ^= unit;
        result *= 1'099'511'628'211ULL;
    }
    return static_cast<std::size_t>(result);
}

Value::Value() noexcept : storage_(Undefined{}) {}

Value::Value(const bool value) noexcept : storage_(value) {}

Value::Value(const double value) noexcept : storage_(value) {}

Value::Value(std::string value) : storage_(std::move(value)) {}

Value::Value(const std::string_view value) : storage_(std::string(value)) {}

Value::Value(const char* const value) : storage_(require_string(value)) {}

Value::Value(const Undefined value) noexcept : storage_(value) {}

Value::Value(const Null value) noexcept : storage_(value) {}

Value::Value(const ObjectHandle value, std::shared_ptr<Heap> lifetime)
    : storage_(value), lifetime_anchor_(std::move(lifetime)) {
    if (!value.valid()) {
        throw std::invalid_argument("runtime object handle is invalid");
    }
}

Value Value::undefined() noexcept {
    return Value{Undefined{}};
}

Value Value::null() noexcept {
    return Value{Null{}};
}

Value Value::boolean(const bool value) noexcept {
    return Value{value};
}

Value Value::number(const double value) noexcept {
    return Value{value};
}

Value Value::string(std::string value) {
    return Value{std::move(value)};
}

Value::Kind Value::kind() const noexcept {
    switch (storage_.index()) {
    case 0: return Kind::undefined;
    case 1: return Kind::null;
    case 2: return Kind::boolean;
    case 3: return Kind::number;
    case 4: return Kind::string;
    case 5: {
        const auto kind = std::get<ObjectHandle>(storage_).kind;
        switch (kind) {
        case ObjectKind::ordinary: return Kind::object;
        case ObjectKind::array: return Kind::array;
        case ObjectKind::function: return Kind::function;
        }
        return Kind::object;
    }
    default: return Kind::undefined;
    }
}

bool Value::is_undefined() const noexcept {
    return std::holds_alternative<Undefined>(storage_);
}

bool Value::is_null() const noexcept {
    return std::holds_alternative<Null>(storage_);
}

bool Value::is_boolean() const noexcept {
    return std::holds_alternative<bool>(storage_);
}

bool Value::is_number() const noexcept {
    return std::holds_alternative<double>(storage_);
}

bool Value::is_string() const noexcept {
    return std::holds_alternative<std::string>(storage_);
}

bool Value::is_function() const noexcept {
    return std::holds_alternative<ObjectHandle>(storage_) &&
           std::get<ObjectHandle>(storage_).kind == ObjectKind::function;
}

bool Value::is_object() const noexcept {
    return std::holds_alternative<ObjectHandle>(storage_) &&
           std::get<ObjectHandle>(storage_).kind == ObjectKind::ordinary;
}

bool Value::is_array() const noexcept {
    return std::holds_alternative<ObjectHandle>(storage_) &&
           std::get<ObjectHandle>(storage_).kind == ObjectKind::array;
}

bool Value::is_heap_object() const noexcept {
    return std::holds_alternative<ObjectHandle>(storage_);
}

bool Value::is_heap_reference() const noexcept {
    return is_heap_object();
}

bool Value::is_callable() const noexcept {
    return is_function();
}

bool Value::as_boolean() const {
    return std::get<bool>(storage_);
}

double Value::as_number() const {
    return std::get<double>(storage_);
}

const std::string& Value::as_string() const & {
    return std::get<std::string>(storage_);
}

const ObjectHandle& Value::as_object() const & {
    return std::get<ObjectHandle>(storage_);
}

const ObjectHandle& Value::as_heap_handle() const & {
    return as_object();
}

const Value::Storage& Value::storage() const & noexcept {
    return storage_;
}

bool Value::has_lifetime_anchor() const noexcept {
    return static_cast<bool>(lifetime_anchor_);
}

std::optional<Value> Value::get_own_property(const std::string_view key) const {
    if (!is_heap_object()) {
        throw std::logic_error(
            "own-property inspection requires an object, array, or function");
    }
    if (!lifetime_anchor_) {
        throw std::logic_error("object Value has no lifetime anchor");
    }
    const auto result = lifetime_anchor_->get_own_property(*this, key);
    if (!result.ok()) {
        throw std::runtime_error(result.error.message);
    }
    if (!result.found) {
        return std::nullopt;
    }
    return lifetime_anchor_->anchor(result.value);
}

bool Value::has_own_property(const std::string_view key) const {
    if (!is_heap_object()) {
        return false;
    }
    if (!lifetime_anchor_) {
        throw std::logic_error("object Value has no lifetime anchor");
    }
    const auto result = lifetime_anchor_->get_own_property(*this, key);
    if (!result.ok()) {
        throw std::runtime_error(result.error.message);
    }
    return result.found;
}

std::optional<std::size_t> Value::array_length() const {
    if (!is_array()) {
        return std::nullopt;
    }
    if (!lifetime_anchor_) {
        throw std::logic_error("array Value has no lifetime anchor");
    }
    return lifetime_anchor_->array_length_of(*this);
}

bool Value::array_has_element(const std::size_t index) const {
    if (!is_array()) {
        return false;
    }
    if (!lifetime_anchor_) {
        throw std::logic_error("array Value has no lifetime anchor");
    }
    return lifetime_anchor_->array_has_element(*this, index);
}

bool operator==(const Value& left, const Value& right) noexcept {
    return strict_equal(left, right);
}

bool operator!=(const Value& left, const Value& right) noexcept {
    return !strict_equal(left, right);
}

bool is_nullish(const Value& value) noexcept {
    return value.is_undefined() || value.is_null();
}

bool requires_object_to_primitive(const Value& value) noexcept {
    return value.is_heap_object();
}

bool to_boolean(const Value& value) noexcept {
    switch (value.kind()) {
    case Value::Kind::undefined:
    case Value::Kind::null: return false;
    case Value::Kind::boolean: return value.as_boolean();
    case Value::Kind::number: {
        const double number = value.as_number();
        return number != 0.0 && !std::isnan(number);
    }
    case Value::Kind::string: return !value.as_string().empty();
    case Value::Kind::function: return true;
    case Value::Kind::object:
    case Value::Kind::array: return true;
    }
    return false;
}

double to_number(const Value& value) noexcept {
    switch (value.kind()) {
    case Value::Kind::undefined: return std::numeric_limits<double>::quiet_NaN();
    case Value::Kind::null: return 0.0;
    case Value::Kind::boolean: return value.as_boolean() ? 1.0 : 0.0;
    case Value::Kind::number: return value.as_number();
    case Value::Kind::string: return parse_string_number(value.as_string());
    case Value::Kind::function: return std::numeric_limits<double>::quiet_NaN();
    case Value::Kind::object:
    case Value::Kind::array: return std::numeric_limits<double>::quiet_NaN();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

std::string to_string(const Value& value) {
    switch (value.kind()) {
    case Value::Kind::undefined: return "undefined";
    case Value::Kind::null: return "null";
    case Value::Kind::boolean: return value.as_boolean() ? "true" : "false";
    case Value::Kind::number: return number_to_string(value.as_number());
    case Value::Kind::string: return value.as_string();
    // Source reconstruction is a frontend concern. This stable spelling keeps
    // primitive concatenation deterministic until function source reflection
    // is deliberately added to the supported runtime subset.
    case Value::Kind::function: return "function";
    case Value::Kind::object:
    case Value::Kind::array:
        throw std::domain_error(
            "object-to-string conversion is not supported by this runtime subset");
    }
    return "undefined";
}

std::string_view type_of(const Value& value) noexcept {
    switch (value.kind()) {
    case Value::Kind::undefined: return "undefined";
    case Value::Kind::null: return "object";
    case Value::Kind::boolean: return "boolean";
    case Value::Kind::number: return "number";
    case Value::Kind::string: return "string";
    case Value::Kind::function: return "function";
    case Value::Kind::object:
    case Value::Kind::array: return "object";
    }
    return "undefined";
}

bool strict_equal(const Value& left, const Value& right) noexcept {
    if (left.kind() != right.kind()) {
        return false;
    }

    switch (left.kind()) {
    case Value::Kind::undefined:
    case Value::Kind::null: return true;
    case Value::Kind::boolean: return left.as_boolean() == right.as_boolean();
    case Value::Kind::number: {
        const double left_number = left.as_number();
        const double right_number = right.as_number();
        return !std::isnan(left_number) && !std::isnan(right_number) &&
               left_number == right_number;
    }
    case Value::Kind::string:
        return ecmascript_string_equal(left.as_string(), right.as_string());
    case Value::Kind::function:
    case Value::Kind::object:
    case Value::Kind::array:
        return left.as_object() == right.as_object();
    }
    return false;
}

bool loose_equal(const Value& left, const Value& right) noexcept {
    if (left.kind() == right.kind()) {
        return strict_equal(left, right);
    }
    if (is_nullish(left) && is_nullish(right)) {
        return true;
    }
    if (left.is_number() && right.is_string()) {
        const double converted = to_number(right);
        return !std::isnan(converted) && left.as_number() == converted;
    }
    if (left.is_string() && right.is_number()) {
        return loose_equal(right, left);
    }
    if (left.is_boolean()) {
        return loose_equal(Value::number(left.as_boolean() ? 1.0 : 0.0), right);
    }
    if (right.is_boolean()) {
        return loose_equal(left, Value::number(right.as_boolean() ? 1.0 : 0.0));
    }
    // Heap references deliberately do not take an approximate ToPrimitive
    // path. The VM diagnoses operations that require that unsupported hook.
    return false;
}

std::optional<bool> abstract_relational_less(const Value& left,
                                             const Value& right) noexcept {
    if (left.is_string() && right.is_string()) {
        return utf16_less(left.as_string(), right.as_string());
    }

    const double left_number = to_number(left);
    const double right_number = to_number(right);
    if (std::isnan(left_number) || std::isnan(right_number)) {
        return std::nullopt;
    }
    return left_number < right_number;
}

bool relational_less(const Value& left, const Value& right) noexcept {
    return abstract_relational_less(left, right).value_or(false);
}

bool relational_less_equal(const Value& left, const Value& right) noexcept {
    const auto reversed = abstract_relational_less(right, left);
    return reversed.has_value() && !*reversed;
}

bool relational_greater(const Value& left, const Value& right) noexcept {
    return abstract_relational_less(right, left).value_or(false);
}

bool relational_greater_equal(const Value& left, const Value& right) noexcept {
    const auto direct = abstract_relational_less(left, right);
    return direct.has_value() && !*direct;
}

} // namespace tsc::runtime
