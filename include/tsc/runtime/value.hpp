#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace tsc::runtime {

class Heap;

struct Undefined final {
    friend constexpr bool operator==(Undefined, Undefined) noexcept = default;
};

struct Null final {
    friend constexpr bool operator==(Null, Null) noexcept = default;
};

// The VM owns concrete callable implementations. A Callable is an internal
// payload of a heap function entry; it is deliberately not a Value identity.
// Keeping the opaque base here prevents the portable runtime layer from
// depending on bytecode, interpreter, or native-code backends.
class Callable {
public:
    virtual ~Callable() = 0;

protected:
    Callable() = default;
    Callable(const Callable&) = default;
    Callable& operator=(const Callable&) = default;
    Callable(Callable&&) noexcept = default;
    Callable& operator=(Callable&&) noexcept = default;
};

using CallableRef = std::shared_ptr<Callable>;

enum class ObjectKind : std::uint8_t {
    ordinary,
    array,
    function,
};

// A language-visible reference is a stable, platform-independent arena handle.
// The numeric heap id participates in identity but never exposes an address.
struct ObjectHandle final {
    std::uint64_t heap_id = 0;
    std::uint32_t index = std::numeric_limits<std::uint32_t>::max();
    ObjectKind kind = ObjectKind::ordinary;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return heap_id != 0 && index != std::numeric_limits<std::uint32_t>::max();
    }

    friend constexpr bool operator==(ObjectHandle, ObjectHandle) noexcept = default;
};

class Value final {
public:
    enum class Kind : std::uint8_t {
        undefined,
        null,
        boolean,
        number,
        string,
        function,
        object,
        array,
    };

    using Storage =
        std::variant<Undefined, Null, bool, double, std::string, ObjectHandle>;

    Value() noexcept;
    explicit Value(bool value) noexcept;
    explicit Value(double value) noexcept;
    explicit Value(std::string value);
    explicit Value(std::string_view value);
    explicit Value(const char* value);

    [[nodiscard]] static Value undefined() noexcept;
    [[nodiscard]] static Value null() noexcept;
    [[nodiscard]] static Value boolean(bool value) noexcept;
    [[nodiscard]] static Value number(double value) noexcept;
    [[nodiscard]] static Value string(std::string value);

    [[nodiscard]] Kind kind() const noexcept;

    [[nodiscard]] bool is_undefined() const noexcept;
    [[nodiscard]] bool is_null() const noexcept;
    [[nodiscard]] bool is_boolean() const noexcept;
    [[nodiscard]] bool is_number() const noexcept;
    [[nodiscard]] bool is_string() const noexcept;
    [[nodiscard]] bool is_function() const noexcept;
    [[nodiscard]] bool is_object() const noexcept;
    [[nodiscard]] bool is_array() const noexcept;
    // All object, array, and function Values use the same stable handle
    // representation. is_heap_object is retained as the compatibility name
    // for that common reference predicate.
    [[nodiscard]] bool is_heap_object() const noexcept;
    [[nodiscard]] bool is_heap_reference() const noexcept;
    [[nodiscard]] bool is_callable() const noexcept;

    [[nodiscard]] bool as_boolean() const;
    [[nodiscard]] double as_number() const;
    [[nodiscard]] const std::string& as_string() const &;
    [[nodiscard]] const std::string& as_string() const && = delete;
    [[nodiscard]] const ObjectHandle& as_object() const &;
    [[nodiscard]] const ObjectHandle& as_object() const && = delete;
    [[nodiscard]] const ObjectHandle& as_heap_handle() const &;
    [[nodiscard]] const ObjectHandle& as_heap_handle() const && = delete;
    [[nodiscard]] const Storage& storage() const & noexcept;
    [[nodiscard]] const Storage& storage() const && = delete;

    friend bool operator==(const Value& left, const Value& right) noexcept;
    friend bool operator!=(const Value& left, const Value& right) noexcept;

    // Escaped object graphs keep their whole execution arena alive. These
    // inspection helpers deliberately expose own properties only.
    [[nodiscard]] bool has_lifetime_anchor() const noexcept;
    [[nodiscard]] std::optional<Value> get_own_property(
        std::string_view key) const;
    [[nodiscard]] bool has_own_property(std::string_view key) const;
    [[nodiscard]] std::optional<std::size_t> array_length() const;
    [[nodiscard]] bool array_has_element(std::size_t index) const;

private:
    friend class Heap;

    explicit Value(Undefined value) noexcept;
    explicit Value(Null value) noexcept;
    explicit Value(ObjectHandle value, std::shared_ptr<Heap> lifetime = {});

    Storage storage_;
    std::shared_ptr<Heap> lifetime_anchor_;
};

using ValueKind = Value::Kind;

[[nodiscard]] bool is_nullish(const Value& value) noexcept;
[[nodiscard]] bool requires_object_to_primitive(const Value& value) noexcept;
[[nodiscard]] bool to_boolean(const Value& value) noexcept;
[[nodiscard]] double to_number(const Value& value) noexcept;
[[nodiscard]] std::string to_string(const Value& value);
[[nodiscard]] std::string_view type_of(const Value& value) noexcept;

// Runtime strings retain their UTF-8/WTF-8 spelling, but ECMAScript observes
// a sequence of UTF-16 code units. These allocation-free helpers therefore
// make an astral scalar spelling equivalent to its surrogate-pair spelling.
[[nodiscard]] bool ecmascript_string_equal(
    std::string_view left, std::string_view right) noexcept;
[[nodiscard]] std::size_t ecmascript_string_hash(
    std::string_view value) noexcept;

[[nodiscard]] bool strict_equal(const Value& left, const Value& right) noexcept;
[[nodiscard]] bool loose_equal(const Value& left, const Value& right) noexcept;

// ECMAScript abstract relational comparison has a third, unordered result
// when either numeric operand is NaN. The optional form preserves it so <= and
// >= are not implemented as an incorrect negation of a false comparison.
[[nodiscard]] std::optional<bool> abstract_relational_less(
    const Value& left, const Value& right) noexcept;
[[nodiscard]] bool relational_less(const Value& left, const Value& right) noexcept;
[[nodiscard]] bool relational_less_equal(const Value& left, const Value& right) noexcept;
[[nodiscard]] bool relational_greater(const Value& left, const Value& right) noexcept;
[[nodiscard]] bool relational_greater_equal(const Value& left, const Value& right) noexcept;

} // namespace tsc::runtime
