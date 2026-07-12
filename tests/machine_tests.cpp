#include <tsc/machine.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using tsc::mc::CodeBuffer;
using tsc::mc::CodeArena;
using tsc::mc::ExecutableMemory;
using tsc::mc::FunctionSlot;
using tsc::mc::x64::Assembler;
using tsc::mc::x64::Condition;
using tsc::mc::x64::Reg;

void check(const bool condition, const std::string_view expression, const int line) {
    if (!condition) {
        throw std::runtime_error("check failed at line " + std::to_string(line) + ": " +
                                 std::string(expression));
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

void check_bytes(const std::span<const std::byte> actual,
                 const std::initializer_list<unsigned> expected) {
    CHECK(actual.size() == expected.size());
    std::size_t index = 0;
    for (const auto value : expected) {
        CHECK(std::to_integer<unsigned>(actual[index]) == value);
        ++index;
    }
}

CodeBuffer make_unary_version(const std::int32_t increment,
                              const std::uint64_t spin_iterations = 0) {
    Assembler assembler;
    if (spin_iterations != 0) {
        const auto loop = assembler.make_label();
        assembler.mov(Reg::rdx, spin_iterations)
                 .bind(loop)
                 .sub(Reg::rdx, 1)
                 .cmp(Reg::rdx, 0)
                 .jcc(Condition::not_equal, loop);
    }
    assembler.mov(Reg::rax, Reg::rcx).add(Reg::rax, increment).ret();
    return std::move(assembler).finish();
}

void check_rx_page(const void* const address) {
    MEMORY_BASIC_INFORMATION info{};
    CHECK(VirtualQuery(address, &info, sizeof(info)) == sizeof(info));
    CHECK(info.State == MEM_COMMIT);
    CHECK(info.Protect == PAGE_EXECUTE_READ);
}

std::atomic<bool> blocking_call_entered{false};
std::atomic<bool> release_blocking_call{false};

std::int64_t blocking_target(const std::int64_t value) noexcept {
    blocking_call_entered.store(true, std::memory_order_release);
    while (!release_blocking_call.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    return value + 1;
}

CodeBuffer make_blocking_version() {
    // Windows x64 requires 32 bytes of shadow space and 16-byte stack
    // alignment at the indirect call. FF /2 with ModRM 11 010 000 is call rax.
    constexpr std::array call_rax{std::byte{0xFF}, std::byte{0xD0}};

    Assembler assembler;
    assembler.endbr64()
             .sub(Reg::rsp, 40)
             .mov(Reg::rax,
                  static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&blocking_target)))
             .raw(call_rax)
             .add(Reg::rsp, 40)
             .ret();
    return std::move(assembler).finish();
}

void test_immediate_encoding() {
    Assembler assembler;
    assembler.mov(Reg::rax, std::uint64_t{0x1122334455667788}).ret();
    const auto code = std::move(assembler).finish();
    check_bytes(code.bytes(), {0x48, 0xB8, 0x88, 0x77, 0x66, 0x55,
                               0x44, 0x33, 0x22, 0x11, 0xC3});
}

void test_rex_encoding() {
    Assembler assembler;
    assembler.mov(Reg::r9, Reg::r10).add(Reg::r15, Reg::r8).ret();
    const auto code = std::move(assembler).finish();
    check_bytes(code.bytes(), {0x4D, 0x89, 0xD1, 0x4D, 0x01, 0xC7, 0xC3});
}

void test_label_fixups() {
    Assembler forward;
    const auto target = forward.make_label();
    forward.jmp(target).nop().bind(target).ret();
    const auto forward_code = std::move(forward).finish();
    check_bytes(forward_code.bytes(), {0xE9, 0x01, 0x00, 0x00, 0x00, 0x90, 0xC3});

    Assembler backward;
    const auto start = backward.make_label();
    backward.bind(start).nop().jmp(start);
    const auto backward_code = std::move(backward).finish();
    check_bytes(backward_code.bytes(), {0x90, 0xE9, 0xFA, 0xFF, 0xFF, 0xFF});
}

void test_buffer_concatenation() {
    Assembler first;
    first.mov(Reg::rax, std::uint64_t{42});
    auto head = std::move(first).finish();

    Assembler second;
    second.ret();
    auto tail = std::move(second).finish();

    CodeBuffer code;
    CHECK(code.append(head) == 0);
    CHECK(code.append(tail) == head.size());

    auto memory = ExecutableMemory::copy_of(code.bytes());
    const auto answer = memory.entry<std::uint64_t()>();
    CHECK(answer() == 42);

    CodeBuffer self_append;
    self_append.emit_u8(0xAA);
    self_append.emit_u8(0xBB);
    self_append.append(self_append);
    check_bytes(self_append.bytes(), {0xAA, 0xBB, 0xAA, 0xBB});
}

void test_win64_add() {
    Assembler assembler;
    assembler.mov(Reg::rax, Reg::rcx).add(Reg::rax, Reg::rdx).ret();
    auto code = std::move(assembler).finish();
    auto memory = ExecutableMemory::copy_of(code.bytes());
    const auto add = memory.entry<std::int64_t(std::int64_t, std::int64_t)>();
    CHECK(add(20, 22) == 42);
    CHECK(add(-10, 3) == -7);
    CHECK(memory.executable());
}

void test_conditional_branch() {
    Assembler assembler;
    const auto left_is_greater = assembler.make_label();
    assembler.cmp(Reg::rcx, Reg::rdx)
             .jcc(Condition::greater_or_equal, left_is_greater)
             .mov(Reg::rax, Reg::rdx)
             .ret()
             .bind(left_is_greater)
             .mov(Reg::rax, Reg::rcx)
             .ret();

    auto code = std::move(assembler).finish();
    auto memory = ExecutableMemory::copy_of(code.bytes());
    const auto maximum = memory.entry<std::int64_t(std::int64_t, std::int64_t)>();
    CHECK(maximum(7, 3) == 7);
    CHECK(maximum(-2, 5) == 5);
    CHECK(maximum(9, 9) == 9);
}

void test_published_versions() {
    using Signature = std::int64_t(std::int64_t);

    CodeArena arena;
    const auto code_v1 = make_unary_version(1);
    const auto v1 = arena.publish<Signature>(code_v1);
    CHECK(v1(10) == 11);

    FunctionSlot<Signature> function(v1);
    CHECK(function(10) == 11);

    const auto code_v2 = make_unary_version(2);
    const auto v2 = arena.publish<Signature>(code_v2);
    CHECK(v1.address() != v2.address());
    check_rx_page(v1.address());
    check_rx_page(v2.address());

    function.update(v2);
    CHECK(function(10) == 12);
    CHECK(v1(10) == 11);

    // A failed publication cannot produce a handle and therefore cannot
    // change the slot's already-published version.
    bool threw = false;
    try {
        const CodeBuffer empty;
        const auto invalid = arena.publish<Signature>(empty);
        function.update(invalid);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(function(10) == 12);
}

void test_call_pins_published_version() {
    using Signature = std::int64_t(std::int64_t);

    blocking_call_entered.store(false, std::memory_order_relaxed);
    release_blocking_call.store(false, std::memory_order_relaxed);

    CodeArena arena;
    const auto old_code = make_blocking_version();
    FunctionSlot<Signature> function(arena.publish<Signature>(old_code));

    const auto next_code = make_unary_version(2);
    const auto next = arena.publish<Signature>(next_code);

    std::int64_t result = 0;
    std::exception_ptr call_error;
    std::atomic<bool> caller_done{false};
    std::thread caller([&] {
        try {
            result = function(40);
        } catch (...) {
            call_error = std::current_exception();
        }
        caller_done.store(true, std::memory_order_release);
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!blocking_call_entered.load(std::memory_order_acquire) &&
           !caller_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }

    const bool entered = blocking_call_entered.load(std::memory_order_acquire);
    if (!entered) {
        release_blocking_call.store(true, std::memory_order_release);
        caller.join();
        if (call_error) {
            std::rethrow_exception(call_error);
        }
        CHECK(entered);
        return;
    }

    try {
        // The temporary old handle is gone. After this update only the active
        // call's snapshot can keep its RX return address alive.
        function.update(next);
    } catch (...) {
        release_blocking_call.store(true, std::memory_order_release);
        caller.join();
        throw;
    }

    release_blocking_call.store(true, std::memory_order_release);
    caller.join();
    if (call_error) {
        std::rethrow_exception(call_error);
    }

    CHECK(result == 41);
    CHECK(function(40) == 42);
}

void test_concurrent_updates() {
    using Signature = std::int64_t(std::int64_t);

    constexpr unsigned caller_count = 4;
    constexpr unsigned update_count = 1000;

    CodeArena arena;
    const auto code_v1 = make_unary_version(1, 128);
    const auto code_v2 = make_unary_version(2, 128);
    FunctionSlot<Signature> function(arena.publish<Signature>(code_v1));

    std::atomic<unsigned> ready{0};
    std::atomic<unsigned> active{0};
    std::atomic<std::uint64_t> calls{0};
    std::atomic<bool> start{false};
    std::atomic<bool> stop{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> updates_started{false};
    std::array<std::atomic<bool>, caller_count> called_during_updates{};

    std::vector<std::thread> callers;
    callers.reserve(caller_count);
    for (unsigned index = 0; index < caller_count; ++index) {
        callers.emplace_back([&, index] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            try {
                const auto first = function(10);
                if (first != 11 && first != 12) {
                    failed.store(true, std::memory_order_relaxed);
                }
                calls.fetch_add(1, std::memory_order_relaxed);
                active.fetch_add(1, std::memory_order_release);

                while (!stop.load(std::memory_order_acquire)) {
                    const auto value = function(10);
                    if (value != 11 && value != 12) {
                        failed.store(true, std::memory_order_relaxed);
                    }
                    if (updates_started.load(std::memory_order_acquire)) {
                        called_during_updates[index].store(true, std::memory_order_release);
                    }
                    calls.fetch_add(1, std::memory_order_relaxed);
                }
            } catch (...) {
                failed.store(true, std::memory_order_relaxed);
            }
        });
    }

    std::exception_ptr update_error;
    std::thread updater([&] {
        while (ready.load(std::memory_order_acquire) != caller_count) {
            std::this_thread::yield();
        }
        start.store(true, std::memory_order_release);

        while (active.load(std::memory_order_acquire) != caller_count &&
               !failed.load(std::memory_order_relaxed)) {
            std::this_thread::yield();
        }

        if (!failed.load(std::memory_order_relaxed)) {
            try {
                for (unsigned index = 0; index < update_count; ++index) {
                    const auto& code = index % 2 == 0 ? code_v1 : code_v2;
                    // Fresh handles make the slot the only long-lived owner;
                    // replaced pages are reclaimed as soon as callers unpin.
                    const auto replacement = arena.publish<Signature>(code);
                    function.update(replacement);
                    if (index == 0) {
                        updates_started.store(true, std::memory_order_release);

                        bool all_callers_observed = false;
                        while (!all_callers_observed &&
                               !failed.load(std::memory_order_relaxed)) {
                            all_callers_observed = true;
                            for (const auto& observed : called_during_updates) {
                                if (!observed.load(std::memory_order_acquire)) {
                                    all_callers_observed = false;
                                    break;
                                }
                            }
                            if (!all_callers_observed) {
                                std::this_thread::yield();
                            }
                        }
                    }
                    if (index % 16 == 0) {
                        std::this_thread::yield();
                    }
                }
            } catch (...) {
                update_error = std::current_exception();
                failed.store(true, std::memory_order_relaxed);
            }
        }

        stop.store(true, std::memory_order_release);
    });

    updater.join();
    for (auto& caller : callers) {
        caller.join();
    }

    if (update_error) {
        std::rethrow_exception(update_error);
    }
    CHECK(!failed.load(std::memory_order_relaxed));
    CHECK(active.load(std::memory_order_relaxed) == caller_count);
    CHECK(calls.load(std::memory_order_relaxed) >= caller_count);
    for (const auto& observed : called_during_updates) {
        CHECK(observed.load(std::memory_order_relaxed));
    }
}

void test_invalid_states() {
    bool threw = false;
    try {
        Assembler assembler;
        const auto nowhere = assembler.make_label();
        assembler.jmp(nowhere);
        static_cast<void>(std::move(assembler).finish());
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);

    const std::byte ret{0xC3};
    auto memory = ExecutableMemory::allocate(1);
    memory.append({&ret, 1});
    memory.seal();
    threw = false;
    try {
        memory.append({&ret, 1});
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        memory.write(0, {&ret, 1});
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_page_protection() {
    const std::byte ret{0xC3};
    auto memory = ExecutableMemory::allocate(1);
    memory.append({&ret, 1});

    MEMORY_BASIC_INFORMATION info{};
    CHECK(VirtualQuery(memory.address(), &info, sizeof(info)) == sizeof(info));
    CHECK(info.Protect == PAGE_READWRITE);

    memory.seal();
    info = {};
    CHECK(VirtualQuery(memory.address(), &info, sizeof(info)) == sizeof(info));
    CHECK(info.Protect == PAGE_EXECUTE_READ);
}

void test_overlapping_memory_write() {
    const std::byte initial[]{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    auto memory = ExecutableMemory::allocate(sizeof(initial));
    memory.append(initial);
    memory.write(1, memory.bytes().first(3));
    check_bytes(memory.bytes(), {1, 1, 2, 3});
}

} // namespace

int main() {
    try {
        test_immediate_encoding();
        test_rex_encoding();
        test_label_fixups();
        test_buffer_concatenation();
        test_win64_add();
        test_conditional_branch();
        test_published_versions();
        test_call_pins_published_version();
        test_concurrent_updates();
        test_invalid_states();
        test_page_protection();
        test_overlapping_memory_write();
        std::cout << "all machine-code tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
