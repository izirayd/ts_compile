#pragma once

#include <tsc/frontend/syntax.hpp>

#include <memory>
#include <string>

namespace tsc::frontend {

struct ParseOptions final {
    // JSX/TSX intentionally remains a separate future lexical mode.
    // Standard class/member decorators are always parsed. This option controls
    // legacy-only placements such as parameter decorators.
    bool allow_legacy_decorators = true;
    // Internally clamped to a conservative hard limit so adversarial input
    // cannot exhaust the native C++ stack before recovery is reached.
    std::size_t maximum_nesting_depth = 128;
    std::size_t maximum_diagnostics = 256;
};

class Parser final {
public:
    explicit Parser(std::shared_ptr<const SourceText> source,
                    ParseOptions options = {});
    ~Parser();

    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;
    Parser(Parser&&) noexcept;
    Parser& operator=(Parser&&) noexcept;

    [[nodiscard]] SyntaxTree parse();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] SyntaxTree parse(std::string source,
                               std::string file_name = {},
                               ParseOptions options = {});
[[nodiscard]] SyntaxTree parse(std::shared_ptr<const SourceText> source,
                               ParseOptions options = {});

} // namespace tsc::frontend
