# TSVM: Technical Design for a Direct TypeScript Runtime

Status: Draft 0.2; the portable vertical slice is implemented<br>
Date: 2026-07-11<br>
Initial platform: Windows x64<br>
Current low-level foundation: `tsc_machine`

## 1. Purpose

TSVM is a runtime for direct TypeScript execution without generating and then
executing JavaScript. Source `.ts` code is parsed by its own frontend, transformed
into internal bytecode/IR, and interpreted or JIT-compiled directly to machine
code.

Target architecture:

~~~text
.ts source
    |
    v
parser -> binder -> semantic lowering
                    ^
                    | future TypeEvidence from checker
    |
    v
verified register bytecode + metadata
    |                         |
    | cold path               | hot path
    v                         v
interpreter             baseline JIT
    |                         |
    +----------+--------------+
               |
        type/shape feedback
               |
               v
         optimizing JIT
               |
               v
       Windows x64 machine code
~~~

There is no intermediate `.js`, JavaScript bytecode, or external JavaScript
engine in the runtime pipeline. ECMAScript-compatible semantics are implemented
directly by bytecode operations and runtime helpers.

Core performance principle:

> Dynamic capabilities are always correct, but only genuinely dynamic paths pay
> the full cost. Stable types and object shapes are specialized by the JIT and
> run as unboxed machine operations.

## 2. Goals

The project must:

- execute TypeScript directly while preserving `any`, type assertions, and
  dynamic objects;
- provide accurate runtime semantics for `number`, strings, objects, arrays,
  functions, exceptions, and modules;
- start cold code quickly through a bytecode interpreter;
- specialize hot `any` by observed types without changing results;
- support deoptimization when JIT assumptions are violated;
- support `async`/`await`, Promise-compatible microtasks, and non-blocking I/O;
- use several CPU cores through isolates/actors and a shared scheduler;
- provide explicitly bounded shared memory with atomic operations;
- preserve W^X: code pages must never be writable and executable at the same
  time;
- provide a C++ embedding API and diagnostic mappings to TypeScript source;
- begin with Windows x64 without coupling the frontend and runtime to one
  backend.

## 3. Non-goals of the first version

The first production version does not include:

- executing JavaScript source as a separate input format;
- a shared mutable object heap across multiple isolates;
- JIT compilation during source parsing;
- a native persistent code cache containing absolute addresses;
- ARM64 and other operating systems before the backend ABI is stable;
- C++ exceptions crossing JIT frames;
- a sandbox for untrusted code in a single process;
- guaranteed static speed for every megamorphic `any`.

`eval`, `with`, `Proxy`, legacy decorators, namespaces, and rare historical
TypeScript constructs require separate compatibility decisions. Their presence
must not block the kernel vertical slice.

## 4. Semantic contract

### 4.1 Direct TypeScript rather than transpilation

The frontend must parse TypeScript syntax and immediately apply semantic lowering.
Constructs that exist only at compile time do not create runtime objects:

- interfaces and type aliases;
- generic constraints;
- `keyof`, conditional, and mapped types;
- type annotations;
- type assertions.

Constructs with runtime effects—classes, enums, parameter properties, decorators
from the selected standard, async functions, and modules—are lowered into
internal TSVM operations, not JavaScript source.

Official TypeScript tools and an existing JavaScript runtime may serve as an
oracle in differential tests, but they are not runtime dependencies of TSVM.

### 4.2 Trust in types

The TypeScript type checker is useful for early specialization, but its result
cannot be treated unconditionally as a runtime guarantee at the `any`, FFI,
deserialization, dynamic-import, or type-assertion boundaries.

Each type fact has one of three levels:

| Level | Source | Use |
|---|---|---|
| Proven | local data flow without a dynamic boundary | machine operation without a guard |
| Guarded | annotation or interprocedural assumption | specialization with a runtime guard |
| Observed | feedback from a specific call/property site | JIT version with guard and deopt |

A type assertion does not convert a value. For example, `value as number` is not
equivalent to `Number(value)`. The optimizer may use an assertion only as Guarded
evidence.

### 4.3 `any`

`any` means the absence of a static constraint, not a separate runtime type. An
`any` value is held in an ordinary `Value` and can contain a primitive, heap
reference, or callable.

An operation on `any` must have:

1. a universal semantic implementation;
2. one or more specialized fast paths;
3. assumption guards;
4. a recovery path through a generic stub or deoptimization.

A check must not be removed merely because the source annotation names a
concrete type if the value could have crossed a dynamic boundary.

### 4.4 Numbers and conversions

`number` has IEEE-754 binary64 semantics, including `NaN`, `Infinity`, `-0`, and
rounding rules. Internal `Int32` is a representation optimization, not a new
observable type.

At minimum, `+` must distinguish:

- Int32 + Int32 with an overflow check;
- Number + Number;
- string concatenation after ToPrimitive;
- BigInt + BigInt;
- mixed BigInt and Number with an exception;
- a complete generic path with custom conversion hooks.

`===`, `==`, `Object.is`, and relational comparison are different bytecode
operations or different runtime helpers.

## 5. System components

| Component | Responsibility |
|---|---|
| Frontend | source text, parser, binder, lowering, diagnostics; the checker evolves separately |
| Module loader | module graph, live bindings, dynamic import, cache |
| Bytecode compiler | register-bytecode allocation, constants, handlers |
| Interpreter | cold execution, profiling, fallback/deopt point |
| Runtime | Value semantics, objects, strings, calls, exceptions, built-ins |
| Heap/GC | allocation, roots, barriers, collection, weak references |
| Baseline JIT | fast bytecode-to-x64 lowering |
| Optimizing JIT | SSA, specialization, inlining, guards, OSR, deopt |
| Code heap | W^X publication, metadata, reclamation, entry cells |
| Scheduler | isolates, tasks, microtasks, timers, I/O completion |
| Host layer | filesystem/network capabilities, IOCP, embedding API |

Proposed source layout:

~~~text
include/tsc/
  frontend/       source, syntax, binder, lowering; future checker
  bytecode/       opcodes, function image, verifier
  runtime/        value, object, string, array, function, exception
  gc/             heap, barriers, handles, stack maps
  vm/             isolate, thread state, interpreter, frames
  jit/            feedback, baseline, IR, deopt, code object
  async/          promise, task, scheduler, channel
  mc/             platform machine-code backend

src/
  frontend/
  bytecode/
  runtime/
  gc/
  vm/
  jit/
  async/
  mc/x64/
~~~

## 6. Frontend

### 6.1 Pipeline

The frontend performs:

1. UTF source decoding and retention of byte/line offsets.
2. Lexing and parsing with error recovery.
3. Construction of an immutable syntax tree.
4. Binding of lexical scopes, symbols, slots, captures, and labels.
5. Semantic lowering of TypeScript constructs through an executable whitelist.
6. Optional complete type checking and generation of TypeEvidence in a future
   iteration.
7. Construction of control flow directly during bytecode emission.
8. Emission of verified register bytecode and source metadata.

The parser, binder, lowering, and checker must not depend on x64 or GC. The
syntax tree can be released after bytecode and diagnostic information are
produced.

In the implemented portable binder, a static scope descriptor has an owning
`NodeId` and `ScopeActivation` (`frame_entry`, `block_entry`, `loop_entry`,
`catch_entry`). `BindingInitialization` distinguishes `var`/`let`/`const`,
parameters, hoisted functions, named-function self, and catch parameters.
`let`/`const` are declared before reference traversal, but their runtime cell
remains uninitialized. This correctly binds `let x = x` and `typeof x` while
leaving the TDZ as a runtime check.

A classic `for` scope retains the precise list of per-iteration symbols. A named
function expression inserts a private function-name scope between the lexical
parent and parameter scope; a catch parameter receives its own catch scope. This
metadata is not an x64 ABI and is used identically by the portable bytecode
compiler and interpreter.


### 6.2 Module semantics

A module has a stable `ModuleId` and passes through these states:

`Parsed -> Linked -> Instantiated -> Evaluating -> Evaluated/Failed`.

Live bindings are represented by cells rather than copies of values. Cyclic
imports are resolved during linking. Top-level await turns module evaluation into
an asynchronous state.

The first cache must store platform-independent bytecode:

~~~text
cache key =
  source hash
  + compiler version
  + language options
  + bytecode format version
  + semantic feature flags
~~~

Native code is not persisted initially. A persistent bytecode image stores
serializable literal descriptors rather than process-local HeapRefs. During module
instantiation, those descriptors become per-isolate traced constant values.

### 6.3 Closed and open worlds

For a local function without dynamic import or FFI, the checker can prove argument
types at every call site. Exported functions, virtual calls, and values that have
passed through `any` are considered an open boundary and require entry guards.

A change to the module graph or a host binding invalidates dependent optimized
code through dependency tokens.

## 7. Runtime Value

### 7.1 Representation

The portable vertical slice uses an explicit `std::variant`: separate tags for
`undefined` and `null`, `bool`, IEEE-754 `double`, an owned UTF-8/WTF-8 string,
and `ObjectHandle` for an ordinary object/array/function. The handle has the
platform-independent form `{heap_id, index, kind}` and contains no C++ pointer.
This portable representation is not a 64-bit runtime ABI and does not leak into
bytecode: the constant pool contains only `number|string` descriptors, including
static property keys. Truthiness, nullish checks, primitive conversions, and
equality are centralized in `tsc_runtime`.

A string retains its original UTF-8/WTF-8 spelling, but observable equality,
relational ordering, and own-property-index hashing use the decoded UTF-16-code-
unit sequence. Thus a UTF-8 astral scalar and WTF-8 surrogate-pair spelling are
equal and map to one hash bucket; a lone surrogate remains an independent code
unit.

Heap storage contains stripped values without a strong lifetime anchor. For an
object/array/function value, an anchor is added only to a result or uncaught value
that escapes execution and retains the whole arena. Therefore internal
object-to-object links do not create `shared_ptr` cycles. The description after
the portable arena fixes the target optimized form with shapes and tracing GC.

An opaque `CallableRef` exists only as an internal slot of a function heap entry
and never becomes a `Value` or a second identity. Objects, arrays, and functions
are truthy; `typeof` object/array returns `"object"` and `typeof` function
returns `"function"`; equality of reference values compares the one identity
handle. General `ToPrimitive` is deliberately absent: the interpreter checks
`requires_object_to_primitive` and raises a catchable `TypeError` at arithmetic,
concatenation, and relational/loose-comparison boundaries. An object's
`to_string` does not expose a C++ address or host spelling.

On Windows x64, the base `Value` occupies 64 bits. The recommended initial
representation is NaN-boxing with NaN canonicalization:

- ordinary unreserved bit patterns represent binary64;
- reserved quiet-NaN space contains a tag and payload;
- Int32 is stored inline;
- undefined, null, and boolean use immediate tags;
- heap values use a checked HeapRef;
- BigInt, Symbol, and complex strings are heap objects.

The exact bit allocation is an internal ABI and is fixed in a separate
`value_layout.hpp` with compile-time tests.

A HeapRef must not be constructed by truncating an arbitrary C++ pointer. Two
safe options are allowed:

- a reserved heap cage and compressed offset;
- a canonical pointer that is proven to fit and is runtime-validated.

Until a stable layout is selected, the debug build must include an alternative
extended tagged representation for cross-checking.

### 7.2 Invariants

- Every `Value` has exactly one valid interpretation.
- Every NaN produced by floating-point operations is canonicalized before boxing.
- `-0` is always stored as binary64 and is never folded into inline Int32 zero.
- Unboxed references in JIT registers and stack slots are described by a stack
  map.
- C++ host code holds heap values only through `Handle` or `PersistentHandle`.
- An unmanaged pointer does not survive a safepoint.
- The representation is not observable by user TypeScript code.

### 7.3 Core structures

Simplified:

~~~cpp
using RawValue = std::uint64_t;

struct ThreadState;
struct Isolate;

struct HeapObjectHeader {
    std::uint32_t shape_or_kind;
    std::uint16_t flags;
    std::uint16_t size_class;
};

struct HandleScope {
    ThreadState* thread;
    HandleBlock* saved_block;
    std::uint32_t saved_top;
};
~~~

The layout of hot objects must be checked with `static_assert` and cache-locality
benchmarks.

## 8. Objects, shapes, arrays, and strings

### 8.1 Portable arena

The implemented interpreter creates a separate `Heap` for each execution. The
arena does not reuse slots, so `ObjectHandle {heap_id,index,kind}` is stable. One
allocation unit corresponds to an object header, named property, array slot, or
hole; the limit is configured through `InterpreterOptions`. Heap helpers return a
status rather than permitting partial mutation when the limit is exceeded.

Three intrinsic roots are created in a separate fixed bootstrap reserve and do
not count toward the main allocation quota: `%Object.prototype%` has a null
`[[Prototype]]`, and `%Array.prototype%` and `%Function.prototype%` point to
the Object prototype. Every ordinary heap entry has a `kind`, nullable
handle-only `[[Prototype]]`, a named-property table, array elements, or an opaque
callable slot. Error objects also inherit the Object prototype. Traversal detects
cycles and is bounded by `InterpreterOptions::maximum_prototype_depth`.

An ordinary object uses an insertion-ordered vector of own properties and a
key-to-slot hash index. A duplicate key replaces an existing value after
left-to-right evaluation. An array stores `vector<optional<Value>>`: `nullopt` is
a hole and an engaged `undefined` is a stored element. Named properties are
separate; `length` is synthesized from the vector and read-only. Exact canonical
decimal indices `0..2^32-2` distinguish elements from named properties.

A returned object/array/function provides own-only inspection to the embedding and
passes its anchor to nested values. Language property Get performs own lookup,
then bounded prototype traversal. `DefineOwnDataProperty` is used for
literal/class initialization; ordinary `Set` updates a writable own data property,
rejects a non-writable own/inherited data property, and creates an own property
on the receiver for an inherited writable data property. Array `length` remains
read-only. Descriptors, accessors, arbitrary prototype mutation, and built-ins
are not modeled here. A separate bounded emergency reserve creates an Error
object even after the primary allocation budget is exhausted.

A function entry strongly owns its opaque callable payload. Captured `Cell`
objects, named self-binding, properties, and prototype/constructor cycles contain
only handles, so the graph `Heap -> callable -> Cell -> handle` has no
`shared_ptr` back-edge. There is no weak registry or manual capture cleanup. An
escaped object/array/function retains an arena anchor; tracing collection of
individual unreachable slots does not exist in Stage 1.

Ordinary-function allocation is an atomic four-unit transaction: a function
entry, initial prototype object, writable `F.prototype`, and writable
`F.prototype.constructor === F`. The function's internal prototype is the
Function prototype; the initial `F.prototype` inherits the Object prototype.
Replacing the property affects only future instances.

A class does not create a separate observable identity: its constructor is the
same unified heap-backed function entry. Two explicit classifications serve
different purposes and appear in binder, bytecode, and runtime metadata:

- `FunctionFlavor` determines object form and call policy:
  `ordinary_constructor`, `class_constructor`, `method`, `script`;
- `ConstructorKind` determines receiver timing: an ordinary function and a class
  without `extends` are `base`, a class with `extends` is `derived`, and
  method/script are `none`.

Behavior is not inferred from a name, AST spelling, the presence of `super`, or
a `prototype` property. An ordinary function is callable/constructable with a
writable own prototype; a class constructor is constructable but rejects a bare
language call and has a non-writable own prototype; a method is callable,
non-constructable, has no initial prototype allocation, and has a handle-only
`[[HomeObject]]`. `CallableRef` remains the internal payload of the same entry.

Base and derived class allocation is one atomic four-unit transaction: constructor
header, initial prototype header, non-writable own `C.prototype`, and writable
`C.prototype.constructor === C`. A base class has the parents
`%Function.prototype%` and `%Object.prototype%`. For `D extends B`, the
constructor parent is handle `B` and the prototype parent is handle
`B.prototype`; `extends null` retains `%Function.prototype%` for the constructor
and null for the initial prototype, but the kind remains derived. Therefore
default forwarding raises a catchable `TypeError` when it tries to call the
missing parent. Inheritance/HomeObject/property links contain only handles and
need no additional units. A method header and installation property count against
the quota, but a method receives no prototype object. An allocation fault follows
the language exception path, and the outer class binding receives no value before
complete publication.

Legacy colon-form `{ __proto__: value }`/`{ "__proto__": value }` is not
approximated as an ordinary property store: lowering reports one stable
diagnostic at the property span. Computed `{ ["__proto__"]: value }` and
shorthand `{ __proto__ }` are ordinary own properties and do not change the
prototype.


#### 8.1.1 Portable `[[Call]]`, `[[Construct]]`, and `instanceof`

`make_closure` creates an ordinary-constructor heap function entry and publishes
only its handle. `make_class_constructor` atomically creates a base-class graph;
`make_derived_class_constructor` receives an already evaluated superclass
register and creates a derived graph; `make_method` creates a method entry,
verifiedly accepts an initialized HomeObject register, and cannot be substituted
by `make_closure`. Call verifies the entry/callable slot and creates a frame; a
bare call uses `this=undefined`, while a receiver call retains the original base
even if the method is found on a prototype.

A bare call to an ordinary function is permitted. A bare call to a class
constructor evaluates the callee and arguments exactly once from left to right,
then raises a catchable `TypeError` at the call-expression span and does not
execute the body. `new method(...)` similarly evaluates arguments first and then
raises `TypeError` at the new-expression span. An extracted method remains
callable with `this=undefined`; a receiver call passes the base.

The compiler emits `construct destination, constructor, argument_base,
argument_count`: the callee is evaluated once and arguments once, from left to
right, then copied into a contiguous layout. The runtime check is made after
arguments. Direct `new F()` invokes `Construct(F, args, newTarget=F)`; an alias
preserves handle identity. A base constructor reads `newTarget.prototype`, selects
an object handle or an Object-prototype fallback, creates the receiver before
defaults/body, and calls the body with initialized `this`. An object/array/function
return replaces the receiver; a primitive/null/`undefined` return leaves it.

A derived constructor creates a frame without a receiver:
`this_initialized=false`, and defaults already observe uninitialized `this`.
`load_this` before a successful `super()` raises a catchable `ReferenceError`.
`super_construct` takes the parent from the current function's internal
`constructor_parent`, not from a lexical superclass variable or
`prototype.constructor`, and invokes `Construct(parent, args, current newTarget)`.
A successful object result initializes `this` exactly once; a throw does not
change state, and a second successful super raises `ReferenceError`. A
multi-level chain retains one most-derived `newTarget`, so the base constructor's
receiver inherits `Derived.prototype`.

Derived completion is normalized independently. An object/array/function return
replaces initialized or uninitialized `this`; implicit/explicit `undefined`
requires initialized `this` and returns it; a non-`undefined` primitive/null
raises `TypeError`. A missing super is therefore a dynamic language
`ReferenceError`, not a statically forbidden bytecode path. Return/throw/break/
continue and nested finally blocks use the common completion machine without
losing `this`/`newTarget` state.

Every call frame stores a current function handle and explicit `newTarget`
`Value`. Bare/member calls and nested ordinary functions receive `undefined`;
parameter defaults observe the frame value. `load_new_target` is forbidden only
in a script image. Changing writable `C.prototype.constructor` changes neither
`[[Construct]]`, `super()`, nor `instanceof`; assignment
`C.prototype = value` is rejected as a store to a non-writable property.

A super property uses the real HomeObject: its lookup base is
`HomeObject.[[Prototype]]` and its receiver is current `this`. For an instance
method, the HomeObject is `D.prototype`; for a static method it is `D`; a
constructor uses `D.prototype`. Get/Set opcodes receive an explicit saved
receiver, and a computed key is normalized once. Receiver-aware Set checks the
first descriptor on the base chain, rejects a non-writable property or array
length, and defines an own property on the receiver without changing `B` or
`B.prototype`. The API is ready for future accessors, although accessor syntax is
still unsupported.

`instance_of destination, value, constructor` implements a simplified ECMAScript
boundary without `Symbol.hasInstance`: the RHS must be callable/constructable,
its `prototype` must be a heap reference, a primitive LHS returns false, and a
heap LHS walks a cycle/depth-safe chain with identity-handle comparison.
A non-callable RHS, primitive prototype, or traversal limit is materialized as a
catchable `TypeError`.

Construct/super/property operations have a complete `SourceSpan` and an
exceptional CFG edge. The verifier separately checks constructor/value/destination
roles, a contiguous construct range, and overflow; `make_closure`, both class
creation operations, `make_method`, `super_construct`, super Get/Set, and
`load_this` can also throw. An exceptional successor receives incoming register
state, so a destination holding a class/method/super result is initialized only
on the normal edge.

#### 8.1.2 Heritage evaluation and lexical publication

A class declaration predeclares a mutable lexical TDZ outer cell. A class body
receives a separate immutable inner-name cell for a declaration and named
expression; it is visible to constructor/method closures but not to the outer
scope. Later assignment to the outer name is allowed and does not change the
self identity of methods. An anonymous class expression has no inner cell.

Evaluation has one order: create/activate the inner cell and leave it in the TDZ;
evaluate the runtime heritage expression exactly once inside the private-name
scope; validate the superclass and inherited `prototype`; atomically create the
base or derived constructor/prototype graph; create and define instance/static
methods in source order; initialize the inner cell with value C; only then
initialize the outer declaration cell or return the expression value. Thus
`class Self extends Self {}` gets an inner-name `ReferenceError`, while a
heritage, allocation, or method-installation fault does not publish a partial
class value.

Heritage accepts the current runtime-slice expressions: identifier, member/call,
`null`, and generic instantiation. Type arguments are erased without runtime
references; `implements` is type-only too. A constructable ordinary function is a
valid parent. A non-null superclass must be a constructable function in the
current heap with an object/array/function/null `prototype`. Static lookup uses
the constructor link and instance lookup uses the prototype link. Reassignment of
the original outer variable after evaluation does not modify the retained handle
graph.

A missing base constructor is synthetic function metadata with flavor
`class_constructor`, kind `base`, an exact class span, and this canonical verified
body:

~~~text
load_undefined r0
return_value r0
~~~

A missing derived constructor has kind `derived` and canonical forwarding that
reads the original frame argument vector without a rest array:

~~~text
super_construct_forward r0
return_value r0
~~~

This is bytecode, not a textual rewrite or host callback. The verifier requires
the exact body/metadata, direct-child target relation, valid
`FunctionFlavor`/`ConstructorKind`, initialized/in-range superclass/HomeObject/
receiver/key registers, and resource limits; it rejects a corrupt image before
dispatch. It does not try to prove that every derived path calls `super()`: that
is enforced by dynamic `this` state.

`Module::dump()` remains a deterministic internal test format and shows flavor,
constructor kind, superclass, HomeObject, super operations, and `load_new_target`.
For example, the semantic sequence for a derived class has the following meaning
(the exact register/constant indices belong to the compiler):

~~~text
activate_lexical class-self Derived
call rBase, selectBase
make_derived_class_constructor rC, fConstructor, superclass=rBase
get_property rProto, rC, "prototype"
make_method rRead, fRead, home=rProto
define_property rProto, "read", rRead
make_method rCreate, fCreate, home=rC
define_property rC, "create", rCreate
initialize_local class-self Derived, rC
initialize_local class Derived, rC
~~~

### 8.2 Shapes (target GC model)

A shape is an immutable description of an object's layout:

- ordered property descriptors;
- inline/out-of-line storage offsets;
- prototype identity;
- accessor attributes;
- transition table;
- version/epoch for invalidation.

Adding an ordinary property transitions an object through a shape transition.
Frequent deletion, unstable descriptors, or a large number of properties moves
an object into dictionary mode.

Changing a prototype or descriptor increments the corresponding epoch and
invalidates optimized code that depended on the old chain.

### 8.3 Inline caches

Every dynamic site has a `FeedbackSlot`:

~~~text
Uninitialized
    -> Monomorphic(shape/type)
    -> Polymorphic(up to N entries)
    -> Megamorphic(global lookup cache)
~~~

A monomorphic property load performs:

1. a HeapRef guard;
2. a ShapeId guard;
3. a direct load at the known offset;
4. an optional result-type guard only when required by following code.

IC data is held in RW metadata while executable pages remain RX. Updating an IC
does not require rewriting published machine code.

### 8.4 Optimized arrays

The minimum element kinds are:

- PackedInt32;
- PackedDouble;
- PackedValue;
- HoleyInt32;
- HoleyDouble;
- HoleyValue;
- Dictionary.

An element-kind transition is monotonic toward a more general representation.
Writing a HeapRef into the old generation performs a write barrier.

A bounds check is removed only when a range is proven or under a guard tied to a
deopt point.

### 8.5 Strings

Observable string indexing follows UTF-16 code units. The MVP uses flat UTF-16
and interned strings. Latin-1 storage, slices, and ropes are allowed later if
flattening and indexing preserve semantics.

String interning must not retain unreachable strings forever: the table uses weak
references or a separate lifetime policy for symbols/module names.


## 9. Bytecode and interpreter

### 9.1 Format

Register-based bytecode is selected. A bytecode function contains:

- the number of virtual registers and arguments;
- constant pool;
- instruction stream;
- exception-handler table;
- source-position table;
- scope/debug table;
- `FeedbackVector` layout;
- loop headers and OSR metadata;
- async/generator/strict/module flags.

The implemented Stage 1 image uses four fixed `uint32` operands,
a per-function constant pool, `local_count`, `parameter_slots`, a named-function
`self_slot`, transitive capture descriptors, parent function, `FunctionFlavor`,
independent `ConstructorKind`, a synthetic-default-constructor marker, and a
`SourceSpan` on every instruction. `LocalDescriptor` retains a name and kind
`var/let/const/function/parameter/self/catch/class/class-self`. `dump()` is a
deterministic test format, not a persistent bytecode ABI. Static property keys
are addressed as verified string-constant indices; the image contains no runtime
object handles.

`ExceptionRegion` contains a half-open try interval, optional catch interval,
optional finally interval, and source span. The try interval includes normal
leave; finally protects try and catch but not its own body. Regions can be
nested; partially overlapping regions are invalid.

Core instructions:

| Group | Examples |
|---|---|
| Data | `load_constant`, `move`, `load_undefined`, `load_this`, `load_new_target` |
| Arithmetic | `add`, `subtract`, `multiply`, `divide`, `power` |
| Compare | `strict_equal`, `equal`, `less` |
| Control | `jump`, conditional jumps, `return_value` |
| Object | `new_object`, `new_array`, ordered define/get/set static/computed property, receiver-aware super Get/Set, `to_property_key` |
| Function/call | `make_closure`, base/derived class creation, `make_method home=rN`, bare/receiver call, `construct`, explicit/forwarding `super_construct`, `instance_of` |
| Scope | Prepare/LoadParameter, ActivateLexical, CloneLexical, InitializeLocal, Load/StoreLocal, CreateClosure |
| Exception/control | CompleteNormal/Break/Continue, LoadException, EndFinally, Throw |
| Async | CreatePromise, Await, ResumeAsync |
| VM | CheckInterrupt, Safepoint |

Instructions contain no raw pointers. All references use indices into the
constant pool, module cells, or metadata tables.

### 9.2 Verifier

Before execution, the verifier checks:

- bounds of registers/constants/feedback slots;
- branch targets only at instruction boundaries;
- handler-region correctness;
- definite initialization of registers;
- consistency of async suspension points;
- admissibility of privileged runtime opcodes;
- size and depth limits.

For a class image, the gate additionally checks raw `FunctionFlavor` and
`ConstructorKind` enums, the compatibility matrix, pairing of a base/derived
creation opcode with target metadata, direct-child parent relation,
initialized superclass/HomeObject/super receiver, normalized computed key,
super/new-target context, explicit super argument range, and both canonical
default-constructor bodies. `make_method` cannot create an ordinary function, and
`make_closure` cannot create a method/class constructor; `super_construct` is
allowed only in a derived class constructor, and forwarding only in a synthetic
derived default.

The Stage 1 verifier already checks raw opcode range; exact form and zero unused
operands; register/local/capture/constant/function bounds; local kind for lexical
activation/initialization; direct-parent closure creation; capture sources;
property-key constants; literal property/array counts and indices; overflow-safe
call arguments; receiver layout; source spans; jumps; and lack of fallthrough.
For lexical cells, it additionally checks statically obvious double
initialization and clone-before-initialize; dynamically dependent TDZ remains a
runtime check.

Exception regions are checked before execution: interval bounds and order,
nesting without crossings, unique handler entries, required
`load_exception`/`end_finally`, and prohibition of ordinary jumps through
handler/protected boundaries. The CFG includes exceptional edges for potentially
throwing instructions, return/break/continue edges through finally, and every
possible `end_finally` resume edge. Reachability, terminal paths, and definite
register initialization are computed on this expanded CFG. The interpreter
repeats verification before every run. Allocation, key conversion, property
get/set, receiver calls, and object-coercing arithmetic/comparison are in the
throwing set. Incoming register state propagates along an exceptional edge; a
throwing instruction's destination is initialized only on the normal edge.

Computed-property operands have a distinct `property_key_register` kind and
dataflow provenance. Only a normal `to_property_key` result establishes this
fact; `move` propagates it, other writes clear it, and a CFG join intersects
incoming facts. Therefore every computed define/get/set key is proven to read an
initialized, normalized string, including after branches and exceptional edges.

JIT accepts only verified bytecode.

### 9.3 Interpreter

The interpreter is the reference runtime implementation and fallback point. Its
primary goal is correctness and quick startup, not maximum steady-state speed.

`InterpreterFrame` contains the current function handle, PC, registers, lexical
environment, explicit `newTarget`, `this` value plus initialization state,
construction-completion policy, original argument vector, caller destination, and
current handler state. Heap handles in registers are resolved only by the
execution heap; a frame and a pending-super continuation do not retain a raw
pointer to a reallocateable stack element. The portable slice has no tracing GC.

Stage 1 implements an explicit frame with function/IP/registers/local
cells/captures. `Cell` stores a `Value`, `initialized`, and mutability.
`activate_lexical` creates a fresh uninitialized cell on block/loop/catch entry,
a declaration performs `initialize_local`, and checked loads/stores raise TDZ
`ReferenceError`. Parameters first enter an uninitialized staging state, then the
raw argument value/default is processed and the binding is initialized from left
to right; defaults cannot read themselves or a later parameter before
initialization. After the initializer but before the first test, and then before
each update, `clone_lexical` in a classic `for` copies a cell into a fresh
iteration activation; a closure created earlier continues to own the old cell.

The compiler does not materialize a reference as a `Value`. The binder
distinguishes `binding/property/super_constructor/super_property/new_target/
unresolved_typeof`, and the bytecode compiler builds a temporary `Reference` of
binding, ordinary, or super static/computed property kind. A base/receiver and
computed key are evaluated once and retained in registers for read/modify/write,
update, and call. `to_property_key` accepts only a primitive key boundary;
object/function keys do not receive approximate host conversion.

A member/element call first retrieves the callee from the same reference, then
packs the contiguous layout `receiver, arguments...` for `call_with_receiver`.
The verifier checks the full range and definite initialization. A bare call
passes `undefined`; nested functions do not inherit the caller's receiver. Array
literals create a known holey length in advance and define only present elements,
so a hole differs from explicit `undefined`.

Control flow is not encoded as special runtime values. `CompletionKind`
distinguishes normal, return, throw, break, and continue; a frame holds a
`PendingFinally` stack. On exit from a protected interval, pending completion is
saved, the innermost finally runs, and `end_finally` resumes it. An abrupt
completion from finally clears the replaced record, so nested finally blocks
neither lose nor conflate completion kinds.

A common instruction counter limits the entire call tree; a separate quota limits
heap allocation. An uncaught throw and a runtime fault retain source position and
a TypeScript stack trace; `ReferenceError`/`TypeError` materialize an ordinary
Error object, and their span identifies the checked operation. The interpreter
does not include or invoke the x64 assembler.

Saturating hot counters are updated at call sites and loop backedges. Feedback is
written to a separate `FeedbackVector`, so bytecode remains immutable and can be
cached safely.

Generic semantic helpers are shared by the interpreter and JIT. There must not
be two diverging implementations of ToPrimitive, property lookup, or Promise
resolution.


## 10. Tiered JIT

### 10.1 Tiers

| Tier | Input | Purpose |
|---|---|---|
| Interpreter | verified bytecode | minimum latency, profiling, fallback |
| Baseline JIT | bytecode | fast machine code, generic helpers, simple ICs |
| Optimizing JIT | SSA IR + feedback | unboxing, inlining, specialization, LICM |

The transition to baseline is initiated by an invocation/backedge threshold. The
optimizing tier starts only when feedback is sufficiently stable and compilation
is expected to pay for itself.

Compilation may run on background threads from immutable bytecode/feedback
snapshots. A version is published only after dependency validation and the code
has been fully sealed.

A snapshot contains no movable HeapRefs and does not allow a compiler thread to
dereference an isolate heap. It may contain type classes, ShapeId/epochs,
serializable literals, stable atom/function IDs, and rooted handle IDs. Resolving
CodeRoots and final dependency revalidation occur in the owner-worker isolate at
a safepoint before an EntryVersion is published.

### 10.2 Fast `any`

For `AddAny dst, left, right`, a baseline path may be:

~~~text
if left.tag == Int32 and right.tag == Int32:
    result = checked_add_i32
    if no overflow: box Int32 and continue

if both values are Number:
    unbox/cast to double
    result = add_f64
    canonicalize NaN
    box and continue

call RuntimeAddAny(left, right)
if exception pending: jump exception exit
~~~

With stable Number feedback, the optimizing JIT builds:

~~~text
GuardNumber(left)  [deopt id 41]
GuardNumber(right) [deopt id 42]
l = UnboxF64(left)
r = UnboxF64(right)
sum = F64Add(l, r)
...
BoxF64 only when value escapes optimized region
~~~

Thus `any` inside a monomorphic hot loop requires neither boxing nor repeated tag
checks for every operation. Guards remain at specialization boundaries.

### 10.3 SSA IR

The optimizing IR has:

- basic blocks and phi nodes;
- value, effect, and control dependencies;
- a type lattice: Undefined, Null, Bool, Int32, Double, Number, String, BigInt,
  Object(ShapeSet), Callable, and Any;
- explicit Guard, Convert, Box, and Unbox nodes;
- calls with side-effect summaries;
- allocation nodes eligible for escape analysis;
- FrameState at every potentially deoptimizing operation.

Minimum passes:

1. CFG simplification.
2. Constant folding with exact language semantics.
3. Type propagation.
4. Representation selection.
5. Guard elimination/dominance.
6. Inlining within a budget.
7. Common-subexpression elimination.
8. Bounds-check elimination.
9. Loop-invariant code motion.
10. Escape analysis and scalar replacement.
11. Linear-scan register allocation.
12. Code generation and metadata emission.

### 10.4 Deoptimization

Every guard has a `DeoptId`. `DeoptTable` maps a native PC/DeoptId to:

- bytecode function and resume PC;
- virtual-register values;
- locations in machine registers/stack/constants;
- boxing and materialization recipes;
- inline call stack;
- active exception/async state.

Each record contains a `ResumeKind`:

| Kind | Meaning |
|---|---|
| Before | the visible effect has not happened; the bytecode operation may execute |
| After | the effect has happened; continuation starts at the successor |
| Exception | `pending_exception` is already set; handler search starts |
| Continuation | a multi-stage helper continues from retained internal state |

On guard failure, the runtime:

1. saves GPR/XMM registers in `DeoptContext`;
2. publishes all machine-state roots through the stack map before the first
   allocation;
3. reconstructs non-allocating `Value` recovery recipes;
4. materializes virtual objects;
5. restores one or more `InterpreterFrame` values;
6. lowers feedback confidence;
7. continues according to `ResumeKind`.

Deopt is not an exception and must not be visible to the program. A call, store,
ToPrimitive, or any other operation with an observable effect is never repeated
after that effect has occurred.

### 10.5 OSR

`LoopHeader` stores an OSR counter and a mapping from interpreter registers to
the expected representations in an optimized loop. Entry is allowed only after
guards. On failure, execution stays in the current tier.

Exit from an optimized loop uses ordinary deopt metadata. OSR is forbidden in
regions without a complete FrameState.

### 10.6 Invalidation

An optimized `CodeObject` stores dependency tokens:

- shape/prototype epoch;
- module-cell version;
- built-in identity/version;
- callee-entry generation;
- runtime feature flags.

A semantic dependency change first marks a version invalid, then atomically
switches the stable entry to baseline. Active frames retain the bytes against
reclamation and must leave through the deopt protocol. An ordinary tier
replacement with no semantic change may mark the old version retired immediately
and permit active frames to finish it.

Lifetime retirement and semantic invalidation are distinct operations. If a
prototype/module/built-in change makes an active frame's assumption false, that
frame must not simply finish old code. Potentially reentrant runtime calls and
safepoints check the invalidation epoch and deopt. Between those points, an
operation is either protected by a local guard or the compiler must prove that
the dependency cannot change. New calls after invalidation enter baseline/generic
entry.

## 11. Calling convention and code metadata

### 11.1 Generic entry ABI

The first ABI must be simple and verifiable:

~~~cpp
RawValue JitEntry(
    ThreadState* thread,
    RawValue callee,
    RawValue this_value,
    const RawValue* argv,
    std::uint32_t argc) noexcept;
~~~

The host/JIT boundary uses the Win64 ABI. Optimized code may use its own
fast-call ABI with unboxed arguments, but every such version has a generic-entry
trampoline with guards.

Before its first safepoint, the trampoline registers `callee`, `this_value`, and
the `argv` range as roots or copies them into a fully initialized VM frame.
`argv` must not point to an undescribed region of the native stack.

Runtime helpers do not throw C++ exceptions through JIT frames. An error is
stored in `ThreadState::pending_exception`, while a helper returns a separate
tagged status or follows an explicit control edge; a language `RawValue` is not
used as an exception sentinel.

### 11.2 Stable entry

Every callable function has an immovable `EntryCell` that publishes target and
generation as one immutable version:

~~~cpp
struct EntryVersion {
    void* target;
    std::uint64_t generation;
    AbiDescriptor abi;
    CodeObject* owner;
};

struct EntryCell {
    std::atomic<EntryVersion*> current;
    FunctionMetadata* metadata;
};
~~~

Calls pass through an entry cell or immutable trampoline. Tier-up publishes a new
`EntryVersion*` with a release store, and the caller reads it with an acquire
load. Target and generation are never observed from different versions.

Before loading `current`, a caller enters a thread-local code-read epoch/hazard
and remains there until it registers the callee frame or returns. This closes the
window in which a target is loaded but its return address/frame is still
invisible to the reclaimer. For proven-stable direct calls, the optimizing JIT
registers a dependency and retains a code-lifetime edge to the callee; the MVP
uses stable entries only.

This is cheaper than `atomic<shared_ptr>` on every call. Code lifetime is
provided by epoch/safepoint reclamation.

### 11.3 CodeObject

`CodeObject` contains:

- RX code range;
- native constant pool without GC pointers;
- relocation records before publication;
- entry offsets;
- safepoints and stack maps;
- PC-to-source map;
- exception/landing metadata;
- DeoptTable and FrameStates;
- dependency tokens;
- unwind metadata;
- a list of RW IC/entry cells;
- lifecycle state: Building, Published, Retired, Reclaimed;
- separate semantic-valid/invalidation epoch.

After Published, bytes and metadata read by signal/crash machinery are immutable.
GC-managed literals are not embedded as raw pointers in RX code. They reside in a
traced RW `CodeRoots` sidecar, and machine code reaches them through a stable
indirection/index. A moving GC updates the sidecar without rewriting code.


## 12. Evolution of the current `tsc_machine`

The current state is confirmed directly by the implementation:

- [`CodeBuffer` and the minimal x64 assembler](../include/tsc/machine.hpp);
- [`ExecutableMemory`, W^X publication, and cache flush](../src/machine.cpp);
- [`FunctionSlot` and concurrent lifetime tests](../tests/machine_tests.cpp);
- [the explicit list of missing frontend/backend capabilities](../README.md).

Today the pipeline begins with manual assembler calls from C++, not from `.ts`.
`CodeArena` creates a separate executable allocation for every version, and
`FunctionSlot` loads an atomic `shared_ptr` on every call. These are correct PoC
mechanisms, but they are not the final code heap or JIT dispatch.

### 12.1 What is retained

The current components remain useful:

- `CodeBuffer` and little-endian emission;
- labels and rel32 fixups;
- `ExecutableMemory` with RW -> RX and `FlushInstructionCache`;
- RAII lifetime for published code;
- page-protection and concurrent-version-replacement tests;
- `raw()` as a temporary escape hatch for bring-up tests.

### 12.2 What is extended or replaced

| Current state | Required state |
|---|---|
| Several GPR register-to-register operations | memory addressing, shifts, bit operations, multiply/divide |
| No floating point | SSE2 scalar double, conversions, comparisons |
| Local rel32 labels | relocations, external symbols, RIP-relative pools, thunks |
| Manual stack adjustment | frame builder, spills, Win64 shadow space/alignment |
| No unwind | unwind information and function-table registration |
| One fresh allocation per version | slab/chunk code heap and size classes |
| `FunctionSlot` with `shared_ptr` pin | EntryCell + epoch/safepoint reclamation |
| Immutable code without IC model | RX code + separate RW IC cells |
| Typed C++ function pointer | generic VM ABI + guarded fast-call ABI |

The minimal x64 backend API must add:

- `Mem{base,index,scale,disp}`;
- byte/word/dword/qword loads and stores;
- `lea`, `test`, shifts, `imul`, checked-arithmetic primitives;
- `movsd/addsd/subsd/mulsd/divsd/ucomisd/cvtsi2sd/cvttsd2si`;
- indirect `call`/`jmp`;
- push/pop or a formal prologue/epilogue builder;
- constant pools and relocation kinds;
- register sets and clobber descriptions;
- safepoint labels;
- unwind emission;
- CPU-feature detection.

`raw()` is not used by the production compiler: every required encoding receives a
typed assembler API and unit tests.

### 12.3 Code heap and W^X

The MVP may continue to publish one immutable allocation per `CodeObject`. The
production code heap uses page-aligned chunks filled while RW, then sealed
entirely and permanently as RX.

Patchable state lives in separate RW data pages. Self-modifying code and RWX are
forbidden. Old chunks are released only after no thread can have an instruction
pointer inside them.

On Windows, CFG/CET policy must also be considered, and valid indirect targets
and unwind tables must be registered where required by process configuration.

## 13. Garbage collector

### 13.1 Heap model

Every isolate has its own GC heap. MVP:

- bump-pointer nursery;
- stop-the-isolate minor copying collection;
- old-generation mark-sweep;
- remembered set/card table;
- large-object space;
- precise roots for interpreter and JIT;
- handle scopes for C++.

Production evolution:

- concurrent marking of the old generation;
- incremental marking with bounded slices;
- selective compaction;
- parallel sweeping;
- weak references and finalization;
- allocation sampling and heap snapshots.

When moving to concurrent marking, the baseline scheme is an SATB pre-write
barrier for the old generation together with a generational card post-write
barrier. A root snapshot starts only through an owner-worker-isolate safepoint
handshake.

### 13.2 Safepoints and roots

Safepoints occur:

- before/after runtime calls that can allocate;
- on loop backedges;
- in function prologues by interrupt budget;
- before suspension/await;
- in explicit `CheckInterrupt`.

A stack map describes every safepoint:

- boxed Values;
- compressed/unboxed HeapRefs;
- spill slots;
- inline-frame/materialization roots.

JIT code must not call an allocation helper without a stack map. Decoded raw and
derived heap pointers cannot be live across a safepoint; after it, an address is
recomputed from the updated HeapRef.

An isolate's complete root set includes globals and module cells,
interpreter/JIT frames, handle chains, a pending exception, task/microtask queues,
Promise reactions, async frames, scheduler-owned continuations, and traced
CodeRoots/IC sidecars. External inbox/I/O records contain no GC pointers.

### 13.3 Write barriers

A HeapRef store performs:

- a generational old-to-young barrier;
- an incremental-marking barrier when marking is active;
- a shape/element-kind transition before publishing the new value;
- release semantics only for explicitly shared runtime cells.

Ordinary isolate objects need no atomic fields because no more than one mutator
thread accesses an isolate at a time.

## 14. Multithreading

### 14.1 Isolate model

The primary unit of parallelism is an `Isolate`:

- its own heap and GC;
- globals/module instances;
- FeedbackVectors and JIT dependencies;
- microtask queue;
- pending exceptions and async frames;
- one mutator thread at any given time.

An isolate may migrate between worker threads only at a scheduler boundary where
the originating worker's OS stack contains no C++/JIT frames for the isolate. An
internal safepoint alone is insufficient. Early migration requires deopt and
materialization of a transferable interpreter continuation.

A shared work-stealing pool runs runnable isolates/tasks. Two workers never
execute one isolate at the same time.

The scheduler uses explicit states:

~~~text
Idle -> Queued -> Running -> Queued/Idle
                         \-> Stopping -> Terminated
~~~

After CAS, the `Running -> Idle` transition must recheck the external inbox;
otherwise an event published between the final queue check and transition to Idle
can lose a wakeup. An external thread may change only the inbox and run-state
token; direct heap access is forbidden.

Queues and late I/O completions address an isolate through
`IsolateToken{id,generation}` or a strong runtime pin. After termination, an old
token cannot select a new isolate with the same numeric ID.

### 14.2 Actors and channels

Parallel work is created through host/library API rather than new TypeScript
syntax:

~~~ts
const worker = await Isolate.spawn("./worker.ts", initData);
await worker.channel.send(message);
const result = await worker.channel.receive();
~~~

Transfer permits:

- structured clone;
- immutable shared blobs;
- transfer of ownership for ArrayBuffer/resources;
- handles to host capabilities under explicit policy.

An ordinary HeapRef, Promise, closure, or mutable object does not cross an
isolate boundary.

A channel guarantees FIFO for one sender/receiver pair. Backpressure uses bounded
capacity; `send` returns a Promise and does not block an OS thread. Successful
message publication performs release, and receipt performs acquire. A transferable
backing store is detached from the sender before release and becomes available to
the receiver only after acquire.

### 14.3 Shared memory

Shared memory is limited to `SharedBuffer` and typed views. It contains no
HeapRefs.

The MVP permits shared mutation only through sequentially consistent `Atomics`
operations. The API may later add explicit acquire/release/relaxed variants if
the memory model is formally specified.

Ordinary mutable access to `SharedBuffer` is prohibited by the MVP verifier and
runtime API. If non-atomic reads/writes appear later, their tear/race semantics
must first be fixed in a separate ADR and implemented without C++ undefined
behavior.

The MVP provides `Atomics.waitAsync`, which parks a continuation rather than a
scheduler worker. Synchronous `Atomics.wait` before stack/yield maps exist is
permitted only in an explicitly designated blocking isolate or is rejected by the
runtime. Comparing the expected value and registering a waiter have one
linearization point so a notification between them cannot be lost.

### 14.4 No shared object heap

A concurrent shared object heap is outside the core design because it would
require:

- atomic object fields or data-race rules;
- synchronized shape transitions and prototype epochs;
- cross-thread write barriers;
- global safepoints or a substantially more complex GC;
- cross-thread inline-cache invalidation;
- protection for Promise/closure/module state.

If this mode appears, it will be a separate opt-in memory domain rather than a
semantic change to ordinary objects.


## 15. Async runtime

### 15.1 Lowering `async`/`await`

An async function is lowered into a heap-resident state machine containing:

- program counter/state;
- saved locals;
- lexical environment;
- result-Promise capability;
- exception state;
- cancellation-observation token as an extension;
- a reference to the isolate.

Calling an async function synchronously executes its body through the first real
suspension point and immediately returns the result Promise. A synchronous throw
inside the body turns the result Promise into a rejection rather than escaping as
a C++/host exception through the caller frame.

`Await` performs PromiseResolve semantics, preserves live state, and always puts
the continuation into the microtask queue. Even an already fulfilled promise never
continues an async function synchronously.

The JIT treats a suspension point as a full safepoint. Every live unboxed value
has boxing/materialization recipes.

### 15.2 Event loop

Every isolate has:

- a FIFO microtask queue;
- a queue of runnable tasks;
- timers;
- inbound actor messages;
- I/O completions;
- interrupt/cancellation flags.

A Promise belongs to exactly one isolate. Its state and reaction list need no
atomics; an I/O/actor thread publishes only a completion record to the external
inbox, and settlement is performed by the current owner-worker isolate.

After a task, the runtime drains microtasks under the selected compatibility
contract and then returns the isolate to the scheduler. An infinite microtask
chain is limited by a fairness budget with a diagnostic/starvation policy.

A fairness yield may give the physical worker to another isolate, but the current
isolate remains at the microtask checkpoint. The next macrotask for that isolate
does not begin until its microtask queue is empty.

### 15.3 I/O

The Windows host backend uses IOCP. The platform-independent interface is:

~~~cpp
struct IoReactor {
    virtual OperationId submit(IoRequest, IsolateId, ContinuationId) = 0;
    virtual bool cancel(OperationId) = 0;
    virtual void poll(CompletionBatch&) = 0;
};
~~~

A completion never executes user code on a reactor thread. It only publishes the
corresponding runnable continuation to the isolate.

The buffer of an active I/O operation resides in stable off-heap backing storage:
a pointer into a moving heap cannot be passed to the Windows kernel. Completion
and cancellation race through one terminal state; exactly one path publishes the
continuation and the losing path only releases native resources.
`CancelIoEx` does not permit immediate release of `IoRequest`: the request and
backing store remain alive until the actual completion packet. The reactor retains
only a generation-safe continuation ID, not a GC pointer.

### 15.4 Cancellation and structured concurrency

A standard Promise does not become cancelable on its own. TSVM provides
library-level `CancellationToken` and `TaskGroup`:

- cancellation is cooperative;
- it is observed at await, interrupt checks, and cancelable host operations;
- TaskGroup completion waits for or cancels child tasks according to policy;
- unhandled rejection and detached tasks have an explicit diagnostic policy.

This extension must not change ordinary `async`/`await` behavior.

## 16. Exceptions

Portable bytecode stores verified `ExceptionRegion` values, and the interpreter
routes `ControlCompletion` to the innermost catch/finally according to the
current PC. A language `throw` carries the original runtime `Value`; return,
break, and continue travel through the same dispatcher as separate completion
kinds but do not become exceptions.

Runtime faults (`ReferenceError`, `TypeError`, instruction/stack limits) have a
typed `RuntimeError`, exact `SourceSpan`, line/UTF-16 position, and stack trace.
`ReferenceError` and `TypeError` are routed to language handlers; protective
instruction/stack limits remain fatal to a run. A catchable fault materializes as
an ordinary Error object with own string `name`, `message`, and `stack`
properties; a catch parameter receives that object `Value`. A hidden interpreter
map associates an Error handle with structured kind/source/frames, so a rethrow
preserves identity and original metadata. For an ordinary language `throw`, catch
also receives the original `Value` without conversion, including an object/array.

Error objects are allocated from a separate bounded emergency reserve: exhaustion
of the main heap budget can itself follow the catch/finally path. The instruction
limit, stack limit, invalid bytecode, and exhaustion of the emergency reserve
remain fatal. `RuntimeError::thrown_value` on an uncaught fault/throw receives the
same anchored handle a language handler would observe.

In the target JIT model, `ThreadState` contains a pending exception and compiled
code creates exception edges to landing/deopt blocks.

Rules:

- a language throw is not implemented as a C++ throw through JIT frames;
- a runtime helper reports an error through a separate tagged status/completion,
  never by substituting a special runtime `Value`;
- the interpreter finds a handler by bytecode PC and validated exception regions;
- optimized code either jumps to a local handler or deopts with an exact inline
  stack;
- on transition to tracing GC, the current arena Error object becomes an ordinary
  GC-managed value without changing language shape;
- a stack trace is built from PC/source and inline-frame metadata;
- rejection of an async function preserves original cause/stack policy.

Win64 unwind metadata remains mandatory for profilers, debuggers, crash handling,
and correct unwinding of host frames.

## 17. Embedding and FFI

The embedding API must operate on:

- `Runtime` — shared scheduler/code services;
- `Isolate` — an independent language world;
- `Context` — globals/capabilities;
- `HandleScope`;
- `Local<T>` and `Persistent<T>`;
- compile/evaluate/call results without C++ exceptions by default.

The FFI boundary is always a dynamic boundary:

- arguments are checked or converted;
- callbacks enter through the generic-entry trampoline;
- the host does not retain a raw HeapRef;
- a non-blocking host call publishes a Promise/continuation;
- a synchronous blocking call is allowed only in a pinned blocking isolate/worker
  or is forbidden by policy;
- a capability object explicitly bounds filesystem/network/process access.

A synchronous FFI call cannot be transparently sent to a pool while the same
native stack continues without fibers or full continuation materialization. The
shared scheduler accepts blocking operations only through an async host API.

GC or a user callback must not run while the host holds an unfixed pointer into a
movable object.

## 18. Scheduler

The runtime contains:

- N CPU worker threads;
- one I/O reactor thread or integration with a host loop;
- an optional blocking-call pool;
- global injection queue;
- per-worker work-stealing deque;
- timer service;
- lower-priority compilation workers.

The scheduling unit is a runnable isolate continuation. Compilation priorities
must not displace latency-sensitive microtasks.

Long CPU work receives cooperative budget polls in a function prologue, at loop
backedges, and in interpreter dispatch. When the budget is exhausted, the
interpreter retains `pc` and returns the isolate to the scheduler. The JIT uses a
yield map or deopts into a resumable interpreter frame. A runtime helper must be
short. Only async host jobs that return a completion enter the bounded
backpressure-enabled blocking pool; a synchronous call requires a pinned
dedicated worker.

State is divided into:

- non-transferable `WorkerThreadState`: OS thread, native stack, platform TLS;
- transferable isolate `ExecutionState`: VM stack, handles, pending exception,
  async context, and safepoint/interrupt state.

For reproducible tests, a deterministic single-thread scheduler with virtual time
is provided.


## 19. Compilation and code cache

### 19.1 Compilation jobs

A `CompileJob` contains immutable:

- FunctionId and bytecode version;
- feedback snapshot;
- target tier;
- CPU feature set;
- dependency candidates;
- cancellation/generation token.

Before publication, the runtime revalidates generation and dependencies. A stale
job is destroyed without changing the EntryCell. A feedback snapshot contains only
copies and stable IDs, not raw/HeapRef pointers. Creation of traced CodeRoots,
resolution of IDs, and entry publication are performed by the owner isolate after
safepoint validation.

### 19.2 Reclamation

After replacement, a CodeObject enters Retired. Reclamation is allowed when:

- all mutator threads have passed the safepoint epoch;
- no active frame/return address points into the code range;
- a profiler/debugger retains no metadata handle;
- background symbolization is finished.

A `shared_ptr` pin on every JIT call is not used on the hot path.

### 19.3 Persistent cache

The first version caches bytecode only. A persistent native cache is allowed
after stabilizing:

- CodeObject format;
- relocations;
- CPU feature mask;
- runtime ABI;
- security policy;
- dependency validation.

A native-cache miss or error always safely falls back to bytecode.

## 20. Debugging and observability

Every instruction/IR node/PC is associated when necessary with:

- SourceId;
- UTF-16 source span;
- FunctionId;
- inline call chain;
- bytecode PC;
- tier and CodeObjectId.

The runtime provides:

- TypeScript stack traces;
- sampling profiler;
- tier-up/deopt/OSR/IC-transition events;
- GC pause/allocation metrics;
- async causal links;
- scheduler/actor tracing;
- JIT disassembly in a debug build;
- deterministic event log for tests.

In the portable slice, every bytecode instruction already carries a byte
`SourceSpan`. `RuntimeError` retains that span, the computed line/UTF-16 column,
and frames with function name/call-site position. Thus a TDZ `ReferenceError`,
call errors, and an uncaught throw are formatted without a dependency on the
machine backend.

Deopt and invalidation reasons have stable enum identifiers, not only strings.

## 21. Security

- W^X is mandatory; RWX is forbidden.
- The JIT never executes unverified bytecode.
- Code/heap/stack/module-graph sizes are bounded by configuration quotas.
- Address arithmetic and relocation are checked for overflow/range.
- Indirect targets obey platform CFG/CET policy.
- Generated stack frames have unwind metadata.
- A background compiler receives no mutable pointers into an isolate heap.
- Host capabilities are deny-by-default.
- A native sandbox for untrusted code requires a process boundary.
- Fuzzing of the frontend, verifier, bytecode interpreter, decoder, and deopt
  metadata is a release gate.

## 22. Test strategy

### 22.1 Levels

1. Unit tests for Value bits, assembler encodings, shapes, and bytecode verifier.
2. Semantic tests for every operation and edge case.
3. Cross-tier tests: interpreter, baseline, and optimizing tier give the same
   result/exception/side effects.
4. Differential tests against a pinned TypeScript/ECMAScript oracle outside the
   production runtime.
5. Property-based generation of valid programs.
6. GC stress: collection at every allocation/safepoint.
7. Deopt stress: force failure of every guard.
8. IC stress: mono -> poly -> mega, prototype invalidation.
9. Async-ordering tests with virtual time.
10. Channel/atomics concurrency-linearizability tests.
11. Long-running soak tests for code reclamation and isolate migration.
12. Fuzzing of the parser, bytecode image, and host boundary.

Code-lifetime stress separately delays a caller after it loads EntryVersion but
before jump/frame registration, concurrently retires the version, and verifies
that hazard/epoch prevents reclamation. Side-effect tests force deopt before and
after an accessor, ToPrimitive, and a host callback and require exactly one
observable invocation.

For the portable lexical/control slice, separate binder/lowering,
compiler/verifier, interpreter, and E2E cases are mandatory: TDZ and `typeof`,
fresh block cells, per-iteration closures and continue/update, named self scope,
catch shadowing, normal and abrupt finally completions, nested replacement,
corrupt exception regions, source spans, and stack traces. The object/reference
slice additionally checks literal evaluation order and duplicate keys, identity,
holes/explicit undefined, canonical indices and length growth, single-evaluation
compound/update, receiver calls/strict `this`, object throw/rethrow identity,
Error-object shape, heap quota, and malformed property/allocation/receiver
bytecode.

### 22.2 Required semantic `any` cases

- Number -> String transition at one call site;
- Int32 overflow into Double;
- NaN, Infinity, and -0;
- BigInt-mixing exception;
- object ToPrimitive with side effects;
- property addition/deletion/prototype mutation;
- accessor, Proxy, and dictionary fallback according to the selected scope;
- FFI returns a value contradicting an annotation;
- deopt inside an inlined function and loop;
- GC during a generic helper and deopt materialization.

### 22.3 Performance suites

At minimum, measure:

- startup and first-call latency;
- baseline/optimizing compile time;
- monomorphic and megamorphic `any` arithmetic;
- property/element IC-hit latency;
- numeric loops without allocation/boxing;
- async-task and Promise throughput;
- actor-message throughput/latency;
- minor/major GC pause percentiles;
- code size and retired-code memory;
- deopt rate and causes;
- scheduler fairness.

Results are published with median, p95/p99, warmup policy, CPU/OS/build
configuration, and checksum. One benchmark run is not a conclusion.

### 22.4 Portable-slice build matrix

Release-gate commands do not depend on pre-existing build artifacts:

~~~powershell
cmake -S . -B build/full -G "Visual Studio 17 2022" -A x64
cmake --build build/full --config Debug --parallel
ctest --test-dir build/full -C Debug --output-on-failure
cmake --build build/full --config Release --parallel
ctest --test-dir build/full -C Release --output-on-failure

cmake -S . -B build/portable-wx -G "Visual Studio 17 2022" -A x64 `
  -DTSC_BUILD_MACHINE=OFF -DCMAKE_CXX_FLAGS="/WX"
cmake --build build/portable-wx --config Debug --parallel
ctest --test-dir build/portable-wx -C Debug --output-on-failure
cmake --build build/portable-wx --config Release --parallel
ctest --test-dir build/portable-wx -C Release --output-on-failure
~~~

For a non-MSVC portable build, `/WX` is replaced with the corresponding
warnings-as-errors flag, for example `-Werror`.


## 23. Implementation stages

### Stage 0. Machine-backend foundation

Status: the base part is implemented. Current result:

- `CodeBuffer` and a custom subset x64 encoder;
- labels/rel32 fixups and a typed entry point;
- RW -> RX publication without RWX;
- existing machine tests and benchmark.

Before the full stage gate, the following remain:

- typed memory operands;
- SSE2 scalar double;
- indirect calls;
- Win64 frame builder;
- relocations and constant pools;
- CodeObject/EntryCell prototype;
- stack-map labels.

Gate: the assembler no longer requires `raw()` for a runtime-helper call.

### Stage 1. Direct vertical slice

Status: implemented.

Support:

- native parser for a small TS core;
- lexical binder, TDZ metadata, scope activations, hoisting, captures, and
  const/duplicate/unknown diagnostics;
- functions, defaults, recursion, closures, named self scope, locals, and calls;
- fresh blocks, per-iteration classic `for`, break/continue/labels;
- `try/catch`, `try/finally`, `try/catch/finally`, and a distinct completion model;
- undefined, null, boolean, IEEE double, string, and unified handle-backed
  function/object/array values;
- execution arena with stable handles, escaped lifetime anchors, holey arrays,
  own/inherited properties, intrinsic prototypes, handle-only cycles, and an
  allocation quota;
- binding/static/computed references, single evaluation for assignment/update,
  receiver calls, and strict-style `this`;
- ordinary `[[Call]]`/`[[Construct]]`, writable function-prototype cycles, `new`,
  and simplified handle-identity `instanceof`;
- ordinary classes with single inheritance: class declaration/expression, runtime
  heritage, base/derived constructors, `extends null`, explicit/default `super`,
  instance/static inheritance, super properties, class TDZ/self binding,
  FunctionFlavor/ConstructorKind/HomeObject, and `new.target`;
- arithmetic/comparison/equality with an explicit object-to-primitive boundary;
- type-only erasure and runtime-identity assertions;
- register bytecode, deterministic dump, exception regions, exceptional-CFG
  verifier, and interpreter;
- direct `.ts -> bytecode -> result` without JavaScript;
- source diagnostics, object-valued catchable `ReferenceError`/`TypeError`,
  spans, and stack traces.

The Stage 1 boundary intentionally excludes arbitrary prototype mutation, public
Object/Array/Function constructors and built-ins, descriptors, fields, parameter
properties, accessors, private/computed elements, decorators/static blocks,
abstract/declare/export classes, modules/namespaces, async/await, generators,
Proxy/Symbol, `delete`/`in`/optional chaining, JIT, tracing GC, and an external
JavaScript runtime. Spread/iterator semantics, object-literal methods, and
accessors are not executed approximately. Colon-form non-computed `__proto__` is
also rejected, whereas computed/shorthand `__proto__` remains an ordinary own
property. Block-level function declarations use one function-scope-hoisting rule
and do not promise precise capture of a reactivated lexical scope. A differential
suite with a pinned external oracle remains a separate pre-release gate and is
not a production-runtime dependency.

The next recommended foundation slice is heap-backed Promise records, a
per-execution FIFO job queue, explicit suspended-frame/continuation handles, an
async-function flavor, `await` with registers/lexical cells/exception regions/
pending finally, and a session API `start()/run_until_idle()`. It is built on the
finished synchronous frame/completion/newTarget state and does not expand class
syntax.

### Stage 2. Dynamic core and GC

Support:

- optimized 64-bit Value;
- `any`;
- optimized strings and expanded array element kinds;
- shapes, prototype semantics, and FeedbackVector;
- cycle-aware closure ownership and GC-managed arena/Error objects;
- generational GC;
- generic runtime helpers.

Gate: every dynamic edge case is correct under GC stress.

### Stage 3. Baseline and optimizing JIT

Support:

- baseline compilation;
- stable entries;
- property/call IC;
- SSA optimizing tier;
- guards/deopt/OSR;
- background compilation;
- code retirement.

Gate: cross-tier/deopt-stress tests pass, and a monomorphic numeric loop has no
boxing/allocation in its body.

### Stage 4. Async

Support:

- Promise runtime;
- async state machines;
- microtask ordering;
- timers and IOCP reactor;
- cancellation extension;
- deterministic scheduler tests.

Gate: async ordering and exception propagation match the semantic contract.

### Stage 5. Multithreading

Support:

- worker pool and isolate migration;
- spawn/channels/structured clone/transfer;
- shared buffers and Atomics;
- per-isolate GC;
- background JIT coordination.

Gate: assertions and stress tests prove that one isolate has no simultaneous
mutators; actor/atomic tests pass under sustained load.

### Stage 6. Compatibility and production hardening

- expanded TypeScript syntax/runtime coverage;
- modules, top-level await, and dynamic import;
- debugger/profiler;
- concurrent old-generation GC;
- CFG/CET/unwind hardening;
- quotas/capabilities;
- bytecode cache;
- fuzz/soak/performance release gates.

## 24. First proof scenario

The first end-to-end prototype now executes:

~~~ts
function factorial(n: number): number {
    if (n <= 1) return 1;
    return n * factorial(n - 1);
}

function prefix(text: string) {
    function render(value: number = factorial(6)) {
        return text + value;
    }
    return render;
}

prefix("answer=")(); // "answer=720"
~~~

Verification sequence:

1. The parser preserves type syntax and evaluation order.
2. The binder resolves recursion and creates transitive captures.
3. Lowering erases annotations/assertions and admits only the runtime subset.
4. The compiler emits closure/default/call/control-flow instructions with spans.
5. The verifier proves image safety.
6. The interpreter produces `720`, preserves capture `text`, and returns the
   string.

The next proof scenario for the JIT is to specialize dynamic `add(a, b)` for
Number, then safely deopt on String without diverging from the interpreter.

## 25. Architecture-readiness criteria

The architecture is considered validated when:

- no production path generates or executes JavaScript;
- the interpreter is a complete fallback for every supported operation;
- the JIT does not change observable semantics;
- every speculative assumption has a guard and correct deopt;
- every allocating JIT point has a stack map;
- published code obeys W^X;
- tier replacement uses no shared_ptr/lock on every hot call;
- one isolate never has two mutators;
- an async continuation always returns to the correct isolate;
- shared memory contains no movable HeapRefs;
- differential, GC-stress, deopt-stress, and concurrency tests are green;
- compatibility limits are documented as a feature matrix.

## 26. Main risks

| Risk | Consequence | Mitigation |
|---|---|---|
| Complete TypeScript frontend is too large | long path to runtime | vertical subsets, compatibility matrix |
| NaN-boxing/pointer-assumption error | corruption/security | heap cage, validation, debug representation |
| Incomplete deopt metadata | incorrect state | FrameState verifier, deopt-everywhere tests |
| GC/JIT mismatch | use-after-free | precise stack maps, safepoint assertions |
| Megamorphic `any` | poor speed | PIC/global cache/generic stub, honest metrics |
| Prototype/shape invalidation | incorrect optimization | immutable shapes, epochs, dependency tokens |
| Shared-object concurrency | races and complex GC | isolates + shared buffers only |
| Async starvation | high tail latency | fairness budget, tracing, structured concurrency |
| Compilation overhead exceeds benefit | regression | tier budgets, profiling, cancellation |
| Page-per-function memory waste | RSS growth | CodeObject chunks/slabs |

## 27. Unresolved decisions

Before stabilizing the public runtime ABI, separate ADRs must decide:

1. The exact 64-bit Value layout and heap-cage strategy.
2. The TypeScript/ECMAScript feature matrix of the first compatible version.
3. Policy for `eval`, `Proxy`, and legacy decorators.
4. Semantics of non-atomic shared-buffer access.
5. Bytecode format and versioning.
6. Internal fast-call ABI.
7. Old-generation GC: mark-sweep or early compaction.
8. Whether immutable native code may be shared between isolates.
9. Persistent-cache trust/signing policy.
10. Public actor/cancellation API without new language syntax.

These decisions do not block Stages 0–1, but they must not be made implicitly in
private implementations.
