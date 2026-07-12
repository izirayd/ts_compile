#pragma once

#include <tsc/frontend/diagnostic.hpp>
#include <tsc/frontend/token.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace tsc::frontend {

struct LexResult final {
    std::shared_ptr<const SourceText> source;
    std::vector<Token> tokens;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool has_errors() const noexcept;
};

class Lexer final {
public:
    struct Checkpoint final {
        std::size_t position = 0;
        bool line_break_before = false;
        bool beginning_of_file = true;
        std::size_t diagnostic_count = 0;
    };

    explicit Lexer(std::shared_ptr<const SourceText> source);

    // Context-neutral scan: '/' is returned as slash/slash_equals. The parser
    // invokes the rescan operations where the grammar supplies lexical context.
    [[nodiscard]] Token scan();
    // A rescan accepts only the most recently scanned token from this Lexer.
    // A fabricated, stale, or structurally invalid token is returned unchanged.
    [[nodiscard]] Token rescan_regular_expression(const Token& slash_token);
    [[nodiscard]] Token rescan_template_continuation(const Token& close_brace);
    [[nodiscard]] Token rescan_greater_than(const Token& greater_token);

    [[nodiscard]] Checkpoint checkpoint() const noexcept;
    void restore(Checkpoint checkpoint);

    [[nodiscard]] std::shared_ptr<const SourceText> source() const noexcept;
    [[nodiscard]] std::span<const Diagnostic> diagnostics() const & noexcept;
    [[nodiscard]] std::span<const Diagnostic> diagnostics() const && = delete;

    // Standalone convenience pass. It resolves template continuations and uses
    // ECMAScript lexical-goal heuristics for regular expressions. The parser is
    // authoritative for ambiguous slash tokens.
    [[nodiscard]] LexResult scan_all();

private:
    std::shared_ptr<const SourceText> source_;
    std::size_t position_ = 0;
    bool line_break_before_ = false;
    bool beginning_of_file_ = true;
    std::vector<Diagnostic> diagnostics_;

    [[nodiscard]] Token scan_token();
};

[[nodiscard]] LexResult lex(std::string source, std::string file_name = {});
[[nodiscard]] LexResult lex(std::shared_ptr<const SourceText> source);

} // namespace tsc::frontend
