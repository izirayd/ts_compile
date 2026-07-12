#include <tsc/frontend/diagnostic.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace tsc::frontend {
namespace {

struct DecodedCodePoint final {
    std::size_t width = 1;
    std::size_t utf16_units = 1;
};

[[nodiscard]] std::uint8_t byte_at(const std::string_view text,
                                   const std::size_t offset) noexcept {
    return static_cast<std::uint8_t>(
        static_cast<unsigned char>(text[offset]));
}

[[nodiscard]] bool is_continuation(const std::uint8_t byte) noexcept {
    return (byte & 0xC0U) == 0x80U;
}

// Invalid encodings consume one byte and stand for one replacement character.
// Besides being deterministic, that rule guarantees progress on arbitrary input.
[[nodiscard]] DecodedCodePoint decode_code_point(const std::string_view text,
                                                 const std::size_t offset) noexcept {
    const auto remaining = text.size() - offset;
    const auto first = byte_at(text, offset);
    if (first <= 0x7FU) {
        return {};
    }

    if (first >= 0xC2U && first <= 0xDFU && remaining >= 2U &&
        is_continuation(byte_at(text, offset + 1U))) {
        return {2U, 1U};
    }

    if (remaining >= 3U) {
        const auto second = byte_at(text, offset + 1U);
        const auto third = byte_at(text, offset + 2U);
        const bool valid_second =
            (first == 0xE0U && second >= 0xA0U && second <= 0xBFU) ||
            ((first >= 0xE1U && first <= 0xECU) && is_continuation(second)) ||
            (first == 0xEDU && second >= 0x80U && second <= 0x9FU) ||
            ((first >= 0xEEU && first <= 0xEFU) && is_continuation(second));
        if (valid_second && is_continuation(third)) {
            return {3U, 1U};
        }
    }

    if (remaining >= 4U) {
        const auto second = byte_at(text, offset + 1U);
        const auto third = byte_at(text, offset + 2U);
        const auto fourth = byte_at(text, offset + 3U);
        const bool valid_second =
            (first == 0xF0U && second >= 0x90U && second <= 0xBFU) ||
            ((first >= 0xF1U && first <= 0xF3U) && is_continuation(second)) ||
            (first == 0xF4U && second >= 0x80U && second <= 0x8FU);
        if (valid_second && is_continuation(third) && is_continuation(fourth)) {
            return {4U, 2U};
        }
    }

    return {};
}

[[nodiscard]] bool is_utf8_line_separator(const std::string_view text,
                                          const std::size_t offset) noexcept {
    return text.size() - offset >= 3U && byte_at(text, offset) == 0xE2U &&
           byte_at(text, offset + 1U) == 0x80U &&
           (byte_at(text, offset + 2U) == 0xA8U ||
            byte_at(text, offset + 2U) == 0xA9U);
}

[[nodiscard]] std::string_view severity_name(
    const DiagnosticSeverity severity) noexcept {
    switch (severity) {
    case DiagnosticSeverity::error:
        return "error";
    case DiagnosticSeverity::warning:
        return "warning";
    case DiagnosticSeverity::note:
        return "note";
    }
    return "unknown";
}

} // namespace

SourceText::SourceText(std::string text, std::string file_name)
    : text_(std::move(text)), file_name_(std::move(file_name)) {
    line_starts_.push_back(0U);

    const std::string_view source{text_};
    std::size_t offset = 0U;
    while (offset < source.size()) {
        const auto byte = byte_at(source, offset);
        if (byte == 0x0DU) {
            ++offset;
            if (offset < source.size() && byte_at(source, offset) == 0x0AU) {
                ++offset;
            }
            line_starts_.push_back(offset);
            continue;
        }
        if (byte == 0x0AU) {
            ++offset;
            line_starts_.push_back(offset);
            continue;
        }
        if (is_utf8_line_separator(source, offset)) {
            offset += 3U;
            line_starts_.push_back(offset);
            continue;
        }

        offset += decode_code_point(source, offset).width;
    }
}

std::shared_ptr<const SourceText> SourceText::from(std::string text,
                                                   std::string file_name) {
    return std::make_shared<const SourceText>(std::move(text),
                                              std::move(file_name));
}

std::string_view SourceText::text() const & noexcept {
    return text_;
}

std::string_view SourceText::file_name() const & noexcept {
    return file_name_;
}

std::size_t SourceText::size() const noexcept {
    return text_.size();
}

std::size_t SourceText::line_count() const noexcept {
    return line_starts_.size();
}

std::span<const std::size_t> SourceText::line_starts() const & noexcept {
    return line_starts_;
}

std::string_view SourceText::slice(const SourceSpan span) const & {
    if (span.begin > span.end || span.end > text_.size()) {
        throw std::out_of_range("source span is outside the source text");
    }
    return std::string_view{text_}.substr(span.begin, span.length());
}

SourcePosition SourceText::position_at(const std::size_t byte_offset) const {
    if (byte_offset > text_.size()) {
        throw std::out_of_range("source byte offset is outside the source text");
    }

    const auto next_line =
        std::upper_bound(line_starts_.begin(), line_starts_.end(), byte_offset);
    const auto line_index = static_cast<std::size_t>(
        std::distance(line_starts_.begin(), next_line) - 1);
    const auto line_start = line_starts_[line_index];

    const std::string_view source{text_};
    std::size_t column = 0U;
    std::size_t offset = line_start;
    while (offset < byte_offset) {
        const auto decoded = decode_code_point(source, offset);
        // An offset inside a valid multi-byte encoding denotes the position at
        // the beginning of that scalar value rather than a fictitious column.
        if (decoded.width > byte_offset - offset) {
            break;
        }
        column += decoded.utf16_units;
        offset += decoded.width;
    }

    return {line_index, column};
}

SourceSpan SourceText::line_span(const std::size_t zero_based_line) const {
    if (zero_based_line >= line_starts_.size()) {
        throw std::out_of_range("source line is outside the source text");
    }

    const auto begin = line_starts_[zero_based_line];
    std::size_t end = zero_based_line + 1U < line_starts_.size()
                          ? line_starts_[zero_based_line + 1U]
                          : text_.size();

    const std::string_view source{text_};
    if (end >= begin + 2U && byte_at(source, end - 2U) == 0x0DU &&
        byte_at(source, end - 1U) == 0x0AU) {
        end -= 2U;
    } else if (end >= begin + 1U &&
               (byte_at(source, end - 1U) == 0x0DU ||
                byte_at(source, end - 1U) == 0x0AU)) {
        --end;
    } else if (end >= begin + 3U && byte_at(source, end - 3U) == 0xE2U &&
               byte_at(source, end - 2U) == 0x80U &&
               (byte_at(source, end - 1U) == 0xA8U ||
                byte_at(source, end - 1U) == 0xA9U)) {
        end -= 3U;
    }

    return {begin, end};
}

std::string format_diagnostic(const SourceText& source,
                              const Diagnostic& diagnostic) {
    const auto offset = std::min(diagnostic.span.begin, source.size());
    const auto position = source.position_at(offset);
    const auto location = source.file_name().empty() ? std::string_view{"<source>"}
                                                      : source.file_name();
    return std::string{location} + ':' + std::to_string(position.line + 1U) + ':' +
           std::to_string(position.column_utf16 + 1U) + ": " +
           std::string{severity_name(diagnostic.severity)} + " TS" +
           std::to_string(static_cast<std::uint16_t>(diagnostic.code)) + ": " +
           diagnostic.message;
}

} // namespace tsc::frontend
