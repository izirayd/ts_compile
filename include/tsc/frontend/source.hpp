#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tsc::frontend {

// Half-open byte range [begin, end) in the original UTF-8 source.
struct SourceSpan final {
    std::size_t begin = 0;
    std::size_t end = 0;

    [[nodiscard]] constexpr std::size_t length() const noexcept {
        return end >= begin ? end - begin : 0;
    }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return begin == end;
    }

    [[nodiscard]] constexpr bool contains(const std::size_t offset) const noexcept {
        return offset >= begin && offset < end;
    }

    friend constexpr bool operator==(SourceSpan, SourceSpan) noexcept = default;
};

// Zero-based line and UTF-16 column. UTF-16 columns make source locations
// directly usable by debuggers and Language Server Protocol clients.
struct SourcePosition final {
    std::size_t line = 0;
    std::size_t column_utf16 = 0;

    friend constexpr bool operator==(SourcePosition, SourcePosition) noexcept = default;
};

class SourceText final {
public:
    explicit SourceText(std::string text, std::string file_name = {});

    [[nodiscard]] static std::shared_ptr<const SourceText> from(
        std::string text, std::string file_name = {});

    [[nodiscard]] std::string_view text() const & noexcept;
    [[nodiscard]] std::string_view text() const && = delete;
    [[nodiscard]] std::string_view file_name() const & noexcept;
    [[nodiscard]] std::string_view file_name() const && = delete;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t line_count() const noexcept;
    [[nodiscard]] std::span<const std::size_t> line_starts() const & noexcept;
    [[nodiscard]] std::span<const std::size_t> line_starts() const && = delete;

    [[nodiscard]] std::string_view slice(SourceSpan span) const &;
    [[nodiscard]] std::string_view slice(SourceSpan span) const && = delete;
    [[nodiscard]] SourcePosition position_at(std::size_t byte_offset) const;
    [[nodiscard]] SourceSpan line_span(std::size_t zero_based_line) const;

private:
    std::string text_;
    std::string file_name_;
    std::vector<std::size_t> line_starts_;
};

} // namespace tsc::frontend
