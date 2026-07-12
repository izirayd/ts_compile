#include <tsc/machine.hpp>

#include <cstdint>
#include <iostream>
#include <utility>

namespace {

tsc::mc::CodeBuffer make_version(const std::int32_t increment) {
    using namespace tsc::mc::x64;

    Assembler assembler;
    assembler.endbr64()
             .mov(Reg::rax, Reg::rcx)
             .add(Reg::rax, increment)
             .ret();
    return std::move(assembler).finish();
}

} // namespace

int main() {
    using namespace tsc::mc;

    using Signature = std::int64_t(std::int64_t);

    CodeArena arena;
    const auto code_v1 = make_version(1);
    const auto v1 = arena.publish<Signature>(code_v1);
    FunctionSlot<Signature> function(v1);

    const auto before_update = function(10);

    const auto code_v2 = make_version(2);
    const auto v2 = arena.publish<Signature>(code_v2);
    function.update(v2);

    const auto after_update = function(10);
    const auto old_handle = v1(10);

    std::cout << "slot before update: " << before_update << '\n'
              << "slot after update:  " << after_update << '\n'
              << "old v1 handle:      " << old_handle << '\n';

    return before_update == 11 && after_update == 12 && old_handle == 11 ? 0 : 1;
}
