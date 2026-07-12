#pragma once

#include <tsc/frontend/syntax.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tsc::frontend {

template <class Tag>
struct BindingId final {
    static constexpr std::uint32_t invalid_value =
        std::numeric_limits<std::uint32_t>::max();

    std::uint32_t value = invalid_value;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return value != invalid_value;
    }

    friend constexpr bool operator==(BindingId, BindingId) noexcept = default;
};

struct SymbolIdTag;
struct SlotIdTag;
struct ScopeIdTag;
struct FunctionIdTag;
struct ClassIdTag;

using SymbolId = BindingId<SymbolIdTag>;
using SlotId = BindingId<SlotIdTag>;
using ScopeId = BindingId<ScopeIdTag>;
using FunctionId = BindingId<FunctionIdTag>;
using ClassId = BindingId<ClassIdTag>;

enum class SymbolKind : std::uint8_t {
    builtin,
    variable,
    function,
    parameter,
    catch_parameter,
    class_name,
};

enum class DeclarationKind : std::uint8_t {
    builtin,
    var,
    let,
    const_declaration,
    function,
    parameter,
    named_function_expression,
    catch_parameter,
    class_declaration,
    class_self,
};

enum class ScopeKind : std::uint8_t {
    builtin,
    source,
    function,
    block,
    loop,
    function_name,
    catch_clause,
    class_name,
};

// Describes the first value visible through a binding cell. In particular,
// let/const cells exist before their declarations but remain uninitialized
// until the declaration executes.
enum class BindingInitialization : std::uint8_t {
    builtin,
    var_undefined,
    let_uninitialized,
    const_uninitialized,
    parameter,
    hoisted_function,
    named_function_self,
    catch_parameter,
    class_uninitialized,
    class_self_uninitialized,
};

// A BoundScope is a static descriptor. This value tells bytecode generation
// when a fresh runtime activation of that descriptor is required.
enum class ScopeActivation : std::uint8_t {
    static_scope,
    frame_entry,
    block_entry,
    loop_entry,
    catch_entry,
    class_evaluation,
};

// Semantic function classification. Runtime behavior must never be inferred
// from a source name or from the presence of a property.
enum class FunctionFlavor : std::uint8_t {
    script,
    ordinary_constructor,
    class_constructor,
    method,
};

// Receiver timing is independent from call policy/function-object shape.
// In particular, both base and derived class constructors have the same
// FunctionFlavor but different [[Construct]] entry/return behavior.
enum class ConstructorKind : std::uint8_t {
    none,
    base,
    derived,
};

enum class FunctionOrigin : std::uint8_t {
    syntax,
    synthetic_default_constructor,
};

enum class ClassMethodTarget : std::uint8_t {
    none,
    instance,
    static_method,
};

// References are compile-time metadata, never runtime Values. Property
// references keep their base/key structure in the immutable syntax tree;
// this side table tells lowering/bytecode generation how an expression must be
// consumed without guessing from identifier spelling.
enum class BoundReferenceKind : std::uint8_t {
    none,
    binding,
    property,
    super_property,
    super_constructor,
    new_target,
    unresolved_typeof,
};

struct BoundSymbol final {
    SymbolId id{};
    std::string name;
    SymbolKind kind = SymbolKind::variable;
    DeclarationKind declaration_kind = DeclarationKind::var;
    ScopeId scope{};
    FunctionId function{};
    SlotId slot{};
    NodeId declaration{};
    bool is_const = false;
    bool hoisted = false;
    BindingInitialization initialization = BindingInitialization::var_undefined;
};

struct BoundScope final {
    ScopeId id{};
    ScopeKind kind = ScopeKind::block;
    ScopeId parent{};
    FunctionId function{};
    SourceSpan span{};
    std::vector<SymbolId> symbols;
    NodeId owner{};
    ScopeActivation activation = ScopeActivation::static_scope;
    bool per_iteration = false;
    std::vector<SymbolId> per_iteration_symbols;
};

// `index` addresses the source in the immediate parent environment. When
// from_local is true it is a parent local SlotId value; otherwise it is the
// index in the parent function's captures vector. The descriptor's position in
// the current function's captures vector is its capture index.
struct BoundCapture final {
    SymbolId symbol{};
    bool from_local = true;
    std::uint32_t index = 0;
};

struct HoistedFunction final {
    NodeId declaration{};
    SymbolId symbol{};
    FunctionId function{};
};

struct BoundFunction final {
    FunctionId id{};
    NodeId node{};
    FunctionId parent{};
    ScopeId scope{};
    SymbolId self_symbol{};
    std::uint32_t local_count = 0;
    std::vector<SymbolId> parameters;
    std::vector<BoundCapture> captures;
    std::vector<HoistedFunction> hoisted_function_declarations;
    ScopeId name_scope{};
    FunctionFlavor flavor = FunctionFlavor::ordinary_constructor;
    ConstructorKind constructor_kind = ConstructorKind::base;
    FunctionOrigin origin = FunctionOrigin::syntax;
    ClassId class_owner{};
    ClassMethodTarget method_target = ClassMethodTarget::none;

    [[nodiscard]] std::optional<std::uint32_t> capture_index(SymbolId symbol) const noexcept;
};

struct BoundClassMethod final {
    NodeId node{};
    FunctionId function{};
    ClassMethodTarget target = ClassMethodTarget::none;
    // Decoded identifier/string spelling or raw numeric spelling. Numeric
    // canonicalization remains a property-key operation in the compiler.
    std::string property_name;
};

struct BoundClass final {
    ClassId id{};
    NodeId node{};
    SymbolId outer_symbol{};
    SymbolId self_symbol{};
    ScopeId name_scope{};
    // The runtime expression following `extends`, with heritage type
    // arguments retained only as erasable children. Invalid means no extends.
    NodeId heritage_expression{};
    FunctionId constructor_function{};
    bool has_default_constructor = false;
    std::vector<BoundClassMethod> methods;
};

struct BindingResult final {
    std::shared_ptr<const SyntaxTree> tree;
    std::vector<Diagnostic> diagnostics;
    std::vector<BoundScope> scopes;
    std::vector<BoundSymbol> symbols;
    std::vector<BoundFunction> functions;
    std::vector<BoundClass> classes;

    // Declaration/reference syntax node -> symbol. Non-binding nodes contain
    // an invalid id. Function/source syntax node -> its own FunctionId.
    std::vector<SymbolId> node_symbols;
    std::vector<FunctionId> node_functions;
    // Every visited runtime node -> the function whose frame owns evaluation.
    std::vector<FunctionId> node_owners;
    // Scope-entry syntax node -> the static scope activated at that node.
    std::vector<ScopeId> node_scopes;
    // Runtime expression/target syntax node -> its reference category.
    std::vector<BoundReferenceKind> node_references;
    // Supported class declaration/expression node -> BoundClass. Unsupported
    // outer class forms deliberately have no entry and remain opaque.
    std::vector<ClassId> node_classes;

    [[nodiscard]] bool has_errors() const noexcept;
    [[nodiscard]] std::optional<SymbolId> symbol_for(NodeId node) const noexcept;
    [[nodiscard]] std::optional<FunctionId> function_for(NodeId node) const noexcept;
    [[nodiscard]] std::optional<FunctionId> owner_for(NodeId node) const noexcept;
    [[nodiscard]] std::optional<ScopeId> scope_for(NodeId node) const noexcept;
    [[nodiscard]] std::optional<BoundReferenceKind> reference_for(
        NodeId node) const noexcept;
    [[nodiscard]] std::optional<ClassId> class_for(NodeId node) const noexcept;
};

// The returned result owns the tree through a shared immutable reference.
// FunctionId{0} always denotes the source/root function.
[[nodiscard]] BindingResult bind(std::shared_ptr<const SyntaxTree> tree);

inline BindingResult bind(std::shared_ptr<SyntaxTree> tree) {
    return bind(std::shared_ptr<const SyntaxTree>{std::move(tree)});
}

} // namespace tsc::frontend
