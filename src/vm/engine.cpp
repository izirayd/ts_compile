#include <tsc/vm/engine.hpp>

#include <tsc/frontend/binder.hpp>
#include <tsc/frontend/lowering.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

namespace tsc::vm {
namespace {

void append_diagnostics(std::vector<frontend::Diagnostic>& destination,
                        const std::span<const frontend::Diagnostic> source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

void sort_diagnostics(std::vector<frontend::Diagnostic>& diagnostics) {
    std::stable_sort(diagnostics.begin(), diagnostics.end(),
                     [](const frontend::Diagnostic& left,
                        const frontend::Diagnostic& right) {
                         if (left.span.begin != right.span.begin) {
                             return left.span.begin < right.span.begin;
                         }
                         return static_cast<std::uint16_t>(left.code) <
                                static_cast<std::uint16_t>(right.code);
                     });
}

void append_diagnostics(std::vector<frontend::Diagnostic>& destination,
                        const std::vector<frontend::Diagnostic>& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

} // namespace

Engine::Engine(const EngineOptions options) : options_(options) {}

ExecuteResult Engine::execute(std::string source, std::string file_name) const {
    ExecuteResult result;

    auto syntax = std::make_shared<const frontend::SyntaxTree>(
        frontend::parse(std::move(source), std::move(file_name), options_.parse));
    result.source = syntax->source_ptr();
    append_diagnostics(result.diagnostics, syntax->diagnostics());
    if (syntax->has_errors()) {
        sort_diagnostics(result.diagnostics);
        return result;
    }

    auto binding = std::make_shared<const frontend::BindingResult>(
        frontend::bind(std::move(syntax)));
    append_diagnostics(result.diagnostics, binding->diagnostics);
    const bool binding_has_errors = binding->has_errors();

    auto lowering = std::make_shared<const frontend::LoweringResult>(
        frontend::lower(std::move(binding)));
    append_diagnostics(result.diagnostics, lowering->diagnostics);
    if (binding_has_errors || lowering->has_errors()) {
        sort_diagnostics(result.diagnostics);
        return result;
    }

    const auto compilation = bytecode::compile(std::move(lowering), options_.compile);
    append_diagnostics(result.diagnostics, compilation.diagnostics);
    if (compilation.has_errors() || !compilation.module) {
        sort_diagnostics(result.diagnostics);
        return result;
    }
    result.module = compilation.module;

    const auto execution = Interpreter{options_.interpreter}.execute(result.module);
    if (execution.error) {
        result.runtime_error = execution.error;
    } else {
        result.value = execution.value;
    }
    return result;
}

} // namespace tsc::vm
