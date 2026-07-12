#include <tsc/runtime/heap.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tsc::runtime {
namespace {

struct Property final {
    std::string key;
    Value value = Value::undefined();
    bool writable = true;
};

enum class FunctionCallPolicy : std::uint8_t {
    allow_call,
    reject_without_construct,
};

struct TransparentStringHash final {
    using is_transparent = void;

    [[nodiscard]] std::size_t operator()(const std::string_view value) const noexcept {
        return ecmascript_string_hash(value);
    }

    [[nodiscard]] std::size_t operator()(const std::string& value) const noexcept {
        return (*this)(std::string_view(value));
    }
};

struct TransparentStringEqual final {
    using is_transparent = void;

    [[nodiscard]] bool operator()(const std::string_view left,
                                  const std::string_view right) const noexcept {
        return ecmascript_string_equal(left, right);
    }
};

struct HeapEntry final {
    ObjectKind kind = ObjectKind::ordinary;
    std::optional<ObjectHandle> prototype;
    std::vector<Property> properties;
    std::unordered_map<std::string, std::size_t, TransparentStringHash,
                       TransparentStringEqual> property_indices;
    std::vector<std::optional<Value>> elements;
    CallableRef callable;
    FunctionFlavor function_flavor = FunctionFlavor::ordinary_constructor;
    ConstructorKind constructor_kind = ConstructorKind::none;
    FunctionCallPolicy call_policy = FunctionCallPolicy::allow_call;
    bool constructable = false;
    bool create_initial_prototype = false;
    std::optional<ObjectHandle> home_object;
    std::optional<ObjectHandle> constructor_parent;
    bool has_explicit_constructor_parent = false;
};

struct PropertyAttributesResult final {
    bool found = false;
    bool writable = true;
    HeapError error{};

    [[nodiscard]] bool ok() const noexcept {
        return error.ok();
    }
};

inline constexpr std::size_t intrinsic_entry_count = 3U;
inline constexpr std::uint32_t object_prototype_index = 0U;
inline constexpr std::uint32_t array_prototype_index = 1U;
inline constexpr std::uint32_t function_prototype_index = 2U;

std::atomic<std::uint64_t> next_heap_id{1U};

[[nodiscard]] HeapError error(const HeapErrorCode code, std::string message) {
    return HeapError{code, std::move(message)};
}

[[nodiscard]] std::optional<std::uint32_t> canonical_array_index(
    const std::string_view key) noexcept {
    if (key.empty() || (key.size() > 1U && key.front() == '0')) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const char character : key) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        value = value * 10U + static_cast<unsigned>(character - '0');
        if (value > 4'294'967'294ULL) {
            return std::nullopt;
        }
    }
    return static_cast<std::uint32_t>(value);
}

[[nodiscard]] const Property* find_property(
    const HeapEntry& entry, const std::string_view key) noexcept {
    const auto found = entry.property_indices.find(key);
    if (found != entry.property_indices.end() &&
        found->second < entry.properties.size()) {
        return &entry.properties[found->second];
    }
    return nullptr;
}

[[nodiscard]] Property* find_property(
    HeapEntry& entry, const std::string_view key) noexcept {
    const auto found = entry.property_indices.find(key);
    if (found != entry.property_indices.end() &&
        found->second < entry.properties.size()) {
        return &entry.properties[found->second];
    }
    return nullptr;
}

[[nodiscard]] HeapValueResult own_property(
    const HeapEntry& entry, const std::string_view key) {
    if (entry.kind == ObjectKind::array) {
        if (key == "length") {
            return {Value::number(static_cast<double>(entry.elements.size())),
                    true, {}};
        }
        if (const auto index = canonical_array_index(key)) {
            if (static_cast<std::size_t>(*index) < entry.elements.size() &&
                entry.elements[*index].has_value()) {
                return {*entry.elements[*index], true, {}};
            }
            // A hole is not an own property. Named storage is checked as a
            // defensive invariant before prototype traversal continues.
        }
    }
    if (const auto* const property = find_property(entry, key)) {
        return {property->value, true, {}};
    }
    return {Value::undefined(), false, {}};
}

[[nodiscard]] PropertyAttributesResult own_property_attributes(
    const HeapEntry& entry, const std::string_view key) noexcept {
    if (entry.kind == ObjectKind::array) {
        if (key == "length") {
            return {true, false, {}};
        }
        if (const auto index = canonical_array_index(key)) {
            if (static_cast<std::size_t>(*index) < entry.elements.size() &&
                entry.elements[*index].has_value()) {
                return {true, true, {}};
            }
        }
    }
    if (const auto* const property = find_property(entry, key)) {
        return {true, property->writable, {}};
    }
    return {};
}

[[nodiscard]] bool has_handle_capacity(const std::size_t current,
                                       const std::size_t additional) noexcept {
    const auto maximum_count =
        static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
    return current <= maximum_count && additional <= maximum_count - current;
}

} // namespace

struct Heap::Impl final {
    explicit Impl(const HeapOptions selected_options)
        : options(selected_options), heap_id(next_heap_id.fetch_add(1U)) {
        if (heap_id == 0U) {
            heap_id = next_heap_id.fetch_add(1U);
        }

        entries.reserve(intrinsic_entry_count);

        auto object_prototype_entry = std::make_unique<HeapEntry>();

        auto array_prototype_entry = std::make_unique<HeapEntry>();
        array_prototype_entry->prototype = object_prototype_handle();

        auto function_prototype_entry = std::make_unique<HeapEntry>();
        function_prototype_entry->prototype = object_prototype_handle();

        entries.push_back(std::move(object_prototype_entry));
        entries.push_back(std::move(array_prototype_entry));
        entries.push_back(std::move(function_prototype_entry));
    }

    [[nodiscard]] ObjectHandle object_prototype_handle() const noexcept {
        return {heap_id, object_prototype_index, ObjectKind::ordinary};
    }

    [[nodiscard]] ObjectHandle array_prototype_handle() const noexcept {
        return {heap_id, array_prototype_index, ObjectKind::ordinary};
    }

    [[nodiscard]] ObjectHandle function_prototype_handle() const noexcept {
        return {heap_id, function_prototype_index, ObjectKind::ordinary};
    }

    [[nodiscard]] const HeapEntry* entry(const ObjectHandle handle) const noexcept {
        if (!handle.valid() || handle.heap_id != heap_id ||
            static_cast<std::size_t>(handle.index) >= entries.size()) {
            return nullptr;
        }
        const auto* const result = entries[handle.index].get();
        return result != nullptr && result->kind == handle.kind ? result : nullptr;
    }

    [[nodiscard]] HeapEntry* entry(const ObjectHandle handle) noexcept {
        return const_cast<HeapEntry*>(std::as_const(*this).entry(handle));
    }

    [[nodiscard]] const HeapEntry* entry(const Value& value) const noexcept {
        return value.is_heap_object() ? entry(value.as_object()) : nullptr;
    }

    [[nodiscard]] HeapEntry* entry(const Value& value) noexcept {
        return value.is_heap_object() ? entry(value.as_object()) : nullptr;
    }

    [[nodiscard]] HeapValueResult inherited_property(
        const Value& base, const std::string_view key) const {
        const auto* current = entry(base);
        if (current == nullptr) {
            return {Value::undefined(), false,
                    error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                                : HeapErrorCode::non_object_base,
                          base.is_heap_object()
                              ? "invalid heap object handle"
                              : "property access requires an object, array, or function")};
        }

        try {
            std::vector<ObjectHandle> visited;
            auto current_handle = base.as_object();
            std::size_t followed_edges = 0U;
            for (;;) {
                auto own = own_property(*current, key);
                if (own.found || !own.ok()) {
                    return own;
                }
                if (!current->prototype) {
                    return {Value::undefined(), false, {}};
                }
                if (followed_edges >= options.maximum_prototype_depth) {
                    return {Value::undefined(), false,
                            error(HeapErrorCode::prototype_depth_limit,
                                  "maximum prototype traversal depth exceeded")};
                }

                // Own hits, null roots, and a zero traversal budget need no
                // auxiliary allocation. Allocate cycle-tracking storage only
                // once an edge is actually about to be followed.
                if (visited.empty()) {
                    const auto reserve_count =
                        std::min<std::size_t>(
                            options.maximum_prototype_depth, 8U);
                    visited.reserve(reserve_count);
                }
                visited.push_back(current_handle);
                const auto next = *current->prototype;
                const auto* const next_entry = entry(next);
                if (next_entry == nullptr) {
                    return {Value::undefined(), false,
                            error(HeapErrorCode::invalid_handle,
                                  "prototype chain contains an invalid handle")};
                }
                if (std::find(visited.begin(), visited.end(), next) !=
                    visited.end()) {
                    return {Value::undefined(), false,
                            error(HeapErrorCode::prototype_cycle,
                                  "prototype chain contains a cycle")};
                }
                current_handle = next;
                current = next_entry;
                ++followed_edges;
            }
        } catch (const std::bad_alloc&) {
            return {Value::undefined(), false,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal allocation failed safely")};
        } catch (const std::length_error&) {
            return {Value::undefined(), false,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal size is not representable")};
        }
    }

    // Set needs the first inherited data-property attributes, but must not use
    // the inherited value as the assignment target. The receiver's own
    // property has already been checked by the caller.
    [[nodiscard]] PropertyAttributesResult inherited_property_attributes(
        const Value& base, const std::string_view key) const {
        const auto* current = entry(base);
        if (current == nullptr) {
            return {false, true,
                    error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                                : HeapErrorCode::non_object_base,
                          base.is_heap_object()
                              ? "invalid heap object handle"
                              : "property assignment requires an object, array, or function")};
        }

        try {
            std::vector<ObjectHandle> visited;
            auto current_handle = base.as_object();
            std::size_t followed_edges = 0U;
            for (;;) {
                if (!current->prototype) {
                    return {};
                }
                if (followed_edges >= options.maximum_prototype_depth) {
                    return {false, true,
                            error(HeapErrorCode::prototype_depth_limit,
                                  "maximum prototype traversal depth exceeded")};
                }
                if (visited.empty()) {
                    const auto reserve_count = std::min<std::size_t>(
                        options.maximum_prototype_depth, 8U);
                    visited.reserve(reserve_count);
                }
                visited.push_back(current_handle);

                const auto next = *current->prototype;
                const auto* const next_entry = entry(next);
                if (next_entry == nullptr) {
                    return {false, true,
                            error(HeapErrorCode::invalid_handle,
                                  "prototype chain contains an invalid handle")};
                }
                if (std::find(visited.begin(), visited.end(), next) !=
                    visited.end()) {
                    return {false, true,
                            error(HeapErrorCode::prototype_cycle,
                                  "prototype chain contains a cycle")};
                }
                ++followed_edges;
                if (const auto own = own_property_attributes(*next_entry, key);
                    own.found || !own.ok()) {
                    return own;
                }
                current_handle = next;
                current = next_entry;
            }
        } catch (const std::bad_alloc&) {
            return {false, true,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal allocation failed safely")};
        } catch (const std::length_error&) {
            return {false, true,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal size is not representable")};
        }
    }

    [[nodiscard]] HeapBooleanResult prototype_chain_contains(
        const Value& base, const ObjectHandle target) const {
        const auto* current = entry(base);
        if (current == nullptr) {
            return {false,
                    error(HeapErrorCode::invalid_handle,
                          "instanceof value contains an invalid heap handle")};
        }

        try {
            std::vector<ObjectHandle> visited;
            auto current_handle = base.as_object();
            std::size_t followed_edges = 0U;
            for (;;) {
                if (!current->prototype) {
                    return {false, {}};
                }
                if (followed_edges >= options.maximum_prototype_depth) {
                    return {false,
                            error(HeapErrorCode::prototype_depth_limit,
                                  "maximum prototype traversal depth exceeded")};
                }

                const auto next = *current->prototype;
                const auto* const next_entry = entry(next);
                if (next_entry == nullptr) {
                    return {false,
                            error(HeapErrorCode::invalid_handle,
                                  "prototype chain contains an invalid handle")};
                }
                ++followed_edges;
                if (next == target) {
                    return {true, {}};
                }
                if (visited.empty()) {
                    const auto reserve_count =
                        std::min<std::size_t>(
                            options.maximum_prototype_depth, 8U);
                    visited.reserve(reserve_count);
                }
                visited.push_back(current_handle);
                if (std::find(visited.begin(), visited.end(), next) !=
                    visited.end()) {
                    return {false,
                            error(HeapErrorCode::prototype_cycle,
                                  "prototype chain contains a cycle")};
                }
                current_handle = next;
                current = next_entry;
            }
        } catch (const std::bad_alloc&) {
            return {false,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal allocation failed safely")};
        } catch (const std::length_error&) {
            return {false,
                    error(HeapErrorCode::allocation_limit,
                          "prototype traversal size is not representable")};
        }
    }

    HeapOptions options;
    std::uint64_t heap_id = 0;
    std::size_t allocation_units = 0;
    std::size_t emergency_errors = 0;
    std::vector<std::unique_ptr<HeapEntry>> entries;
};

std::shared_ptr<Heap> Heap::create(const HeapOptions options) {
    return std::shared_ptr<Heap>(new Heap(options));
}

Heap::Heap(const HeapOptions options) : impl_(std::make_unique<Impl>(options)) {}

Heap::~Heap() = default;

HeapValueResult Heap::allocate_object(const std::size_t property_hint) {
    return allocate_object_with_prototype(object_prototype(), property_hint);
}

HeapValueResult Heap::allocate_object_with_prototype(
    const Value& prototype, const std::size_t property_hint) {
    if (!prototype.is_heap_object()) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_prototype,
                      "object prototype must be an object, array, or function")};
    }
    if (impl_->entry(prototype) == nullptr) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "object prototype is not owned by this heap")};
    }
    if (impl_->allocation_units >= impl_->options.allocation_limit) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation limit exceeded")};
    }
    if (!has_handle_capacity(impl_->entries.size(), 1U)) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap object handle space exhausted")};
    }

    try {
        auto entry = std::make_unique<HeapEntry>();
        entry->prototype = prototype.as_object();
        const auto available_after_header =
            impl_->options.allocation_limit - impl_->allocation_units - 1U;
        entry->properties.reserve(
            std::min(property_hint, available_after_header));
        entry->property_indices.reserve(
            std::min(property_hint, available_after_header));
        const auto index = static_cast<std::uint32_t>(impl_->entries.size());
        impl_->entries.push_back(std::move(entry));
        ++impl_->allocation_units;
        return {Value{ObjectHandle{impl_->heap_id, index, ObjectKind::ordinary}},
                true, {}};
    } catch (const std::bad_alloc&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation failed safely")};
    } catch (const std::length_error&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation size is not representable")};
    }
}

HeapValueResult Heap::allocate_array(const std::size_t length) {
    const auto remaining = impl_->options.allocation_limit >=
                                   impl_->allocation_units
                               ? impl_->options.allocation_limit -
                                     impl_->allocation_units
                               : 0U;
    if (remaining == 0U || length > remaining - 1U ||
        !has_handle_capacity(impl_->entries.size(), 1U)) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation limit exceeded")};
    }
    try {
        auto entry = std::make_unique<HeapEntry>();
        entry->kind = ObjectKind::array;
        entry->prototype = impl_->array_prototype_handle();
        entry->elements.resize(length);
        const auto index = static_cast<std::uint32_t>(impl_->entries.size());
        impl_->entries.push_back(std::move(entry));
        impl_->allocation_units += length + 1U;
        return {Value{ObjectHandle{impl_->heap_id, index, ObjectKind::array}},
                true, {}};
    } catch (const std::bad_alloc&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation failed safely")};
    } catch (const std::length_error&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "array allocation size is not representable")};
    }
}

HeapValueResult Heap::allocate_function(CallableRef callable) {
    return allocate_function_with_flavor(
        std::move(callable), FunctionFlavor::ordinary_constructor,
        ConstructorKind::base, std::nullopt);
}

HeapValueResult Heap::allocate_class_constructor(CallableRef callable) {
    return allocate_function_with_flavor(
        std::move(callable), FunctionFlavor::class_constructor,
        ConstructorKind::base, std::nullopt);
}

HeapValueResult Heap::allocate_derived_class_constructor(
    CallableRef callable, const Value& superclass) {
    if (superclass.is_null()) {
        return allocate_function_with_flavor(
            std::move(callable), FunctionFlavor::class_constructor,
            ConstructorKind::derived, std::nullopt, std::nullopt, true);
    }

    const auto* const superclass_entry = impl_->entry(superclass);
    if (superclass_entry == nullptr) {
        if (superclass.is_heap_object()) {
            return {Value::undefined(), false,
                    error(HeapErrorCode::invalid_handle,
                          "derived superclass has an invalid heap handle")};
        }
        return {Value::undefined(), false,
                error(HeapErrorCode::non_constructable,
                      "derived superclass is not a constructor")};
    }
    if (superclass_entry->kind != ObjectKind::function ||
        !superclass_entry->callable || !superclass_entry->constructable) {
        return {Value::undefined(), false,
                error(HeapErrorCode::non_constructable,
                      "derived superclass is not constructable")};
    }

    return allocate_function_with_flavor(
        std::move(callable), FunctionFlavor::class_constructor,
        ConstructorKind::derived, std::nullopt, superclass, true);
}

HeapValueResult Heap::allocate_method(CallableRef callable,
                                      const Value& home_object) {
    return allocate_function_with_flavor(
        std::move(callable), FunctionFlavor::method, ConstructorKind::none,
        home_object);
}

HeapValueResult Heap::allocate_function_with_flavor(
    CallableRef callable,
    const FunctionFlavor flavor,
    const ConstructorKind constructor_kind,
    const std::optional<Value>& home_object,
    const std::optional<Value>& constructor_parent,
    const bool has_explicit_constructor_parent) {
    if (!callable) {
        return {Value::undefined(), false,
                error(HeapErrorCode::non_callable,
                       "function allocation requires a callable payload")};
    }
    const bool creates_initial_prototype = flavor != FunctionFlavor::method;
    const std::size_t required_units = creates_initial_prototype ? 4U : 1U;
    const std::size_t required_entries = creates_initial_prototype ? 2U : 1U;

    const bool valid_classification =
        (flavor == FunctionFlavor::ordinary_constructor &&
         constructor_kind == ConstructorKind::base &&
         !has_explicit_constructor_parent) ||
        (flavor == FunctionFlavor::class_constructor &&
         (constructor_kind == ConstructorKind::base ||
          constructor_kind == ConstructorKind::derived) &&
         (constructor_kind == ConstructorKind::derived) ==
             has_explicit_constructor_parent) ||
        (flavor == FunctionFlavor::method &&
         constructor_kind == ConstructorKind::none &&
         !has_explicit_constructor_parent);
    if (!valid_classification) {
        return {Value::undefined(), false,
                error(HeapErrorCode::non_constructable,
                      "function flavor and constructor kind are incompatible")};
    }

    std::optional<ObjectHandle> selected_home_object;
    if (flavor == FunctionFlavor::method) {
        if (!home_object || !home_object->is_heap_object()) {
            return {Value::undefined(), false,
                    error(HeapErrorCode::invalid_home_object,
                          "method HomeObject must be an object, array, or function")};
        }
        if (impl_->entry(*home_object) == nullptr) {
            return {Value::undefined(), false,
                    error(HeapErrorCode::invalid_handle,
                          "method HomeObject is not owned by this heap")};
        }
        selected_home_object = home_object->as_object();
    }

    std::optional<ObjectHandle> selected_constructor_parent;
    std::optional<ObjectHandle> selected_prototype_parent;
    ObjectHandle selected_function_prototype =
        impl_->function_prototype_handle();
    if (constructor_kind == ConstructorKind::derived) {
        if (constructor_parent) {
            const auto* const parent_entry = impl_->entry(*constructor_parent);
            if (parent_entry == nullptr) {
                return {Value::undefined(), false,
                        error(HeapErrorCode::invalid_handle,
                              "derived constructor parent has an invalid handle")};
            }
            if (parent_entry->kind != ObjectKind::function ||
                !parent_entry->callable || !parent_entry->constructable) {
                return {Value::undefined(), false,
                        error(HeapErrorCode::non_constructable,
                              "derived constructor parent is not constructable")};
            }

            const auto parent_prototype =
                impl_->inherited_property(*constructor_parent, "prototype");
            if (!parent_prototype.ok()) {
                return {Value::undefined(), false, parent_prototype.error};
            }
            if (!parent_prototype.found) {
                return {Value::undefined(), false,
                        error(HeapErrorCode::invalid_prototype,
                              "superclass has no prototype property")};
            }
            if (parent_prototype.value.is_null()) {
                selected_prototype_parent.reset();
            } else if (parent_prototype.value.is_heap_object()) {
                if (impl_->entry(parent_prototype.value) == nullptr) {
                    return {Value::undefined(), false,
                            error(HeapErrorCode::invalid_handle,
                                  "superclass prototype is not owned by this heap")};
                }
                selected_prototype_parent =
                    parent_prototype.value.as_object();
            } else {
                return {Value::undefined(), false,
                        error(HeapErrorCode::invalid_prototype,
                              "superclass prototype must be an object, array, "
                              "function, or null")};
            }
            selected_constructor_parent = constructor_parent->as_object();
            selected_function_prototype = *selected_constructor_parent;
        } else {
            // `extends null` keeps the constructor on %Function.prototype%,
            // while the initial instance prototype has a null parent. The
            // explicit-parent bit distinguishes this from a base constructor.
            selected_prototype_parent.reset();
        }
    } else if (creates_initial_prototype) {
        selected_prototype_parent = impl_->object_prototype_handle();
    }

    const auto remaining = impl_->options.allocation_limit >=
                                   impl_->allocation_units
                               ? impl_->options.allocation_limit -
                                     impl_->allocation_units
                               : 0U;
    if (remaining < required_units) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "heap allocation limit exceeded while creating function")};
    }
    if (!has_handle_capacity(impl_->entries.size(), required_entries)) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                       "heap object handle space exhausted")};
    }

    try {
        // Reserve every commit slot first. Once the entries are fully built,
        // the unique_ptr moves below cannot allocate or partially commit.
        impl_->entries.reserve(impl_->entries.size() + required_entries);

        const auto function_index =
            static_cast<std::uint32_t>(impl_->entries.size());
        const auto prototype_index = function_index + 1U;
        const ObjectHandle function_handle{
            impl_->heap_id, function_index, ObjectKind::function};
        const ObjectHandle prototype_handle{
            impl_->heap_id, prototype_index, ObjectKind::ordinary};

        auto function_entry = std::make_unique<HeapEntry>();
        function_entry->kind = ObjectKind::function;
        function_entry->prototype = selected_function_prototype;
        function_entry->callable = std::move(callable);
        function_entry->function_flavor = flavor;
        function_entry->constructor_kind = constructor_kind;
        function_entry->call_policy =
            flavor == FunctionFlavor::class_constructor
                ? FunctionCallPolicy::reject_without_construct
                : FunctionCallPolicy::allow_call;
        function_entry->constructable = flavor != FunctionFlavor::method;
        function_entry->create_initial_prototype = creates_initial_prototype;
        function_entry->home_object = selected_home_object;
        function_entry->constructor_parent = selected_constructor_parent;
        function_entry->has_explicit_constructor_parent =
            has_explicit_constructor_parent;

        std::unique_ptr<HeapEntry> prototype_entry;
        if (creates_initial_prototype) {
            function_entry->properties.reserve(1U);
            function_entry->property_indices.reserve(1U);
            function_entry->properties.push_back(Property{
                "prototype", Value{prototype_handle},
                flavor != FunctionFlavor::class_constructor});
            function_entry->property_indices.emplace("prototype", 0U);

            prototype_entry = std::make_unique<HeapEntry>();
            prototype_entry->prototype = selected_prototype_parent;
            prototype_entry->properties.reserve(1U);
            prototype_entry->property_indices.reserve(1U);
            prototype_entry->properties.push_back(
                Property{"constructor", Value{function_handle}, true});
            prototype_entry->property_indices.emplace("constructor", 0U);
            if (flavor == FunctionFlavor::class_constructor) {
                function_entry->home_object = prototype_handle;
            }
        }

        impl_->entries.push_back(std::move(function_entry));
        if (prototype_entry) {
            impl_->entries.push_back(std::move(prototype_entry));
        }
        impl_->allocation_units += required_units;
        return {Value{function_handle}, true, {}};
    } catch (const std::bad_alloc&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "function allocation failed safely")};
    } catch (const std::length_error&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "function allocation size is not representable")};
    }
}

HeapValueResult Heap::allocate_error_object(std::string name,
                                            std::string message,
                                            std::string stack) {
    if (impl_->emergency_errors >=
            impl_->options.emergency_error_object_limit ||
        !has_handle_capacity(impl_->entries.size(), 1U)) {
        return {Value::undefined(), false,
                error(HeapErrorCode::emergency_error_limit,
                      "emergency Error object limit exceeded")};
    }
    try {
        auto entry = std::make_unique<HeapEntry>();
        entry->prototype = impl_->object_prototype_handle();
        entry->properties.reserve(3U);
        entry->property_indices.reserve(3U);
        entry->properties.push_back({"name", Value::string(std::move(name))});
        entry->properties.push_back({"message", Value::string(std::move(message))});
        entry->properties.push_back({"stack", Value::string(std::move(stack))});
        entry->property_indices.emplace("name", 0U);
        entry->property_indices.emplace("message", 1U);
        entry->property_indices.emplace("stack", 2U);
        const auto index = static_cast<std::uint32_t>(impl_->entries.size());
        impl_->entries.push_back(std::move(entry));
        ++impl_->emergency_errors;
        return {Value{ObjectHandle{impl_->heap_id, index, ObjectKind::ordinary}},
                true, {}};
    } catch (const std::bad_alloc&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::emergency_error_limit,
                      "Error object allocation failed safely")};
    } catch (const std::length_error&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::emergency_error_limit,
                      "Error object allocation size is not representable")};
    }
}

HeapError Heap::define_property(const Value& base,
                                const std::string_view key,
                                const Value& value,
                                const bool writable) {
    auto* const entry = impl_->entry(base);
    if (entry == nullptr) {
        return error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                           : HeapErrorCode::non_object_base,
                     base.is_heap_object()
                         ? "invalid heap object handle"
                         : "property definition requires an object, array, or function");
    }
    if (value.is_heap_object() && !owns(value)) {
        return error(HeapErrorCode::invalid_handle,
                     "cannot store a foreign heap object");
    }
    if (entry->kind == ObjectKind::array) {
        if (key == "length") {
            return error(HeapErrorCode::read_only_array_length,
                         "array length is read-only in this runtime subset");
        }
        if (const auto index = canonical_array_index(key)) {
            if (!writable) {
                return error(
                    HeapErrorCode::non_writable_property,
                    "non-writable array elements are not supported by this runtime subset");
            }
            return define_array_element(base, *index, value);
        }
    }

    try {
        Value stored = value;
        stored.lifetime_anchor_.reset();
        if (auto* const property = find_property(*entry, key)) {
            if (!property->writable) {
                return error(HeapErrorCode::non_writable_property,
                             "cannot redefine non-writable property '" +
                                 std::string(key) + "'");
            }
            property->value = std::move(stored);
            property->writable = writable;
            return {};
        }
        if (impl_->allocation_units >= impl_->options.allocation_limit) {
            return error(HeapErrorCode::allocation_limit,
                         "heap allocation limit exceeded while adding property");
        }
        const auto property_index = entry->properties.size();
        entry->properties.push_back(
            Property{std::string(key), std::move(stored), writable});
        try {
            entry->property_indices.emplace(entry->properties.back().key,
                                            property_index);
        } catch (...) {
            entry->properties.pop_back();
            throw;
        }
        ++impl_->allocation_units;
        return {};
    } catch (const std::bad_alloc&) {
        return error(HeapErrorCode::allocation_limit,
                     "property storage failed safely");
    } catch (const std::length_error&) {
        return error(HeapErrorCode::allocation_limit,
                     "property storage size is not representable");
    }
}

HeapError Heap::define_array_element(const Value& base,
                                     const std::size_t index,
                                     const Value& value) {
    auto* const entry = impl_->entry(base);
    if (entry == nullptr) {
        return error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                           : HeapErrorCode::non_object_base,
                     base.is_heap_object() ? "invalid heap object handle"
                                           : "array element base is not an array");
    }
    if (entry->kind != ObjectKind::array) {
        return error(HeapErrorCode::non_object_base,
                     "array element definition requires an array");
    }
    if (value.is_heap_object() && !owns(value)) {
        return error(HeapErrorCode::invalid_handle,
                     "cannot store a foreign heap object");
    }

    Value stored;
    try {
        stored = value;
        stored.lifetime_anchor_.reset();
    } catch (const std::bad_alloc&) {
        return error(HeapErrorCode::allocation_limit,
                     "array element storage failed safely");
    }

    const auto old_length = entry->elements.size();
    std::size_t growth = 0U;
    if (index >= old_length) {
        if (index == std::numeric_limits<std::size_t>::max()) {
            return error(HeapErrorCode::allocation_limit,
                         "array index cannot be represented");
        }
        const auto new_length = index + 1U;
        growth = new_length - old_length;
        if (impl_->allocation_units > impl_->options.allocation_limit ||
            growth > impl_->options.allocation_limit - impl_->allocation_units) {
            return error(HeapErrorCode::allocation_limit,
                         "heap allocation limit exceeded while growing array");
        }
        try {
            entry->elements.resize(new_length);
        } catch (const std::bad_alloc&) {
            return error(HeapErrorCode::allocation_limit,
                         "array growth failed safely");
        } catch (const std::length_error&) {
            return error(HeapErrorCode::allocation_limit,
                         "array growth size is not representable");
        }
    }
    try {
        entry->elements[index] = std::move(stored);
    } catch (const std::bad_alloc&) {
        if (growth != 0U) {
            entry->elements.resize(old_length);
        }
        return error(HeapErrorCode::allocation_limit,
                     "array element storage failed safely");
    }
    impl_->allocation_units += growth;
    return {};
}

HeapValueResult Heap::get_own_property(const Value& base,
                                       const std::string_view key) const {
    const auto* const entry = impl_->entry(base);
    if (entry == nullptr) {
        return {Value::undefined(), false,
                error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                            : HeapErrorCode::non_object_base,
                      base.is_heap_object()
                          ? "invalid heap object handle"
                          : "property access requires an object, array, or function")};
    }
    try {
        return own_property(*entry, key);
    } catch (const std::bad_alloc&) {
        return {Value::undefined(), false,
                error(HeapErrorCode::allocation_limit,
                      "property read allocation failed safely")};
    }
}

HeapValueResult Heap::get_property(const Value& base,
                                   const std::string_view key) const {
    return get_property_with_receiver(base, key, base);
}

HeapError Heap::set_property(const Value& base,
                             const std::string_view key,
                             const Value& value) {
    return set_property_with_receiver(base, key, base, value);
}

HeapValueResult Heap::get_property_with_receiver(
    const Value& base, const std::string_view key,
    const Value& receiver) const {
    if (receiver.is_heap_object() && impl_->entry(receiver) == nullptr) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "property receiver has an invalid heap handle")};
    }
    // The current subset has data properties only, so receiver does not alter
    // the returned value. Keeping it explicit makes the future accessor path
    // receiver-correct without changing the interpreter/runtime contract.
    return impl_->inherited_property(base, key);
}

HeapError Heap::set_property_with_receiver(
    const Value& base, const std::string_view key,
    const Value& receiver, const Value& value) {
    const auto* const base_entry = impl_->entry(base);
    if (base_entry == nullptr) {
        return error(base.is_heap_object() ? HeapErrorCode::invalid_handle
                                           : HeapErrorCode::non_object_base,
                     base.is_heap_object()
                          ? "invalid heap object handle"
                          : "property assignment requires an object, array, or function");
    }

    auto attributes = own_property_attributes(*base_entry, key);
    if (!attributes.found) {
        attributes = impl_->inherited_property_attributes(base, key);
        if (!attributes.ok()) {
            return attributes.error;
        }
    }
    if (attributes.found && !attributes.writable) {
        if (base_entry->kind == ObjectKind::array && key == "length") {
            return error(HeapErrorCode::read_only_array_length,
                         "array length is read-only in this runtime subset");
        }
        return error(HeapErrorCode::non_writable_property,
                     "cannot assign through non-writable property '" +
                         std::string(key) + "'");
    }

    if (impl_->entry(receiver) == nullptr) {
        return error(receiver.is_heap_object() ? HeapErrorCode::invalid_handle
                                               : HeapErrorCode::non_object_base,
                     receiver.is_heap_object()
                         ? "property receiver has an invalid heap handle"
                         : "property assignment receiver must be an object, array, or function");
    }
    // Define/update only the explicit receiver. This intentionally does not
    // walk receiver.[[Prototype]] again: the writable decision was made from
    // `base`, which is distinct for a super reference.
    return define_property(receiver, key, value);
}

PropertyKeyResult Heap::to_property_key(const Value& value) const {
    if (value.is_heap_object()) {
        return {{}, error(HeapErrorCode::unsupported_property_key,
                          "object and function property keys require unsupported "
                          "object-to-primitive conversion")};
    }
    try {
        return {to_string(value), {}};
    } catch (const std::bad_alloc&) {
        return {{}, error(HeapErrorCode::allocation_limit,
                          "property key conversion allocation failed safely")};
    }
}

CallableRef Heap::callable_of(const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function) {
        return {};
    }
    return entry->callable;
}

bool Heap::is_class_constructor(const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    return entry != nullptr && entry->kind == ObjectKind::function &&
           entry->callable &&
           entry->function_flavor == FunctionFlavor::class_constructor &&
           (entry->constructor_kind == ConstructorKind::base ||
            entry->constructor_kind == ConstructorKind::derived) &&
           entry->call_policy == FunctionCallPolicy::reject_without_construct;
}

bool Heap::is_constructable(const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    return entry != nullptr && entry->kind == ObjectKind::function &&
           entry->callable && entry->constructable &&
           entry->constructor_kind != ConstructorKind::none;
}

std::optional<ConstructorKind> Heap::constructor_kind_of(
    const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable) {
        return std::nullopt;
    }
    return entry->constructor_kind;
}

HeapValueResult Heap::home_object_of(const Value& value) const {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "HomeObject lookup requires a valid function handle")};
    }
    if (!entry->home_object) {
        return {Value::undefined(), false, {}};
    }
    if (impl_->entry(*entry->home_object) == nullptr) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "function HomeObject contains an invalid handle")};
    }
    return {Value{*entry->home_object}, true, {}};
}

HeapValueResult Heap::constructor_parent_of(const Value& value) const {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable ||
        entry->constructor_kind != ConstructorKind::derived ||
        !entry->has_explicit_constructor_parent) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "constructor parent lookup requires a derived constructor")};
    }
    if (!entry->constructor_parent) {
        return {Value::undefined(), false, {}};
    }
    if (impl_->entry(*entry->constructor_parent) == nullptr) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "constructor parent contains an invalid handle")};
    }
    return {Value{*entry->constructor_parent}, true, {}};
}

HeapBooleanResult Heap::instance_of(const Value& value,
                                    const Value& constructor) const {
    const auto* const constructor_entry = impl_->entry(constructor);
    if (constructor_entry == nullptr) {
        if (constructor.is_function()) {
            return {false,
                    error(HeapErrorCode::invalid_handle,
                          "instanceof constructor has an invalid heap handle")};
        }
        return {false,
                error(HeapErrorCode::non_callable,
                      "right-hand side of instanceof is not callable")};
    }
    if (constructor_entry->kind != ObjectKind::function ||
        !constructor_entry->callable) {
        return {false,
                error(HeapErrorCode::non_callable,
                      "right-hand side of instanceof is not callable")};
    }
    if (!constructor_entry->constructable) {
        return {false,
                error(HeapErrorCode::non_constructable,
                      "right-hand side of instanceof is not constructable")};
    }

    const auto prototype = get_property(constructor, "prototype");
    if (!prototype.ok()) {
        return {false, prototype.error};
    }
    if (!prototype.found || !prototype.value.is_heap_object()) {
        return {false,
                error(HeapErrorCode::invalid_prototype,
                      "function has non-object prototype in instanceof")};
    }
    if (!owns(prototype.value)) {
        return {false,
                error(HeapErrorCode::invalid_handle,
                      "instanceof prototype is not owned by this heap")};
    }
    if (!value.is_heap_object()) {
        return {false, {}};
    }
    return impl_->prototype_chain_contains(value, prototype.value.as_object());
}

HeapValueResult Heap::internal_prototype_of(const Value& value) const {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr) {
        return {Value::undefined(), false,
                error(value.is_heap_object() ? HeapErrorCode::invalid_handle
                                             : HeapErrorCode::non_object_base,
                      value.is_heap_object()
                          ? "invalid heap object handle"
                          : "internal prototype requires an object, array, or function")};
    }
    if (!entry->prototype) {
        return {Value::undefined(), false, {}};
    }
    if (impl_->entry(*entry->prototype) == nullptr) {
        return {Value::undefined(), false,
                error(HeapErrorCode::invalid_handle,
                      "internal prototype contains an invalid handle")};
    }
    return {Value{*entry->prototype}, true, {}};
}

Value Heap::object_prototype() const {
    return Value{impl_->object_prototype_handle()};
}

Value Heap::array_prototype() const {
    return Value{impl_->array_prototype_handle()};
}

Value Heap::function_prototype() const {
    return Value{impl_->function_prototype_handle()};
}

Value Heap::anchor(Value value) {
    if (value.is_heap_object() && !owns(value)) {
        throw std::invalid_argument("cannot anchor a foreign heap object");
    }
    if (value.is_heap_object()) {
        value.lifetime_anchor_ = shared_from_this();
    } else {
        value.lifetime_anchor_.reset();
    }
    return value;
}

bool Heap::owns(const Value& value) const noexcept {
    return impl_->entry(value) != nullptr;
}

std::optional<std::size_t> Heap::array_length_of(
    const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::array) {
        return std::nullopt;
    }
    return entry->elements.size();
}

bool Heap::array_has_element(const Value& value,
                             const std::size_t index) const noexcept {
    const auto* const entry = impl_->entry(value);
    return entry != nullptr && entry->kind == ObjectKind::array &&
           index < entry->elements.size() && entry->elements[index].has_value();
}

std::size_t Heap::allocation_units() const noexcept {
    return impl_->allocation_units;
}

std::size_t Heap::object_count() const noexcept {
    return impl_->entries.size();
}

std::size_t Heap::intrinsic_object_count() const noexcept {
    return intrinsic_entry_count;
}

HeapError Heap::set_internal_prototype_for_testing(
    const Value& base, const std::optional<Value>& prototype) {
    auto* const entry = impl_->entry(base);
    if (entry == nullptr) {
        return error(HeapErrorCode::invalid_handle,
                     "prototype test base has an invalid handle");
    }
    if (!prototype) {
        entry->prototype.reset();
        return {};
    }
    if (!prototype->is_heap_object()) {
        return error(HeapErrorCode::invalid_prototype,
                     "prototype test value must be an object, array, or function");
    }
    if (impl_->entry(*prototype) == nullptr) {
        return error(HeapErrorCode::invalid_handle,
                     "prototype test value is not owned by this heap");
    }
    entry->prototype = prototype->as_object();
    return {};
}

std::optional<FunctionFlavor> Heap::function_flavor_for_testing(
    const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable) {
        return std::nullopt;
    }
    return entry->function_flavor;
}

std::optional<ConstructorKind> Heap::constructor_kind_for_testing(
    const Value& value) const noexcept {
    return constructor_kind_of(value);
}

HeapValueResult Heap::constructor_parent_for_testing(
    const Value& value) const {
    return constructor_parent_of(value);
}

std::optional<Value> Heap::home_object_for_testing(const Value& value) const {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable || !entry->home_object) {
        return std::nullopt;
    }
    if (impl_->entry(*entry->home_object) == nullptr) {
        return std::nullopt;
    }
    return Value{*entry->home_object};
}

std::optional<bool> Heap::creates_initial_prototype_for_testing(
    const Value& value) const noexcept {
    const auto* const entry = impl_->entry(value);
    if (entry == nullptr || entry->kind != ObjectKind::function ||
        !entry->callable) {
        return std::nullopt;
    }
    return entry->create_initial_prototype;
}

std::optional<bool> Heap::own_property_writable_for_testing(
    const Value& base, const std::string_view key) const noexcept {
    const auto* const entry = impl_->entry(base);
    if (entry == nullptr) {
        return std::nullopt;
    }
    const auto attributes = own_property_attributes(*entry, key);
    return attributes.found ? std::optional<bool>{attributes.writable}
                            : std::nullopt;
}

std::string_view heap_error_code_name(const HeapErrorCode code) noexcept {
    switch (code) {
    case HeapErrorCode::none: return "none";
    case HeapErrorCode::allocation_limit: return "allocation_limit";
    case HeapErrorCode::emergency_error_limit: return "emergency_error_limit";
    case HeapErrorCode::invalid_handle: return "invalid_handle";
    case HeapErrorCode::non_object_base: return "non_object_base";
    case HeapErrorCode::non_callable: return "non_callable";
    case HeapErrorCode::non_constructable: return "non_constructable";
    case HeapErrorCode::invalid_prototype: return "invalid_prototype";
    case HeapErrorCode::prototype_cycle: return "prototype_cycle";
    case HeapErrorCode::prototype_depth_limit: return "prototype_depth_limit";
    case HeapErrorCode::unsupported_property_key: return "unsupported_property_key";
    case HeapErrorCode::invalid_home_object: return "invalid_home_object";
    case HeapErrorCode::non_writable_property: return "non_writable_property";
    case HeapErrorCode::read_only_array_length: return "read_only_array_length";
    }
    return "unknown_heap_error";
}

} // namespace tsc::runtime
