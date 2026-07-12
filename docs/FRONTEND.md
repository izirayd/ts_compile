# TypeScript frontend

`tsc_frontend` is a C++20 frontend independent of x64 and the runtime. It accepts
UTF-8 source text, builds an arena-based AST, binds the executable subset, and
produces a semantic-lowering view. Ordinary lexical, syntax, and binding errors
are returned as diagnostics rather than C++ exceptions.

## Public pipeline

~~~cpp
#include <tsc/frontend/binder.hpp>
#include <tsc/frontend/lowering.hpp>
#include <tsc/frontend/parser.hpp>

#include <memory>

auto tree = tsc::frontend::parse(source, "module.ts");
if (tree.has_errors()) {
    for (const auto& diagnostic : tree.diagnostics()) {
        std::cerr << format_diagnostic(tree.source(), diagnostic) << '\n';
    }
}

const auto& root = tree.node(tree.root());
for (const auto child : root.children) {
    const auto& statement = tree.node(child.node);
    // SyntaxKind + ChildRole define a stable node structure.
}

auto syntax = std::make_shared<const tsc::frontend::SyntaxTree>(std::move(tree));
auto binding = std::make_shared<const tsc::frontend::BindingResult>(
    tsc::frontend::bind(syntax));
auto lowered = tsc::frontend::lower(binding);
~~~

`SyntaxTree` owns the source text, tokens, diagnostics, and every node. A
parser-issued `NodeId` contains an arena cookie, so passing an ID to another tree
is detected as an error. An ID remains valid while its tree is alive. Nodes are
read-only; methods returning a `span`, `string_view`, or reference are deleted for
rvalue owners, so a view cannot be obtained from a temporary `parse(...)` result.
`SourceSpan` is a half-open UTF-8 byte range `[begin, end)`.
`SourceText::position_at` converts a byte offset into a zero-based line/UTF-16
column for debuggers and LSP.

A cooked string/template `Token::value` preserves lone UTF-16 surrogates as
WTF-8. The runtime preserves UTF-8/WTF-8 spelling, but computes equality and
hashing from the decoded UTF-16-code-unit sequence: UTF-8 spelling of an astral
scalar and the equivalent WTF-8 surrogate-pair spelling denote the same string
and property key. `dump()` prints a lone surrogate as `\uD800` and is always
UTF-8. A template span with an invalid escape in a tagged template has
`NodeFlags::cooked_missing` set; this represents cooked `undefined` while the raw
spelling remains available through the source span.

For debugging, `SyntaxTree::dump()` emits a deterministic tree. It is a
diagnostic and golden-test format, not a serialization ABI.

## Lexical goals

Ordinary `Lexer::scan()` deliberately returns `/` as `slash` and the first `>` as
`greater_than`. Only the parser knows whether the position begins a regexp or
closes a generic. It therefore has:

- `rescan_regular_expression()` for a regexp in prefix position;
- `rescan_template_continuation()` after a template-substitution expression;
- `rescan_greater_than()` for `>=`, `>>`, `>>=`, `>>>`, and `>>>=` in an
  expression.

`lex()`/`scan_all()` are convenient standalone passes using lexical-goal
heuristics, rather than the parser's input token cache. The parser result remains
authoritative for ambiguous `/` and compound `>` tokens; `scan()` plus the
contextual rescan methods provide the precise low-level contract.

## Current syntactic coverage

The frontend parses:

- literals, regexps, and nested template literals;
- unary, update, binary, logical, conditional, assignment, and comma
  expressions;
- functions, async/generator and generic arrows, calls/`new`, `new.target`,
  `instanceof`, member/index access, optional chains, `await`, `yield`, `as`,
  `satisfies`, non-null assertions, and type assertions;
- arrays/objects, spread/rest, and binding patterns;
- blocks, variables, `if`, loops, `switch`, jumps, labels, and exceptions;
- classes with generics, inheritance, fields, methods, accessors,
  private/computed names, parameter properties, index signatures, decorators,
  and static blocks;
- interfaces, type aliases, enums, and ambient namespaces/modules;
- ES modules, type-only import/export, import-equals, and export assignment;
- primitive/reference/literal, union/intersection/conditional/infer, function,
  constructor, tuple, array, object, mapped, indexed-access, query/import,
  predicate, and template-literal types.

The parser performs recovery through `ErrorExpression`, `ErrorStatement`, and
`ErrorType`; a missing token receives a zero-width span. Limits on depth and
diagnostic count protect subsequent fuzz and corpus passes.

## Compatibility boundary

This is a broad syntactic frontend and a binder for an executable subset, not a
complete TypeScript type checker. The presence of a node in the AST does not mean
that its runtime semantics are ready: lowering uses the closed whitelist
described in the [runtime subset matrix](RUNTIME_SUBSET.md).

The following are not yet implemented separately:

- JSX/TSX lexical mode;
- a complete Unicode `ID_Start`/`ID_Continue` table (valid non-ASCII scalars are
  accepted permissively);
- semantic validation, declaration merging, and overload compatibility;
- legacy decorator emit, namespace/enum lowering, and module linking;
- a complete type checker, static definite-assignment analysis, and live module
  bindings.

## Binder and lowering

The AST preserves child order and does not collapse constructs that matter to
semantics: logical short-circuiting, an assignment target, the receiver of a
method call, ordered optional-chain segments, and a base expression evaluated
only once. For the executable object slice, this means separate
`ChildRole::object`/`property` and `object`/`index` roles, ordered object
properties/array elements, and a callee that retains its member reference until
the receiver is selected.

The implemented binder:

1. builds source/function/function-name/block/loop/catch scopes, symbols, and
   function-local slots;
2. associates each scope with its owning `NodeId`, records `ScopeActivation`,
   and provides the `node_scopes`/`scope_for()` side table;
3. marks each symbol through `BindingInitialization` as a built-in, hoisted
   `var`, uninitialized `let`/`const`/class declaration, parameter, hoisted
   function, named function/class self, or catch parameter;
4. hoists `var` and function declarations, resolves references and shadowing;
5. diagnoses unknown names, duplicate lexical declarations, and stores to
   `const`;
6. creates transitive capture descriptors for closures;
7. marks a lexical initializer in a classic `for` as a per-iteration scope and
   retains the exact list of bindings that the VM must clone before the first
   test and before every update;
8. binds a catch parameter in its own lexical scope and validates
   `break`/`continue` and loop labels, including jumps out of try regions;
9. records `BoundReferenceKind` (`binding`, `property`, `super_constructor`,
   `super_property`, `new_target`, `unresolved_typeof`) in
   `node_references`: a reference does not become a special runtime `Value`, and
   the compiler does not recognize a semantic operation from the spelling of
   `super`/`new.target`;
10. for an object literal, does not bind a non-computed property name as an
    identifier, but does bind a shorthand name and a computed-key expression;
    member/element assignment and update receive property-reference metadata;
11. marks every `this_expression` with its owning function through the existing
    `node_owners` side table. An ordinary function creates its own strict-style
    receiver and does not inherit the receiver of its caller;
12. for an executable `new_expression`, binds the callee as a plain expression
    and then arguments strictly in source order; type arguments remain
    type-only. For `instanceof`, binds left and then right as ordinary expression
    operands. The binder does not infer constructability from spelling or symbol
    kind;
13. stores independent `FunctionFlavor` and `ConstructorKind`, a structural class
    owner/method target, and a runtime `heritage_expression` for each
    `BoundClass`. `super()` is valid only in a direct derived constructor, a
    super property only in a constructor/method with a HomeObject contract, and
    `new.target` only in a frame-owning function/constructor/method, not in a
    nested function that inherits neither context.

Static predeclaration of `let`/`const` is intentional: a read before the
declaration, including `let value = value` and `typeof value`, resolves to the
correct symbol rather than becoming `unknown_identifier`. The runtime cell for
that symbol remains uninitialized, so a checked load raises `ReferenceError` at
the reference span. `var` uses a different initialization policy and sees
`undefined` from function/source activation.

A direct unresolved identifier under unary `typeof` is a distinct binder category
and does not produce `unknown_identifier`: `typeof missing` compiles to
`"undefined"`. An ordinary read of `missing` remains a diagnostic, while a
resolved binding in the TDZ follows the usual checked load and raises
`ReferenceError`. The compiler does not guess this case from the source spelling.

A named function expression receives a separate `function_name` scope between its
lexical parent and parameter/function scope. Its immutable self-name is available
to defaults and the body, does not enter the outer scope, and can be shadowed by a
parameter with the same name. Similarly, a catch parameter is not visible in
`finally`; the catch body is a child block scope and can capture the parameter in
an ordinary closure.

Lowering does not clone the immutable arena. It builds a side table describing
the disposition of each reachable node. Runtime nodes are marked executable,
interfaces/type aliases/annotations are erased, assertions are identity
operations, and syntax outside the current subset is unsupported with an exact
span. The bytecode compiler accepts only this verified view.

The executable whitelist includes anonymous/named function expressions, ordinary
class declarations and anonymous/named class expressions with optional
`extends`, `super(...)`, super-property read/call/write/update, `new.target`,
`new` (with or without parentheses and with erased type arguments), `instanceof`,
`try/catch`, `try/finally`, `try/catch/finally`, object/array literals,
identifier/string/numeric/computed object keys, shorthand properties,
member/element read/write/update, receiver calls, and `this`, including
`catch {}` without a parameter. An array `omitted_expression` is preserved as a
hole. A catch type annotation is erased. A destructuring catch parameter is not
yet in the runtime subset: lowering emits one diagnostic at the pattern span and
marks the pattern/body subtree unsupported without creating cascading diagnostics
from the body.

The binder predeclares a class declaration as a mutable lexical TDZ binding and,
before binding heritage, creates a separate immutable class-name scope.
Consequently, `class Self extends Self {}` resolves its heritage reference to the
inner cell and the runtime receives a TDZ `ReferenceError`, not the outer
binding. A heritage call/member expression is bound exactly once inside this
scope and can capture outer variables. Generic heritage is represented as an
ordinary runtime expression or an identity `instantiation_expression`; its
`type_argument` children are not bound and are erased. `implements` is always
type-only.

Constructors and methods are `BoundFunction` values with explicit
`FunctionFlavor` and independent `ConstructorKind`: an ordinary function/base
class is `base`, a class with `extends` is `derived`, and a method/script is
`none`. Static/non-static ownership is stored structurally, and a non-computed
method name is not a lexical reference. A named class expression has only a
private inner class binding; an outer declaration binding and the inner
self-binding are intentionally distinct. Constructor/method closures capture
outer cells and the class self, so a class in a fresh block/iteration environment
receives a fresh constructor/prototype/method graph.

Lowering implements inheritance through semantic class/super/new-target
primitives, not through a class-to-function textual rewrite or a synthetic AST.
Class/method type parameters, parameter/return annotations, heritage type
arguments, and `implements` are erased. Explicit/default base and derived
constructors, instance/static ordinary methods, `super(...)`, super
member/element references, and `new.target` remain executable. The default
constructor is passed to the compiler as explicit synthetic metadata; derived
forwarding does not introduce rest/spread syntax.

Executable class evaluation preserves the structural order: activate the inner
cell, leave it in the TDZ, evaluate heritage, create the base/derived
constructor graph, install methods in source order, initialize the inner cell,
then initialize the outer declaration binding or return the class-expression
value. Neither failed heritage nor an allocation/method failure publishes a
partial class identity.

`super_constructor` metadata resides on the outer call expression,
`super_property` on the outer member/element expression, and `new_target` on the
exact meta-property node. A nested ordinary function creates a new ownership
context and receives no lexical super/newTarget. An unsupported heritage form or
invalid super use produces one stable diagnostic at the exact outermost span; the
binder does not traverse its runtime subtree and does not create cascading
diagnostics. A field, parameter property, accessor, private/computed name,
decorator, static block, async/generator/abstract/declare/export element, or
unsupported parameter pattern uses the same opaque recovery. A second
constructor and a static non-computed `prototype` method are diagnosed
consistently. Object-literal method syntax remains unsupported and is not an
alternative class-lowering form.

Object/array spread and iterator semantics, object methods, getters, setters,
shorthand default initializers, private/malformed member names, and unsupported
property keys stop at the outermost unsupported construct. For every such node,
lowering produces one stable diagnostic with the exact `SourceSpan` without
starting cascaded binding errors from its body. A function-valued property remains
the supported alternative to method syntax. The colon-form non-computed
`{ __proto__: value }` and `{ "__proto__": value }` are syntactically legacy
prototype setters and therefore receive one diagnostic at the property span; the
binder does not bind their initializer and does not create a cascade. Computed
`{ ["__proto__"]: value }` and shorthand `{ __proto__ }` do not have that special
form: they are supported ordinary own keys, though shorthand still requires a
resolvable `__proto__` binding. A hoisted block-level function declaration that
captures a reactivated block/loop/catch scope likewise receives one diagnostic at
the declaration span; this keeps a stale pre-activation cell out of bytecode.

Type assertions, `as`, `satisfies`, and non-null assertions do not transform the
runtime value. Lowering removes the wrapper when emitting bytecode; a future
checker/optimizer can use the type evidence further without changing the runtime
value.

Async/generator syntax currently remains parser-only coverage. The next runtime
slice first adds heap-backed Promise records, a FIFO job queue, and explicit
continuation handles; only then can the frontend make async functions and
`await` executable without approximate lowering.
