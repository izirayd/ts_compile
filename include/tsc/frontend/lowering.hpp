#pragma once

#include <tsc/frontend/binder.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace tsc::frontend {

enum class NodeDisposition : std::uint8_t {
    unvisited,
    executable,
    erased,
    identity,
    unsupported,
};

struct LoweringResult final {
    std::shared_ptr<const BindingResult> binding;
    std::vector<NodeDisposition> node_dispositions;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool has_errors() const noexcept;
    [[nodiscard]] std::optional<NodeDisposition> disposition(NodeId node) const noexcept;
};

[[nodiscard]] LoweringResult lower(std::shared_ptr<const BindingResult> binding);

inline LoweringResult lower(std::shared_ptr<BindingResult> binding) {
    return lower(std::shared_ptr<const BindingResult>{std::move(binding)});
}

} // namespace tsc::frontend
