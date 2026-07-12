#include <tsc/runtime/heap.hpp>
#include <tsc/runtime/value.hpp>

#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace tsc::runtime {

struct HeapTestAccess final {
    [[nodiscard]] static HeapError set_prototype(
        Heap& heap, const Value& base, const std::optional<Value>& prototype) {
        return heap.set_internal_prototype_for_testing(base, prototype);
    }

    [[nodiscard]] static std::optional<FunctionFlavor> function_flavor(
        const Heap& heap, const Value& value) {
        return heap.function_flavor_for_testing(value);
    }

    [[nodiscard]] static std::optional<ConstructorKind> constructor_kind(
        const Heap& heap, const Value& value) {
        return heap.constructor_kind_for_testing(value);
    }

    [[nodiscard]] static HeapValueResult constructor_parent(
        const Heap& heap, const Value& value) {
        return heap.constructor_parent_for_testing(value);
    }

    [[nodiscard]] static std::optional<Value> home_object(
        const Heap& heap, const Value& value) {
        return heap.home_object_for_testing(value);
    }

    [[nodiscard]] static std::optional<bool> creates_initial_prototype(
        const Heap& heap, const Value& value) {
        return heap.creates_initial_prototype_for_testing(value);
    }

    [[nodiscard]] static std::optional<bool> own_property_writable(
        const Heap& heap, const Value& base, const std::string_view key) {
        return heap.own_property_writable_for_testing(base, key);
    }
};

} // namespace tsc::runtime

namespace {

using namespace tsc::runtime;

void check(const bool condition, const std::string_view expression, const int line) {
    if (!condition) {
        throw std::runtime_error("check failed at line " + std::to_string(line) + ": " +
                                 std::string(expression));
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

template <class Exception, class Function>
void check_throws(Function&& function) {
    bool caught = false;
    try {
        std::forward<Function>(function)();
    } catch (const Exception&) {
        caught = true;
    }
    CHECK(caught);
}

struct TestCallable final : Callable {};

[[nodiscard]] Value require_allocation(const HeapValueResult& result) {
    CHECK(result.ok());
    CHECK(result.found);
    CHECK(result.value.is_heap_object());
    return result.value;
}

[[nodiscard]] Value require_property(const HeapValueResult& result) {
    CHECK(result.ok());
    CHECK(result.found);
    return result.value;
}

[[nodiscard]] Value require_function(
    const std::shared_ptr<Heap>& heap,
    CallableRef callable = std::make_shared<TestCallable>()) {
    const auto result = heap->allocate_function(std::move(callable));
    CHECK(result.ok());
    CHECK(result.found);
    CHECK(result.value.is_function());
    return result.value;
}

[[nodiscard]] std::string require_string_property(
    const HeapValueResult& result) {
    const auto value = require_property(result);
    CHECK(value.is_string());
    return value.as_string();
}

void test_kinds_factories_and_accessors() {
    const Value default_value;
    const auto undefined = Value::undefined();
    const auto null = Value::null();
    const auto boolean = Value::boolean(true);
    const auto number = Value::number(42.5);
    const auto string = Value::string("hello");
    const auto heap = Heap::create();
    const auto callable = std::make_shared<TestCallable>();
    const auto function = require_function(heap, callable);

    CHECK(default_value.kind() == Value::Kind::undefined);
    CHECK(undefined.is_undefined());
    CHECK(null.kind() == ValueKind::null);
    CHECK(null.is_null());
    CHECK(boolean.is_boolean());
    CHECK(boolean.as_boolean());
    CHECK(number.is_number());
    CHECK(number.as_number() == 42.5);
    CHECK(string.is_string());
    CHECK(string.as_string() == "hello");
    CHECK(function.is_function());
    CHECK(function.is_callable());
    CHECK(function.is_heap_object());
    CHECK(function.is_heap_reference());
    CHECK(function.as_object().kind == ObjectKind::function);
    CHECK(function.as_heap_handle() == function.as_object());
    CHECK(heap->callable_of(function) == callable);
    CHECK(heap->is_constructable(function));
    CHECK(std::holds_alternative<double>(number.storage()));

    check_throws<std::bad_variant_access>([&] { static_cast<void>(number.as_string()); });
    check_throws<std::invalid_argument>([] { static_cast<void>(Value{nullptr}); });
    const auto rejected = heap->allocate_function({});
    CHECK(!rejected.ok());
    CHECK(rejected.error.code == HeapErrorCode::non_callable);
}

void test_truthiness_and_nullish() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    const auto heap = Heap::create();
    const auto callable = require_function(heap);

    CHECK(is_nullish(Value::undefined()));
    CHECK(is_nullish(Value::null()));
    CHECK(!is_nullish(Value::boolean(false)));

    CHECK(!to_boolean(Value::undefined()));
    CHECK(!to_boolean(Value::null()));
    CHECK(!to_boolean(Value::boolean(false)));
    CHECK(to_boolean(Value::boolean(true)));
    CHECK(!to_boolean(Value::number(0.0)));
    CHECK(!to_boolean(Value::number(-0.0)));
    CHECK(!to_boolean(Value::number(nan)));
    CHECK(to_boolean(Value::number(infinity)));
    CHECK(!to_boolean(Value::string("")));
    CHECK(to_boolean(Value::string("0")));
    CHECK(to_boolean(callable));
}

void test_number_conversion() {
    const auto heap = Heap::create();
    CHECK(std::isnan(to_number(Value::undefined())));
    CHECK(to_number(Value::null()) == 0.0);
    CHECK(!std::signbit(to_number(Value::null())));
    CHECK(to_number(Value::boolean(false)) == 0.0);
    CHECK(to_number(Value::boolean(true)) == 1.0);
    CHECK(to_number(Value::number(12.25)) == 12.25);
    CHECK(to_number(Value::string("")) == 0.0);
    CHECK(to_number(Value::string(" \t\r\n")) == 0.0);
    CHECK(to_number(Value::string("42.5")) == 42.5);
    CHECK(to_number(Value::string("+.5")) == 0.5);
    CHECK(to_number(Value::string("1.")) == 1.0);
    CHECK(to_number(Value::string("1.25e2")) == 125.0);
    CHECK(to_number(Value::string("0x10")) == 16.0);
    CHECK(to_number(Value::string("0Xff")) == 255.0);
    CHECK(to_number(Value::string("0b101")) == 5.0);
    CHECK(to_number(Value::string("0o17")) == 15.0);
    CHECK(to_number(Value::string("Infinity")) ==
          std::numeric_limits<double>::infinity());
    CHECK(to_number(Value::string("-Infinity")) ==
          -std::numeric_limits<double>::infinity());

    const double negative_zero = to_number(Value::string("-0"));
    CHECK(negative_zero == 0.0);
    CHECK(std::signbit(negative_zero));

    const std::string unicode_whitespace =
        std::string("\xEF\xBB\xBF") + "42" + "\xC2\xA0";
    CHECK(to_number(Value::string(unicode_whitespace)) == 42.0);

    CHECK(std::isnan(to_number(Value::string("not a number"))));
    CHECK(std::isnan(to_number(Value::string("0x"))));
    CHECK(std::isnan(to_number(Value::string("0b102"))));
    CHECK(std::isnan(to_number(Value::string("+0x10"))));
    CHECK(std::isnan(to_number(require_function(heap))));

    CHECK(std::isinf(to_number(Value::string("1e9999"))));
    CHECK(to_number(Value::string("1e-9999")) == 0.0);
    const double negative_underflow = to_number(Value::string("-1e-9999"));
    CHECK(negative_underflow == 0.0);
    CHECK(std::signbit(negative_underflow));
}

void test_string_and_typeof_conversion() {
    const auto heap = Heap::create();
    const auto function = require_function(heap);
    CHECK(to_string(Value::undefined()) == "undefined");
    CHECK(to_string(Value::null()) == "null");
    CHECK(to_string(Value::boolean(false)) == "false");
    CHECK(to_string(Value::boolean(true)) == "true");
    CHECK(to_string(Value::number(42.5)) == "42.5");
    CHECK(to_string(Value::number(-0.0)) == "0");
    CHECK(to_string(Value::number(std::numeric_limits<double>::quiet_NaN())) == "NaN");
    CHECK(to_string(Value::number(std::numeric_limits<double>::infinity())) == "Infinity");
    CHECK(to_string(Value::number(-std::numeric_limits<double>::infinity())) == "-Infinity");
    CHECK(to_string(Value::number(1.0e6)) == "1000000");
    CHECK(to_string(Value::number(1.0e-6)) == "0.000001");
    CHECK(to_string(Value::number(1.0e-7)) == "1e-7");
    CHECK(to_string(Value::number(1.0e21)) == "1e+21");
    CHECK(to_string(Value::string("kept")) == "kept");
    CHECK(to_string(function) == "function");

    CHECK(type_of(Value::undefined()) == "undefined");
    CHECK(type_of(Value::null()) == "object");
    CHECK(type_of(Value::boolean(false)) == "boolean");
    CHECK(type_of(Value::number(0.0)) == "number");
    CHECK(type_of(Value::string("")) == "string");
    CHECK(type_of(function) == "function");
}

void test_strict_and_loose_equality() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const auto heap = Heap::create();

    CHECK(strict_equal(Value::undefined(), Value::undefined()));
    CHECK(strict_equal(Value::null(), Value::null()));
    CHECK(!strict_equal(Value::undefined(), Value::null()));
    CHECK(strict_equal(Value::number(0.0), Value::number(-0.0)));
    CHECK(!strict_equal(Value::number(nan), Value::number(nan)));
    CHECK(strict_equal(Value::string("same"), Value::string("same")));
    const std::string astral_scalar = "\xF0\x9F\x98\x80";
    const std::string surrogate_pair =
        "\xED\xA0\xBD\xED\xB8\x80";
    const std::string lone_high_surrogate = "\xED\xA0\xBD";
    CHECK(ecmascript_string_equal(astral_scalar, surrogate_pair));
    CHECK(ecmascript_string_hash(astral_scalar) ==
          ecmascript_string_hash(surrogate_pair));
    CHECK(strict_equal(Value::string(astral_scalar),
                       Value::string(surrogate_pair)));
    CHECK(loose_equal(Value::string(astral_scalar),
                      Value::string(surrogate_pair)));
    CHECK(!strict_equal(Value::string(astral_scalar),
                        Value::string(lone_high_surrogate)));
    CHECK(!strict_equal(Value::number(1.0), Value::string("1")));

    const auto first_callable = std::make_shared<TestCallable>();
    const auto second_callable = std::make_shared<TestCallable>();
    const auto first = require_function(heap, first_callable);
    const auto first_alias = first;
    const auto second = require_function(heap, second_callable);
    CHECK(strict_equal(first, first_alias));
    CHECK(first == first_alias);
    CHECK(!strict_equal(first, second));
    CHECK(first != second);

    CHECK(loose_equal(Value::undefined(), Value::null()));
    CHECK(loose_equal(Value::number(42.0), Value::string("42")));
    CHECK(loose_equal(Value::string(""), Value::number(0.0)));
    CHECK(loose_equal(Value::boolean(false), Value::number(0.0)));
    CHECK(loose_equal(Value::boolean(true), Value::string("1")));
    CHECK(!loose_equal(Value::boolean(true), Value::string("not numeric")));
    CHECK(!loose_equal(first, Value::string("function")));
    CHECK(!loose_equal(first, second));
}

void test_relational_comparison() {
    CHECK(relational_less(Value::number(1.0), Value::number(2.0)));
    CHECK(relational_less(Value::string("10"), Value::number(2.0)) == false);
    CHECK(relational_less(Value::string("apple"), Value::string("banana")));
    // UTF-8 byte order would give the opposite result. ECMAScript compares
    // the UTF-16 sequence D800 DC00 with the single code unit E000.
    CHECK(relational_less(Value::string("\xF0\x90\x80\x80"),
                          Value::string("\xEE\x80\x80")));
    CHECK(relational_less(Value::null(), Value::boolean(true)));
    CHECK(relational_less_equal(Value::number(2.0), Value::number(2.0)));
    CHECK(relational_greater(Value::number(3.0), Value::string("2")));
    CHECK(relational_greater_equal(Value::number(3.0), Value::number(3.0)));

    const auto unordered = abstract_relational_less(
        Value::number(std::numeric_limits<double>::quiet_NaN()), Value::number(1.0));
    CHECK(!unordered.has_value());
    CHECK(!relational_less(Value::number(std::numeric_limits<double>::quiet_NaN()),
                           Value::number(1.0)));
    CHECK(!relational_less_equal(Value::number(std::numeric_limits<double>::quiet_NaN()),
                                 Value::number(1.0)));
    CHECK(!relational_greater(Value::number(std::numeric_limits<double>::quiet_NaN()),
                              Value::number(1.0)));
    CHECK(!relational_greater_equal(Value::number(std::numeric_limits<double>::quiet_NaN()),
                                     Value::number(1.0)));
}

void test_heap_object_array_identity_and_value_semantics() {
    const auto heap = Heap::create();
    const auto object = require_allocation(heap->allocate_object());
    const auto object_alias = object;
    const auto second_object = require_allocation(heap->allocate_object());
    const auto array = require_allocation(heap->allocate_array(0));
    const auto foreign_heap = Heap::create();
    const auto foreign_object =
        require_allocation(foreign_heap->allocate_object());

    CHECK(object.kind() == ValueKind::object);
    CHECK(object.is_object());
    CHECK(!object.is_array());
    CHECK(object.is_heap_object());
    CHECK(object.as_object().valid());
    CHECK(object.as_object().kind == ObjectKind::ordinary);
    CHECK(array.kind() == ValueKind::array);
    CHECK(array.is_array());
    CHECK(!array.is_object());
    CHECK(array.is_heap_object());
    CHECK(array.as_object().kind == ObjectKind::array);

    CHECK(to_boolean(object));
    CHECK(to_boolean(array));
    CHECK(type_of(object) == "object");
    CHECK(type_of(array) == "object");
    CHECK(requires_object_to_primitive(object));
    CHECK(requires_object_to_primitive(array));

    CHECK(strict_equal(object, object_alias));
    CHECK(loose_equal(object, object_alias));
    CHECK(object == object_alias);
    CHECK(!strict_equal(object, second_object));
    CHECK(!loose_equal(object, second_object));
    CHECK(object != second_object);
    CHECK(!strict_equal(object, array));
    CHECK(!strict_equal(object, foreign_object));
    CHECK(!loose_equal(object, foreign_object));
    CHECK(object.as_object().heap_id != foreign_object.as_object().heap_id);
}

void test_ordinary_own_property_storage() {
    const auto heap = Heap::create();
    const auto object = require_allocation(heap->allocate_object(4));
    CHECK(heap->allocation_units() == 1U);
    CHECK(heap->intrinsic_object_count() == 3U);
    CHECK(heap->object_count() == 4U);

    const auto missing = heap->get_property(object, "missing");
    CHECK(missing.ok());
    CHECK(!missing.found);
    CHECK(missing.value.is_undefined());

    CHECK(heap->define_property(object, "value", Value::number(1.0)).ok());
    CHECK(heap->allocation_units() == 2U);
    auto value = heap->get_property(object, "value");
    CHECK(require_property(value).as_number() == 1.0);

    CHECK(heap->set_property(object, "value", Value::number(42.0)).ok());
    CHECK(heap->allocation_units() == 2U);
    value = heap->get_property(object, "value");
    CHECK(require_property(value).as_number() == 42.0);

    CHECK(heap->set_property(object, "text", Value::string("kept")).ok());
    CHECK(heap->allocation_units() == 3U);
    CHECK(require_string_property(heap->get_property(object, "text")) == "kept");
    CHECK(heap->object_count() == 4U);

    const std::string astral_scalar = "\xF0\x9F\x98\x80";
    const std::string surrogate_pair =
        "\xED\xA0\xBD\xED\xB8\x80";
    CHECK(heap->set_property(object, astral_scalar, Value::number(1.0)).ok());
    CHECK(heap->allocation_units() == 4U);
    CHECK(require_property(heap->get_property(object, surrogate_pair)).as_number() ==
          1.0);
    CHECK(heap->set_property(object, surrogate_pair, Value::number(2.0)).ok());
    CHECK(heap->allocation_units() == 4U);
    CHECK(require_property(heap->get_property(object, astral_scalar)).as_number() ==
          2.0);

    const auto escaped = heap->anchor(object);
    CHECK(escaped.has_lifetime_anchor());
    CHECK(escaped.has_own_property("value"));
    CHECK(escaped.has_own_property("text"));
    CHECK(!escaped.has_own_property("missing"));
    const auto inspected = escaped.get_own_property("value");
    CHECK(inspected.has_value());
    CHECK(inspected->is_number());
    CHECK(inspected->as_number() == 42.0);
}

void test_array_indices_holes_and_length_growth() {
    const auto heap = Heap::create();
    const auto array = require_allocation(heap->allocate_array(3));
    CHECK(heap->allocation_units() == 4U);
    CHECK(heap->array_length_of(array) == 3U);
    CHECK(!heap->array_has_element(array, 0));
    CHECK(!heap->array_has_element(array, 1));
    CHECK(!heap->array_has_element(array, 2));

    const auto initial_hole = heap->get_property(array, "1");
    CHECK(initial_hole.ok());
    CHECK(!initial_hole.found);
    CHECK(initial_hole.value.is_undefined());

    CHECK(heap->define_array_element(array, 1, Value::undefined()).ok());
    CHECK(heap->array_has_element(array, 1));
    const auto explicit_undefined = heap->get_property(array, "1");
    CHECK(explicit_undefined.ok());
    CHECK(explicit_undefined.found);
    CHECK(explicit_undefined.value.is_undefined());
    CHECK(heap->allocation_units() == 4U);

    CHECK(heap->set_property(array, "0", Value::number(10.0)).ok());
    const auto numeric_zero = heap->to_property_key(Value::number(0.0));
    CHECK(numeric_zero.ok());
    CHECK(numeric_zero.key == "0");
    CHECK(require_property(heap->get_property(array, numeric_zero.key)).as_number() ==
          10.0);

    CHECK(heap->set_property(array, "00", Value::number(99.0)).ok());
    CHECK(require_property(heap->get_property(array, "00")).as_number() == 99.0);
    CHECK(require_property(heap->get_property(array, "0")).as_number() == 10.0);
    CHECK(heap->array_length_of(array) == 3U);

    CHECK(heap->set_property(array, "5", Value::number(7.0)).ok());
    CHECK(heap->array_length_of(array) == 6U);
    CHECK(heap->array_has_element(array, 5));
    CHECK(!heap->array_has_element(array, 3));
    CHECK(!heap->array_has_element(array, 4));
    CHECK(require_property(heap->get_property(array, "5")).as_number() == 7.0);
    CHECK(require_property(heap->get_property(array, "length")).as_number() == 6.0);
    const auto grown_hole = heap->get_property(array, "4");
    CHECK(grown_hole.ok());
    CHECK(!grown_hole.found);
    CHECK(grown_hole.value.is_undefined());

    const auto escaped = heap->anchor(array);
    CHECK(escaped.array_length() == 6U);
    CHECK(escaped.array_has_element(1));
    CHECK(!escaped.array_has_element(4));
    CHECK(escaped.has_own_property("00"));
}

void test_heap_allocation_unit_limits_are_safe() {
    HeapOptions options;
    options.allocation_limit = 3U;
    const auto heap = Heap::create(options);
    const auto object = require_allocation(heap->allocate_object());
    CHECK(heap->set_property(object, "first", Value::number(1.0)).ok());
    CHECK(heap->set_property(object, "second", Value::number(2.0)).ok());
    CHECK(heap->allocation_units() == 3U);

    const auto rejected_property =
        heap->set_property(object, "third", Value::number(3.0));
    CHECK(!rejected_property.ok());
    CHECK(rejected_property.code == HeapErrorCode::allocation_limit);
    CHECK(!rejected_property.message.empty());
    CHECK(!heap->get_property(object, "third").found);
    CHECK(heap->allocation_units() == 3U);

    CHECK(heap->set_property(object, "first", Value::number(10.0)).ok());
    CHECK(require_property(heap->get_property(object, "first")).as_number() ==
          10.0);
    CHECK(heap->allocation_units() == 3U);

    const auto rejected_object = heap->allocate_object();
    CHECK(!rejected_object.ok());
    CHECK(!rejected_object.found);
    CHECK(rejected_object.value.is_undefined());
    CHECK(rejected_object.error.code == HeapErrorCode::allocation_limit);
    CHECK(heap->object_count() == 4U);

    HeapOptions array_options;
    array_options.allocation_limit = 4U;
    const auto array_heap = Heap::create(array_options);
    const auto array = require_allocation(array_heap->allocate_array(2));
    CHECK(array_heap->allocation_units() == 3U);
    CHECK(array_heap->define_array_element(array, 2, Value::number(2.0)).ok());
    CHECK(array_heap->allocation_units() == 4U);
    CHECK(array_heap->array_length_of(array) == 3U);
    const auto rejected_growth =
        array_heap->define_array_element(array, 4, Value::number(4.0));
    CHECK(!rejected_growth.ok());
    CHECK(rejected_growth.code == HeapErrorCode::allocation_limit);
    CHECK(array_heap->array_length_of(array) == 3U);
    CHECK(!array_heap->array_has_element(array, 4));
}

void test_error_object_emergency_reserve_and_properties() {
    HeapOptions options;
    options.allocation_limit = 0U;
    options.emergency_error_object_limit = 1U;
    const auto heap = Heap::create(options);
    CHECK(heap->intrinsic_object_count() == 3U);
    CHECK(heap->object_count() == 3U);
    CHECK(heap->allocation_units() == 0U);

    const auto rejected_normal = heap->allocate_object();
    CHECK(!rejected_normal.ok());
    CHECK(rejected_normal.error.code == HeapErrorCode::allocation_limit);

    const auto allocated = heap->allocate_error_object(
        "TypeError", "cannot read property", "at fault (error.ts:1:1)");
    const auto error = require_allocation(allocated);
    CHECK(error.is_object());
    CHECK(heap->object_count() == 4U);
    CHECK(heap->allocation_units() == 0U);
    CHECK(require_string_property(heap->get_property(error, "name")) ==
          "TypeError");
    CHECK(require_string_property(heap->get_property(error, "message")) ==
          "cannot read property");
    CHECK(require_string_property(heap->get_property(error, "stack")) ==
          "at fault (error.ts:1:1)");

    const auto escaped = heap->anchor(error);
    CHECK(escaped.has_own_property("name"));
    CHECK(escaped.has_own_property("message"));
    CHECK(escaped.has_own_property("stack"));

    const auto exhausted =
        heap->allocate_error_object("ReferenceError", "missing", "stack");
    CHECK(!exhausted.ok());
    CHECK(!exhausted.found);
    CHECK(exhausted.value.is_undefined());
    CHECK(exhausted.error.code == HeapErrorCode::emergency_error_limit);
    CHECK(!exhausted.error.message.empty());
}

void test_escaped_anchored_graph_survives_local_heap_reset() {
    Value escaped = Value::undefined();
    std::weak_ptr<Heap> weak_heap;
    {
        const auto heap = Heap::create();
        const auto parent = require_allocation(heap->allocate_object());
        const auto child = require_allocation(heap->allocate_object());
        CHECK(heap->set_property(child, "answer", Value::number(42.0)).ok());
        CHECK(heap->set_property(parent, "child", child).ok());
        escaped = heap->anchor(parent);
        weak_heap = heap;
    }

    CHECK(!weak_heap.expired());
    CHECK(escaped.has_lifetime_anchor());
    CHECK(escaped.has_own_property("child"));
    {
        const auto nested = escaped.get_own_property("child");
        CHECK(nested.has_value());
        CHECK(nested->is_object());
        CHECK(nested->has_lifetime_anchor());
        const auto answer = nested->get_own_property("answer");
        CHECK(answer.has_value());
        CHECK(answer->is_number());
        CHECK(answer->as_number() == 42.0);
    }
    CHECK(!weak_heap.expired());
    escaped = Value::undefined();
    CHECK(weak_heap.expired());
}

void test_object_cycles_do_not_retain_execution_heap() {
    Value escaped = Value::undefined();
    std::weak_ptr<Heap> weak_heap;
    {
        const auto heap = Heap::create();
        const auto first = require_allocation(heap->allocate_object());
        const auto second = require_allocation(heap->allocate_object());
        CHECK(heap->set_property(first, "peer", second).ok());
        CHECK(heap->set_property(second, "peer", first).ok());
        escaped = heap->anchor(first);
        weak_heap = heap;
    }

    CHECK(!weak_heap.expired());
    escaped = Value::undefined();
    CHECK(weak_heap.expired());
}

void test_intrinsic_roots_and_default_prototype_links() {
    const auto heap = Heap::create();
    CHECK(heap->intrinsic_object_count() == 3U);
    CHECK(heap->object_count() == 3U);
    CHECK(heap->allocation_units() == 0U);

    const auto object_prototype = heap->object_prototype();
    const auto array_prototype = heap->array_prototype();
    const auto function_prototype = heap->function_prototype();
    CHECK(object_prototype.is_object());
    CHECK(array_prototype.is_object());
    CHECK(function_prototype.is_object());
    CHECK(object_prototype != array_prototype);
    CHECK(object_prototype != function_prototype);
    CHECK(array_prototype != function_prototype);

    const auto foreign_heap = Heap::create();
    CHECK(foreign_heap->object_prototype() != object_prototype);
    CHECK(foreign_heap->array_prototype() != array_prototype);
    CHECK(foreign_heap->function_prototype() != function_prototype);
    CHECK(!heap->owns(foreign_heap->object_prototype()));

    const auto object_root = heap->internal_prototype_of(object_prototype);
    CHECK(object_root.ok());
    CHECK(!object_root.found);
    CHECK(require_property(heap->internal_prototype_of(array_prototype)) ==
          object_prototype);
    CHECK(require_property(heap->internal_prototype_of(function_prototype)) ==
          object_prototype);

    const auto object = require_allocation(heap->allocate_object());
    const auto array = require_allocation(heap->allocate_array(0U));
    const auto function = require_function(heap);
    const auto error_object = require_allocation(
        heap->allocate_error_object("TypeError", "message", "stack"));
    CHECK(require_property(heap->internal_prototype_of(object)) ==
          object_prototype);
    CHECK(require_property(heap->internal_prototype_of(array)) ==
          array_prototype);
    CHECK(require_property(heap->internal_prototype_of(function)) ==
          function_prototype);
    CHECK(require_property(heap->internal_prototype_of(error_object)) ==
          object_prototype);

    CHECK(heap->set_property(object_prototype, "rootValue",
                             Value::number(17.0)).ok());
    for (const auto& value : {object, array, function, error_object}) {
        const auto inherited = heap->get_property(value, "rootValue");
        CHECK(require_property(inherited).as_number() == 17.0);
        CHECK(!heap->get_own_property(value, "rootValue").found);
    }
}

void test_function_object_identity_properties_and_atomic_allocation() {
    {
        HeapOptions options;
        options.allocation_limit = 3U;
        const auto heap = Heap::create(options);
        const auto rejected =
            heap->allocate_function(std::make_shared<TestCallable>());
        CHECK(!rejected.ok());
        CHECK(rejected.error.code == HeapErrorCode::allocation_limit);
        CHECK(heap->allocation_units() == 0U);
        CHECK(heap->object_count() == 3U);
    }
    {
        HeapOptions options;
        options.allocation_limit = 4U;
        const auto heap = Heap::create(options);
        const auto function = require_function(heap);
        CHECK(heap->allocation_units() == 4U);
        CHECK(heap->object_count() == 5U);
        const auto prototype = require_property(
            heap->get_own_property(function, "prototype"));
        CHECK(prototype.is_object());
        CHECK(require_property(
                  heap->get_own_property(prototype, "constructor")) == function);
        const auto rejected = heap->allocate_object();
        CHECK(!rejected.ok());
        CHECK(heap->allocation_units() == 4U);
        CHECK(heap->object_count() == 5U);
    }
    {
        HeapOptions options;
        options.allocation_limit = 4U;
        const auto heap = Heap::create(options);
        static_cast<void>(require_allocation(heap->allocate_object()));
        const auto count_before = heap->object_count();
        const auto units_before = heap->allocation_units();
        const auto rejected =
            heap->allocate_function(std::make_shared<TestCallable>());
        CHECK(!rejected.ok());
        CHECK(heap->object_count() == count_before);
        CHECK(heap->allocation_units() == units_before);
    }

    const auto heap = Heap::create();
    const auto first_payload = std::make_shared<TestCallable>();
    const auto first = require_function(heap, first_payload);
    const auto first_alias = first;
    // The callable slot is an implementation payload, not a second language
    // identity: two creation events remain distinct even when a test payload
    // is deliberately reused.
    const auto second = require_function(heap, first_payload);
    CHECK(first == first_alias);
    CHECK(first != second);
    CHECK(strict_equal(first, first_alias));
    CHECK(!strict_equal(first, second));
    CHECK(type_of(first) == "function");
    CHECK(to_boolean(first));
    CHECK(first.is_heap_object());
    CHECK(!first.is_object());
    CHECK(!first.is_array());
    CHECK(heap->callable_of(first) == first_payload);
    CHECK(heap->callable_of(second) == first_payload);
    CHECK(heap->is_constructable(first));
    CHECK(!heap->callable_of(heap->object_prototype()));
    CHECK(!heap->is_constructable(heap->object_prototype()));

    CHECK(heap->set_property(first, "value", Value::number(42.0)).ok());
    CHECK(require_property(heap->get_property(first, "value")).as_number() ==
          42.0);
    CHECK(heap->get_own_property(first, "value").found);
    CHECK(!heap->get_own_property(second, "value").found);
    CHECK(!heap->get_own_property(first, "name").found);
    CHECK(!heap->get_own_property(first, "length").found);
    CHECK(heap->to_property_key(first).error.code ==
          HeapErrorCode::unsupported_property_key);

    const auto prototype =
        require_property(heap->get_own_property(first, "prototype"));
    CHECK(require_property(heap->internal_prototype_of(prototype)) ==
          heap->object_prototype());
    CHECK(require_property(heap->get_own_property(prototype, "constructor")) ==
          first);
    CHECK(heap->set_property(first, "prototype", Value::number(1.0)).ok());
    CHECK(require_property(heap->get_own_property(first, "prototype")).as_number() ==
          1.0);
}

void test_function_flavors_class_method_home_and_shapes() {
    {
        HeapOptions options;
        options.allocation_limit = 3U;
        const auto heap = Heap::create(options);
        const auto rejected = heap->allocate_class_constructor(
            std::make_shared<TestCallable>());
        CHECK(!rejected.ok());
        CHECK(rejected.error.code == HeapErrorCode::allocation_limit);
        CHECK(heap->allocation_units() == 0U);
        CHECK(heap->object_count() == heap->intrinsic_object_count());
    }

    const auto heap = Heap::create();
    const auto ordinary = require_function(heap);
    const auto class_result = heap->allocate_class_constructor(
        std::make_shared<TestCallable>());
    CHECK(class_result.ok());
    const auto class_constructor = class_result.value;
    const auto class_prototype = require_property(
        heap->get_own_property(class_constructor, "prototype"));

    CHECK(HeapTestAccess::function_flavor(*heap, ordinary) ==
          FunctionFlavor::ordinary_constructor);
    CHECK(HeapTestAccess::function_flavor(*heap, class_constructor) ==
          FunctionFlavor::class_constructor);
    CHECK(HeapTestAccess::creates_initial_prototype(*heap, ordinary) == true);
    CHECK(HeapTestAccess::creates_initial_prototype(*heap, class_constructor) ==
          true);
    CHECK(!HeapTestAccess::home_object(*heap, ordinary).has_value());
    CHECK(HeapTestAccess::home_object(*heap, class_constructor) ==
          class_prototype);
    CHECK(!heap->is_class_constructor(ordinary));
    CHECK(heap->is_class_constructor(class_constructor));
    CHECK(heap->is_constructable(ordinary));
    CHECK(heap->is_constructable(class_constructor));
    CHECK(require_property(heap->internal_prototype_of(class_constructor)) ==
          heap->function_prototype());
    CHECK(require_property(heap->internal_prototype_of(class_prototype)) ==
          heap->object_prototype());
    CHECK(require_property(
              heap->get_own_property(class_prototype, "constructor")) ==
          class_constructor);
    CHECK(HeapTestAccess::own_property_writable(
              *heap, ordinary, "prototype") == true);
    CHECK(HeapTestAccess::own_property_writable(
              *heap, class_constructor, "prototype") == false);
    CHECK(HeapTestAccess::own_property_writable(
              *heap, class_prototype, "constructor") == true);

    const auto method_payload = std::make_shared<TestCallable>();
    const auto method_result = heap->allocate_method(
        method_payload, class_prototype);
    CHECK(method_result.ok());
    const auto method = method_result.value;
    CHECK(method.is_function());
    CHECK(type_of(method) == "function");
    CHECK(to_boolean(method));
    CHECK(HeapTestAccess::function_flavor(*heap, method) ==
          FunctionFlavor::method);
    CHECK(HeapTestAccess::creates_initial_prototype(*heap, method) == false);
    CHECK(HeapTestAccess::home_object(*heap, method) == class_prototype);
    CHECK(!heap->is_class_constructor(method));
    CHECK(!heap->is_constructable(method));
    CHECK(!heap->get_own_property(method, "prototype").found);
    CHECK(require_property(heap->internal_prototype_of(method)) ==
          heap->function_prototype());
    CHECK(heap->callable_of(method) == method_payload);
    CHECK(heap->set_property(method, "value", Value::number(42.0)).ok());
    CHECK(require_property(heap->get_own_property(method, "value")).as_number() ==
          42.0);

    const auto units_before_invalid = heap->allocation_units();
    const auto objects_before_invalid = heap->object_count();
    const auto primitive_home = heap->allocate_method(
        std::make_shared<TestCallable>(), Value::number(1.0));
    CHECK(!primitive_home.ok());
    CHECK(primitive_home.error.code == HeapErrorCode::invalid_home_object);
    CHECK(heap->allocation_units() == units_before_invalid);
    CHECK(heap->object_count() == objects_before_invalid);

    const auto foreign_heap = Heap::create();
    const auto foreign_home = require_allocation(foreign_heap->allocate_object());
    const auto rejected_foreign = heap->allocate_method(
        std::make_shared<TestCallable>(), foreign_home);
    CHECK(!rejected_foreign.ok());
    CHECK(rejected_foreign.error.code == HeapErrorCode::invalid_handle);
    CHECK(heap->allocation_units() == units_before_invalid);
    CHECK(heap->object_count() == objects_before_invalid);
}

void test_derived_class_layout_constructor_kinds_and_validation() {
    {
        HeapOptions options;
        options.allocation_limit = 7U;
        const auto heap = Heap::create(options);
        const auto base = heap->allocate_class_constructor(
            std::make_shared<TestCallable>());
        CHECK(base.ok());
        CHECK(heap->allocation_units() == 4U);
        const auto objects_before = heap->object_count();
        const auto rejected = heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), base.value);
        CHECK(!rejected.ok());
        CHECK(rejected.error.code == HeapErrorCode::allocation_limit);
        CHECK(heap->allocation_units() == 4U);
        CHECK(heap->object_count() == objects_before);
    }
    {
        HeapOptions options;
        options.allocation_limit = 8U;
        const auto heap = Heap::create(options);
        const auto base = require_allocation(heap->allocate_class_constructor(
            std::make_shared<TestCallable>()));
        const auto derived = require_allocation(
            heap->allocate_derived_class_constructor(
                std::make_shared<TestCallable>(), base));
        CHECK(heap->allocation_units() == 8U);
        CHECK(heap->object_count() == heap->intrinsic_object_count() + 4U);
        CHECK(heap->constructor_kind_of(derived) == ConstructorKind::derived);
    }
    {
        HeapOptions options;
        options.allocation_limit = 3U;
        const auto heap = Heap::create(options);
        const auto rejected = heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), Value::null());
        CHECK(!rejected.ok());
        CHECK(rejected.error.code == HeapErrorCode::allocation_limit);
        CHECK(heap->allocation_units() == 0U);
        CHECK(heap->object_count() == heap->intrinsic_object_count());
    }

    const auto heap = Heap::create();
    const auto ordinary = require_function(heap);
    const auto base = require_allocation(heap->allocate_class_constructor(
        std::make_shared<TestCallable>()));
    const auto base_prototype = require_property(
        heap->get_own_property(base, "prototype"));
    const auto derived = require_allocation(
        heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), base));
    const auto derived_prototype = require_property(
        heap->get_own_property(derived, "prototype"));

    CHECK(heap->constructor_kind_of(ordinary) == ConstructorKind::base);
    CHECK(heap->constructor_kind_of(base) == ConstructorKind::base);
    CHECK(heap->constructor_kind_of(derived) == ConstructorKind::derived);
    CHECK(HeapTestAccess::constructor_kind(*heap, derived) ==
          ConstructorKind::derived);
    CHECK(require_property(heap->internal_prototype_of(derived)) == base);
    CHECK(require_property(heap->internal_prototype_of(derived_prototype)) ==
          base_prototype);
    CHECK(require_property(heap->constructor_parent_of(derived)) == base);
    CHECK(require_property(HeapTestAccess::constructor_parent(*heap, derived)) ==
          base);
    CHECK(require_property(heap->home_object_of(derived)) == derived_prototype);
    CHECK(require_property(
              heap->get_own_property(derived_prototype, "constructor")) ==
          derived);
    CHECK(HeapTestAccess::own_property_writable(
              *heap, derived, "prototype") == false);
    CHECK(HeapTestAccess::own_property_writable(
              *heap, derived_prototype, "constructor") == true);
    CHECK(heap->is_class_constructor(derived));
    CHECK(heap->is_constructable(derived));

    CHECK(heap->define_property(base, "staticValue", Value::number(17.0)).ok());
    CHECK(require_property(heap->get_property(derived, "staticValue")).as_number() ==
          17.0);
    CHECK(!heap->get_own_property(derived, "staticValue").found);
    CHECK(heap->define_property(base_prototype, "instanceValue",
                                Value::number(25.0)).ok());
    const auto instance = require_allocation(
        heap->allocate_object_with_prototype(derived_prototype));
    CHECK(require_property(heap->get_property(instance, "instanceValue")).as_number() ==
          25.0);
    CHECK(heap->instance_of(instance, derived).value);
    CHECK(heap->instance_of(instance, base).value);

    const auto second_level = require_allocation(
        heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), derived));
    const auto second_prototype = require_property(
        heap->get_own_property(second_level, "prototype"));
    const auto second_instance = require_allocation(
        heap->allocate_object_with_prototype(second_prototype));
    CHECK(require_property(heap->internal_prototype_of(second_level)) == derived);
    CHECK(require_property(heap->internal_prototype_of(second_prototype)) ==
          derived_prototype);
    CHECK(heap->instance_of(second_instance, second_level).value);
    CHECK(heap->instance_of(second_instance, derived).value);
    CHECK(heap->instance_of(second_instance, base).value);

    CHECK(heap->set_property(base_prototype, "constructor",
                             Value::number(1.0)).ok());
    CHECK(require_property(heap->constructor_parent_of(derived)) == base);

    const auto null_derived = require_allocation(
        heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), Value::null()));
    const auto null_prototype = require_property(
        heap->get_own_property(null_derived, "prototype"));
    CHECK(heap->constructor_kind_of(null_derived) == ConstructorKind::derived);
    CHECK(require_property(heap->internal_prototype_of(null_derived)) ==
          heap->function_prototype());
    const auto null_prototype_parent =
        heap->internal_prototype_of(null_prototype);
    CHECK(null_prototype_parent.ok());
    CHECK(!null_prototype_parent.found);
    const auto null_constructor_parent =
        heap->constructor_parent_of(null_derived);
    CHECK(null_constructor_parent.ok());
    CHECK(!null_constructor_parent.found);
    CHECK(require_property(heap->home_object_of(null_derived)) == null_prototype);
    const auto null_instance = require_allocation(
        heap->allocate_object_with_prototype(null_prototype));
    CHECK(heap->instance_of(null_instance, null_derived).value);

    const auto ordinary_parent = require_function(heap);
    const auto ordinary_parent_prototype = require_property(
        heap->get_own_property(ordinary_parent, "prototype"));
    const auto ordinary_derived = require_allocation(
        heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(), ordinary_parent));
    const auto ordinary_derived_prototype = require_property(
        heap->get_own_property(ordinary_derived, "prototype"));
    CHECK(require_property(heap->internal_prototype_of(ordinary_derived)) ==
          ordinary_parent);
    CHECK(require_property(
              heap->internal_prototype_of(ordinary_derived_prototype)) ==
          ordinary_parent_prototype);

    const auto null_prototype_parent_function = require_function(heap);
    CHECK(heap->set_property(null_prototype_parent_function, "prototype",
                             Value::null()).ok());
    const auto null_prototype_child = require_allocation(
        heap->allocate_derived_class_constructor(
            std::make_shared<TestCallable>(),
            null_prototype_parent_function));
    const auto null_prototype_child_object = require_property(
        heap->get_own_property(null_prototype_child, "prototype"));
    CHECK(require_property(heap->internal_prototype_of(null_prototype_child)) ==
          null_prototype_parent_function);
    CHECK(!heap->internal_prototype_of(null_prototype_child_object).found);

    const auto method_home = require_allocation(heap->allocate_object());
    const auto method = require_allocation(heap->allocate_method(
        std::make_shared<TestCallable>(), method_home));
    CHECK(heap->constructor_kind_of(method) == ConstructorKind::none);
    const auto non_constructable = heap->allocate_derived_class_constructor(
        std::make_shared<TestCallable>(), method);
    CHECK(!non_constructable.ok());
    CHECK(non_constructable.error.code == HeapErrorCode::non_constructable);
    const auto primitive = heap->allocate_derived_class_constructor(
        std::make_shared<TestCallable>(), Value::number(1.0));
    CHECK(!primitive.ok());
    CHECK(primitive.error.code == HeapErrorCode::non_constructable);
    const auto plain = require_allocation(heap->allocate_object());
    const auto plain_result = heap->allocate_derived_class_constructor(
        std::make_shared<TestCallable>(), plain);
    CHECK(!plain_result.ok());
    CHECK(plain_result.error.code == HeapErrorCode::non_constructable);

    const auto invalid_prototype_parent = require_function(heap);
    CHECK(heap->set_property(invalid_prototype_parent, "prototype",
                             Value::number(1.0)).ok());
    const auto units_before_invalid = heap->allocation_units();
    const auto objects_before_invalid = heap->object_count();
    const auto invalid_prototype = heap->allocate_derived_class_constructor(
        std::make_shared<TestCallable>(), invalid_prototype_parent);
    CHECK(!invalid_prototype.ok());
    CHECK(invalid_prototype.error.code == HeapErrorCode::invalid_prototype);
    CHECK(heap->allocation_units() == units_before_invalid);
    CHECK(heap->object_count() == objects_before_invalid);

    const auto foreign_heap = Heap::create();
    const auto foreign_parent = require_function(foreign_heap);
    const auto foreign = heap->allocate_derived_class_constructor(
        std::make_shared<TestCallable>(), foreign_parent);
    CHECK(!foreign.ok());
    CHECK(foreign.error.code == HeapErrorCode::invalid_handle);

    const auto base_parent_query = heap->constructor_parent_of(base);
    CHECK(!base_parent_query.ok());
    CHECK(base_parent_query.error.code == HeapErrorCode::invalid_handle);
    const auto ordinary_home = heap->home_object_of(ordinary);
    CHECK(ordinary_home.ok());
    CHECK(!ordinary_home.found);
}

void test_receiver_aware_get_and_set_for_super_semantics() {
    const auto heap = Heap::create();
    const auto base = require_allocation(heap->allocate_object());
    CHECK(heap->define_property(base, "open", Value::number(2.0), true).ok());
    CHECK(heap->define_property(base, "locked", Value::number(1.0), false).ok());
    CHECK(heap->define_property(base, "receiverLocked", Value::number(3.0),
                                true).ok());

    const auto receiver = require_allocation(
        heap->allocate_object_with_prototype(base));
    CHECK(heap->define_property(receiver, "locked", Value::number(7.0), true).ok());
    CHECK(heap->define_property(receiver, "receiverLocked", Value::number(8.0),
                                false).ok());

    const auto super_read =
        heap->get_property_with_receiver(base, "open", receiver);
    CHECK(require_property(super_read).as_number() == 2.0);
    CHECK(require_property(
              heap->get_property_with_receiver(base, "open",
                                               Value::undefined())).as_number() ==
          2.0);

    CHECK(heap->set_property_with_receiver(
              base, "open", receiver, Value::number(42.0)).ok());
    CHECK(require_property(heap->get_own_property(receiver, "open")).as_number() ==
          42.0);
    CHECK(require_property(heap->get_own_property(base, "open")).as_number() ==
          2.0);
    CHECK(heap->set_property_with_receiver(
              base, "missing", receiver, Value::number(11.0)).ok());
    CHECK(require_property(
              heap->get_own_property(receiver, "missing")).as_number() == 11.0);
    CHECK(!heap->get_own_property(base, "missing").found);

    const auto inherited_locked = heap->set_property_with_receiver(
        base, "locked", receiver, Value::number(99.0));
    CHECK(!inherited_locked.ok());
    CHECK(inherited_locked.code == HeapErrorCode::non_writable_property);
    CHECK(require_property(
              heap->get_own_property(receiver, "locked")).as_number() == 7.0);
    CHECK(require_property(heap->get_own_property(base, "locked")).as_number() ==
          1.0);

    const auto receiver_locked = heap->set_property_with_receiver(
        base, "receiverLocked", receiver, Value::number(99.0));
    CHECK(!receiver_locked.ok());
    CHECK(receiver_locked.code == HeapErrorCode::non_writable_property);
    CHECK(require_property(
              heap->get_own_property(receiver, "receiverLocked")).as_number() ==
          8.0);

    const auto array_receiver = require_allocation(heap->allocate_array(0U));
    const auto length = heap->set_property_with_receiver(
        base, "length", array_receiver, Value::number(1.0));
    CHECK(!length.ok());
    CHECK(length.code == HeapErrorCode::read_only_array_length);
    CHECK(heap->array_length_of(array_receiver) == 0U);

    const auto primitive_receiver = heap->set_property_with_receiver(
        base, "value", Value::undefined(), Value::number(1.0));
    CHECK(!primitive_receiver.ok());
    CHECK(primitive_receiver.code == HeapErrorCode::non_object_base);
    const auto primitive_base = heap->set_property_with_receiver(
        Value::null(), "value", receiver, Value::number(1.0));
    CHECK(!primitive_base.ok());
    CHECK(primitive_base.code == HeapErrorCode::non_object_base);

    const auto foreign_heap = Heap::create();
    const auto foreign_receiver = require_allocation(foreign_heap->allocate_object());
    const auto foreign_read =
        heap->get_property_with_receiver(base, "open", foreign_receiver);
    CHECK(!foreign_read.ok());
    CHECK(foreign_read.error.code == HeapErrorCode::invalid_handle);
    const auto foreign_write = heap->set_property_with_receiver(
        base, "open", foreign_receiver, Value::number(1.0));
    CHECK(!foreign_write.ok());
    CHECK(foreign_write.code == HeapErrorCode::invalid_handle);
    const auto foreign_value = require_allocation(foreign_heap->allocate_object());
    const auto foreign_store = heap->set_property_with_receiver(
        base, "open", receiver, foreign_value);
    CHECK(!foreign_store.ok());
    CHECK(foreign_store.code == HeapErrorCode::invalid_handle);
}

void test_derived_graph_escaped_lifetime_is_handle_only() {
    Value escaped = Value::undefined();
    std::weak_ptr<Heap> weak_heap;
    std::weak_ptr<TestCallable> weak_base_payload;
    std::weak_ptr<TestCallable> weak_derived_payload;
    std::weak_ptr<TestCallable> weak_method_payload;
    {
        const auto heap = Heap::create();
        const auto base_payload = std::make_shared<TestCallable>();
        const auto base = require_allocation(
            heap->allocate_class_constructor(base_payload));
        const auto derived_payload = std::make_shared<TestCallable>();
        const auto derived = require_allocation(
            heap->allocate_derived_class_constructor(derived_payload, base));
        const auto prototype = require_property(
            heap->get_own_property(derived, "prototype"));
        const auto method_payload = std::make_shared<TestCallable>();
        const auto method = require_allocation(
            heap->allocate_method(method_payload, prototype));
        CHECK(heap->define_property(prototype, "read", method).ok());
        const auto instance = require_allocation(
            heap->allocate_object_with_prototype(prototype));
        CHECK(heap->define_property(instance, "derived", derived).ok());
        CHECK(heap->define_property(instance, "method", method).ok());
        escaped = heap->anchor(instance);
        weak_heap = heap;
        weak_base_payload = base_payload;
        weak_derived_payload = derived_payload;
        weak_method_payload = method_payload;
    }

    CHECK(!weak_heap.expired());
    CHECK(!weak_base_payload.expired());
    CHECK(!weak_derived_payload.expired());
    CHECK(!weak_method_payload.expired());
    CHECK(escaped.has_lifetime_anchor());
    {
        const auto retained_heap = weak_heap.lock();
        CHECK(retained_heap);
        const auto derived = escaped.get_own_property("derived");
        const auto method = escaped.get_own_property("method");
        CHECK(derived.has_value() && derived->is_function());
        CHECK(method.has_value() && method->is_function());
        CHECK(derived->has_lifetime_anchor());
        CHECK(method->has_lifetime_anchor());
        const auto parent = retained_heap->constructor_parent_of(*derived);
        CHECK(parent.ok() && parent.found && parent.value.is_function());
        const auto home = retained_heap->home_object_of(*method);
        CHECK(home.ok() && home.found && home.value.is_object());
        CHECK(require_property(
                  retained_heap->get_own_property(home.value, "read")) ==
              *method);
    }
    escaped = Value::undefined();
    CHECK(weak_heap.expired());
    CHECK(weak_base_payload.expired());
    CHECK(weak_derived_payload.expired());
    CHECK(weak_method_payload.expired());
}

void test_define_and_set_writable_property_boundary() {
    const auto heap = Heap::create();
    const auto prototype = require_allocation(heap->allocate_object());
    CHECK(heap->define_property(prototype, "locked", Value::number(1.0),
                                false).ok());
    CHECK(heap->define_property(prototype, "open", Value::number(2.0),
                                true).ok());
    CHECK(HeapTestAccess::own_property_writable(*heap, prototype, "locked") ==
          false);
    CHECK(HeapTestAccess::own_property_writable(*heap, prototype, "open") ==
          true);

    const auto receiver = require_allocation(
        heap->allocate_object_with_prototype(prototype));
    const auto inherited_rejection =
        heap->set_property(receiver, "locked", Value::number(3.0));
    CHECK(!inherited_rejection.ok());
    CHECK(inherited_rejection.code == HeapErrorCode::non_writable_property);
    CHECK(!heap->get_own_property(receiver, "locked").found);
    CHECK(require_property(heap->get_property(receiver, "locked")).as_number() ==
          1.0);

    CHECK(heap->set_property(receiver, "open", Value::number(4.0)).ok());
    CHECK(require_property(heap->get_own_property(receiver, "open")).as_number() ==
          4.0);
    CHECK(require_property(heap->get_own_property(prototype, "open")).as_number() ==
          2.0);
    CHECK(HeapTestAccess::own_property_writable(*heap, receiver, "open") == true);

    // DefineOwnDataProperty ignores an inherited non-writable property and
    // creates a fresh own data property on the literal/class receiver.
    CHECK(heap->define_property(receiver, "locked", Value::number(5.0)).ok());
    CHECK(heap->set_property(receiver, "locked", Value::number(6.0)).ok());
    CHECK(require_property(heap->get_own_property(receiver, "locked")).as_number() ==
          6.0);
    CHECK(require_property(heap->get_own_property(prototype, "locked")).as_number() ==
          1.0);

    const auto fixed = require_allocation(heap->allocate_object());
    CHECK(heap->define_property(fixed, "value", Value::number(7.0), false).ok());
    const auto own_rejection =
        heap->set_property(fixed, "value", Value::number(8.0));
    CHECK(!own_rejection.ok());
    CHECK(own_rejection.code == HeapErrorCode::non_writable_property);
    const auto redefine_rejection =
        heap->define_property(fixed, "value", Value::number(9.0));
    CHECK(!redefine_rejection.ok());
    CHECK(redefine_rejection.code == HeapErrorCode::non_writable_property);
    CHECK(require_property(heap->get_own_property(fixed, "value")).as_number() ==
          7.0);

    const auto ordinary = require_function(heap);
    const auto replacement = require_allocation(heap->allocate_object());
    CHECK(heap->set_property(ordinary, "prototype", replacement).ok());
    CHECK(require_property(heap->get_own_property(ordinary, "prototype")) ==
          replacement);

    const auto class_result = heap->allocate_class_constructor(
        std::make_shared<TestCallable>());
    CHECK(class_result.ok());
    const auto class_constructor = class_result.value;
    const auto class_prototype = require_property(
        heap->get_own_property(class_constructor, "prototype"));
    const auto class_replacement = require_allocation(heap->allocate_object());
    const auto class_rejection = heap->set_property(
        class_constructor, "prototype", class_replacement);
    CHECK(!class_rejection.ok());
    CHECK(class_rejection.code == HeapErrorCode::non_writable_property);
    CHECK(require_property(
              heap->get_own_property(class_constructor, "prototype")) ==
          class_prototype);
    CHECK(heap->set_property(class_prototype, "constructor",
                             Value::number(42.0)).ok());
    CHECK(require_property(
              heap->get_own_property(class_prototype, "constructor")).as_number() ==
          42.0);

    CHECK(heap->define_property(heap->array_prototype(), "0",
                                Value::number(11.0), false).ok());
    const auto array = require_allocation(heap->allocate_array(1U));
    CHECK(HeapTestAccess::own_property_writable(*heap, array, "length") == false);
    CHECK(!heap->array_has_element(array, 0U));
    const auto inherited_index_rejection =
        heap->set_property(array, "0", Value::number(12.0));
    CHECK(!inherited_index_rejection.ok());
    CHECK(inherited_index_rejection.code ==
          HeapErrorCode::non_writable_property);
    CHECK(!heap->array_has_element(array, 0U));
    CHECK(require_property(heap->get_property(array, "0")).as_number() == 11.0);
    const auto length_rejection =
        heap->set_property(array, "length", Value::number(0.0));
    CHECK(!length_rejection.ok());
    CHECK(length_rejection.code == HeapErrorCode::read_only_array_length);
}

void test_class_method_allocation_stages_and_escaped_graph() {
    {
        HeapOptions options;
        options.allocation_limit = 4U;
        const auto heap = Heap::create(options);
        const auto class_result = heap->allocate_class_constructor(
            std::make_shared<TestCallable>());
        CHECK(class_result.ok());
        const auto prototype = require_property(
            heap->get_own_property(class_result.value, "prototype"));
        const auto objects_before = heap->object_count();
        const auto rejected = heap->allocate_method(
            std::make_shared<TestCallable>(), prototype);
        CHECK(!rejected.ok());
        CHECK(rejected.error.code == HeapErrorCode::allocation_limit);
        CHECK(heap->allocation_units() == 4U);
        CHECK(heap->object_count() == objects_before);
    }
    {
        HeapOptions options;
        options.allocation_limit = 5U;
        const auto heap = Heap::create(options);
        const auto class_result = heap->allocate_class_constructor(
            std::make_shared<TestCallable>());
        CHECK(class_result.ok());
        const auto prototype = require_property(
            heap->get_own_property(class_result.value, "prototype"));
        const auto method = heap->allocate_method(
            std::make_shared<TestCallable>(), prototype);
        CHECK(method.ok());
        CHECK(heap->allocation_units() == 5U);
        const auto rejected_install =
            heap->define_property(prototype, "read", method.value);
        CHECK(!rejected_install.ok());
        CHECK(rejected_install.code == HeapErrorCode::allocation_limit);
        CHECK(!heap->get_own_property(prototype, "read").found);
        CHECK(heap->allocation_units() == 5U);
    }
    {
        HeapOptions options;
        options.allocation_limit = 6U;
        const auto heap = Heap::create(options);
        const auto class_result = heap->allocate_class_constructor(
            std::make_shared<TestCallable>());
        CHECK(class_result.ok());
        const auto prototype = require_property(
            heap->get_own_property(class_result.value, "prototype"));
        const auto method = heap->allocate_method(
            std::make_shared<TestCallable>(), prototype);
        CHECK(method.ok());
        CHECK(heap->define_property(prototype, "read", method.value).ok());
        CHECK(heap->allocation_units() == 6U);
        const auto rejected_instance =
            heap->allocate_object_with_prototype(prototype);
        CHECK(!rejected_instance.ok());
        CHECK(rejected_instance.error.code == HeapErrorCode::allocation_limit);
    }

    Value escaped_method = Value::undefined();
    std::weak_ptr<Heap> weak_heap;
    std::weak_ptr<TestCallable> weak_class_payload;
    std::weak_ptr<TestCallable> weak_method_payload;
    {
        const auto heap = Heap::create();
        const auto class_payload = std::make_shared<TestCallable>();
        const auto class_result = heap->allocate_class_constructor(class_payload);
        CHECK(class_result.ok());
        const auto prototype = require_property(
            heap->get_own_property(class_result.value, "prototype"));
        const auto method_payload = std::make_shared<TestCallable>();
        const auto method = heap->allocate_method(method_payload, prototype);
        CHECK(method.ok());
        CHECK(heap->define_property(prototype, "read", method.value).ok());
        escaped_method = heap->anchor(method.value);
        weak_heap = heap;
        weak_class_payload = class_payload;
        weak_method_payload = method_payload;
    }
    CHECK(!weak_heap.expired());
    CHECK(!weak_class_payload.expired());
    CHECK(!weak_method_payload.expired());
    CHECK(escaped_method.is_function());
    CHECK(escaped_method.has_lifetime_anchor());
    {
        const auto retained_heap = weak_heap.lock();
        CHECK(retained_heap);
        const auto home = HeapTestAccess::home_object(
            *retained_heap, escaped_method);
        CHECK(home.has_value());
        CHECK(home->is_object());
        CHECK(require_property(
                  retained_heap->get_own_property(*home, "read")) ==
              escaped_method);
    }
    escaped_method = Value::undefined();
    CHECK(weak_heap.expired());
    CHECK(weak_class_payload.expired());
    CHECK(weak_method_payload.expired());
}

void test_inherited_lookup_shadowing_and_array_holes() {
    const auto heap = Heap::create();
    const auto prototype = require_allocation(heap->allocate_object());
    CHECK(heap->set_property(prototype, "value", Value::number(1.0)).ok());
    CHECK(heap->set_property(prototype, "inherited", Value::string("yes")).ok());
    const auto object = require_allocation(
        heap->allocate_object_with_prototype(prototype));

    CHECK(require_property(heap->get_property(object, "value")).as_number() ==
          1.0);
    CHECK(require_string_property(heap->get_property(object, "inherited")) ==
          "yes");
    CHECK(!heap->get_own_property(object, "value").found);
    CHECK(heap->set_property(object, "value", Value::number(2.0)).ok());
    CHECK(require_property(heap->get_property(object, "value")).as_number() ==
          2.0);
    CHECK(require_property(heap->get_property(prototype, "value")).as_number() ==
          1.0);

    CHECK(heap->set_property(object, "__proto__", Value::number(7.0)).ok());
    CHECK(require_property(heap->get_own_property(object, "__proto__")).as_number() ==
          7.0);
    CHECK(require_property(heap->internal_prototype_of(object)) == prototype);

    const auto escaped = heap->anchor(object);
    CHECK(escaped.has_own_property("value"));
    CHECK(!escaped.has_own_property("inherited"));
    CHECK(!escaped.get_own_property("inherited").has_value());

    const auto array_prototype = heap->array_prototype();
    CHECK(heap->set_property(array_prototype, "1", Value::number(99.0)).ok());
    CHECK(heap->set_property(array_prototype, "shared", Value::string("array")).ok());
    const auto array = require_allocation(heap->allocate_array(3U));
    CHECK(!heap->array_has_element(array, 1U));
    CHECK(require_property(heap->get_property(array, "1")).as_number() == 99.0);
    CHECK(require_string_property(heap->get_property(array, "shared")) ==
          "array");
    CHECK(!heap->get_own_property(array, "1").found);
    CHECK(heap->define_array_element(array, 1U, Value::undefined()).ok());
    const auto own_undefined = heap->get_property(array, "1");
    CHECK(own_undefined.found);
    CHECK(own_undefined.value.is_undefined());

    const auto function_prototype = heap->function_prototype();
    CHECK(heap->set_property(function_prototype, "shared",
                             Value::string("function")).ok());
    const auto function = require_function(heap);
    CHECK(require_string_property(heap->get_property(function, "shared")) ==
          "function");
    CHECK(!heap->get_own_property(function, "shared").found);
    CHECK(heap->set_property(function, "shared", Value::string("own")).ok());
    CHECK(require_string_property(heap->get_property(function, "shared")) ==
          "own");
}

void test_selected_prototype_and_instanceof_boundary() {
    const auto heap = Heap::create();
    const auto constructor = require_function(heap);
    const auto initial_prototype = require_property(
        heap->get_own_property(constructor, "prototype"));
    CHECK(heap->set_property(initial_prototype, "value", Value::number(1.0)).ok());
    const auto old_instance = require_allocation(
        heap->allocate_object_with_prototype(initial_prototype));
    CHECK(require_property(heap->get_property(old_instance, "value")).as_number() ==
          1.0);
    CHECK(heap->instance_of(old_instance, constructor).ok());
    CHECK(heap->instance_of(old_instance, constructor).value);
    CHECK(!heap->instance_of(Value::number(1.0), constructor).value);

    const auto plain = require_allocation(heap->allocate_object());
    const auto plain_result = heap->instance_of(plain, constructor);
    CHECK(plain_result.ok());
    CHECK(!plain_result.value);
    const auto invalid_rhs = heap->instance_of(old_instance, plain);
    CHECK(!invalid_rhs.ok());
    CHECK(invalid_rhs.error.code == HeapErrorCode::non_callable);

    const auto replacement = require_allocation(heap->allocate_object());
    CHECK(heap->set_property(replacement, "value", Value::number(2.0)).ok());
    CHECK(heap->set_property(constructor, "prototype", replacement).ok());
    const auto new_instance = require_allocation(
        heap->allocate_object_with_prototype(replacement));
    CHECK(require_property(heap->get_property(new_instance, "value")).as_number() ==
          2.0);
    const auto old_after_replacement =
        heap->instance_of(old_instance, constructor);
    CHECK(old_after_replacement.ok());
    CHECK(!old_after_replacement.value);
    CHECK(heap->instance_of(new_instance, constructor).value);
    CHECK(require_property(heap->internal_prototype_of(old_instance)) ==
          initial_prototype);
    CHECK(require_property(heap->internal_prototype_of(new_instance)) ==
          replacement);

    CHECK(heap->set_property(constructor, "prototype", Value::number(7.0)).ok());
    const auto invalid_prototype =
        heap->instance_of(Value::number(1.0), constructor);
    CHECK(!invalid_prototype.ok());
    CHECK(invalid_prototype.error.code == HeapErrorCode::invalid_prototype);

    const auto primitive_prototype =
        heap->allocate_object_with_prototype(Value::number(1.0));
    CHECK(!primitive_prototype.ok());
    CHECK(primitive_prototype.error.code == HeapErrorCode::invalid_prototype);
    const auto foreign_heap = Heap::create();
    const auto foreign_prototype =
        require_allocation(foreign_heap->allocate_object());
    const auto foreign_result =
        heap->allocate_object_with_prototype(foreign_prototype);
    CHECK(!foreign_result.ok());
    CHECK(foreign_result.error.code == HeapErrorCode::invalid_handle);
}

void test_prototype_cycle_and_depth_protection() {
    {
        const auto heap = Heap::create();
        const auto first = require_allocation(heap->allocate_object());
        const auto second = require_allocation(
            heap->allocate_object_with_prototype(first));
        CHECK(HeapTestAccess::set_prototype(*heap, first, second).ok());
        CHECK(heap->define_property(first, "own", Value::number(1.0)).ok());
        CHECK(require_property(heap->get_property(first, "own")).as_number() ==
              1.0);
        const auto cycle = heap->get_property(first, "missing");
        CHECK(!cycle.ok());
        CHECK(cycle.error.code == HeapErrorCode::prototype_cycle);

        const auto constructor = require_function(heap);
        const auto instance_result = heap->instance_of(first, constructor);
        CHECK(!instance_result.ok());
        CHECK(instance_result.error.code == HeapErrorCode::prototype_cycle);
    }
    {
        HeapOptions options;
        options.maximum_prototype_depth = 0U;
        const auto heap = Heap::create(options);
        const auto object = require_allocation(heap->allocate_object());
        CHECK(heap->define_property(object, "own", Value::number(1.0)).ok());
        CHECK(require_property(heap->get_property(object, "own")).as_number() ==
              1.0);

        const auto root_missing =
            heap->get_property(heap->object_prototype(), "missing");
        CHECK(root_missing.ok());
        CHECK(!root_missing.found);

        const auto traversal_disabled = heap->get_property(object, "missing");
        CHECK(!traversal_disabled.ok());
        CHECK(traversal_disabled.error.code ==
              HeapErrorCode::prototype_depth_limit);
    }
    {
        HeapOptions options;
        options.maximum_prototype_depth = 2U;
        const auto heap = Heap::create(options);
        const auto first = require_allocation(heap->allocate_object());
        const auto second = require_allocation(
            heap->allocate_object_with_prototype(first));
        const auto third = require_allocation(
            heap->allocate_object_with_prototype(second));
        CHECK(heap->set_property(first, "atLimit", Value::number(2.0)).ok());
        CHECK(heap->set_property(heap->object_prototype(), "tooDeep",
                                 Value::number(3.0)).ok());
        CHECK(require_property(heap->get_property(third, "atLimit")).as_number() ==
              2.0);
        const auto limited = heap->get_property(third, "tooDeep");
        CHECK(!limited.ok());
        CHECK(limited.error.code == HeapErrorCode::prototype_depth_limit);
    }
}

void test_function_prototype_graph_escaped_lifetime() {
    Value escaped = Value::undefined();
    std::weak_ptr<Heap> weak_heap;
    std::weak_ptr<TestCallable> weak_callable;
    {
        const auto heap = Heap::create();
        const auto callable = std::make_shared<TestCallable>();
        const auto function = require_function(heap, callable);
        const auto prototype = require_property(
            heap->get_own_property(function, "prototype"));
        CHECK(require_property(
                  heap->get_own_property(prototype, "constructor")) == function);
        CHECK(heap->set_property(function, "self", function).ok());
        escaped = heap->anchor(function);
        weak_heap = heap;
        weak_callable = callable;
    }

    CHECK(!weak_heap.expired());
    CHECK(!weak_callable.expired());
    CHECK(escaped.is_function());
    CHECK(escaped.has_lifetime_anchor());
    {
        const auto prototype = escaped.get_own_property("prototype");
        CHECK(prototype.has_value());
        CHECK(prototype->is_object());
        CHECK(prototype->has_lifetime_anchor());
        const auto constructor = prototype->get_own_property("constructor");
        CHECK(constructor.has_value());
        CHECK(constructor->is_function());
        CHECK(*constructor == escaped);
        CHECK(constructor->has_lifetime_anchor());
        const auto self = escaped.get_own_property("self");
        CHECK(self.has_value());
        CHECK(*self == escaped);
        CHECK(self->has_lifetime_anchor());
    }
    escaped = Value::undefined();
    CHECK(weak_heap.expired());
    CHECK(weak_callable.expired());
}

template <class Function>
void run_test(const std::string_view name, Function&& function) {
    try {
        std::forward<Function>(function)();
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("kinds_factories_and_accessors", test_kinds_factories_and_accessors);
        run_test("truthiness_and_nullish", test_truthiness_and_nullish);
        run_test("number_conversion", test_number_conversion);
        run_test("string_and_typeof_conversion", test_string_and_typeof_conversion);
        run_test("strict_and_loose_equality", test_strict_and_loose_equality);
        run_test("relational_comparison", test_relational_comparison);
        run_test("heap_object_array_identity_and_value_semantics",
                 test_heap_object_array_identity_and_value_semantics);
        run_test("ordinary_own_property_storage",
                 test_ordinary_own_property_storage);
        run_test("array_indices_holes_and_length_growth",
                 test_array_indices_holes_and_length_growth);
        run_test("heap_allocation_unit_limits_are_safe",
                 test_heap_allocation_unit_limits_are_safe);
        run_test("error_object_emergency_reserve_and_properties",
                 test_error_object_emergency_reserve_and_properties);
        run_test("escaped_anchored_graph_survives_local_heap_reset",
                 test_escaped_anchored_graph_survives_local_heap_reset);
        run_test("object_cycles_do_not_retain_execution_heap",
                 test_object_cycles_do_not_retain_execution_heap);
        run_test("intrinsic_roots_and_default_prototype_links",
                 test_intrinsic_roots_and_default_prototype_links);
        run_test("function_object_identity_properties_and_atomic_allocation",
                 test_function_object_identity_properties_and_atomic_allocation);
        run_test("function_flavors_class_method_home_and_shapes",
                 test_function_flavors_class_method_home_and_shapes);
        run_test("derived_class_layout_constructor_kinds_and_validation",
                 test_derived_class_layout_constructor_kinds_and_validation);
        run_test("receiver_aware_get_and_set_for_super_semantics",
                 test_receiver_aware_get_and_set_for_super_semantics);
        run_test("derived_graph_escaped_lifetime_is_handle_only",
                 test_derived_graph_escaped_lifetime_is_handle_only);
        run_test("define_and_set_writable_property_boundary",
                 test_define_and_set_writable_property_boundary);
        run_test("class_method_allocation_stages_and_escaped_graph",
                 test_class_method_allocation_stages_and_escaped_graph);
        run_test("inherited_lookup_shadowing_and_array_holes",
                 test_inherited_lookup_shadowing_and_array_holes);
        run_test("selected_prototype_and_instanceof_boundary",
                 test_selected_prototype_and_instanceof_boundary);
        run_test("prototype_cycle_and_depth_protection",
                 test_prototype_cycle_and_depth_protection);
        run_test("function_prototype_graph_escaped_lifetime",
                 test_function_prototype_graph_escaped_lifetime);
        std::cout << "all runtime value tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
