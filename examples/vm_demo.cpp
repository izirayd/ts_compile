#include <tsc/runtime/value.hpp>
#include <tsc/vm/engine.hpp>

#include <cstdint>
#include <iostream>
#include <string>

int main() {
    tsc::vm::Engine engine;
    auto result = engine.execute(R"TS(
        class Base<T> {
            constructor(start: number = 0) {
                this.value = start;
                this.createdBy = new.target;
            }

            add(delta: number) {
                this.value += delta;
                return this;
            }

            static create(start: number) {
                return new this(start);
            }

            static kind() {
                return "base";
            }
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

            static create(start: number) {
                return super.create(start);
            }

            static kind() {
                return super.kind() + ":counter";
            }
        }

        const counters = [];

        for (let i = 0; i < 2; i++) {
            counters[i] = Counter.create(i);
        }

        try {
            counters[0].add(5);
            counters[1].add(10);
        } finally {
            counters[0].add(2);
        }

        (Counter.prototype.constructor === Counter &&
         counters[0] instanceof Counter &&
         counters[0] instanceof Base &&
         counters[1] instanceof Counter &&
         counters[0].createdBy === Counter &&
         counters[0].add === Counter.prototype.add &&
         Counter.kind() === "base:counter")
            ? counters[0].value * 100 + counters[1].value
            : 0;
    )TS", "vm-demo.ts");

    for (const auto& diagnostic : result.diagnostics) {
        if (result.source) {
            std::cerr << tsc::frontend::format_diagnostic(*result.source, diagnostic)
                      << '\n';
        } else {
            std::cerr << "diagnostic "
                      << static_cast<std::uint16_t>(diagnostic.code) << ": "
                      << diagnostic.message << '\n';
        }
    }
    if (result.runtime_error) {
        std::cerr << result.runtime_error->format() << '\n';
        return 1;
    }
    if (!result.value) {
        return 1;
    }

    if (!result.value->is_number()) {
        std::cerr << "vm demo produced an unexpected non-number result\n";
        return 1;
    }

    std::cout << "result = " << result.value->as_number() << "\n\n"
              << result.module->dump();
    return 0;
}
