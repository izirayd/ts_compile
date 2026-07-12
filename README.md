# TSVM foundation

A runtime foundation for directly executing TypeScript without LLVM, transpilation
to JavaScript, or an external JavaScript engine. The repository contains the
portable pipeline
`source -> parser -> binder -> lowering -> verified bytecode -> interpreter -> Value`
and an independent proof-of-concept machine-code backend for Windows x64.

Frontend:

- UTF-8 source text with byte spans and line/UTF-16-column coordinates;
- a TypeScript lexer with regexp/template/generic rescans;
- a recursive-descent + Pratt parser with recovery and an arena-based AST;
- core ES/TS syntax: functions, classes, modules, control flow, and a rich type
  grammar;
- separate representations for member/element references, assignment targets,
  and call receivers; optional chains are parsed syntactically but are not
  executed.

Portable VM:

- a lexical binder with hoisting, `SymbolId`/`SlotId`, capture descriptors,
  `BindingInitialization`, and scope-activation metadata;
- whitelist-based lowering that erases type-only syntax and preserves assertions
  as runtime identity operations;
- register bytecode with local/key descriptors; object, array, function, and
  property operations; receivers; `construct`/`super_construct`; super-property
  operations; `load_new_target` and `instance_of`; exception regions; source
  spans; a deterministic dump; and a verifier that accounts for exceptional CFG
  edges;
- a portable `Value` for primitives, functions, ordinary objects, and arrays;
  every reference identity is represented by a single stable
  `{heap_id, index, kind}` handle rather than a C++ pointer or a separate callable
  sidecar;
- an execution `Heap` with insertion-ordered own properties, nullable
  handle-only `[[Prototype]]` links, intrinsic Object/Array/Function prototype
  roots, holey arrays, UTF-16-code-unit equality and hashing for string keys, a
  configurable allocation limit, and a lifetime anchor for values that escape
  execution;
- closures over captured `Cell` objects, TDZ state for lexical cells, fresh block
  activations, and cloned per-iteration bindings in classic `for` loops; a
  function entry strongly owns its callable payload, while
  captures/property/prototype links remain handle-only and avoid `shared_ptr`
  cycles;
- named-function self-binding, `try`/`catch`/`finally`, and distinct completion
  kinds for normal/return/throw/break/continue;
- binding/property references with single evaluation, strict-style `this` for
  receiver calls, and `undefined` for bare calls;
- ordinary construction with a writable `F.prototype`, inherited receiver calls,
  exact constructor-return normalization, and simplified `instanceof`;
- ordinary classes with single inheritance: declarations and anonymous/named
  expressions, runtime heritage, base/derived constructors, `super(...)`,
  instance/static super properties, and `new.target`; `FunctionFlavor` and the
  separate `ConstructorKind` are explicit verifier-visible metadata;
- catchable object-valued `ReferenceError`/`TypeError` values, instruction and
  heap budgets, source locations, and TypeScript stack traces;
- a single `tsc::vm::Engine` entry point for `.ts -> result`.

Machine backend:

- a conventional `CodeBuffer` for bytes and fragment concatenation;
- a custom encoder for several x86-64 instructions (`REX`, `ModRM`, immediate);
- labels and fixups for near `jmp`, `jcc`, and `call` through `rel32`;
- an RAII wrapper around `VirtualAlloc`: memory is created as `RW` and then
  permanently changed to `RX`; `RWX` is not used;
- typed acquisition of an entry point from its C++ signature.

## Project documentation

- [TSVM: Technical Design for a Direct TypeScript Runtime](docs/TSVM_TECHNICAL_DESIGN.md) —
  the target architecture for the frontend, bytecode interpreter, tiered JIT,
  fast `any`, GC, async support, and multithreading.
- [TypeScript frontend](docs/FRONTEND.md) — the parser/binder/lowering API,
  syntactic coverage, and semantic boundary.
- [Runtime subset matrix](docs/RUNTIME_SUBSET.md) — the precise boundary between
  what the parser understands, lowering erases, the VM executes, and what it
  explicitly diagnoses.

## Direct TypeScript execution

~~~cpp
#include <tsc/vm/engine.hpp>

tsc::vm::Engine engine;
auto result = engine.execute(R"TS(
    function factorial(n: number): number {
        if (n <= 1) return 1;
        return n * factorial(n - 1);
    }
    factorial(6);
)TS", "factorial.ts");

if (result.value) {
    std::cout << result.value->as_number(); // 720
}
~~~

Compile diagnostics are available in `result.diagnostics` (the source used for
formatting is retained in `result.source`). An uncaught `throw`, a TDZ
`ReferenceError`, an instruction-limit failure, or a call error is reported in
`result.runtime_error` together with a source location and stack trace. Catchable
VM faults are ordinary object values with own `name`, `message`, and `stack`
properties. The resulting verified image is available as `result.module` and has
a deterministic `dump()` for golden tests; that dump is not a persistent bytecode
ABI.

Object, array, and function values copied from `Engine::execute` continue to own
the lifetime anchor of the entire execution heap. An embedding can safely inspect
their own properties through `get_own_property()` and distinguish an array hole
from a stored `undefined` with `array_has_element()`. The arena remains alive while
at least one such anchor exists; it is released in one step after the last anchor
is gone.

## Frontend quick example

~~~cpp
#include <tsc/frontend/parser.hpp>

auto tree = tsc::frontend::parse(R"TS(
    export function add(a: number, b: number): number { return a + b; }
)TS", "add.ts");

if (!tree.has_errors()) {
    std::cout << tree.dump();
}
~~~

The AST stores `SyntaxKind`, named `ChildRole` values, exact source spans,
modifiers, and operators. Type-only nodes remain in the tree until semantic
lowering.

## Machine-backend quick example

~~~cpp
using namespace tsc::mc;
using namespace tsc::mc::x64;

Assembler a;
a.mov(Reg::rax, Reg::rcx)
 .add(Reg::rax, Reg::rdx)
 .ret();

auto code = std::move(a).finish();
auto memory = ExecutableMemory::copy_of(code.bytes());
auto add = memory.entry<std::int64_t(std::int64_t, std::int64_t)>();
auto answer = add(20, 22); // 42
~~~

`ExecutableMemory` must outlive every function pointer obtained from it. Under
Win64, the first four integer arguments are in `RCX`, `RDX`, `R8`, and `R9`; the
result is in `RAX`.

## Build

The `debug-o1` preset uses Visual Studio 2022, x64, `/Zi`, and `/O1`. The usual
`/RTC1` option, which is incompatible with `/O1`, is not enabled in this preset.

~~~powershell
cmake --preset debug-o1
cmake --build --preset debug-o1
ctest --preset debug-o1
~~~

A full multi-config build of the machine and portable parts in the standard Debug
and Release configurations:

~~~powershell
cmake -S . -B build/full -G "Visual Studio 17 2022" -A x64
cmake --build build/full --config Debug --parallel
ctest --test-dir build/full -C Debug --output-on-failure
cmake --build build/full --config Release --parallel
ctest --test-dir build/full -C Release --output-on-failure
~~~

A portable configuration without the Windows x64 backend and with
warnings-as-errors for every C++ target:

~~~powershell
cmake -S . -B build/portable-wx -G "Visual Studio 17 2022" -A x64 `
  -DTSC_BUILD_MACHINE=OFF -DCMAKE_CXX_FLAGS="/EHsc /WX"
cmake --build build/portable-wx --config Debug --parallel
ctest --test-dir build/portable-wx -C Debug --output-on-failure
cmake --build build/portable-wx --config Release --parallel
ctest --test-dir build/portable-wx -C Release --output-on-failure
~~~

If CMake from Visual Studio is not on `PATH`, the same sequence with automatic
toolchain discovery can be run with one command:

~~~powershell
.\build.cmd
~~~

Run the examples:

~~~powershell
.\build\debug-o1\Debug\tsc_frontend_demo.exe
.\build\debug-o1\Debug\tsc_vm_demo.exe
.\build\debug-o1\Debug\tsc_machine_demo.exe
~~~

`tsc_vm_demo` executes a complete inheritance/super/new.target scenario with
arrays, loop activations, `finally`, and `instanceof`. The expected result is
`result = 1522`, followed by a deterministic bytecode dump.

A portable build of the frontend, bytecode, runtime, and VM on another platform
is also configured with `-DTSC_BUILD_MACHINE=OFF`; the equivalent of `/WX` is
provided by the compiler flag, for example `-Werror`.

## Benchmark

The compact benchmark is built by the `debug-o1` preset and is run separately
from CTest:

~~~powershell
.\build\debug-o1\Debug\tsc_machine_bench.exe
~~~

The output has at least seven runs and an automatically selected batch lasting at
least 200 ms:

~~~text
native noinline baseline      median=... ns/call     min=...  max=...  iterations=...  checksum=...
ExecutableMemory::entry      median=... ns/call     min=...  max=...  iterations=...  checksum=...
PublishedFunction            median=... ns/call     min=...  max=...  iterations=...  checksum=...
FunctionSlot stable call     median=... ns/call     min=...  max=...  iterations=...  checksum=...
FunctionSlot::update         median=... ns/update   min=...  max=...  iterations=...  checksum=...
CodeArena::publish           median=... µs/publish  min=...  max=...  iterations=...  checksum=...
concurrent calls             median=.../s           min=...  max=...
concurrent updates           median=.../s           min=...  max=...
~~~

`FunctionSlot` holds an atomic `shared_ptr`, so this line measures not only an
indirect call but also retention of the chosen version's lifetime. The result of a
single run should not be treated as a general performance conclusion; repeat the
benchmark.

A complete TypeScript type checker is still outside the project. The portable VM
uses one handle identity for ordinary objects, arrays, and heap-backed function
objects. Each entry has a nullable internal `[[Prototype]]`; own/inherited lookup,
a writable `F.prototype`, `F.prototype.constructor`, ordinary
`[[Call]]`/`[[Construct]]`, `new` (including erased type arguments), and simplified
prototype-identity `instanceof` are available. The intrinsic
`%Object.prototype%`, `%Array.prototype%`, and `%Function.prototype%` belong to
the execution heap, but global `Object`/`Array`/`Function` constructors and their
built-in methods are absent.

The class slice uses the same heap-backed function object and two independent
classifications. `FunctionFlavor` determines the call policy and function-object
form: `ordinary_constructor`, `class_constructor`, `method`, or `script`.
`ConstructorKind` separately determines when the receiver appears: `base`,
`derived`, or `none`. Ordinary functions and classes without `extends` have
kind `base`, classes with `extends` have kind `derived`, and methods/scripts have
kind `none`; behavior is not inferred from a name, the presence of `super`, or a
`prototype` property.

A heritage expression executes exactly once inside a private class-name scope,
while the inner name remains in the TDZ. After validating the superclass, one
atomic four-unit transaction creates the derived-constructor header, prototype
header, non-writable `D.prototype`, and writable `D.prototype.constructor`. For a
constructable `B`, the handle-only links `D.[[Prototype]] = B` and
`D.prototype.[[Prototype]] = B.prototype` are installed. `extends null` leaves
the constructor on `%Function.prototype%`, gives the initial prototype a null
parent, and still creates a derived constructor. Methods are installed in source
order, the inner cell is initialized, and the outer class binding is published
only after complete success. Reassigning the original superclass variable does
not alter the retained links.

Base construction creates its receiver before defaults and the body, selecting
its prototype through the actual `newTarget.prototype`. A derived frame begins
with uninitialized `this`: accessing `this` before a successful `super()` and
calling `super()` twice raise catchable `ReferenceError` values. `super(...)`
takes the constructor parent from the class constructor's internal handle, calls
its `[[Construct]]` with the same most-derived `newTarget`, and initializes
`this` only after success. An object, array, or function return from a derived
constructor replaces `this`; an implicit or `undefined` return requires
initialized `this`, while a non-`undefined` primitive/null return raises
`TypeError`. Completion/finally preserves these rules and identity.

Every frame holds an explicit `newTarget`: a direct `new F()` passes the actual
`F`, a bare/member call passes `undefined`, and a multi-level super chain retains
one most-derived value. A super property begins lookup at
`HomeObject.[[Prototype]]` but uses the current `this` as its receiver. Therefore
instance and static super calls retain their receiver while an extracted method
does not. Receiver-aware super Set checks the writable descriptor on the base
chain and creates or updates an own property on the receiver without modifying
the base object.

Fields, parameter properties, accessors, private/computed elements, decorators,
static blocks, abstract/declare/export classes, and async/generator methods are
unsupported, along with modules/namespaces, async/await, generators, Proxy,
Symbol, the descriptor API, `delete`, `in`, and optional chaining.

There is no JIT, portable-VM dependency on the machine backend, external
JavaScript runtime, transpilation to JavaScript, or tracing GC. Spread/iterator
semantics, object methods, getters, and setters receive a stable lowering
diagnostic rather than approximate behavior. Object-to-primitive conversion is
also not emulated: arithmetic, concatenation, and comparisons that require it
raise a catchable `TypeError`. Legacy prototype-setter syntax
`{ __proto__: value }` and `{ "__proto__": value }` receives the same stable
lowering diagnostic; computed `{ ["__proto__"]: value }` and shorthand
`{ __proto__ }` create ordinary own properties and do not alter the prototype.

Function/prototype/object/HomeObject links are stable handles, so constructor
cycles do not create `shared_ptr` cycles. Ordinary-function allocation counts the
header, initial prototype, and two initial properties as four units. Class
allocation separately counts the constructor header, prototype header,
`prototype`/`constructor` properties, method headers, and their installation
properties; inheritance links require no allocation units and a method receives
no prototype allocation. The three intrinsic roots and the emergency Error
reserve are limited separately. Prototype traversal detects cycles and is bounded
by `maximum_prototype_depth`. A missing base constructor uses canonical synthetic
bytecode `load_undefined r0; return_value r0`; a missing derived constructor uses
`super_construct_forward r0; return_value r0`, which forwards the original frame
arguments without a rest array. Both have a class `SourceSpan`, the
`class_constructor` flavor, a corresponding `ConstructorKind`, and are verified;
neither a textual rewrite nor a host callback is used.

The next recommended foundational slice does not expand class syntax. It consists
of heap-backed Promise records, a per-execution FIFO job queue, explicit
suspended-frame/continuation handles, then an async-function flavor, `await`, and
an execution-session `start()/run_until_idle()` API. Block-level function
declarations currently follow the function-scope hoisting rule; a form that
captures a reactivated block/loop/catch lexical scope is diagnosed as unsupported
before bytecode emission. The machine backend currently lacks memory operands,
SSE, stack frames, unwind metadata, and a section linker. Syntax and runtime
coverage are tracked separately; JSX/TSX is not yet part of lexer mode.
