# Portable runtime subset

This matrix describes the executable portable vertical slice after adding
heap-backed function objects, internal prototypes, construction, ordinary classes
with single inheritance, objects, arrays, and property references. The syntactic
parser is intentionally broader than the VM: the presence of a `SyntaxKind` does
not mean that the construct can be executed. The binder and lowering use a closed
whitelist; everything else is either erased as type-only syntax or stops the
pipeline with a stable `unsupported_runtime_syntax` diagnostic at the exact source
byte span.

| Construct | Parser | Binder/lowering | Interpreter |
|---|---|---|---|
| `undefined`, `null`, boolean, number, string | yes | executable | primitive `runtime::Value` |
| ordinary function declaration/expression | yes | symbols + captures | one callable, property-bearing function handle |
| ordinary object, array, function | yes | executable handle value | arena identity `{heap_id,index,kind}` |
| `{ value: 1, "text": 2, 3: 4, shorthand }` | yes | ordered properties | own properties; last duplicate wins |
| `{ [primitiveKey]: value }` | yes | computed-key expression | primitive `to_property_key` |
| `{ __proto__: value }`, `{ "__proto__": value }` | yes | one stable diagnostic at the property | legacy prototype setter is not executed |
| `{ ["__proto__"]: value }`, `{ __proto__ }` | yes | computed/shorthand rules | ordinary own property; no prototype semantics |
| object spread, methods, getters/setters | yes | one stable diagnostic | no |
| `[a, , undefined]` | yes | ordered elements + omissions | holey array, `length` 3 |
| array spread/iterator semantics | yes | one stable diagnostic | no |
| `object.name`, `object[key]` | yes | property reference | own lookup, then a bounded prototype chain |
| property `=`, compound assignment, `++`/`--` | yes | binding/property-target metadata | base/key evaluated once |
| `array[index]`, canonical string index | yes | computed property | unified element storage |
| store beyond an array boundary | yes | property store | increases read-only `length` |
| `this` | yes | owning-function metadata | receiver of the current frame |
| member/element call | yes | receiver reference | base passed as the strict receiver |
| bare call | yes | plain-value call | receiver is `undefined` |
| `new F`, `new F(args)`, `new F<T>`, `new F<T>(args)` | yes | executable; type arguments erased | internal `[[Construct]]` |
| `value instanceof F` | yes | executable binary operator | prototype-handle identity walk |
| `new.target` in function/constructor/method | yes | executable frame metadata | actual newTarget or `undefined` |
| top-level `new.target` | yes | one stable diagnostic at the meta-property | no |
| unary `+`, `-`, `!`, `typeof`, `void` | yes | executable | yes |
| `typeof missing` | yes | `unresolved_typeof` reference | `"undefined"` without a diagnostic |
| `+`, `-`, `*`, `/`, `%`, `**` | yes | executable | primitives; heap object -> `TypeError` |
| `<`, `<=`, `>`, `>=`, `==`, `!=`, `===`, `!==` | yes | executable | primitive semantics + reference-identity boundary |
| `&&`, `||`, `??` | yes | short-circuit CFG | returns an operand value |
| conditional and sequence expression | yes | control flow | yes |
| parentheses | yes | identity/reference wrapper | yes |
| `as`, `satisfies`, `<T>value`, `value!` | yes | runtime identity | no conversion |
| block, expression statement | yes | activation metadata | fresh lexical cells on every entry |
| `let`, `const`, `var` | yes | TDZ/hoisting/local descriptors | checked captured cells |
| function declaration, parameters/defaults | yes | function image | calls/recursion |
| anonymous/named function expression | yes | function image/private self | callable closure |
| `if/else`, `while`, `do/while`, classic `for` | yes | jumps + activation | per-iteration clone for lexical `for` |
| `break`, `continue`, loop labels | yes | validated completion target | yes, including `finally` |
| `return`, `throw` | yes | distinct completion | object identity is preserved |
| `try/catch`, `try/finally`, `try/catch/finally` | yes | exception regions | yes |
| catchable `ReferenceError`/`TypeError` | runtime | Error object | own `name/message/stack` |
| optional `catch {}` and identifier catch parameter | yes | catch scope/type erasure | yes |
| destructuring catch parameter | yes | one diagnostic at the pattern span | no |
| interface and type alias | yes | erased | no runtime value is created |
| type annotations/parameters/arguments | yes | erased | absent from bytecode |
| `class` declaration/expression, optional `extends` | yes | executable runtime heritage; types/`implements` erased | base/derived constructor; inherited constructor/prototype graph |
| `extends null`, ordinary constructable function, multi-level inheritance | yes | executable | exact constructor/prototype parent handles |
| `super(args)` in a direct derived constructor | yes | `super_constructor` reference | parent `[[Construct]]` with current newTarget |
| `super.name`, `super[key]`, calls/assignment/update | yes | `super_property` reference | HomeObject lookup + current receiver |
| class fields/accessors/private/computed/async/generator/decorated/static block | yes | one stable diagnostic at the outermost element | no |
| import/export/enum/namespace | yes | diagnostic, except type erasure | no |
| async/await, generators, decorators, arrows | yes | diagnostic | no |
| switch, for-in/of | yes | diagnostic | no |
| template/regexp/BigInt/optional chain | yes | diagnostic | no |

## Heap, storage, and lifetime

- `Value` stores an object, array, or function not as a pointer but as a checked,
  stable `{heap_id, index, kind}` handle. Identity includes all three fields;
  bytecode never contains heap handles or raw pointers. A function has no second
  observable `CallableRef` identity: its opaque callable payload is an internal
  slot of the same heap entry observed by equality, properties, calls, and
  construction.
- One `Heap` belongs to one execution. Its arena does not delete individual slots,
  keeping handles stable. This slice has no tracing GC.
- The first three entries are a fixed bootstrap reserve:
  `%Object.prototype%` with a null prototype, and `%Array.prototype%` and
  `%Function.prototype%`, both inheriting from `%Object.prototype%`. The roots
  do not consume the main `heap_allocation_limit`; therefore a limit of zero
  permits primitive-only execution and catchable Error values from the emergency
  reserve.
- Every entry contains a `kind`, a nullable handle-only `[[Prototype]]`, named
  properties, array elements, or an opaque callable slot. An object literal
  inherits the Object prototype, an array the Array prototype, a function the
  Function prototype, and an Error object the Object prototype. Lookup checks
  own storage and then the chain. `DefineOwnDataProperty` is used for
  literal/class initialization, while ordinary `Set` updates a writable own
  property, rejects a non-writable own/inherited property, and creates a writable
  own property on the receiver for an inherited writable data property. Array
  `length` remains read-only.
- Creating an ordinary function is an atomic four-main-heap-unit transaction:
  function header, initial prototype header, own `F.prototype`, and
  `F.prototype.constructor`. Both properties are writable. The initial cycle
  contains only handles and is not a `shared_ptr` cycle.
- A class constructor uses the same entry identity but carries explicit
  `FunctionFlavor`, an independent `ConstructorKind`, a class-call policy, and
  constructability. A base class has `ConstructorKind::base`; a class with
  `extends`, including `extends null`, is `derived`; a method is `none`.
- Base and derived class allocation is an atomic four-unit transaction:
  constructor header, initial prototype header, non-writable own `C.prototype`,
  and writable `C.prototype.constructor`. For a base constructor, the internal
  parent is `%Function.prototype%` and the prototype parent is
  `%Object.prototype%`. For `D extends B` they are the stable handles `B` and
  `B.prototype` respectively; for `extends null` they are
  `%Function.prototype%` and null. Inheritance links consume no allocation units
  and create no `shared_ptr` cycles.
- A superclass must be a constructable function in the current heap, and its
  inherited `prototype` must be an object, array, function, or null. Validation
  completes before committing the transaction. A method header and installation
  property count toward the allocation quota, but a method receives no initial
  prototype allocation; its HomeObject is also a handle-only link.
- Heap storage always strips `Value::lifetime_anchor_` before a write. Thus
  object-to-object links are handle-only and cannot form `shared_ptr` cycles. A
  strong anchor is added only to a heap-dependent result or uncaught thrown value
  (object, array, or function) when it leaves the interpreter. A copy of such a
  `Value` continues to hold the complete execution heap after `ExecuteResult` is
  destroyed.
- The Heap strongly owns a function entry's callable payload, while a captured
  `Cell` stores only a function handle. The graph
  `Heap -> callable -> Cell -> handle` has no strong back-edge; a weak registry
  and manual closure-cycle cleanup are unnecessary. The last escaped anchor
  releases the arena, payloads, cells, and module.
- Public inspection of an anchored `Value` is limited to own properties:
  `get_own_property`, `has_own_property`, `array_length`, and
  `array_has_element`. A nested object read through this API receives the same
  anchor.
- An ordinary object stores an insertion-ordered `vector` of key/value pairs and
  a key-to-slot hash index for bounded-cost lookup. Initializers execute from
  left to right; a duplicate key replaces the value of its existing entry.
  Property enumeration and the descriptors API are absent.
- An array stores `vector<optional<Value>>`: `nullopt` is a hole, while an
  engaged `Value::undefined()` is explicitly stored `undefined`. Both read as
  `undefined`, but `array_has_element` distinguishes them. Named properties are
  kept separately in the same insertion-ordered property table.
- `length` is synthesized from the element-vector size. A write by an
  out-of-bounds index first safely grows the vector with holes. A write to
  `length` does not perform a partial resize and raises a catchable `TypeError`.
- A canonical array index is an exact decimal string without a leading zero in
  the range `0..4294967294`. Therefore numeric `0` and string `"0"` address the
  same element, while `"01"`, `"-0"`, and `"4294967295"` are named properties.
- The configurable `heap_allocation_limit` counts an object header, named
  property, array slot, or hole as an allocation unit. Exceeding it is returned
  from the Heap as a status and materialized by the VM as a catchable error
  without escaping as a C++ exception. Error objects use a separate bounded
  `emergency_error_object_limit` so a fault in the main heap limit can be
  represented as a language value.
- Prototype traversal detects a repeated handle and is bounded by
  `maximum_prototype_depth`. A cycle/depth fault becomes a catchable `TypeError`;
  a malformed internal handle safely reaches the fatal invalid-bytecode boundary.
  The language subset provides no setter for `[[Prototype]]`.

## Functions, `[[Call]]`, `[[Construct]]`, and `instanceof`

- `make_closure` creates one function entry. An alias, named self-binding,
  recursion, a captured/returned/thrown function, and a property receiver use one
  handle. `typeof function` returns `"function"`, functions are truthy, and
  strict/loose function equality compares handle identity.
- `FunctionFlavor` is metadata rather than an inference from a name or AST
  spelling: `ordinary_constructor` is callable/constructable and receives a
  writable own `prototype`; `class_constructor` is constructable but rejects a
  bare call; `method` is callable, non-constructable, receives no own
  `prototype`, and stores a nullable handle-only `[[HomeObject]]`; `script` is
  not a function object. The separate `ConstructorKind` determines receiver
  timing: an ordinary constructor and a class without `extends` are `base`, a
  class with `extends` is `derived`, and method/script are `none`. `CallableRef`
  remains an internal payload of the same entry, not a second observable
  identity.
- Function own properties `name` and `length` are deliberately absent from the
  current subset; they are not created with approximate attributes/values. Global
  `Function` and `Function.prototype.call/apply/bind` are also absent.
- `[[Call]]` extracts the callable slot from the function entry. A bare call
  passes `undefined`; a member/element call retains the original base as the
  receiver even for inherited lookup. A bare call to a class constructor first
  evaluates arguments from left to right, then raises a catchable `TypeError` and
  does not execute the constructor body. A bare extracted method likewise gets
  `this=undefined`.
- `construct` receives an already evaluated constructor and contiguous arguments,
  passing the actual constructor as `newTarget`. Base construction reads
  `newTarget.prototype`, selects a heap object or the `%Object.prototype%`
  fallback, creates the receiver before defaults/body, and invokes the callable
  with initialized `this`. An object/array/function return replaces the receiver;
  a primitive/null/`undefined` return leaves it unchanged.
- Derived construction creates no receiver on entry. The frame stores the current
  function handle, explicit `newTarget`, `this_initialized=false`, `this_value`,
  and its construction-completion policy. Defaults already see uninitialized
  `this`. `super(...)` takes the parent from the internal
  `constructor_parent`, calls its `[[Construct]]` with the same `newTarget`, and
  initializes `this` once only after a successful object result. A throw from the
  parent does not change state; nested `finally` follows the common completion
  machine.
- A derived object/array/function return replaces initialized or uninitialized
  `this`. An implicit or explicit `undefined` return requires initialized `this`
  and returns it. Completion without `super()` raises `ReferenceError`, a second
  successful `super()` raises `ReferenceError`, and a non-`undefined`
  primitive/null return raises `TypeError`. The errors are catchable and use the
  span of the applicable `this`, `super(...)`, or `return`.
- `new` with a method target raises a catchable `TypeError` after evaluating
  arguments. Base and derived class constructors use different normalization
  policies selected only by a verified `ConstructorKind`.
- The compiler evaluates the callee once and arguments once, strictly from left
  to right; the runtime constructability check occurs after arguments. A member
  target in `new` is consumed as a plain value and does not pass its base as
  `this`.
- `instanceof` evaluates operands from left to right, requires a callable/
  constructable RHS and an object-valued `RHS.prototype`, and then compares a
  heap-reference LHS against a bounded internal prototype chain by handle.
  A primitive LHS returns false; a non-callable RHS and a primitive prototype
  raise catchable `TypeError`.
- Frame-level `newTarget` is the actual function for direct `new`, retains its
  identity through aliases and every `super` level, but is `undefined` for a
  bare/member call and in a nested ordinary function. Parameter defaults observe
  the same frame value.

## Class inheritance, evaluation, and bindings

- Supported features include class declarations, anonymous/named class
  expressions, optional runtime `extends`, explicit/default base and derived
  constructors, and instance/static ordinary methods with identifier, string, or
  numeric non-computed names. Heritage can be an identifier, member/call
  expression, `null`, or a generic instantiation in the current expression
  slice; type arguments are erased. An ordinary constructable function is
  permitted as a superclass, and inheritance can span multiple levels. Duplicate
  ordinary methods are permitted (last wins); instance/static namespaces are
  independent. A second constructor and a static method named `prototype` receive
  a stable diagnostic.
- A class declaration predeclares a mutable lexical TDZ outer cell. Evaluation
  creates a separate immutable inner class-name cell for a declaration/named
  expression; heritage executes inside that private scope before initialization.
  Therefore `class Self extends Self {}` receives a catchable inner-name TDZ
  `ReferenceError`. Heritage captures outer variables and executes exactly once;
  later reassignment of an outer superclass variable does not change the internal
  parent handles.
- Evaluation order is fixed: create/activate the inner cell and leave it in the
  TDZ; evaluate heritage; validate constructor/prototype parents; atomically
  create the constructor/prototype graph; create and install methods in source
  order with HomeObject (`C.prototype` for a constructor/instance method, `C` for
  a static method); initialize the inner cell; only then initialize the outer
  declaration cell or return the expression. Failed heritage/allocation/method
  installation does not publish a partial class value.
- For `D extends B`: `D.[[Prototype]] = B`,
  `D.prototype.[[Prototype]] = B.prototype`, and
  `D.prototype.constructor = D`. For `extends null` the constructor remains on
  `%Function.prototype%`, the initial prototype has a null parent, but the
  constructor kind remains derived; default forwarding therefore raises a
  catchable `TypeError`.
- A missing base constructor uses verified synthetic bytecode
  `load_undefined r0; return_value r0`. A missing derived constructor uses
  `super_construct_forward r0; return_value r0`; the opcode uses the original
  frame arguments without a rest array. Both have `class_constructor` flavor, the
  corresponding `ConstructorKind`, a synthetic marker, and an exact class
  `SourceSpan`; no textual rewrite or host callback is used.
- `make_class_constructor` can create only a base-class function, while
  `make_derived_class_constructor` can create only a derived one and receives an
  initialized superclass register. `make_method` retains an initialized
  HomeObject. Creation, super construction, and super-property operations have
  an exceptional CFG edge; their destinations are initialized only on the normal
  edge. Malformed classifications, direct-child relationships, HomeObject,
  argument layout/key provenance, or a canonical synthetic body are rejected by
  the verifier before interpreter dispatch.

## References, keys, and receiver calls

- The binder side table `BoundReferenceKind` distinguishes `binding`,
  `property`, `super_constructor`, `super_property`, `new_target`, and
  `unresolved_typeof`. A reference is compile-time metadata, not a special
  runtime `Value`.
- A compiler `Reference` distinguishes a binding, a static/computed ordinary
  property, and a static/computed super property. For a property, it evaluates
  and saves the base and key registers once; the same reference is then used for
  read/modify/write, logical assignment, or update. An invalid assignment target
  never reaches bytecode.
- A dot-property name and a non-computed object-literal key are not bound as
  variable references. Shorthand binds the identifier, and a computed key binds
  its expression.
- Primitive computed keys are normalized by `to_property_key`: a string remains
  a string, while number/boolean/null/undefined obtain stable primitive spelling.
  An object, array, or function key would require `ToPrimitive` and therefore
  raises `TypeError` rather than using host stringification.
- A runtime string retains its original UTF-8/WTF-8 spelling, but string equality
  and property-table equality/hash are defined by the UTF-16-code-unit sequence.
  Thus an astral scalar and equivalent surrogate-pair spelling find one own
  property; a lone surrogate remains a separate code unit.
- `call_with_receiver` uses a verified contiguous layout: `r[base]` is the
  receiver, followed by `argument_count` arguments. A bare `call` creates a
  frame with `this = undefined`; ordinary functions and nested bare calls do not
  inherit another receiver. `load_this` reads the receiver of the current frame.
- A super reference evaluates the receiver and computed key once each. Its lookup
  base is always `current_function.[[HomeObject]].[[Prototype]]`, while the
  receiver is the saved current `this`: an instance method starts with the base
  prototype and a static method with the base constructor. Thus
  `super.method()` passes the instance/class receiver, while an extracted method
  is still called with `undefined`.
- Receiver-aware super Set looks for the first data property starting at the
  super base, rejects a non-writable property and read-only array `length`, and
  for a writable/missing descriptor creates or updates an own property on the
  receiver. The base constructor or base prototype is not modified directly.
  Accessors are still absent, but the internal Get/Set API already accepts an
  explicit receiver.
- Lookup performs own storage lookup and then a cycle/depth-bounded internal
  prototype traversal. Primitive boxing and host objects are not emulated; a
  property access on any non-object base, including `null`/`undefined`, raises a
  catchable `TypeError` with the instruction span.
- `const` forbids a store to its binding cell, but mutation of an object in that
  cell uses a property reference and is permitted.

## Errors, comparison, and conversion boundary

- VM-created `ReferenceError` and `TypeError` values are ordinary objects with
  own string properties `name`, `message`, and `stack`. The interpreter stores
  structured kind/source/stack metadata separately, while `catch` receives the
  actual Error object.
- Rethrow recognizes a VM Error handle, preserves its identity and original
  structured metadata. An ordinary language `throw` likewise carries the
  original `Value` without a copy or string conversion; uncaught
  `RuntimeError::thrown_value` refers to the same anchored value.
- The instruction limit, stack limit, exhaustion of the emergency Error reserve,
  and invalid bytecode are fatal VM failures. A normal allocation-limit fault
  follows the language exception path and therefore executes `catch`/`finally`.
- Objects, arrays, and functions are truthy; `typeof object`, `typeof array`,
  and `typeof null` return `"object"`, while `typeof function` returns
  `"function"`. Strict equality of objects, arrays, and functions is identity.
  Loose equality of two reference values is identity; an object compared with
  `null`/`undefined` returns false.
- General object `ToPrimitive` is not implemented. Arithmetic, string
  concatenation, relational comparison, and loose equality with a non-null
  primitive that need such conversion raise a stable `TypeError`. The low-level
  runtime marks this boundary `requires_object_to_primitive`; observable language
  code receives neither a C++ address nor approximate `"[object Object]"`.

TDZ, scope activation, per-iteration environments, named-function self-binding,
and completion/finally semantics retain the rules of the preceding slice. In
particular, `typeof` of an existing uninitialized binding still raises
`ReferenceError`, and a hoisted block function that captures a reactivated
lexical binding is rejected with one lowering diagnostic at the declaration span.

## Remaining limitations

- There is no arbitrary prototype mutation, `__proto__` setter, or
  `Object.create/getPrototypeOf/setPrototypeOf`; internal inheritance works.
- There are no global `Object`/`Array`/`Function` constructors or prototype
  built-ins, apart from internal reading of array `length`.
- There are no fields or parameter properties, private elements, accessors,
  computed method definitions, decorators, static blocks,
  abstract/declare/export class forms, or async/generator methods. There is no
  mixin/multiple-inheritance semantic feature.
- There are no modules, namespaces, async/await, or generators. There is no
  Proxy, Symbol, public property-descriptor API, or object-literal methods.
- There is no `delete`, `in`, optional chaining, `Symbol.hasInstance`, or
  bind/call/apply.
- There is no object/array spread, iterator semantics, or writes to array
  `length`.
- There is no JIT or portable-VM dependency on the Windows x64 machine backend.
- There is no external JavaScript runtime or TypeScript-to-JavaScript
  transpilation.
- There is no tracing GC: unreachable slots are not collected during execution,
  the allocation quota bounds the arena, and the whole arena is released with the
  last anchor.

The next vertical slice is not a new class feature. The recommended sequence is:
heap-backed Promise records, a per-execution FIFO job queue, explicit
suspended-frame/continuation handles, an async-function flavor, `await` with
register/lexical-cell/exception-region/pending-finally preservation, and an
execution-session `start()/run_until_idle()` API.

## Bytecode safety gate

The implemented object/reference group includes `new_object`, `new_array`,
`define_property`, `define_computed_property`, `define_array_element`,
`get_property`, `get_computed_property`, `set_property`,
`set_computed_property`, `get_super_property`,
`get_computed_super_property`, `set_super_property`,
`set_computed_super_property`, `to_property_key`, `load_this`,
`load_new_target`, `call_with_receiver`, `construct`, `super_construct`,
`super_construct_forward`, and `instance_of`. Static keys reside in string
constants and have a separate `property_key_index` operand kind; computed
operations require a verified `property_key_register` produced by
`to_property_key`. The syntactic property count is a bounded
allocation-capacity hint. Literal lengths/element indices have their own verified
operand kinds. Every instruction carries a `SourceSpan`.

For registers, the verifier maintains a separate provenance fact, “normalized
property key”: `to_property_key` establishes it, `move` propagates it, any other
write clears it, and a CFG join retains only a fact true on every incoming path.
Every computed define/get/set must read an initialized register with that fact;
an arbitrary string/number load cannot be presented as a prepared keyed operand.

The verifier rejects unknown opcodes, nonzero unused operands, invalid
register/local/capture/constant/function/key indices, malformed allocation
counts, receiver layout, argument ranges, and reads of uninitialized registers.
For a class image it additionally checks raw `FunctionFlavor`/`ConstructorKind`,
their compatibility, base/derived make pairing, a direct-child relationship,
initialized superclass and explicit super receiver, normalized computed key,
valid super/new-target context, and both canonical synthetic bodies. The absence
of `super()` on a derived path intentionally remains a dynamic `ReferenceError`,
not a verifier proof.

For function/prototype/object/array allocation, key conversion, prototype lookup,
get/set, calls, construct/super-construct, and `instanceof`, the CFG contains an
exceptional edge to the innermost catch/finally. Definite initialization on that
edge uses the instruction's incoming state; a write destination is ready only on
the normal path.

Exception regions are still checked before CFG analysis: ranges must lie in code
and be nested or disjoint, a catch starts with `load_exception`, a finally ends
with `end_finally`, and an ordinary jump cannot bypass completion routing. The
interpreter verifies the incoming image first, then dispatches only a
re-verified immutable snapshot. `Module::dump()` deterministically shows
constants, literal-key order, array-element order, receiver layout,
`construct destination/constructor/argument_base/argument_count`,
`ConstructorKind`, superclass/super receiver, super operations,
`load_new_target`, `instance_of value/constructor`, and spans, but its format is
intentionally internal and not a persistent ABI.
