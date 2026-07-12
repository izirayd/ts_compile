#include <tsc/machine.hpp>

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace tsc::mc {

CodeBuffer::CodeBuffer(const std::size_t reserve_bytes) {
    bytes_.reserve(reserve_bytes);
}

std::size_t CodeBuffer::size() const noexcept {
    return bytes_.size();
}

bool CodeBuffer::empty() const noexcept {
    return bytes_.empty();
}

std::span<const std::byte> CodeBuffer::bytes() const noexcept {
    return bytes_;
}

void CodeBuffer::reserve(const std::size_t byte_count) {
    bytes_.reserve(byte_count);
}

void CodeBuffer::clear() noexcept {
    bytes_.clear();
}

std::size_t CodeBuffer::append(const std::span<const std::byte> bytes) {
    const auto start = bytes_.size();
    if (bytes.empty()) {
        return start;
    }

    // A span may refer to this buffer. vector::insert cannot safely consume a
    // range that it invalidates itself, so preserve aliased bytes first.
    std::vector<std::byte> aliased_copy;
    auto source = bytes;
    if (!bytes_.empty()) {
        const auto less = std::less<const std::byte*>{};
        const auto* own_begin = bytes_.data();
        const auto* own_end = own_begin + bytes_.size();
        const auto* source_begin = bytes.data();
        const auto* source_end = source_begin + bytes.size();
        const bool overlaps = less(source_begin, own_end) && less(own_begin, source_end);
        if (overlaps) {
            aliased_copy.assign(bytes.begin(), bytes.end());
            source = aliased_copy;
        }
    }

    bytes_.insert(bytes_.end(), source.begin(), source.end());
    return start;
}

std::size_t CodeBuffer::append(const CodeBuffer& other) {
    return append(other.bytes());
}

void CodeBuffer::emit_u8(const std::uint8_t value) {
    bytes_.push_back(static_cast<std::byte>(value));
}

void CodeBuffer::emit_u32(const std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        emit_u8(static_cast<std::uint8_t>(value >> shift));
    }
}

void CodeBuffer::emit_u64(const std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        emit_u8(static_cast<std::uint8_t>(value >> shift));
    }
}

void CodeBuffer::patch_i32(const std::size_t offset, const std::int32_t value) {
    constexpr std::size_t width = sizeof(value);
    if (offset > bytes_.size() || width > bytes_.size() - offset) {
        throw std::out_of_range("CodeBuffer::patch_i32 is outside the buffer");
    }

    const auto bits = std::bit_cast<std::uint32_t>(value);
    for (unsigned index = 0; index < width; ++index) {
        bytes_[offset + index] = static_cast<std::byte>(bits >> (index * 8));
    }
}

void CodeBuffer::align(const std::size_t alignment, const std::byte fill) {
    if (!std::has_single_bit(alignment)) {
        throw std::invalid_argument("CodeBuffer alignment must be a non-zero power of two");
    }

    const auto padding = (alignment - (bytes_.size() & (alignment - 1))) & (alignment - 1);
    bytes_.insert(bytes_.end(), padding, fill);
}

namespace x64 {
namespace {

std::atomic<std::uint64_t> next_assembler_owner{1};

[[nodiscard]] std::uint8_t id(const Reg reg) noexcept {
    return static_cast<std::uint8_t>(reg);
}

[[nodiscard]] std::uint8_t modrm(const std::uint8_t reg, const std::uint8_t rm) noexcept {
    return static_cast<std::uint8_t>(0xC0U | ((reg & 7U) << 3U) | (rm & 7U));
}

} // namespace

struct Assembler::LabelState final {
    std::optional<std::size_t> offset;
};

struct Assembler::Fixup final {
    std::uint32_t label_slot;
    std::size_t displacement_offset;
};

Label::Label(const std::uint32_t slot, const std::uint64_t owner) noexcept
    : slot_(slot), owner_(owner) {}

Assembler::Assembler()
    : owner_(next_assembler_owner.fetch_add(1, std::memory_order_relaxed)) {}

Assembler::Assembler(Assembler&& other) noexcept
    : code_(std::move(other.code_)),
      labels_(std::move(other.labels_)),
      fixups_(std::move(other.fixups_)),
      owner_(std::exchange(other.owner_, 0)),
      finished_(std::exchange(other.finished_, true)) {}

Assembler::~Assembler() = default;

std::size_t Assembler::offset() const noexcept {
    return code_.size();
}

std::span<const std::byte> Assembler::bytes() const noexcept {
    return code_.bytes();
}

Label Assembler::make_label() {
    ensure_open();
    if (labels_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("too many assembler labels");
    }
    const auto slot = static_cast<std::uint32_t>(labels_.size());
    labels_.push_back({});
    return Label{slot, owner_};
}

Assembler& Assembler::bind(const Label label) {
    ensure_open();
    validate(label);
    auto& state = labels_[label.slot_];
    if (state.offset.has_value()) {
        throw std::logic_error("label is already bound");
    }
    state.offset = code_.size();
    return *this;
}

Assembler& Assembler::endbr64() {
    ensure_open();
    code_.emit_u8(0xF3);
    code_.emit_u8(0x0F);
    code_.emit_u8(0x1E);
    code_.emit_u8(0xFA);
    return *this;
}

Assembler& Assembler::nop() {
    ensure_open();
    code_.emit_u8(0x90);
    return *this;
}

Assembler& Assembler::int3() {
    ensure_open();
    code_.emit_u8(0xCC);
    return *this;
}

Assembler& Assembler::ret() {
    ensure_open();
    code_.emit_u8(0xC3);
    return *this;
}

Assembler& Assembler::mov(const Reg destination, const std::uint64_t immediate) {
    ensure_open();
    const auto destination_id = id(destination);
    code_.emit_u8(static_cast<std::uint8_t>(0x48U | (destination_id >> 3U)));
    code_.emit_u8(static_cast<std::uint8_t>(0xB8U + (destination_id & 7U)));
    code_.emit_u64(immediate);
    return *this;
}

Assembler& Assembler::mov(const Reg destination, const Reg source) {
    emit_reg_reg(0x89, destination, source);
    return *this;
}

Assembler& Assembler::add(const Reg destination, const Reg source) {
    emit_reg_reg(0x01, destination, source);
    return *this;
}

Assembler& Assembler::add(const Reg destination, const std::int32_t immediate) {
    emit_group_immediate(0, destination, immediate);
    return *this;
}

Assembler& Assembler::sub(const Reg destination, const Reg source) {
    emit_reg_reg(0x29, destination, source);
    return *this;
}

Assembler& Assembler::sub(const Reg destination, const std::int32_t immediate) {
    emit_group_immediate(5, destination, immediate);
    return *this;
}

Assembler& Assembler::cmp(const Reg left, const Reg right) {
    emit_reg_reg(0x39, left, right);
    return *this;
}

Assembler& Assembler::cmp(const Reg left, const std::int32_t immediate) {
    emit_group_immediate(7, left, immediate);
    return *this;
}

Assembler& Assembler::xor_(const Reg destination, const Reg source) {
    emit_reg_reg(0x31, destination, source);
    return *this;
}

Assembler& Assembler::jmp(const Label target) {
    ensure_open();
    validate(target);
    code_.emit_u8(0xE9);
    emit_rel32(target);
    return *this;
}

Assembler& Assembler::call(const Label target) {
    ensure_open();
    validate(target);
    code_.emit_u8(0xE8);
    emit_rel32(target);
    return *this;
}

Assembler& Assembler::jcc(const Condition condition, const Label target) {
    ensure_open();
    validate(target);
    code_.emit_u8(0x0F);
    code_.emit_u8(static_cast<std::uint8_t>(0x80U + static_cast<std::uint8_t>(condition)));
    emit_rel32(target);
    return *this;
}

Assembler& Assembler::raw(const std::span<const std::byte> bytes) {
    ensure_open();
    code_.append(bytes);
    return *this;
}

Assembler& Assembler::align(const std::size_t alignment, const std::byte fill) {
    ensure_open();
    code_.align(alignment, fill);
    return *this;
}

CodeBuffer Assembler::finish() && {
    ensure_open();

    // Validate first, patch second: an error never leaves a half-patched image.
    for (const auto& fixup : fixups_) {
        if (!labels_[fixup.label_slot].offset.has_value()) {
            throw std::logic_error("cannot finish assembler: an emitted label is unbound");
        }

        const auto target = *labels_[fixup.label_slot].offset;
        const auto next_instruction = fixup.displacement_offset + sizeof(std::int32_t);
        if (target > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) ||
            next_instruction > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
            throw std::overflow_error("rel32 offset does not fit internal arithmetic");
        }

        const auto displacement = static_cast<std::int64_t>(target) -
                                  static_cast<std::int64_t>(next_instruction);
        if (displacement < std::numeric_limits<std::int32_t>::min() ||
            displacement > std::numeric_limits<std::int32_t>::max()) {
            throw std::overflow_error("branch target is outside rel32 range");
        }
    }

    for (const auto& fixup : fixups_) {
        const auto target = *labels_[fixup.label_slot].offset;
        const auto next_instruction = fixup.displacement_offset + sizeof(std::int32_t);
        const auto displacement = static_cast<std::int64_t>(target) -
                                  static_cast<std::int64_t>(next_instruction);
        code_.patch_i32(fixup.displacement_offset, static_cast<std::int32_t>(displacement));
    }

    finished_ = true;
    return std::move(code_);
}

void Assembler::ensure_open() const {
    if (finished_ || owner_ == 0) {
        throw std::logic_error("assembler is finished or moved from");
    }
}

void Assembler::validate(const Label label) const {
    if (label.owner_ != owner_ || label.slot_ >= labels_.size()) {
        throw std::invalid_argument("label belongs to another assembler");
    }
}

void Assembler::emit_rex(const bool reg_high, const bool rm_high) {
    code_.emit_u8(static_cast<std::uint8_t>(0x48U |
                                           (reg_high ? 0x04U : 0U) |
                                           (rm_high ? 0x01U : 0U)));
}

void Assembler::emit_reg_reg(const std::uint8_t opcode, const Reg destination, const Reg source) {
    ensure_open();
    const auto destination_id = id(destination);
    const auto source_id = id(source);
    emit_rex(source_id >= 8, destination_id >= 8);
    code_.emit_u8(opcode);
    code_.emit_u8(modrm(source_id, destination_id));
}

void Assembler::emit_group_immediate(const std::uint8_t operation,
                                     const Reg destination,
                                     const std::int32_t immediate) {
    ensure_open();
    const auto destination_id = id(destination);
    emit_rex(false, destination_id >= 8);
    code_.emit_u8(0x81);
    code_.emit_u8(modrm(operation, destination_id));
    code_.emit_u32(std::bit_cast<std::uint32_t>(immediate));
}

void Assembler::emit_rel32(const Label target) {
    const auto displacement_offset = code_.size();
    code_.emit_u32(0);
    fixups_.push_back({target.slot_, displacement_offset});
}

} // namespace x64

namespace {

[[noreturn]] void throw_last_error(const char* operation) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

[[nodiscard]] std::size_t allocation_granularity() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<std::size_t>(info.dwPageSize);
}

[[nodiscard]] std::size_t round_to_page(const std::size_t size) {
    const auto page = allocation_granularity();
    if (size > std::numeric_limits<std::size_t>::max() - (page - 1)) {
        throw std::length_error("executable allocation size overflows");
    }
    return ((size + page - 1) / page) * page;
}

} // namespace

ExecutableMemory ExecutableMemory::allocate(const std::size_t minimum_capacity) {
    if (minimum_capacity == 0) {
        throw std::invalid_argument("executable allocation cannot be empty");
    }

    const auto capacity = round_to_page(minimum_capacity);
    void* const memory = VirtualAlloc(nullptr, capacity, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (memory == nullptr) {
        throw_last_error("VirtualAlloc(PAGE_READWRITE)");
    }
    return ExecutableMemory{memory, capacity};
}

ExecutableMemory ExecutableMemory::copy_of(const std::span<const std::byte> code) {
    if (code.empty()) {
        throw std::invalid_argument("cannot publish empty machine code");
    }
    auto memory = allocate(code.size());
    memory.append(code);
    memory.seal();
    return memory;
}

ExecutableMemory::ExecutableMemory(void* const address, const std::size_t capacity) noexcept
    : address_(address), capacity_(capacity) {}

ExecutableMemory::ExecutableMemory(ExecutableMemory&& other) noexcept
    : address_(std::exchange(other.address_, nullptr)),
      capacity_(std::exchange(other.capacity_, 0)),
      size_(std::exchange(other.size_, 0)),
      executable_(std::exchange(other.executable_, false)) {}

ExecutableMemory& ExecutableMemory::operator=(ExecutableMemory&& other) noexcept {
    if (this != &other) {
        release();
        address_ = std::exchange(other.address_, nullptr);
        capacity_ = std::exchange(other.capacity_, 0);
        size_ = std::exchange(other.size_, 0);
        executable_ = std::exchange(other.executable_, false);
    }
    return *this;
}

ExecutableMemory::~ExecutableMemory() {
    release();
}

std::size_t ExecutableMemory::size() const noexcept {
    return size_;
}

std::size_t ExecutableMemory::capacity() const noexcept {
    return capacity_;
}

bool ExecutableMemory::executable() const noexcept {
    return executable_;
}

const void* ExecutableMemory::address() const noexcept {
    return address_;
}

std::span<const std::byte> ExecutableMemory::bytes() const noexcept {
    return {static_cast<const std::byte*>(address_), size_};
}

std::size_t ExecutableMemory::append(const std::span<const std::byte> bytes) {
    const auto start = size_;
    write(start, bytes);
    return start;
}

void ExecutableMemory::write(const std::size_t offset, const std::span<const std::byte> bytes) {
    if (executable_) {
        throw std::logic_error("cannot write after executable memory has been sealed");
    }
    if (address_ == nullptr) {
        throw std::logic_error("cannot write to moved-from executable memory");
    }
    if (offset > capacity_ || bytes.size() > capacity_ - offset) {
        throw std::out_of_range("executable memory write exceeds its capacity");
    }
    if (bytes.empty()) {
        return;
    }

    std::memmove(static_cast<std::byte*>(address_) + offset, bytes.data(), bytes.size());
    size_ = std::max(size_, offset + bytes.size());
}

void ExecutableMemory::seal() {
    if (executable_) {
        throw std::logic_error("executable memory is already sealed");
    }
    if (address_ == nullptr || size_ == 0) {
        throw std::logic_error("cannot seal empty or moved-from executable memory");
    }

    DWORD previous_protection = 0;
    if (!VirtualProtect(address_, capacity_, PAGE_EXECUTE_READ, &previous_protection)) {
        throw_last_error("VirtualProtect(PAGE_EXECUTE_READ)");
    }
    executable_ = true;

    if (!FlushInstructionCache(GetCurrentProcess(), address_, size_)) {
        throw_last_error("FlushInstructionCache");
    }
}

void ExecutableMemory::release() noexcept {
    if (address_ != nullptr) {
        VirtualFree(address_, 0, MEM_RELEASE);
    }
    address_ = nullptr;
    capacity_ = 0;
    size_ = 0;
    executable_ = false;
}

const void* ExecutableMemory::entry_address(const std::size_t offset) const {
    if (!executable_) {
        throw std::logic_error("machine code must be sealed before it can be called");
    }
    if (offset >= size_) {
        throw std::out_of_range("entry point is outside emitted machine code");
    }
    return static_cast<const std::byte*>(address_) + offset;
}

std::shared_ptr<const ExecutableMemory> CodeArena::publish_bytes(
    const std::span<const std::byte> code) {
    // copy_of completes RW -> RX (including the instruction-cache flush)
    // before the shared owner, and therefore a PublishedFunction, exists.
    auto memory = ExecutableMemory::copy_of(code);
    return std::make_shared<ExecutableMemory>(std::move(memory));
}

} // namespace tsc::mc
