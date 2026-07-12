#include <tsc/runtime/value.hpp>
#include <tsc/vm/engine.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using tsc::frontend::DiagnosticCode;
using tsc::runtime::Value;
using tsc::vm::Engine;
using tsc::vm::ExecuteResult;
using tsc::vm::RuntimeErrorKind;

void check(const bool condition, const std::string_view expression, const int line) {
    if (!condition) {
        throw std::runtime_error("check failed at line " + std::to_string(line) +
                                 ": " + std::string(expression));
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

[[nodiscard]] ExecuteResult execute(std::string source) {
    return Engine{}.execute(std::move(source), "vm-test.ts");
}

[[nodiscard]] Value execute_value(std::string source) {
    auto result = execute(std::move(source));
    if (!result.diagnostics.empty()) {
        throw std::runtime_error("unexpected diagnostic: " +
                                 result.diagnostics.front().message);
    }
    if (result.runtime_error) {
        throw std::runtime_error(result.runtime_error->format());
    }
    CHECK(result.value.has_value());
    return *result.value;
}

void check_number(const Value& value, const double expected) {
    CHECK(value.is_number());
    CHECK(value.as_number() == expected);
}

[[nodiscard]] bool has_diagnostic(const ExecuteResult& result,
                                  const DiagnosticCode code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                       [code](const auto& diagnostic) {
                           return diagnostic.code == code;
                       });
}

void check_reference_error(const ExecuteResult& result) {
    CHECK(result.diagnostics.empty());
    CHECK(!result.value.has_value());
    CHECK(result.runtime_error.has_value());
    CHECK(result.runtime_error->kind == RuntimeErrorKind::reference_error);
    CHECK(!result.runtime_error->stack_trace.empty());
}

void test_factorial_recursion() {
    const auto value = execute_value(R"TS(
        function factorial(n: number): number {
            if (n <= 1) return 1;
            return n * factorial(n - 1);
        }
        factorial(6);
    )TS");
    check_number(value, 720.0);
}

void test_temporal_dead_zone_and_var_initialization() {
    check_reference_error(execute("value; let value = 1;"));
    check_reference_error(execute("value; const value = 1;"));
    check_reference_error(execute("let value = value;"));
    check_reference_error(execute("typeof value; let value = 1;"));

    const auto initialized_let = execute_value("let value; value === undefined;");
    CHECK(initialized_let.is_boolean());
    CHECK(initialized_let.as_boolean());

    const auto hoisted_var =
        execute_value("beforeDeclaration; var beforeDeclaration; "
                      "beforeDeclaration === undefined;");
    CHECK(hoisted_var.is_boolean());
    CHECK(hoisted_var.as_boolean());

    check_reference_error(execute(
        "function later(a = b, b = 1) { return a; } later();"));
    check_reference_error(execute(
        "function selfDefault(a = a) { return a; } selfDefault();"));
    const auto earlier_parameter = execute_value(
        "function ordered(a = 1, b = a) { return b; } ordered();");
    check_number(earlier_parameter, 1.0);
}

void test_closure_and_default_parameter() {
    const auto value = execute_value(R"TS(
        function makeCounter(start: number = 40) {
            let current = start;
            function next(): number {
                current += 1;
                return current;
            }
            return next;
        }
        const counter = makeCounter();
        counter();
        counter();
    )TS");
    check_number(value, 42.0);

    const auto anonymous = execute_value(R"TS(
        const twice = function(value: number) { return value * 2; };
        twice(21);
    )TS");
    check_number(anonymous, 42.0);

    const auto default_order = execute_value(R"TS(
        let evaluated = 0;
        function observe(value = (evaluated = 1)) {
            function value() { return 0; }
        }
        observe();
        evaluated;
    )TS");
    check_number(default_order, 1.0);

    const auto erased_this = execute_value(R"TS(
        function pick(this: string, value: number = 42) { return value; }
        pick();
    )TS");
    check_number(erased_this, 42.0);
}

void test_named_function_expressions() {
    const auto factorial = execute_value(R"TS(
        const factorial = function inner(n: number): number {
            return n <= 1 ? 1 : n * inner(n - 1);
        };
        factorial(6);
    )TS");
    check_number(factorial, 720.0);

    const auto anonymous = execute_value(R"TS(
        const increment = function (value: number) { return value + 1; };
        increment(41);
    )TS");
    check_number(anonymous, 42.0);

    const auto leaked_name = execute(R"TS(
        const factorial = function inner(n: number) {
            return n <= 1 ? 1 : n * inner(n - 1);
        };
        inner(3);
    )TS");
    CHECK(has_diagnostic(leaked_name, DiagnosticCode::unknown_identifier));
    CHECK(!has_diagnostic(leaked_name,
                          DiagnosticCode::unsupported_runtime_syntax));

    const auto self_assignment = execute(R"TS(
        const functionValue = function inner() {
            inner = 1;
            return 0;
        };
        functionValue();
    )TS");
    CHECK(has_diagnostic(self_assignment, DiagnosticCode::assignment_to_const));
    CHECK(!has_diagnostic(self_assignment,
                          DiagnosticCode::unsupported_runtime_syntax));
}

void test_nested_scopes_and_shadowing() {
    const auto value = execute_value(R"TS(
        let value = 1;
        {
            let value = 10;
            value += 5;
        }
        value;
    )TS");
    check_number(value, 1.0);

    const auto fresh_activation = execute_value(R"TS(
        let first;
        let second;
        let iteration = 0;
        while (iteration < 2) {
            {
                let captured = iteration;
                if (iteration === 0) {
                    first = function () { return captured; };
                } else {
                    second = function () { return captured; };
                }
            }
            iteration++;
        }
        first() * 10 + second();
    )TS");
    check_number(fresh_activation, 1.0);
}

void test_for_per_iteration_environments() {
    const auto required_closures = execute_value(R"TS(
        let f0;
        let f1;
        let i = 0;

        for (let x = 10; x < 12; x++) {
            if (i++ === 0) f0 = function () { return x; };
            else f1 = function () { return x; };
        }

        f0() * 100 + f1();
    )TS");
    check_number(required_closures, 1011.0);

    const auto continued = execute_value(R"TS(
        let first;
        let second;
        let visits = 0;
        for (let value = 3; value < 5; value++) {
            if (visits++ === 0) {
                first = function () { return value; };
                continue;
            }
            second = function () { return value; };
        }
        first() * 100 + second() * 10 + visits;
    )TS");
    check_number(continued, 342.0);
}

void test_loops_break_continue_and_labels() {
    const auto value = execute_value(R"TS(
        let sum = 0;
        for (let i = 0; i < 10; i++) {
            if (i === 3) continue;
            if (i === 7) break;
            sum += i;
        }
        let j = 0;
        do { j++; } while (j < 2);
        while (j < 4) { ++j; }
        sum + j;
    )TS");
    check_number(value, 22.0);

    const auto labeled = execute_value(R"TS(
        let visits = 0;
        outer: for (let i = 0; i < 3; i++) {
            while (true) {
                visits++;
                continue outer;
            }
        }
        visits;
    )TS");
    check_number(labeled, 3.0);
}

void test_short_circuit_and_compound_assignments() {
    const auto side_effects = execute_value(R"TS(
        let changed = 0;
        false && (changed = 1);
        true || (changed = 2);
        null ?? (changed += 3);
        5 ?? (changed = 9);
        changed;
    )TS");
    check_number(side_effects, 3.0);

    const auto logical_assignment = execute_value(R"TS(
        let first = 0;
        first ||= 5;
        first &&= first + 1;
        first ??= 100;
        let second = null;
        second ??= 2;
        first + second;
    )TS");
    check_number(logical_assignment, 8.0);

    const auto operand_values = execute_value(R"TS(
        const first = 0 || "fallback";
        const second = 5 && "right";
        const third = null ?? "nullish";
        first + second + third;
    )TS");
    CHECK(operand_values.is_string());
    CHECK(operand_values.as_string() == "fallbackrightnullish");
}

void test_strings_arguments_and_evaluation_order() {
    const auto greeting = execute_value(R"TS(
        function greet(name: string = "world", count: number = 2) {
            return "hello " + name + count;
        }
        greet(undefined, 3);
    )TS");
    CHECK(greeting.is_string());
    CHECK(greeting.as_string() == "hello world3");

    const auto order = execute_value(R"TS(
        let order = "";
        function mark(value: number) {
            order = order + value;
            return value;
        }
        function pair(left: number, right: number) {
            return left * 10 + right;
        }
        pair(mark(1), mark(2));
        order;
    )TS");
    CHECK(order.is_string());
    CHECK(order.as_string() == "12");
}

void test_primitive_semantics_and_updates() {
    const auto equality = execute_value(R"TS(
        const loose = null == undefined;
        const strict = null === undefined;
        loose && !strict && !"" && !0 && !!"value";
    )TS");
    CHECK(equality.is_boolean() && equality.as_boolean());

    const auto special_numbers = execute_value(R"TS(
        (-0 === 0) && (1 / 0 > 1e308) && ((0 / 0) !== (0 / 0));
    )TS");
    CHECK(special_numbers.is_boolean() && special_numbers.as_boolean());

    const auto underflow = execute_value(R"TS(
        (1e-9999 === 0) && (1 / (-1e-9999) === -Infinity);
    )TS");
    CHECK(underflow.is_boolean() && underflow.as_boolean());

    const auto powers = execute_value(R"TS(
        const positiveOne = 1 ** Infinity;
        const negativeOne = (-1) ** Infinity;
        (positiveOne !== positiveOne) && (negativeOne !== negativeOne) &&
        (NaN ** 0 === 1) && ((1 ** NaN) !== (1 ** NaN));
    )TS");
    CHECK(powers.is_boolean() && powers.as_boolean());

    const auto update = execute_value(R"TS(
        let value = "1";
        const old = value++;
        (old === 1) && (value === 2);
    )TS");
    CHECK(update.is_boolean() && update.as_boolean());

    const auto types = execute_value(R"TS(
        function callable() { return 1; }
        typeof undefined + ":" + typeof null + ":" + typeof callable + ":" + typeof void 1;
    )TS");
    CHECK(types.is_string());
    CHECK(types.as_string() == "undefined:object:function:undefined");

    const auto compounds = execute_value(R"TS(
        let value = 2;
        value **= 3;
        value %= 5;
        value *= 4;
        value /= 3;
        value -= 1;
        --value;
        const old = value--;
        (+"4") + value + old;
    )TS");
    check_number(compounds, 7.0);

    const auto comparisons = execute_value(R"TS(
        (2 < 3) && (3 <= 3) && (4 > 3) && (4 >= 4) &&
        (2 != 3) && (2 !== "2") && (2 == "2");
    )TS");
    CHECK(comparisons.is_boolean() && comparisons.as_boolean());

    const auto spellings = execute_value(
        "0x2A + 0b10 + 0o10 + 1_000 + .5 + 1e1;");
    check_number(spellings, 1062.5);
}

void test_object_identity_literals_and_const_mutation() {
    const auto identity = execute_value(R"TS(
        const first = {};
        const alias = first;
        const distinct = {};
        first.value = 42;
        first["element"] = 7;
        first.peer = distinct;
        distinct.peer = first;
        first === alias && first == alias &&
            first !== distinct && first != distinct &&
            !!first && !![] &&
            typeof first === "object" &&
            typeof [] === "object" &&
            typeof null === "object" &&
            first.value === 42 &&
            first.element === 7 &&
            first.peer === distinct && distinct.peer === first &&
            first.peer.peer === first &&
            first.missing === undefined &&
            first["missing"] === undefined;
    )TS");
    CHECK(identity.is_boolean());
    CHECK(identity.as_boolean());

    const auto literal_keys_and_order = execute_value(R"TS(
        let order = "";
        function mark(label, value) {
            order = order + label;
            return value;
        }
        function computedKey() {
            order = order + "k";
            return "computed";
        }
        const x = 10;
        const object = {
            value: mark("a", 1),
            "text": mark("b", 2),
            3: mark("c", 4),
            x,
            [computedKey()]: mark("d", 5),
            value: mark("e", 6)
        };
        order + ":" + object.value + ":" + object.text + ":" +
            object[3] + ":" + object.x + ":" + object.computed;
    )TS");
    CHECK(literal_keys_and_order.is_string());
    CHECK(literal_keys_and_order.as_string() == "abckde:6:2:4:10:5");

    const auto rounded_numeric_key = execute_value(R"TS(
        const object = {
            1000000000000000128: 42,
            1e999: 7
        };
        object[1000000000000000100] + object[Infinity];
    )TS");
    check_number(rounded_numeric_key, 49.0);

    const auto utf16_key_identity = execute_value(R"TS(
        const scalar = "\u{1F600}";
        const pair = "\uD83D\uDE00";
        const lone = "\uD83D";
        const object = {
            "\u{1F600}": 1,
            "\uD83D\uDE00": 2
        };
        scalar === pair && scalar == pair && lone !== scalar &&
            object[scalar] === 2 && object[pair] === 2;
    )TS");
    CHECK(utf16_key_identity.is_boolean());
    CHECK(utf16_key_identity.as_boolean());
}

void test_array_literals_indices_holes_and_length() {
    const auto value = execute_value(R"TS(
        const dense = [10, 20, 30];
        const sparse = [];
        sparse[2] = 7;
        const values = [10,, undefined, 30];
        const alias = values;
        const distinct = [];
        const initial =
            values.length === 4 &&
            values[0] === 10 &&
            values[1] === undefined &&
            values[2] === undefined &&
            values[10] === undefined &&
            values.missing === undefined &&
            values["0"] === values[0] &&
            values["length"] === values.length;
        values["0"] = 11;
        values[6] = 7;
        initial &&
            dense[1] === 20 && dense.length === 3 &&
            sparse[2] === 7 && sparse.length === 3 &&
            values[0] === 11 &&
            values.length === 7 &&
            values[4] === undefined &&
            values[5] === undefined &&
            values[6] === 7 &&
            values === alias && values == alias &&
            values !== distinct && values != distinct &&
            !!values && typeof values === "object";
    )TS");
    CHECK(value.is_boolean());
    CHECK(value.as_boolean());

    const auto evaluation_order = execute_value(R"TS(
        let order = "";
        function mark(label, value) {
            order = order + label;
            return value;
        }
        const values = [mark("a", 1),, mark("b", 2)];
        order + ":" + values.length + ":" + values[0] + ":" + values[2];
    )TS");
    CHECK(evaluation_order.is_string());
    CHECK(evaluation_order.as_string() == "ab:3:1:2");
}

void test_property_references_updates_and_single_evaluation() {
    const auto evaluation_once = execute_value(R"TS(
        let baseCalls = 0;
        let keyCalls = 0;

        function base() {
            baseCalls++;
            return target;
        }

        function key() {
            keyCalls++;
            return "value";
        }

        const target = { value: 40 };
        base()[key()] += 2;

        target.value * 100 + baseCalls * 10 + keyCalls;
    )TS");
    check_number(evaluation_once, 4211.0);

    const auto update_forms = execute_value(R"TS(
        const object = { value: 10, other: 1 };
        object.value = 20;
        object["other"] = 2;
        object.value += 3;
        object["other"] *= 4;
        const memberPostfix = object.value++;
        const elementPostfix = object["other"]++;
        const memberPrefix = ++object.value;
        const elementPrefix = ++object["other"];
        object.value + ":" + object.other + ":" +
            memberPostfix + ":" + elementPostfix + ":" +
            memberPrefix + ":" + elementPrefix;
    )TS");
    CHECK(update_forms.is_string());
    CHECK(update_forms.as_string() == "25:10:23:8:25:10");

    const auto update_evaluation_once = execute_value(R"TS(
        let baseCalls = 0;
        let keyCalls = 0;
        const target = { value: 1 };
        function base() { baseCalls++; return target; }
        function key() { keyCalls++; return "value"; }
        const old = base()[key()]++;
        const current = ++base()[key()];
        old * 1000 + current * 100 + baseCalls * 10 + keyCalls;
    )TS");
    check_number(update_evaluation_once, 1322.0);

    const auto assignment_order = execute_value(R"TS(
        let order = "";
        const target = { value: 0 };
        function base() { order = order + "b"; return target; }
        function key() { order = order + "k"; return "value"; }
        function right() { order = order + "r"; return 7; }
        base()[key()] = right();
        order + ":" + target.value;
    )TS");
    CHECK(assignment_order.is_string());
    CHECK(assignment_order.as_string() == "bkr:7");

    const auto null_assignment_order = execute_value(R"TS(
        let simple = "";
        function simpleKey() { simple += "k"; return "value"; }
        function simpleRight() { simple += "r"; return 1; }
        try { null[simpleKey()] = simpleRight(); }
        catch (error) { simple += "e"; }

        let compound = "";
        function compoundKey() { compound += "k"; return "value"; }
        function compoundRight() { compound += "r"; return 1; }
        try { null[compoundKey()] += compoundRight(); }
        catch (error) { compound += "e"; }
        simple + ":" + compound;
    )TS");
    CHECK(null_assignment_order.is_string());
    CHECK(null_assignment_order.as_string() == "kre:ke");

    const auto logical_assignment_once = execute_value(R"TS(
        let baseCalls = 0;
        let keyCalls = 0;
        let rightCalls = 0;
        const target = { truthy: 1, falsy: 0, nullish: null };
        function base() { baseCalls++; return target; }
        function key(name) { keyCalls++; return name; }
        function right(value) { rightCalls++; return value; }
        base()[key("truthy")] &&= right(2);
        base()[key("truthy")] ||= right(99);
        base()[key("truthy")] ??= right(99);
        base()[key("falsy")] ||= right(3);
        base()[key("nullish")] ??= right(4);
        target.truthy * 100000 + target.falsy * 10000 +
            target.nullish * 1000 + baseCalls * 100 +
            keyCalls * 10 + rightCalls;
    )TS");
    check_number(logical_assignment_once, 234553.0);
}

void test_receiver_calls_and_strict_this() {
    const auto receiver_semantics = execute_value(R"TS(
        const object = {
            value: 42,
            read: function () { return this.value; },
            self: function () { return this; },
            nested: function () {
                function inner() { return this; }
                return inner();
            },
            withDefault: function (value = this.value) { return value; },
            make: function () {
                return function () { return this; };
            }
        };
        const bare = object.self;
        const escaped = object.make();
        object.read() === 42 &&
            object["read"]() === 42 &&
            object.self() === object &&
            object["self"]() === object &&
            object.withDefault() === 42 &&
            bare() === undefined &&
            object.nested() === undefined &&
            escaped() === undefined &&
            object.make()() === undefined;
    )TS");
    CHECK(receiver_semantics.is_boolean());
    CHECK(receiver_semantics.as_boolean());

    const auto receiver_evaluation_once = execute_value(R"TS(
        let baseCalls = 0;
        let keyCalls = 0;
        const object = { self: function () { return this; } };
        function base() { baseCalls++; return object; }
        function key() { keyCalls++; return "self"; }
        const receiver = base()[key()]();
        receiver === object && baseCalls === 1 && keyCalls === 1;
    )TS");
    CHECK(receiver_evaluation_once.is_boolean());
    CHECK(receiver_evaluation_once.as_boolean());

    const auto invalid_property_calls = execute_value(R"TS(
        const object = { value: 42 };
        let failures = 0;
        try {
            object.missing();
        } catch (error) {
            if (error.name === "TypeError") failures += 1;
        }
        try {
            object["missing"]();
        } catch (error) {
            if (error.name === "TypeError") failures += 2;
        }
        try {
            object.value();
        } catch (error) {
            if (error.name === "TypeError") failures += 4;
        }
        failures;
    )TS");
    check_number(invalid_property_calls, 7.0);
}

void test_function_and_var_hoisting() {
    const auto value = execute_value(R"TS(
        assigned = beforeDeclaration();
        var assigned;
        function beforeDeclaration() { return 42; }
        assigned;
    )TS");
    check_number(value, 42.0);
}

void test_sequence_conditional_and_type_erasure() {
    const auto value = execute_value(R"TS(
        interface Shape { value: number }
        type Alias = number;
        let state = 0;
        const next = (state = 1, state + 1);
        const asserted = (next as number);
        const checked = (asserted satisfies Alias);
        const oldStyle = (<number>checked)!;
        oldStyle === 2 ? 42 : 0;
    )TS");
    check_number(value, 42.0);
}

void test_try_catch_semantics() {
    const auto captured_value = execute_value(R"TS(
        let outer = 5;
        let readCaught;
        const marker = function () { return 7; };
        try {
            throw marker;
        } catch (outer) {
            readCaught = function () { return outer(); };
        }
        readCaught() * 10 + outer;
    )TS");
    check_number(captured_value, 75.0);

    const auto optional_catch = execute_value(R"TS(
        let handled = 0;
        try {
            throw "ignored";
        } catch {
            handled = 42;
        }
        handled;
    )TS");
    check_number(optional_catch, 42.0);

    const auto fresh_catch_cells = execute_value(R"TS(
        let first;
        let second;
        let iteration = 0;
        while (iteration < 2) {
            try {
                throw iteration;
            } catch (caught) {
                if (iteration === 0) {
                    first = function () { return caught; };
                } else {
                    second = function () { return caught; };
                }
            }
            iteration++;
        }
        first() * 10 + second();
    )TS");
    check_number(fresh_catch_cells, 1.0);

    const auto caught_reference_error = execute_value(R"TS(
        let caughtAsErrorObject = false;
        try {
            value;
            let value = 1;
        } catch (error) {
            caughtAsErrorObject =
                typeof error === "object" &&
                error.name === "ReferenceError" &&
                typeof error.message === "string" &&
                typeof error.stack === "string";
        }
        caughtAsErrorObject;
    )TS");
    CHECK(caught_reference_error.is_boolean());
    CHECK(caught_reference_error.as_boolean());
}

void test_try_finally_completions() {
    const auto preserved_script_completion =
        execute_value("try { 1; } finally { 2; }");
    check_number(preserved_script_completion, 1.0);

    const auto normal = execute_value(R"TS(
        let value = 0;
        try {
            value = 1;
        } finally {
            value += 2;
        }
        value;
    )TS");
    check_number(normal, 3.0);

    const auto replaced_return = execute_value(R"TS(
        function choose() {
            try {
                return 1;
            } finally {
                return 2;
            }
        }
        choose();
    )TS");
    check_number(replaced_return, 2.0);

    const auto preserved_throw = execute_value(R"TS(
        let cleanup = 0;
        let caught = 0;
        try {
            try {
                throw 8;
            } finally {
                cleanup = 7;
            }
        } catch (value) {
            caught = value;
        }
        cleanup * 10 + caught;
    )TS");
    check_number(preserved_throw, 78.0);

    const auto break_completion = execute_value(R"TS(
        let value = 0;
        while (true) {
            try {
                break;
            } finally {
                value = 7;
            }
        }
        value;
    )TS");
    check_number(break_completion, 7.0);

    const auto continue_completion = execute_value(R"TS(
        let iteration = 0;
        let total = 0;
        while (iteration < 3) {
            try {
                iteration++;
                continue;
            } finally {
                total += iteration;
            }
        }
        total;
    )TS");
    check_number(continue_completion, 6.0);

    const auto nested_replacement = execute_value(R"TS(
        function nested() {
            try {
                try {
                    return 1;
                } finally {
                    return 2;
                }
            } finally {
                return 3;
            }
        }
        function replaceThrow() {
            try {
                throw 9;
            } finally {
                return 4;
            }
        }
        nested() * 10 + replaceThrow();
    )TS");
    check_number(nested_replacement, 34.0);

    const auto finally_throw_replaces_return = execute_value(R"TS(
        let caught = 0;
        function replaceReturn() {
            try {
                return 1;
            } finally {
                throw 6;
            }
        }
        try {
            replaceReturn();
        } catch (value) {
            caught = value;
        }
        caught;
    )TS");
    check_number(finally_throw_replaces_return, 6.0);

    const auto labeled_nested_loops = execute_value(R"TS(
        let score = 0;
        outer: for (let i = 0; i < 3; i++) {
            for (let j = 0; j < 3; j++) {
                try {
                    if (i < 2) continue outer;
                    break outer;
                } finally {
                    score += 10 + i;
                }
            }
        }
        score;
    )TS");
    check_number(labeled_nested_loops, 33.0);
}

void test_object_throw_identity_and_catchable_error_objects() {
    const auto thrown_identity = execute_value(R"TS(
        const marker = { value: 1 };
        let caught;
        try {
            throw marker;
        } catch (error) {
            caught = error;
            error.value += 1;
        }
        caught === marker && marker.value === 2;
    )TS");
    CHECK(thrown_identity.is_boolean());
    CHECK(thrown_identity.as_boolean());

    const auto type_error_shape = execute_value(R"TS(
        let result = "";
        try {
            null.value;
        } catch (error) {
            result = error.name + ":" + typeof error.stack;
        }
        result;
    )TS");
    CHECK(type_error_shape.is_string());
    CHECK(type_error_shape.as_string() == "TypeError:string");

    const auto rethrow_identity = execute_value(R"TS(
        let first;
        let same = false;
        try {
            try {
                undefined.value;
            } catch (error) {
                first = error;
                throw error;
            }
        } catch (error) {
            same = error === first &&
                error.name === "TypeError" &&
                typeof error.message === "string" &&
                typeof error.stack === "string";
        }
        same;
    )TS");
    CHECK(rethrow_identity.is_boolean());
    CHECK(rethrow_identity.as_boolean());
}

void test_typeof_unresolved_and_object_operation_boundaries() {
    const auto unresolved = execute_value("typeof missing;");
    CHECK(unresolved.is_string());
    CHECK(unresolved.as_string() == "undefined");

    const auto ordinary_missing = execute("missing;");
    CHECK(has_diagnostic(ordinary_missing, DiagnosticCode::unknown_identifier));
    check_reference_error(execute("typeof value; let value = 1;"));

    const auto object_arithmetic = execute_value(R"TS(
        const object = {};
        let caught = 0;
        try {
            object + 1;
        } catch (error) {
            if (error.name === "TypeError") caught += 1;
        }
        try {
            "prefix" + object;
        } catch (error) {
            if (error.name === "TypeError") caught += 2;
        }
        caught;
    )TS");
    check_number(object_arithmetic, 3.0);

    const auto length_write = execute_value(R"TS(
        const values = [1, 2, 3];
        let caught = "";
        try {
            values.length = 1;
        } catch (error) {
            caught = error.name + ":" + typeof error.stack;
        }
        caught === "TypeError:string" && values.length === 3;
    )TS");
    CHECK(length_write.is_boolean());
    CHECK(length_write.as_boolean());
}

void test_objects_across_closures_loops_catch_and_finally() {
    const auto closure_loop_objects = execute_value(R"TS(
        const objects = [];
        const callbacks = [];
        for (let i = 0; i < 2; i++) {
            const item = { value: i };
            objects[i] = item;
            callbacks[i] = function () {
                item.value += 10 + i;
                return item;
            };
        }
        const first = callbacks[0]();
        const second = callbacks[1]();
        first === objects[0] && second === objects[1] &&
            first !== second && first.value === 10 && second.value === 12;
    )TS");
    CHECK(closure_loop_objects.is_boolean());
    CHECK(closure_loop_objects.as_boolean());

    const auto catch_finally_mutation = execute_value(R"TS(
        const state = { value: 1 };
        let same = false;
        try {
            throw state;
        } catch (error) {
            same = error === state;
            error.value += 2;
        } finally {
            state.value += 3;
        }
        same && state.value === 6;
    )TS");
    CHECK(catch_finally_mutation.is_boolean());
    CHECK(catch_finally_mutation.as_boolean());

    const auto nested_return_and_throw = execute_value(R"TS(
        const returnedObject = { value: 1 };
        function returnThroughFinally() {
            try {
                try {
                    return returnedObject;
                } finally {
                    returnedObject.value += 2;
                }
            } finally {
                returnedObject.value += 3;
            }
        }

        const thrownObject = { value: 1 };
        let caught;
        try {
            try {
                try {
                    throw thrownObject;
                } finally {
                    thrownObject.value += 2;
                }
            } finally {
                thrownObject.value += 3;
            }
        } catch (error) {
            caught = error;
        }

        const returned = returnThroughFinally();
        returned === returnedObject && returnedObject.value === 6 &&
            caught === thrownObject && thrownObject.value === 6;
    )TS");
    CHECK(nested_return_and_throw.is_boolean());
    CHECK(nested_return_and_throw.as_boolean());
}

void test_complex_object_array_closure_program() {
    const auto value = execute_value(R"TS(
        const state = {
            value: 10,
            read: function () { return this.value; }
        };

        const callbacks = [];
        for (let i = 0; i < 2; i++) {
            callbacks[i] = function () {
                state.value += i;
                return state.read();
            };
        }

        try {
            callbacks[0]();
            callbacks[1]();
        } finally {
            state.value += 30;
        }

        state.value;
    )TS");
    check_number(value, 41.0);
}

void test_function_objects_are_unified_property_bearing_values() {
    const auto value = execute_value(R"TS(
        function FunctionObject() {}
        const alias = FunctionObject;
        FunctionObject.value = 42;
        FunctionObject.read = function () { return this.value; };

        FunctionObject === alias &&
            FunctionObject == alias &&
            typeof FunctionObject === "function" &&
            FunctionObject.read() === 42 &&
            FunctionObject["read"]() === 42 &&
            FunctionObject.prototype.constructor === FunctionObject;
    )TS");
    CHECK(value.is_boolean());
    CHECK(value.as_boolean());

    const auto catch_finally = execute_value(R"TS(
        function MutableFunction() {}
        let first;
        let same = false;
        try {
            try {
                throw MutableFunction;
            } catch (error) {
                first = error;
                error.fromCatch = 20;
                throw error;
            }
        } catch (error) {
            same = error === first && error === MutableFunction;
        } finally {
            MutableFunction.fromFinally = 22;
        }
        same ? MutableFunction.fromCatch + MutableFunction.fromFinally : 0;
    )TS");
    check_number(catch_finally, 42.0);

    auto escaped = execute(R"TS(
        function Escaped() {}
        Escaped.answer = 42;
        Escaped;
    )TS");
    CHECK(escaped.succeeded());
    CHECK(escaped.value.has_value());
    CHECK(escaped.value->is_function());
    CHECK(escaped.value->is_heap_object());
    CHECK(escaped.value->has_lifetime_anchor());
    const auto answer = escaped.value->get_own_property("answer");
    CHECK(answer.has_value());
    check_number(*answer, 42.0);
}

void test_new_receiver_prototype_and_return_semantics() {
    const auto receiver_and_inherited_call = execute_value(R"TS(
        function Box(value) {
            this.value = value;
        }
        Box.prototype.read = function () { return this.value; };
        Box.prototype.increment = function () {
            this.value++;
            return this;
        };

        const box = new Box<number>(40);
        box.increment().increment();
        box.value === 42 && box.read() === 42 && box["read"]() === 42 &&
            box instanceof Box;
    )TS");
    CHECK(receiver_and_inherited_call.is_boolean());
    CHECK(receiver_and_inherited_call.as_boolean());

    const auto no_parentheses = execute_value(R"TS(
        function Empty() { this.value = 42; }
        const value = new Empty<number>;
        value.value;
    )TS");
    check_number(no_parentheses, 42.0);

    const auto default_uses_receiver = execute_value(R"TS(
        function WithDefault(value = this.seed) { this.value = value; }
        WithDefault.prototype.seed = 42;
        new WithDefault().value;
    )TS");
    check_number(default_uses_receiver, 42.0);

    const auto return_normalization = execute_value(R"TS(
        function PrimitiveReturn() {
            this.value = 1;
            return 42;
        }
        function ObjectReturn() {
            this.value = 1;
            return { value: 2 };
        }
        function ArrayReturn() { return [3]; }
        function FunctionReturn() {
            return function Returned() {};
        }

        const primitive = new PrimitiveReturn();
        const object = new ObjectReturn();
        const array = new ArrayReturn();
        const callable = new FunctionReturn();
        primitive.value * 1000 + object.value * 100 + array[0] * 10 +
            (typeof callable === "function" ? 4 : 0);
    )TS");
    check_number(return_normalization, 1234.0);

    const auto replacement = execute_value(R"TS(
        function Versioned() {}
        Versioned.prototype.value = 1;
        const oldValue = new Versioned();

        Versioned.prototype = { value: 2 };
        const newValue = new Versioned();

        oldValue.value * 10 + newValue.value;
    )TS");
    check_number(replacement, 12.0);

    const auto primitive_prototype_fallback = execute_value(R"TS(
        function Fallback() { this.value = 42; }
        Fallback.prototype = 1;
        const value = new Fallback();
        value.value;
    )TS");
    check_number(primitive_prototype_fallback, 42.0);

    const auto fresh_receiver = execute_value(R"TS(
        function Fresh() { this.value = 42; }
        const owner = {
            value: 1,
            make: function () { return new Fresh(); }
        };
        const made = owner.make();
        owner.value === 1 && made.value === 42;
    )TS");
    CHECK(fresh_receiver.is_boolean());
    CHECK(fresh_receiver.as_boolean());

    const auto member_target_is_plain_value = execute_value(R"TS(
        let observed;
        function Constructor() {
            observed = this;
            this.value = 42;
        }
        const owner = { Constructor: Constructor };
        const value = new owner.Constructor;
        observed === value && observed !== owner && value.value === 42;
    )TS");
    CHECK(member_target_is_plain_value.is_boolean());
    CHECK(member_target_is_plain_value.as_boolean());
}

void test_new_evaluation_order_errors_and_abrupt_completion() {
    const auto order = execute_value(R"TS(
        let order = "";

        function Box(value) {
            order += "c";
            this.value = value;
        }
        function constructor() {
            order += "f";
            return Box;
        }
        function argument() {
            order += "a";
            return 42;
        }

        const box = new (constructor())(argument());
        order + ":" + box.value;
    )TS");
    CHECK(order.is_string());
    CHECK(order.as_string() == "fac:42");

    const auto non_constructable = execute_value(R"TS(
        let order = "";
        function argument() {
            order += "a";
            return 1;
        }
        try {
            new ({ value: 1 })(argument());
        } catch (error) {
            order += ":" + error.name;
        }
        order;
    )TS");
    CHECK(non_constructable.is_string());
    CHECK(non_constructable.as_string() == "a:TypeError");

    const auto thrown_identity = execute_value(R"TS(
        const marker = { value: 1 };
        let caught;
        function Throwing() {
            try {
                try {
                    throw marker;
                } finally {
                    marker.value += 2;
                }
            } finally {
                marker.value += 3;
            }
        }
        try {
            new Throwing();
        } catch (error) {
            caught = error;
        }
        caught === marker && marker.value === 6;
    )TS");
    CHECK(thrown_identity.is_boolean());
    CHECK(thrown_identity.as_boolean());

    const auto nested_finally = execute_value(R"TS(
        function ReturnedThroughFinally() {
            try {
                try {
                    return { value: 40 };
                } finally {
                    this.first = 1;
                }
            } finally {
                this.second = 2;
            }
        }
        function ReplacedThroughFinally() {
            try {
                return { value: 1 };
            } finally {
                return { value: 2 };
            }
        }
        new ReturnedThroughFinally().value +
            new ReplacedThroughFinally().value;
    )TS");
    check_number(nested_finally, 42.0);

    const auto primitive_through_nested_finally = execute_value(R"TS(
        function PrimitiveThroughFinally() {
            try {
                try {
                    return 1;
                } finally {
                    this.first = 20;
                }
            } finally {
                this.second = 22;
            }
        }
        const value = new PrimitiveThroughFinally();
        value.first + value.second;
    )TS");
    check_number(primitive_through_nested_finally, 42.0);
}

void test_instanceof_identity_and_error_boundary() {
    const auto ordinary_cases = execute_value(R"TS(
        function Box() {}
        const box = new Box();
        const values = [box];
        box instanceof Box &&
            values[0] instanceof Box &&
            !({} instanceof Box) &&
            !(1 instanceof Box);
    )TS");
    CHECK(ordinary_cases.is_boolean());
    CHECK(ordinary_cases.as_boolean());

    const auto replacement_identity = execute_value(R"TS(
        function Versioned() {}
        const oldValue = new Versioned();
        const oldPrototype = Versioned.prototype;
        Versioned.prototype = {};
        const newValue = new Versioned();
        !(oldValue instanceof Versioned) &&
            newValue instanceof Versioned &&
            oldPrototype.constructor === Versioned;
    )TS");
    CHECK(replacement_identity.is_boolean());
    CHECK(replacement_identity.as_boolean());

    const auto errors = execute_value(R"TS(
        let score = 0;
        try {
            ({}) instanceof 1;
        } catch (error) {
            if (error.name === "TypeError") score += 1;
        }

        function InvalidPrototype() {}
        InvalidPrototype.prototype = 1;
        try {
            ({}) instanceof InvalidPrototype;
        } catch (error) {
            if (error.name === "TypeError") score += 2;
        }
        score;
    )TS");
    check_number(errors, 3.0);

    const auto order = execute_value(R"TS(
        let order = "";
        function left() { order += "l"; return {}; }
        function right() { order += "r"; return 1; }
        try {
            left() instanceof right();
        } catch (error) {
            order += ":" + error.name;
        }
        order;
    )TS");
    CHECK(order.is_string());
    CHECK(order.as_string() == "lr:TypeError");
}

void test_constructors_in_closures_loops_and_finally() {
    const auto closure_and_loop = execute_value(R"TS(
        const constructors = [];
        for (let i = 0; i < 2; i++) {
            constructors[i] = function Created() {
                this.value = 40 + i;
            };
        }
        const first = new constructors[0]();
        const second = new constructors[1]();
        first.value + second.value;
    )TS");
    check_number(closure_and_loop, 81.0);

    const auto required = execute_value(R"TS(
        function Counter(start) {
            this.value = start;
        }

        Counter.prototype.add = function (delta) {
            this.value += delta;
            return this;
        };

        const counters = [];

        for (let i = 0; i < 2; i++) {
            counters[i] = new Counter(i);
        }

        try {
            counters[0].add(10);
            counters[1].add(20);
        } finally {
            counters[0].add(5);
        }

        (counters[0] instanceof Counter &&
         counters[1] instanceof Counter)
            ? counters[0].value * 100 + counters[1].value
            : 0;
    )TS");
    check_number(required, 1521.0);
}

void test_base_classes_required_vertical_slice() {
    const auto value = execute_value(R"TS(
        class Counter<T> {
            constructor(start: number = 0) {
                this.value = start;
            }

            add(delta: number) {
                this.value += delta;
                return this;
            }

            static create(start: number) {
                return new Counter<number>(start);
            }
        }

        const counters = [];

        for (let i = 0; i < 2; i++) {
            counters[i] = Counter.create(i);
        }

        try {
            counters[0].add(10);
            counters[1].add(20);
        } finally {
            counters[0].add(5);
        }

        (Counter.prototype.constructor === Counter &&
         counters[0] instanceof Counter &&
         counters[1] instanceof Counter &&
         counters[0].add === Counter.prototype.add)
            ? counters[0].value * 100 + counters[1].value
            : 0;
    )TS");
    check_number(value, 1521.0);
}

void test_single_inheritance_required_vertical_slice() {
    const auto value = execute_value(R"TS(
        class Base<T> {
            constructor(start: number = 0) {
                this.value = start;
                this.createdBy = new.target;
            }
            add(delta: number) {
                this.value += delta;
                return this;
            }
            static create(start: number) { return new this(start); }
            static kind() { return "base"; }
        }
        class Counter<T> extends Base<T> {
            constructor(start: number = 0) {
                super(start);
                this.value += 1;
            }
            add(delta: number) {
                super.add(delta * 2);
                return this;
            }
            static create(start: number) { return super.create(start); }
            static kind() { return super.kind() + ":counter"; }
        }
        const counters = [];
        for (let i = 0; i < 2; i++) counters[i] = Counter.create(i);
        try {
            counters[0].add(5);
            counters[1].add(10);
        } finally {
            counters[0].add(2);
        }
        (Counter.prototype.constructor === Counter &&
         counters[0] instanceof Counter && counters[0] instanceof Base &&
         counters[1] instanceof Counter &&
         counters[0].createdBy === Counter &&
         counters[0].add === Counter.prototype.add &&
         Counter.kind() === "base:counter")
            ? counters[0].value * 100 + counters[1].value : 0;
    )TS");
    check_number(value, 1522.0);
}

void test_derived_this_return_and_extends_null_semantics() {
    const auto value = execute_value(R"TS(
        class Base { constructor(value = 1) { this.value = value; } }
        class Missing extends Base { constructor() {} }
        class Primitive extends Base {
            constructor() { super(); return 42; }
        }
        class BeforeDefault extends Base {
            constructor(value = this) { super(value); }
        }
        class Double extends Base {
            constructor() { super(1); super(2); }
        }
        class ObjectReturn extends Base {
            constructor() { return { value: 42 }; }
        }
        class FinallyReturn extends Base {
            constructor() {
                try { return undefined; }
                finally { return { value: 7 }; }
            }
        }
        let names = "";
        try { new Missing(); } catch (error) { names += error.name; }
        try { new Primitive(); } catch (error) { names += ":" + error.name; }
        try { new BeforeDefault(); } catch (error) { names += ":" + error.name; }
        try { new Double(); } catch (error) { names += ":" + error.name; }

        let nullNames = "";
        class NullObject extends null {
            constructor() { return { value: 5 }; }
        }
        class NullDefault extends null {}
        try { new NullDefault(); }
        catch (error) { nullNames = error.name; }

        names === "ReferenceError:TypeError:ReferenceError:ReferenceError" &&
        new ObjectReturn().value === 42 &&
        new FinallyReturn().value === 7 &&
        new NullObject().value === 5 && nullNames === "TypeError";
    )TS");
    CHECK(value.is_boolean());
    CHECK(value.as_boolean());
}

void test_super_references_inheritance_and_new_target() {
    const auto value = execute_value(R"TS(
        function Ordinary() { return new.target; }
        function DefaultTarget(value = new.target) { return value; }
        const Alias = Ordinary;
        const bare = Ordinary();
        const constructed = new Alias();
        const defaultBare = DefaultTarget();
        const defaultConstructed = new DefaultTarget();
        class ConstructorDefault {
            constructor(value = new.target) { return value; }
        }
        const constructorDefault = new ConstructorDefault();

        class Base {
            constructor(value) {
                this.value = value;
                this.createdBy = new.target;
            }
            read() { return this.value; }
            target() { return new.target; }
            static identity() { return this; }
            static kind() { return "base"; }
            static target() { return new.target; }
        }
        Base.prototype.shared = 1;
        let Parent = Base;
        class Middle extends Parent {}
        class Derived extends Middle {
            constructor(value) {
                super(value);
                this.fromConstructor = super.read();
            }
            readBase() { return super.read(); }
            write(value) { super.shared = value; return this; }
            bump() { return super.shared++; }
            compound() { super.shared += 3; return this.shared; }
            writeComputed(key, value) { super[key] = value; }
            computed(key) { return super[key](); }
            static identityBase() { return super.identity(); }
            static kind() { return super.kind() + ":derived"; }
            static rejectPrototype() { super.prototype = 1; }
        }
        Parent = function Replacement() {};
        const instance = new Derived(40);
        instance.write(42);
        const old = instance.bump();
        const compound = instance.compound();
        instance.writeComputed("shared", 9);
        const extracted = instance.readBase;
        let extractedName = "";
        try { extracted(); } catch (error) { extractedName = error.name; }
        let readonlyName = "";
        try { Derived.rejectPrototype(); }
        catch (error) { readonlyName = error.name; }

        function nested() {
            function inner() { return new.target; }
            return inner();
        }

        bare === undefined && constructed === Ordinary &&
        defaultBare === undefined && defaultConstructed === DefaultTarget &&
        constructorDefault === ConstructorDefault &&
        instance instanceof Derived && instance instanceof Middle &&
        instance instanceof Base && instance.createdBy === Derived &&
        instance.fromConstructor === 40 && instance.readBase() === 40 &&
        instance.computed("read") === 40 && compound === 4 &&
        instance.target() === undefined && Base.target() === undefined &&
        instance.shared === 9 && Base.prototype.shared === 1 && old === 1 &&
        Derived.identityBase() === Derived &&
        Derived.kind() === "base:derived" &&
        extractedName === "TypeError" && readonlyName === "TypeError" &&
        nested() === undefined;
    )TS");
    CHECK(value.is_boolean());
    CHECK(value.as_boolean());
}

void test_heritage_evaluation_default_forwarding_and_errors() {
    const auto value = execute_value(R"TS(
        let evaluations = 0;
        let order = "";
        function FunctionBase(a, b) {
            this.value = a * 10 + b;
            this.createdBy = new.target;
        }
        FunctionBase.prototype.read = function () { return this.value; };
        const registry = { Base: FunctionBase };
        function selectBase() { evaluations++; return registry.Base; }
        class Derived<T> extends selectBase() {}
        class MemberDerived<T> extends registry.Base<T> {}
        function first() { order += "a"; return 4; }
        function second() { order += "b"; return 2; }
        const instance = new Derived(first(), second());
        const member = new MemberDerived(2, 1);
        let explicitOrder = "";
        function explicitFirst() { explicitOrder += "x"; return 3; }
        function explicitSecond() { explicitOrder += "y"; return 4; }
        class Explicit extends FunctionBase {
            constructor() { super(explicitFirst(), explicitSecond()); }
        }
        const explicit = new Explicit();
        function ReplacingBase() { return { value: 6 }; }
        class ReplacingDerived extends ReplacingBase {
            constructor() { super(); this.value += 1; }
        }
        const replacing = new ReplacingDerived();

        let invalid = "";
        function InvalidPrototype() {}
        InvalidPrototype.prototype = 1;
        try { class Invalid extends InvalidPrototype {} }
        catch (error) { invalid = error.name; }

        let tdz = "";
        try { class Self extends Self {} }
        catch (error) { tdz = error.name; }

        evaluations === 1 && order === "ab" && instance.value === 42 &&
        instance.read() === 42 && instance.createdBy === Derived &&
        member.value === 21 && member.createdBy === MemberDerived &&
        explicitOrder === "xy" && explicit.value === 34 &&
        explicit.createdBy === Explicit &&
        replacing.value === 7 && !(replacing instanceof ReplacingDerived) &&
        invalid === "TypeError" && tdz === "ReferenceError";
    )TS");
    CHECK(value.is_boolean());
    CHECK(value.as_boolean());
}

void test_inheritance_error_source_spans() {
    const auto check_runtime_span = [](
        const std::string& source,
        const std::string_view operation,
        const RuntimeErrorKind kind) {
        const auto result = Engine{}.execute(source, "inheritance-span.ts");
        CHECK(result.diagnostics.empty());
        CHECK(result.runtime_error.has_value());
        CHECK(result.runtime_error->kind == kind);
        const auto begin = source.find(operation);
        CHECK(begin != std::string::npos);
        CHECK(result.runtime_error->span.begin == begin);
        CHECK(result.runtime_error->span.end == begin + operation.size());
        CHECK(!result.runtime_error->stack_trace.empty());
    };

    check_runtime_span(
        "class Bad extends 1 {}", "1", RuntimeErrorKind::type_error);
    check_runtime_span(
        "class B {} class D extends B { constructor() { this.value = 1; } } "
        "new D();",
        "this", RuntimeErrorKind::reference_error);
    check_runtime_span(
        "class N extends null { constructor() { super(); } } new N();",
        "super()", RuntimeErrorKind::type_error);
    check_runtime_span(
        "class B {} class D extends B { constructor() { super(); return 1; } } "
        "new D();",
        "return 1;", RuntimeErrorKind::type_error);
    check_runtime_span(
        "class N extends null { constructor() { return {}; } "
        "read() { return super.value; } } const read = N.prototype.read; read();",
        "super.value", RuntimeErrorKind::type_error);
}

void test_class_bindings_expressions_and_fresh_captures() {
    const auto expressions = execute_value(R"TS(
        const Anonymous = class {
            constructor(value) { this.value = value; }
            read() { return this.value; }
        };
        const Named = class Inner {
            static identity() { return Inner; }
        };
        const leaked = typeof Inner;
        const value = new Anonymous(42);
        value.read() === 42 && Named.identity() === Named &&
            leaked === "undefined" && typeof Anonymous === "function";
    )TS");
    CHECK(expressions.is_boolean());
    CHECK(expressions.as_boolean());

    const auto inheritance_expressions = execute_value(R"TS(
        class Base {
            constructor(value) { this.value = value; }
            read() { return this.value; }
            static identity() { return this; }
        }
        const Anonymous = class extends Base {};
        const Named = class Inner extends Base {
            self() { return Inner; }
            readBase() { return super.read(); }
            static base() { return super.identity(); }
        };
        const anonymous = new Anonymous(20);
        const named = new Named(22);
        anonymous instanceof Base && anonymous instanceof Anonymous &&
        named instanceof Base && named instanceof Named &&
        named.self() === Named && named.readBase() === 22 &&
        Named.base() === Named && typeof Inner === "undefined" &&
        anonymous.read() + named.readBase() === 42;
    )TS");
    CHECK(inheritance_expressions.is_boolean());
    CHECK(inheritance_expressions.as_boolean());

    const auto mutable_outer_immutable_inner = execute_value(R"TS(
        class Box {
            static identity() { return Box; }
            static replaceInner() { Box = 1; }
        }
        const Original = Box;
        let innerError = "";
        try { Original.replaceInner(); }
        catch (error) { innerError = error.name; }
        Box = 42;
        Original.identity() === Original && Box === 42 &&
            innerError === "TypeError";
    )TS");
    CHECK(mutable_outer_immutable_inner.is_boolean());
    CHECK(mutable_outer_immutable_inner.as_boolean());

    const auto tdz = execute_value(R"TS(
        let names = "";
        try {
            Box;
            class Box {}
        } catch (error) {
            names = error.name;
        }
        try {
            typeof Other;
            class Other {}
        } catch (error) {
            names += ":" + error.name;
        }
        names;
    )TS");
    CHECK(tdz.is_string());
    CHECK(tdz.as_string() == "ReferenceError:ReferenceError");

    const auto fresh = execute_value(R"TS(
        class Base { base() { return 10; } }
        const classes = [];
        for (let i = 0; i < 2; i++) {
            classes[i] = class extends Base {
                value() { return super.base() + i; }
            };
        }
        const first = new classes[0]();
        const second = new classes[1]();
        first.value() * 10 + second.value() +
            (classes[0] === classes[1] ? 100 : 0);
    )TS");
    check_number(fresh, 111.0);
}

void test_class_constructor_and_method_call_policies() {
    const auto return_normalization = execute_value(R"TS(
        class Empty {}
        class PrimitiveReturn {
            constructor() { this.value = 1; return 42; }
        }
        class ObjectReturn {
            constructor() { this.value = 1; return { value: 2 }; }
        }
        class ArrayReturn { constructor() { return [3]; } }
        class FunctionReturn {
            constructor() { return function replacement() {}; }
        }
        const empty = new Empty();
        const primitive = new PrimitiveReturn();
        const object = new ObjectReturn();
        const array = new ArrayReturn();
        const callable = new FunctionReturn();
        (empty instanceof Empty ? 10000 : 0) + primitive.value * 1000 +
            object.value * 100 + array[0] * 10 +
            (typeof callable === "function" ? 4 : 0);
    )TS");
    check_number(return_normalization, 11234.0);

    const auto default_uses_receiver = execute_value(R"TS(
        class WithDefault {
            constructor(value = this.seed) { this.value = value; }
        }
        WithDefault.prototype.seed = 42;
        new WithDefault().value;
    )TS");
    check_number(default_uses_receiver, 42.0);

    const auto receiver_and_identity = execute_value(R"TS(
        class Counter {
            increment() { this.value++; return this; }
            increment() { this.value += 2; return this; }
            static setValue(value) { this.value = value; return this; }
        }
        const first = new Counter();
        const second = new Counter();
        first.value = 40;
        Counter.setValue(42);
        first.increment();
        first.increment === second.increment &&
            first.increment === Counter.prototype.increment &&
            first.value === 42 && Counter.value === 42;
    )TS");
    CHECK(receiver_and_identity.is_boolean());
    CHECK(receiver_and_identity.as_boolean());

    const auto literal_names = execute_value(R"TS(
        class NamedMethods {
            ;
            "read"() { return 20; }
            1() { return 22; }
            static "create"() { return new NamedMethods(); }
        }
        const value = NamedMethods["create"]();
        value["read"]() + value[1]();
    )TS");
    check_number(literal_names, 42.0);

    const auto class_call_order = execute_value(R"TS(
        let order = "";
        class Box {
            constructor(value) { order += "c"; this.value = value; }
        }
        function argument() { order += "a"; return 42; }
        try { Box(argument()); }
        catch (error) { order += ":" + error.name; }
        order;
    )TS");
    CHECK(class_call_order.is_string());
    CHECK(class_call_order.as_string() == "a:TypeError");

    const auto method_boundaries = execute_value(R"TS(
        let order = "";
        class Box {
            read(value) { order += "m"; return this.value + value; }
        }
        const box = new Box();
        box.value = 42;
        const read = box.read;
        let bare = "";
        try { read(); } catch (error) { bare = error.name; }
        function argument() { order += "a"; return 1; }
        let construct = "";
        try { new read(argument()); }
        catch (error) { construct = error.name; }
        bare + ":" + construct + ":" + order + ":" +
            (read.prototype === undefined);
    )TS");
    CHECK(method_boundaries.is_string());
    CHECK(method_boundaries.as_string() == "TypeError:TypeError:ma:true");

    const auto abrupt_identity = execute_value(R"TS(
        const marker = { value: 1 };
        let caught;
        class Throwing {
            constructor() {
                try { throw marker; }
                finally { marker.value += 2; }
            }
        }
        class Worker {
            run() {
                try { return 40; }
                finally { this.finalized = 2; }
            }
        }
        try { new Throwing(); }
        catch (error) { caught = error; }
        const worker = new Worker();
        const returned = worker.run();
        caught === marker && marker.value === 3
            ? returned + worker.finalized
            : 0;
    )TS");
    check_number(abrupt_identity, 42.0);
}

void test_class_prototype_writability_and_allocation_faults() {
    const auto writable_boundary = execute_value(R"TS(
        function Ordinary() {}
        const ordinaryReplacement = {};
        Ordinary.prototype = ordinaryReplacement;

        class Box {}
        const original = Box.prototype;
        let name = "";
        try { Box.prototype = {}; }
        catch (error) { name = error.name; }
        Box.prototype.constructor = 42;

        Ordinary.prototype === ordinaryReplacement &&
            Box.prototype === original && Box.prototype.constructor === 42 &&
            name === "TypeError";
    )TS");
    CHECK(writable_boundary.is_boolean());
    CHECK(writable_boundary.as_boolean());

    const auto fault_name = [](const std::size_t limit,
                               const std::string& source) {
        tsc::vm::EngineOptions options;
        options.interpreter.heap_allocation_limit = limit;
        const auto result = Engine{options}.execute(source, "class-limit.ts");
        if (!result.diagnostics.empty() || result.runtime_error || !result.value) {
            throw std::runtime_error("class allocation fault was not catchable");
        }
        CHECK(result.value->is_string());
        return result.value->as_string();
    };
    CHECK(fault_name(3U, R"TS(
        let result = "";
        try { class BeforeConstructor {} }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
    CHECK(fault_name(4U, R"TS(
        let result = "";
        try { class AtMethod { value() { return 1; } } }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
    CHECK(fault_name(5U, R"TS(
        let result = "";
        try { class AtInstall { value() { return 1; } } }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
    CHECK(fault_name(4U, R"TS(
        let result = "";
        class AtInstance {}
        try { new AtInstance(); }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
    CHECK(fault_name(8U, R"TS(
        let result = "";
        class Base {}
        class Derived extends Base {}
        try { new Derived(); }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
    CHECK(fault_name(12U, R"TS(
        let result = "";
        class Base {}
        class Middle extends Base {}
        class Leaf extends Middle {}
        try { new Leaf(); }
        catch (error) { result = error.name; }
        result;
    )TS") == "TypeError");
}

void test_reference_error_source_and_stack_trace() {
    const std::string source =
        "function outer() {\n"
        "    function inner() {\n"
        "        return value;\n"
        "        let value = 1;\n"
        "    }\n"
        "    return inner();\n"
        "}\n"
        "outer();\n";
    const auto result = Engine{}.execute(source, "vm-test.ts");
    check_reference_error(result);

    const auto& error = *result.runtime_error;
    CHECK(error.file_name == "vm-test.ts");
    CHECK(error.span.begin < error.span.end);
    CHECK(error.span.end <= source.size());
    CHECK(source.substr(error.span.begin, error.span.end - error.span.begin) ==
          "value");
    CHECK(error.position.line == 2U);
    CHECK(error.position.column_utf16 == 15U);
    CHECK(error.stack_trace.size() >= 3U);
    CHECK(std::any_of(error.stack_trace.begin(), error.stack_trace.end(),
                      [](const auto& frame) {
                          return frame.function_name == "inner";
                      }));
    CHECK(std::any_of(error.stack_trace.begin(), error.stack_trace.end(),
                      [](const auto& frame) {
                          return frame.function_name == "outer";
                      }));
    const auto formatted = error.format();
    CHECK(formatted.find("before initialization") != std::string::npos);
    CHECK(formatted.find("inner") != std::string::npos);
    CHECK(formatted.find("outer") != std::string::npos);
}

void test_new_and_instanceof_error_source_spans() {
    {
        const std::string source = "new 1(42);";
        const auto result = Engine{}.execute(source, "new-error.ts");
        CHECK(result.diagnostics.empty());
        CHECK(result.runtime_error.has_value());
        CHECK(result.runtime_error->kind == RuntimeErrorKind::type_error);
        CHECK(result.runtime_error->span.begin == 0U);
        CHECK(result.runtime_error->span.end == source.size() - 1U);
        CHECK(result.runtime_error->file_name == "new-error.ts");
        CHECK(!result.runtime_error->stack_trace.empty());
        CHECK(result.runtime_error->thrown_value.has_value());
        const auto stack =
            result.runtime_error->thrown_value->get_own_property("stack");
        CHECK(stack.has_value() && stack->is_string());
        CHECK(stack->as_string().find("new-error.ts:1:1") !=
              std::string::npos);
    }

    {
        const std::string source = "({}) instanceof 1;";
        const auto result = Engine{}.execute(source, "instanceof-error.ts");
        CHECK(result.diagnostics.empty());
        CHECK(result.runtime_error.has_value());
        CHECK(result.runtime_error->kind == RuntimeErrorKind::type_error);
        CHECK(result.runtime_error->span.begin == 0U);
        CHECK(result.runtime_error->span.end == source.size() - 1U);
        CHECK(result.runtime_error->file_name == "instanceof-error.ts");
        CHECK(!result.runtime_error->stack_trace.empty());
    }

    const auto check_class_error_span = [](
        const std::string& source, const std::string_view operation) {
        const auto result = Engine{}.execute(source, "class-error.ts");
        CHECK(result.diagnostics.empty());
        CHECK(result.runtime_error.has_value());
        CHECK(result.runtime_error->kind == RuntimeErrorKind::type_error);
        const auto begin = source.find(operation);
        CHECK(begin != std::string::npos);
        CHECK(result.runtime_error->span.begin == begin);
        CHECK(result.runtime_error->span.end == begin + operation.size());
    };
    check_class_error_span("class Box {}\nBox(1);", "Box(1)");
    check_class_error_span(
        "class Box { read() {} }\nconst read = new Box().read;\nnew read(1);",
        "new read(1)");
    check_class_error_span("class Box {}\nBox.prototype = {};",
                           "Box.prototype = {}");
}

void test_runtime_throw_and_stack_trace() {
    const auto result = execute(R"TS(
        function inner() { throw "boom"; }
        function outer() { return inner(); }
        outer();
    )TS");
    CHECK(result.diagnostics.empty());
    CHECK(!result.value.has_value());
    CHECK(result.runtime_error.has_value());
    CHECK(result.runtime_error->kind == RuntimeErrorKind::uncaught_exception);
    CHECK(result.runtime_error->thrown_value.has_value());
    CHECK(result.runtime_error->thrown_value->is_string());
    CHECK(result.runtime_error->thrown_value->as_string() == "boom");
    CHECK(result.runtime_error->stack_trace.size() >= 3);
    const auto formatted = result.runtime_error->format();
    CHECK(formatted.find("inner") != std::string::npos);
    CHECK(formatted.find("outer") != std::string::npos);
    CHECK(formatted.find("vm-test.ts") != std::string::npos);

    const auto type_error = execute("const value = 1; value();");
    CHECK(type_error.diagnostics.empty());
    CHECK(type_error.runtime_error.has_value());
    CHECK(type_error.runtime_error->kind == RuntimeErrorKind::type_error);
    CHECK(type_error.runtime_error->position.line == 0);
}

void test_instruction_limit() {
    tsc::vm::EngineOptions options;
    options.interpreter.instruction_limit = 100;
    const auto result = Engine{options}.execute("while (true) {}", "limit.ts");
    CHECK(result.diagnostics.empty());
    CHECK(result.runtime_error.has_value());
    CHECK(result.runtime_error->kind == RuntimeErrorKind::instruction_limit);
    CHECK(result.runtime_error->file_name == "limit.ts");

    const auto classic_for =
        Engine{options}.execute("for (;;) {}", "for-limit.ts");
    CHECK(classic_for.diagnostics.empty());
    CHECK(classic_for.runtime_error.has_value());
    CHECK(classic_for.runtime_error->kind == RuntimeErrorKind::instruction_limit);
}

void test_heap_allocation_limit_is_safe_and_catchable() {
    tsc::vm::EngineOptions options;
    options.interpreter.heap_allocation_limit = 2U;
    options.interpreter.emergency_error_object_limit = 4U;
    const auto result = Engine{options}.execute(R"TS(
        let outcome = "";
        try {
            const value = {};
            value.first = 1;
            value.second = 2;
        } catch (error) {
            outcome = error.name + ":" + typeof error.stack;
        }
        outcome;
    )TS", "heap-limit.ts");
    CHECK(result.diagnostics.empty());
    CHECK(!result.runtime_error.has_value());
    CHECK(result.value.has_value());
    CHECK(result.value->is_string());
    CHECK(result.value->as_string() == "TypeError:string");

    tsc::vm::EngineOptions function_options;
    function_options.interpreter.heap_allocation_limit = 3U;
    function_options.interpreter.emergency_error_object_limit = 4U;
    const auto function_result = Engine{function_options}.execute(R"TS(
        let outcome = "";
        try {
            const value = function () {};
            value;
        } catch (error) {
            outcome = error.name + ":" + typeof error.stack;
        }
        outcome;
    )TS", "function-heap-limit.ts");
    CHECK(function_result.diagnostics.empty());
    CHECK(!function_result.runtime_error.has_value());
    CHECK(function_result.value.has_value());
    CHECK(function_result.value->is_string());
    CHECK(function_result.value->as_string() == "TypeError:string");

    tsc::vm::EngineOptions construct_options;
    construct_options.interpreter.heap_allocation_limit = 4U;
    construct_options.interpreter.emergency_error_object_limit = 4U;
    const auto construct_result = Engine{construct_options}.execute(R"TS(
        function Constructor() {}
        let outcome = "";
        try {
            new Constructor();
        } catch (error) {
            outcome = error.name + ":" + typeof error.stack;
        }
        outcome;
    )TS", "construct-heap-limit.ts");
    CHECK(construct_result.diagnostics.empty());
    CHECK(!construct_result.runtime_error.has_value());
    CHECK(construct_result.value.has_value());
    CHECK(construct_result.value->is_string());
    CHECK(construct_result.value->as_string() == "TypeError:string");

    tsc::vm::EngineOptions zero_options;
    zero_options.interpreter.heap_allocation_limit = 0U;
    const auto primitive_only = Engine{zero_options}.execute(
        "let value = 40; value += 2; value;", "zero-heap.ts");
    CHECK(primitive_only.succeeded());
    CHECK(primitive_only.value.has_value());
    check_number(*primitive_only.value, 42.0);
}

void test_prototype_depth_limit_is_catchable() {
    tsc::vm::EngineOptions options;
    options.interpreter.maximum_prototype_depth = 0U;
    const auto result = Engine{options}.execute(R"TS(
        function Constructor() {}
        const value = new Constructor();
        let score = 0;
        try {
            value.missing;
        } catch (error) {
            if (error.name === "TypeError") score += 1;
        }
        try {
            value instanceof Constructor;
        } catch (error) {
            if (error.name === "TypeError") score += 2;
        }
        score;
    )TS", "prototype-limit.ts");
    CHECK(result.succeeded());
    CHECK(result.value.has_value());
    check_number(*result.value, 3.0);
}

void test_execution_arena_breaks_closure_cycles() {
    std::weak_ptr<const tsc::frontend::SourceText> completed_source;
    {
        auto result = execute(R"TS(
            function recursive() { return recursive; }
            0;
        )TS");
        CHECK(result.succeeded());
        completed_source = result.source;
    }
    CHECK(completed_source.expired());

    Value escaped = Value::undefined();
    std::weak_ptr<const tsc::frontend::SourceText> escaped_source;
    {
        auto result = execute(R"TS(
            function recursive() { return recursive; }
            recursive;
        )TS");
        CHECK(result.succeeded());
        CHECK(result.value->is_function());
        escaped = *result.value;
        escaped_source = result.source;
    }
    CHECK(!escaped_source.expired());
    escaped = Value::undefined();
    CHECK(escaped_source.expired());

    Value escaped_instance = Value::undefined();
    std::weak_ptr<const tsc::frontend::SourceText> escaped_instance_source;
    {
        auto result = execute(R"TS(
            function Constructor() { this.answer = 42; }
            new Constructor();
        )TS");
        CHECK(result.succeeded());
        CHECK(result.value->is_object());
        CHECK(result.value->has_lifetime_anchor());
        escaped_instance = *result.value;
        escaped_instance_source = result.source;
    }
    CHECK(!escaped_instance_source.expired());
    const auto answer = escaped_instance.get_own_property("answer");
    CHECK(answer.has_value());
    check_number(*answer, 42.0);
    escaped_instance = Value::undefined();
    CHECK(escaped_instance_source.expired());
}

void test_call_depth_limit() {
    tsc::vm::EngineOptions options;
    options.interpreter.instruction_limit = 10'000;
    options.interpreter.maximum_call_depth = 8;
    const auto result = Engine{options}.execute(R"TS(
        function dive() { return dive(); }
        dive();
    )TS", "depth.ts");
    CHECK(result.diagnostics.empty());
    CHECK(result.runtime_error.has_value());
    CHECK(result.runtime_error->kind == RuntimeErrorKind::stack_overflow);
    CHECK(result.runtime_error->stack_trace.size() == 8U);
}

void test_compile_time_diagnostics() {
    CHECK(has_diagnostic(execute("missing + 1;"),
                         DiagnosticCode::unknown_identifier));
    CHECK(has_diagnostic(execute("let same = 1; let same = 2;"),
                         DiagnosticCode::duplicate_lexical_declaration));
    CHECK(has_diagnostic(execute("const fixed = 1; fixed = 2;"),
                         DiagnosticCode::assignment_to_const));
    const auto supported_class = execute("class Supported {} typeof Supported;");
    CHECK(supported_class.diagnostics.empty());
    CHECK(supported_class.succeeded());
    CHECK(has_diagnostic(execute("break;"),
                         DiagnosticCode::invalid_break_statement));
    CHECK(has_diagnostic(execute("interface OnlyType {} OnlyType;"),
                         DiagnosticCode::unknown_identifier));
    CHECK(has_diagnostic(execute("010;"),
                         DiagnosticCode::unsupported_runtime_syntax));
    CHECK(has_diagnostic(execute("if (true) let leaked = 1; leaked;"),
                         DiagnosticCode::unsupported_runtime_syntax));

    const auto named_cascade = execute(
        "const f = function named() { return missing; }; f();");
    CHECK(has_diagnostic(named_cascade,
                         DiagnosticCode::unknown_identifier));
    CHECK(!has_diagnostic(named_cascade,
                          DiagnosticCode::unsupported_runtime_syntax));

    const auto parameter_cascade = execute(
        "function f({value}) { return value; } f(undefined);");
    CHECK(has_diagnostic(parameter_cascade,
                         DiagnosticCode::unsupported_runtime_syntax));
    CHECK(!has_diagnostic(parameter_cascade, DiagnosticCode::unknown_identifier));

    const auto export_cascade = execute("export const value = missing;");
    CHECK(has_diagnostic(export_cascade,
                         DiagnosticCode::unsupported_runtime_syntax));
    CHECK(!has_diagnostic(export_cascade, DiagnosticCode::unknown_identifier));

    CHECK(has_diagnostic(
        execute("function bad(value: number, this: string) { return value; }"),
        DiagnosticCode::unsupported_runtime_syntax));
    CHECK(has_diagnostic(execute("import { value } from \"module\";"),
                         DiagnosticCode::unsupported_runtime_syntax));
    CHECK(has_diagnostic(execute("@sealed class Decorated {}"),
                         DiagnosticCode::unsupported_runtime_syntax));
    CHECK(has_diagnostic(execute("async function task() { return 1; }"),
                         DiagnosticCode::unsupported_runtime_syntax));

    constexpr std::string_view new_target_source = "new.target;";
    const auto new_target = execute(std::string{new_target_source});
    CHECK(new_target.diagnostics.size() == 1U);
    CHECK(new_target.diagnostics.front().code ==
          DiagnosticCode::unsupported_runtime_syntax);
    const auto new_target_begin = new_target_source.find("new.target");
    CHECK(new_target_begin != std::string_view::npos);
    CHECK(new_target.diagnostics.front().span.begin == new_target_begin);
    CHECK(new_target.diagnostics.front().span.end ==
          new_target_begin + std::string_view{"new.target"}.size());
    CHECK(!new_target.module);

    const auto invalid_new_meta = execute("new.foo;");
    CHECK(has_diagnostic(invalid_new_meta, DiagnosticCode::unexpected_token));
    CHECK(!has_diagnostic(invalid_new_meta,
                          DiagnosticCode::unsupported_runtime_syntax));
    CHECK(!invalid_new_meta.module);
}

void test_bytecode_dump_is_deterministic() {
    const auto first = execute("function add(a: number, b: number) { return a + b; } add(1, 2);");
    const auto second = execute("function add(a: number, b: number) { return a + b; } add(1, 2);");
    CHECK(first.succeeded());
    CHECK(second.succeeded());
    CHECK(first.module);
    CHECK(second.module);
    CHECK(first.module->dump() == second.module->dump());
    CHECK(first.module->dump().find("make_closure") != std::string::npos);
    CHECK(first.module->dump().find("source=\"vm-test.ts\"") != std::string::npos);
}

void run_test(const std::string_view name, void (*test)()) {
    try {
        test();
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + ": " + error.what());
    }
}

} // namespace

int main() {
    try {
        run_test("factorial_recursion", test_factorial_recursion);
        run_test("temporal_dead_zone_and_var_initialization",
                 test_temporal_dead_zone_and_var_initialization);
        run_test("closure_and_default_parameter", test_closure_and_default_parameter);
        run_test("named_function_expressions", test_named_function_expressions);
        run_test("nested_scopes_and_shadowing", test_nested_scopes_and_shadowing);
        run_test("for_per_iteration_environments",
                 test_for_per_iteration_environments);
        run_test("loops_break_continue_and_labels", test_loops_break_continue_and_labels);
        run_test("short_circuit_and_compound_assignments",
                 test_short_circuit_and_compound_assignments);
        run_test("strings_arguments_and_evaluation_order",
                 test_strings_arguments_and_evaluation_order);
        run_test("primitive_semantics_and_updates", test_primitive_semantics_and_updates);
        run_test("object_identity_literals_and_const_mutation",
                 test_object_identity_literals_and_const_mutation);
        run_test("array_literals_indices_holes_and_length",
                 test_array_literals_indices_holes_and_length);
        run_test("property_references_updates_and_single_evaluation",
                 test_property_references_updates_and_single_evaluation);
        run_test("receiver_calls_and_strict_this",
                 test_receiver_calls_and_strict_this);
        run_test("function_and_var_hoisting", test_function_and_var_hoisting);
        run_test("sequence_conditional_and_type_erasure",
                 test_sequence_conditional_and_type_erasure);
        run_test("try_catch_semantics", test_try_catch_semantics);
        run_test("try_finally_completions", test_try_finally_completions);
        run_test("object_throw_identity_and_catchable_error_objects",
                 test_object_throw_identity_and_catchable_error_objects);
        run_test("typeof_unresolved_and_object_operation_boundaries",
                 test_typeof_unresolved_and_object_operation_boundaries);
        run_test("objects_across_closures_loops_catch_and_finally",
                 test_objects_across_closures_loops_catch_and_finally);
        run_test("complex_object_array_closure_program",
                 test_complex_object_array_closure_program);
        run_test("function_objects_are_unified_property_bearing_values",
                 test_function_objects_are_unified_property_bearing_values);
        run_test("new_receiver_prototype_and_return_semantics",
                 test_new_receiver_prototype_and_return_semantics);
        run_test("new_evaluation_order_errors_and_abrupt_completion",
                 test_new_evaluation_order_errors_and_abrupt_completion);
        run_test("instanceof_identity_and_error_boundary",
                 test_instanceof_identity_and_error_boundary);
        run_test("constructors_in_closures_loops_and_finally",
                 test_constructors_in_closures_loops_and_finally);
        run_test("base_classes_required_vertical_slice",
                 test_base_classes_required_vertical_slice);
        run_test("single_inheritance_required_vertical_slice",
                 test_single_inheritance_required_vertical_slice);
        run_test("derived_this_return_and_extends_null_semantics",
                 test_derived_this_return_and_extends_null_semantics);
        run_test("super_references_inheritance_and_new_target",
                 test_super_references_inheritance_and_new_target);
        run_test("heritage_evaluation_default_forwarding_and_errors",
                 test_heritage_evaluation_default_forwarding_and_errors);
        run_test("inheritance_error_source_spans",
                 test_inheritance_error_source_spans);
        run_test("class_bindings_expressions_and_fresh_captures",
                 test_class_bindings_expressions_and_fresh_captures);
        run_test("class_constructor_and_method_call_policies",
                 test_class_constructor_and_method_call_policies);
        run_test("class_prototype_writability_and_allocation_faults",
                 test_class_prototype_writability_and_allocation_faults);
        run_test("reference_error_source_and_stack_trace",
                 test_reference_error_source_and_stack_trace);
        run_test("new_and_instanceof_error_source_spans",
                 test_new_and_instanceof_error_source_spans);
        run_test("runtime_throw_and_stack_trace", test_runtime_throw_and_stack_trace);
        run_test("instruction_limit", test_instruction_limit);
        run_test("heap_allocation_limit_is_safe_and_catchable",
                 test_heap_allocation_limit_is_safe_and_catchable);
        run_test("prototype_depth_limit_is_catchable",
                 test_prototype_depth_limit_is_catchable);
        run_test("execution_arena_breaks_closure_cycles",
                 test_execution_arena_breaks_closure_cycles);
        run_test("call_depth_limit", test_call_depth_limit);
        run_test("compile_time_diagnostics", test_compile_time_diagnostics);
        run_test("bytecode_dump_is_deterministic", test_bytecode_dump_is_deterministic);
        std::cout << "all VM end-to-end tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
