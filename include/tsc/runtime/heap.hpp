#pragma once

#include <tsc/runtime/value.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tsc::runtime {

enum class HeapErrorCode : std::uint8_t {
    none,
    allocation_limit,
    emergency_error_limit,
    invalid_handle,
    non_object_base,
    non_callable,
    non_constructable,
    invalid_prototype,
    prototype_cycle,
    prototype_depth_limit,
    unsupported_property_key,
    invalid_home_object,
    non_writable_property,
    read_only_array_length,
};

enum class FunctionFlavor : std::uint8_t {
    ordinary_constructor,
    class_constructor,
    method,
};

enum class ConstructorKind : std::uint8_t {
    none,
    base,
    derived,
};

struct HeapError final {
    HeapErrorCode code = HeapErrorCode::none;
    std::string message;

    [[nodiscard]] bool ok() const noexcept {
        return code == HeapErrorCode::none;
    }
};

struct HeapValueResult final {
    Value value = Value::undefined();
    bool found = false;
    HeapError error{};

    [[nodiscard]] bool ok() const noexcept {
        return error.ok();
    }
};

struct PropertyKeyResult final {
    std::string key;
    HeapError error{};

    [[nodiscard]] bool ok() const noexcept {
        return error.ok();
    }
};

struct HeapBooleanResult final {
    bool value = false;
    HeapError error{};

    [[nodiscard]] bool ok() const noexcept {
        return error.ok();
    }
};

struct HeapOptions final {
    // One unit is an object header, named property, array slot, or hole.
    std::size_t allocation_limit = 65'536;
    // Error objects use a separate bounded reserve so an allocation-limit
    // fault can itself become a catchable language value.
    std::size_t emergency_error_object_limit = 64;
    // The receiver itself is always inspected. This limit bounds the number
    // of internal [[Prototype]] edges followed after that own-property check.
    std::size_t maximum_prototype_depth = 1'024;
};

// Runtime tests use this friend to exercise defensive cycle handling without
// exposing prototype mutation as a language or embedding API.
struct HeapTestAccess;

class Heap final : public std::enable_shared_from_this<Heap> {
public:
    [[nodiscard]] static std::shared_ptr<Heap> create(HeapOptions options = {});
    ~Heap();

    Heap(const Heap&) = delete;
    Heap& operator=(const Heap&) = delete;
    Heap(Heap&&) = delete;
    Heap& operator=(Heap&&) = delete;

    [[nodiscard]] HeapValueResult allocate_object(
        std::size_t property_hint = 0);
    [[nodiscard]] HeapValueResult allocate_object_with_prototype(
        const Value& prototype, std::size_t property_hint = 0);
    [[nodiscard]] HeapValueResult allocate_array(std::size_t length);
    // Ordinary functions retain the existing constructable/callable shape:
    // one function entry, an initial prototype object, and writable
    // `prototype`/`constructor` properties in one 4-unit transaction.
    [[nodiscard]] HeapValueResult allocate_function(CallableRef callable);
    // A base-class constructor has the same unified function identity and
    // atomic 4-unit graph, but its own `prototype` property is non-writable and
    // its handle-only [[HomeObject]] is the freshly-created prototype object.
    [[nodiscard]] HeapValueResult allocate_class_constructor(
        CallableRef callable);
    // Atomically creates the derived constructor/prototype four-unit graph.
    // `superclass` is either null or a constructable function in this heap.
    [[nodiscard]] HeapValueResult allocate_derived_class_constructor(
        CallableRef callable, const Value& superclass);
    // A method is one function-entry unit: callable, non-constructable, without
    // an own `prototype`. [[HomeObject]] is retained as a stable arena handle.
    [[nodiscard]] HeapValueResult allocate_method(
        CallableRef callable, const Value& home_object);
    [[nodiscard]] HeapValueResult allocate_error_object(
        std::string name, std::string message, std::string stack);

    // DefineOwnDataProperty is used by literal/class initialization and never
    // consults inherited properties. Ordinary assignment uses set_property.
    [[nodiscard]] HeapError define_property(
        const Value& base, std::string_view key, const Value& value,
        bool writable = true);
    [[nodiscard]] HeapError define_array_element(
        const Value& base, std::size_t index, const Value& value);
    [[nodiscard]] HeapValueResult get_own_property(
        const Value& base, std::string_view key) const;
    [[nodiscard]] HeapValueResult get_property(
        const Value& base, std::string_view key) const;
    [[nodiscard]] HeapError set_property(
        const Value& base, std::string_view key, const Value& value);
    // Receiver-aware internal property primitives used by `super`. Accessors
    // are not yet exposed, but the receiver is explicit so adding them will
    // not require changing the VM contract.
    [[nodiscard]] HeapValueResult get_property_with_receiver(
        const Value& base, std::string_view key, const Value& receiver) const;
    [[nodiscard]] HeapError set_property_with_receiver(
        const Value& base, std::string_view key, const Value& receiver,
        const Value& value);

    [[nodiscard]] PropertyKeyResult to_property_key(const Value& value) const;

    [[nodiscard]] CallableRef callable_of(const Value& value) const noexcept;
    [[nodiscard]] bool is_class_constructor(
        const Value& value) const noexcept;
    [[nodiscard]] bool is_constructable(const Value& value) const noexcept;
    [[nodiscard]] std::optional<ConstructorKind> constructor_kind_of(
        const Value& value) const noexcept;
    [[nodiscard]] HeapValueResult home_object_of(const Value& value) const;
    // A derived constructor with `extends null` returns a successful missing
    // result (found == false). Base/non-function inputs are invalid handles.
    [[nodiscard]] HeapValueResult constructor_parent_of(
        const Value& value) const;
    [[nodiscard]] HeapBooleanResult instance_of(
        const Value& value, const Value& constructor) const;

    // A missing result represents the null [[Prototype]] of Object.prototype.
    [[nodiscard]] HeapValueResult internal_prototype_of(
        const Value& value) const;
    [[nodiscard]] Value object_prototype() const;
    [[nodiscard]] Value array_prototype() const;
    [[nodiscard]] Value function_prototype() const;

    [[nodiscard]] Value anchor(Value value);
    [[nodiscard]] bool owns(const Value& value) const noexcept;
    [[nodiscard]] std::optional<std::size_t> array_length_of(
        const Value& value) const noexcept;
    [[nodiscard]] bool array_has_element(
        const Value& value, std::size_t index) const noexcept;
    [[nodiscard]] std::size_t allocation_units() const noexcept;
    [[nodiscard]] std::size_t object_count() const noexcept;
    [[nodiscard]] std::size_t intrinsic_object_count() const noexcept;

private:
    struct Impl;
    friend struct HeapTestAccess;

    explicit Heap(HeapOptions options);
    [[nodiscard]] HeapValueResult allocate_function_with_flavor(
        CallableRef callable, FunctionFlavor flavor,
        ConstructorKind constructor_kind,
        const std::optional<Value>& home_object,
        const std::optional<Value>& constructor_parent = std::nullopt,
        bool has_explicit_constructor_parent = false);
    [[nodiscard]] HeapError set_internal_prototype_for_testing(
        const Value& base, const std::optional<Value>& prototype);
    [[nodiscard]] std::optional<FunctionFlavor>
    function_flavor_for_testing(const Value& value) const noexcept;
    [[nodiscard]] std::optional<ConstructorKind>
    constructor_kind_for_testing(const Value& value) const noexcept;
    [[nodiscard]] HeapValueResult constructor_parent_for_testing(
        const Value& value) const;
    [[nodiscard]] std::optional<Value> home_object_for_testing(
        const Value& value) const;
    [[nodiscard]] std::optional<bool> creates_initial_prototype_for_testing(
        const Value& value) const noexcept;
    [[nodiscard]] std::optional<bool> own_property_writable_for_testing(
        const Value& base, std::string_view key) const noexcept;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string_view heap_error_code_name(HeapErrorCode code) noexcept;

} // namespace tsc::runtime
