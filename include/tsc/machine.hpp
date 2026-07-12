#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace tsc::mc {

// A plain, non-executable byte buffer. All integer emission is little-endian.
class CodeBuffer final {
public:
    CodeBuffer() = default;
    explicit CodeBuffer(std::size_t reserve_bytes);

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

    void reserve(std::size_t byte_count);
    void clear() noexcept;

    std::size_t append(std::span<const std::byte> bytes);
    std::size_t append(const CodeBuffer& other);
    void emit_u8(std::uint8_t value);
    void emit_u32(std::uint32_t value);
    void emit_u64(std::uint64_t value);
    void patch_i32(std::size_t offset, std::int32_t value);
    void align(std::size_t alignment, std::byte fill = std::byte{0x90});

private:
    std::vector<std::byte> bytes_;
};

namespace x64 {

enum class Reg : std::uint8_t {
    rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi,
    r8, r9, r10, r11, r12, r13, r14, r15
};

enum class Condition : std::uint8_t {
    overflow = 0x0,
    no_overflow = 0x1,
    below = 0x2,
    above_or_equal = 0x3,
    equal = 0x4,
    not_equal = 0x5,
    below_or_equal = 0x6,
    above = 0x7,
    sign = 0x8,
    not_sign = 0x9,
    parity = 0xA,
    not_parity = 0xB,
    less = 0xC,
    greater_or_equal = 0xD,
    less_or_equal = 0xE,
    greater = 0xF
};

class Label final {
public:
    Label() = delete;

private:
    friend class Assembler;
    Label(std::uint32_t slot, std::uint64_t owner) noexcept;

    std::uint32_t slot_;
    std::uint64_t owner_;
};

// A deliberately small streaming x86-64 encoder. Branches are always rel32.
class Assembler final {
public:
    Assembler();
    Assembler(const Assembler&) = delete;
    Assembler& operator=(const Assembler&) = delete;
    Assembler(Assembler&& other) noexcept;
    Assembler& operator=(Assembler&&) = delete;
    ~Assembler();

    [[nodiscard]] std::size_t offset() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

    [[nodiscard]] Label make_label();
    Assembler& bind(Label label);

    Assembler& endbr64();
    Assembler& nop();
    Assembler& int3();
    Assembler& ret();

    Assembler& mov(Reg destination, std::uint64_t immediate);
    Assembler& mov(Reg destination, Reg source);
    Assembler& add(Reg destination, Reg source);
    Assembler& add(Reg destination, std::int32_t immediate);
    Assembler& sub(Reg destination, Reg source);
    Assembler& sub(Reg destination, std::int32_t immediate);
    Assembler& cmp(Reg left, Reg right);
    Assembler& cmp(Reg left, std::int32_t immediate);
    Assembler& xor_(Reg destination, Reg source);

    Assembler& jmp(Label target);
    Assembler& call(Label target);
    Assembler& jcc(Condition condition, Label target);

    Assembler& raw(std::span<const std::byte> bytes);
    Assembler& align(std::size_t alignment, std::byte fill = std::byte{0x90});

    [[nodiscard]] CodeBuffer finish() &&;

private:
    struct LabelState;
    struct Fixup;

    void ensure_open() const;
    void validate(Label label) const;
    void emit_rex(bool reg_high, bool rm_high);
    void emit_reg_reg(std::uint8_t opcode, Reg destination, Reg source);
    void emit_group_immediate(std::uint8_t operation, Reg destination, std::int32_t immediate);
    void emit_rel32(Label target);

    CodeBuffer code_;
    std::vector<LabelState> labels_;
    std::vector<Fixup> fixups_;
    std::uint64_t owner_;
    bool finished_ = false;
};

} // namespace x64

// Move-only ownership of pages that transition once from RW to RX. RWX is never used.
class ExecutableMemory final {
public:
    static ExecutableMemory allocate(std::size_t minimum_capacity);
    static ExecutableMemory copy_of(std::span<const std::byte> code);

    ExecutableMemory(const ExecutableMemory&) = delete;
    ExecutableMemory& operator=(const ExecutableMemory&) = delete;
    ExecutableMemory(ExecutableMemory&& other) noexcept;
    ExecutableMemory& operator=(ExecutableMemory&& other) noexcept;
    ~ExecutableMemory();

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t capacity() const noexcept;
    [[nodiscard]] bool executable() const noexcept;
    [[nodiscard]] const void* address() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

    std::size_t append(std::span<const std::byte> bytes);
    void write(std::size_t offset, std::span<const std::byte> bytes);
    void seal();

    template <class Signature>
    [[nodiscard]] Signature* entry(std::size_t offset = 0) const & {
        static_assert(std::is_function_v<Signature>, "entry<T> expects a function signature, e.g. int(int)");
        return reinterpret_cast<Signature*>(entry_address(offset));
    }

    template <class Signature>
    Signature* entry(std::size_t = 0) const && = delete;

private:
    ExecutableMemory(void* address, std::size_t capacity) noexcept;
    void release() noexcept;
    [[nodiscard]] const void* entry_address(std::size_t offset) const;

    void* address_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t size_ = 0;
    bool executable_ = false;
};

class CodeArena;

template <class Signature>
class FunctionSlot;

// A copyable, callable handle to one immutable published version of a function.
template <class Signature>
class PublishedFunction;

template <class Return, class... Arguments>
class PublishedFunction<Return(Arguments...)> final {
public:
    using signature_type = Return(Arguments...);

    PublishedFunction(const PublishedFunction&) noexcept = default;
    PublishedFunction& operator=(const PublishedFunction&) noexcept = default;
    PublishedFunction(PublishedFunction&&) noexcept = default;
    PublishedFunction& operator=(PublishedFunction&&) noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(memory_);
    }

    [[nodiscard]] const void* address() const noexcept {
        return memory_ ? memory_->address() : nullptr;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return memory_ ? memory_->size() : 0;
    }

    Return operator()(Arguments... arguments) const {
        // Keep a strong reference for the complete machine-code call. This is
        // also useful if the handle itself is copied and discarded elsewhere.
        const auto memory = require_memory();
        const auto entry = memory->entry<signature_type>();
        return entry(std::forward<Arguments>(arguments)...);
    }

private:
    friend class CodeArena;
    template <class>
    friend class FunctionSlot;

    explicit PublishedFunction(std::shared_ptr<const ExecutableMemory> memory) noexcept
        : memory_(std::move(memory)) {}

    [[nodiscard]] std::shared_ptr<const ExecutableMemory> require_memory() const {
        if (!memory_) {
            throw std::logic_error("cannot use a moved-from published function");
        }
        return memory_;
    }

    std::shared_ptr<const ExecutableMemory> memory_;
};

// An atomically replaceable function reference. A caller pins the version that
// it observed until that machine-code invocation has returned.
template <class Return, class... Arguments>
class FunctionSlot<Return(Arguments...)> final {
public:
    using signature_type = Return(Arguments...);
    using handle_type = PublishedFunction<signature_type>;

    explicit FunctionSlot(const handle_type& initial)
        : current_(initial.require_memory()) {}

    FunctionSlot(const FunctionSlot&) = delete;
    FunctionSlot& operator=(const FunctionSlot&) = delete;
    FunctionSlot(FunctionSlot&&) = delete;
    FunctionSlot& operator=(FunctionSlot&&) = delete;

    void update(const handle_type& replacement) {
        // Fetch and validate the new owner before publishing it. A handle is
        // only constructed after ExecutableMemory::copy_of has sealed it.
        auto memory = replacement.require_memory();
        current_.store(std::move(memory), std::memory_order_release);
    }

    Return operator()(Arguments... arguments) const {
        const auto memory = current_.load(std::memory_order_acquire);
        const auto entry = memory->entry<signature_type>();
        return entry(std::forward<Arguments>(arguments)...);
    }

private:
    std::atomic<std::shared_ptr<const ExecutableMemory>> current_;
};

// Publishes every function version into a fresh RW allocation which is sealed
// RX before a handle becomes observable. Handles, rather than the arena, own
// the resulting allocation.
class CodeArena final {
public:
    template <class Signature>
    [[nodiscard]] PublishedFunction<Signature> publish(
        const std::span<const std::byte> code) const {
        static_assert(std::is_function_v<Signature>,
                      "publish<T> expects a function signature, e.g. int(int)");
        return PublishedFunction<Signature>{publish_bytes(code)};
    }

    template <class Signature>
    [[nodiscard]] PublishedFunction<Signature> publish(const CodeBuffer& code) const {
        return publish<Signature>(code.bytes());
    }

private:
    [[nodiscard]] static std::shared_ptr<const ExecutableMemory> publish_bytes(
        std::span<const std::byte> code);
};

} // namespace tsc::mc
