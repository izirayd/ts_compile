# Portable runtime subset

Эта матрица описывает исполнимый portable vertical slice после добавления
heap-backed function objects, internal prototypes, construction, ordinary classes
с single inheritance, objects, arrays и property references. Синтаксический
parser намеренно шире VM:
наличие `SyntaxKind` не означает, что конструкцию можно исполнить. Binder и
lowering используют закрытый whitelist; всё остальное либо стирается как
type-only syntax, либо останавливает pipeline стабильной diagnostic
`unsupported_runtime_syntax` с точным byte span исходника.

| Конструкция | Parser | Binder/lowering | Interpreter |
|---|---|---|---|
| `undefined`, `null`, boolean, number, string | да | executable | primitive `runtime::Value` |
| ordinary function declaration/expression | да | symbols + captures | единый callable/property-bearing function handle |
| ordinary object, array, function | да | executable handle value | arena identity `{heap_id,index,kind}` |
| `{ value: 1, "text": 2, 3: 4, shorthand }` | да | ordered properties | own properties, last duplicate wins |
| `{ [primitiveKey]: value }` | да | computed key expression | primitive `to_property_key` |
| `{ __proto__: value }`, `{ "__proto__": value }` | да | одна stable diagnostic на property | legacy prototype setter не исполняется |
| `{ ["__proto__"]: value }`, `{ __proto__ }` | да | computed/shorthand rules | ordinary own property, без prototype semantics |
| object spread, methods, getters/setters | да | одна stable diagnostic | нет |
| `[a, , undefined]` | да | ordered elements + omissions | holey array, `length` 3 |
| array spread/iterator semantics | да | одна stable diagnostic | нет |
| `object.name`, `object[key]` | да | property reference | own lookup, затем bounded prototype chain |
| property `=`, compound assignment, `++`/`--` | да | binding/property target metadata | base/key вычисляются один раз |
| `array[index]`, canonical string index | да | computed property | единое element storage |
| запись за array boundary | да | property store | увеличивает read-only `length` |
| `this` | да | owning function metadata | receiver текущего frame |
| member/element call | да | receiver reference | base передаётся как strict receiver |
| bare call | да | plain value call | receiver равен `undefined` |
| `new F`, `new F(args)`, `new F<T>`, `new F<T>(args)` | да | executable; type args erased | internal `[[Construct]]` |
| `value instanceof F` | да | executable binary operator | prototype-handle identity walk |
| `new.target` в function/constructor/method | да | executable frame metadata | actual newTarget либо `undefined` |
| top-level `new.target` | да | одна stable diagnostic на meta-property | нет |
| unary `+`, `-`, `!`, `typeof`, `void` | да | executable | да |
| `typeof missing` | да | `unresolved_typeof` reference | `"undefined"` без diagnostic |
| `+`, `-`, `*`, `/`, `%`, `**` | да | executable | primitives; heap object -> `TypeError` |
| `<`, `<=`, `>`, `>=`, `==`, `!=`, `===`, `!==` | да | executable | primitive semantics + reference identity boundary |
| `&&`, `||`, `??` | да | short-circuit CFG | возвращает operand value |
| conditional и sequence expression | да | control flow | да |
| parentheses | да | identity/reference wrapper | да |
| `as`, `satisfies`, `<T>value`, `value!` | да | runtime identity | conversion отсутствует |
| block, expression statement | да | activation metadata | fresh lexical cells при каждом входе |
| `let`, `const`, `var` | да | TDZ/hoisting/local descriptors | checked captured cells |
| function declaration, parameters/defaults | да | function image | calls/recursion |
| anonymous/named function expression | да | function image/private self | callable closure |
| `if/else`, `while`, `do/while`, classic `for` | да | jumps + activation | per-iteration clone для lexical `for` |
| `break`, `continue`, loop labels | да | validated completion target | да, включая `finally` |
| `return`, `throw` | да | distinct completion | object identity сохраняется |
| `try/catch`, `try/finally`, `try/catch/finally` | да | exception regions | да |
| catchable `ReferenceError`/`TypeError` | runtime | Error object | own `name/message/stack` |
| optional `catch {}` и identifier catch parameter | да | catch scope/type erasure | да |
| destructuring catch parameter | да | одна diagnostic на pattern span | нет |
| interface и type alias | да | erased | runtime value не создаётся |
| type annotations/parameters/arguments | да | erased | отсутствуют в bytecode |
| `class` declaration/expression, optional `extends` | да | executable runtime heritage; types/implements erased | base/derived constructor, inherited constructor/prototype graph |
| `extends null`, ordinary constructable function, multi-level inheritance | да | executable | exact constructor/prototype parent handles |
| `super(args)` в direct derived constructor | да | `super_constructor` reference | parent `[[Construct]]` с current newTarget |
| `super.name`, `super[key]`, calls/assignment/update | да | `super_property` reference | HomeObject lookup + current receiver |
| class fields/accessors/private/computed/async/generator/decorated/static block | да | одна stable diagnostic на outermost element | нет |
| import/export/enum/namespace | да | diagnostic, кроме type erasure | нет |
| async/await, generators, decorators, arrows | да | diagnostic | нет |
| switch, for-in/of | да | diagnostic | нет |
| template/regexp/BigInt/optional chain | да | diagnostic | нет |

## Heap, storage и lifetime

- `Value` хранит object/array/function не как pointer, а как проверяемый stable
  handle `{heap_id, index, kind}`. Identity включает все три поля; bytecode
  никогда не содержит heap handles или raw pointers. Function не имеет второй
  observable `CallableRef` identity: opaque callable payload является internal
  slot той же heap entry, которую видят equality, properties, calls и construction.
- Один `Heap` принадлежит одному execution. Его arena не удаляет отдельные slots
  и поэтому сохраняет handles стабильными. Tracing GC в этом slice нет.
- Первые три entry являются fixed bootstrap reserve: `%Object.prototype%` с null
  prototype, `%Array.prototype%` и `%Function.prototype%`, оба наследующие
  `%Object.prototype%`. Roots не расходуют основной `heap_allocation_limit`;
  поэтому limit 0 допускает primitive-only execution и catchable Error из
  emergency reserve.
- Каждая entry содержит `kind`, nullable handle-only `[[Prototype]]`, named
  properties, array elements либо opaque callable slot. Object literal наследует
  Object prototype, array — Array prototype, function — Function prototype,
  Error object — Object prototype. Lookup проверяет own storage и затем цепочку.
  `DefineOwnDataProperty` используется literal/class initialization, а ordinary
  `Set` обновляет writable own property, отвергает non-writable own/inherited
  property и создаёт writable own property receiver-а при inherited writable
  data property. Array `length` остаётся read-only.
- Создание ordinary function является атомарной транзакцией из четырёх main-heap
  units: function header, initial prototype header, own `F.prototype` и
  `F.prototype.constructor`. Оба свойства writable. Initial cycle содержит
  только handles и не является `shared_ptr` cycle.
- Class constructor использует ту же entry identity, но несёт explicit
  `FunctionFlavor`, независимый `ConstructorKind`, class-call policy и
  constructability. Base class имеет `ConstructorKind::base`; class с `extends`,
  включая `extends null`, — `derived`; method — `none`.
- Base и derived class allocation являются атомарной 4-unit транзакцией:
  constructor header, initial prototype header, non-writable own `C.prototype`
  и writable `C.prototype.constructor`. Для base constructor internal parent —
  `%Function.prototype%`, а prototype parent — `%Object.prototype%`. Для
  `D extends B` это соответственно stable handles `B` и `B.prototype`; для
  `extends null` — `%Function.prototype%` и null. Inheritance edges не расходуют
  allocation units и не создают `shared_ptr` cycles.
- Superclass обязан быть constructable function текущего heap, а его inherited
  `prototype` — object/array/function либо null. Validation завершается до commit
  транзакции. Method header и installation property учитываются allocation quota,
  но method не получает initial prototype allocation; его HomeObject также
  является handle-only edge.
- Heap storage всегда снимает `Value::lifetime_anchor_` перед записью. Поэтому
  object-to-object edges являются handle-only и не образуют `shared_ptr` cycles.
  Strong anchor добавляется только к heap-dependent result или uncaught thrown
  value (object, array либо function) при выходе
  из interpreter. Копия такого `Value` продолжает держать весь execution heap
  после уничтожения `ExecuteResult`.
- Heap strongly владеет callable payload function entry, а captured `Cell` хранит
  только function handle. Граф `Heap -> callable -> Cell -> handle` не имеет
  strong back-edge; weak registry и ручной closure-cycle cleanup не нужны.
  Последний escaped anchor освобождает arena, payloads, cells и module.
- Public inspection у anchored `Value` ограничена own properties:
  `get_own_property`, `has_own_property`, `array_length` и
  `array_has_element`. Nested object, прочитанный через этот API, получает тот же
  anchor.
- Ordinary object хранит insertion-ordered `vector` пар key/value и hash-index
  key -> slot для bounded-cost lookup. Initializers
  исполняются слева направо; повторный key заменяет value существующей записи.
  Property enumeration и descriptors API отсутствуют.
- Array хранит `vector<optional<Value>>`: `nullopt` является hole, а engaged
  `Value::undefined()` — явно записанным `undefined`. Оба читаются как
  `undefined`, но `array_has_element` различает их. Named properties хранятся
  отдельно в той же insertion-ordered property table.
- `length` синтезируется из размера elements. Запись по индексу за границей
  сначала безопасно увеличивает vector с holes. Запись в `length` не делает
  частичного resize и создаёт catchable `TypeError`.
- Canonical array index — точная decimal string без leading zero в диапазоне
  `0..4294967294`. Поэтому numeric `0` и string `"0"` адресуют один element, а
  `"01"`, `"-0"` и `"4294967295"` являются named properties.
- Настраиваемый `heap_allocation_limit` считает object header, named property,
  array slot или hole как allocation unit. Превышение возвращается из Heap как
  status и материализуется VM в catchable error без выхода C++ exception наружу.
  Error objects имеют отдельный bounded `emergency_error_object_limit`, чтобы
  fault самого основного heap limit можно было представить language value.
- Prototype traversal обнаруживает повторный handle и ограничен
  `maximum_prototype_depth`. Cycle/depth fault становится catchable `TypeError`;
  malformed internal handle завершается безопасной fatal invalid-bytecode
  границей. Language subset не предоставляет setter для `[[Prototype]]`.

## Functions, `[[Call]]`, `[[Construct]]` и `instanceof`

- `make_closure` создаёт одну function entry. Alias, named self-binding,
  recursion, captured/returned/thrown function и property receiver используют
  один handle. `typeof function` возвращает `"function"`, functions truthy,
  strict/loose function equality сравнивает handle identity.
- `FunctionFlavor` является metadata, а не выводом из имени или AST spelling:
  `ordinary_constructor` callable/constructable и получает writable own
  `prototype`; `class_constructor` constructable, но bare call отвергается;
  `method` callable, non-constructable, не получает own `prototype` и хранит
  nullable handle-only `[[HomeObject]]`; `script` не является function object.
  Отдельный `ConstructorKind` определяет receiver timing: ordinary constructor и
  class без `extends` — `base`, class с `extends` — `derived`, method/script —
  `none`. `CallableRef` остаётся internal payload той же entry, а не второй
  observable identity.
- Function own properties `name` и `length` намеренно отсутствуют в текущем
  subset; они не создаются с приблизительными attributes/values. Global
  `Function` и `Function.prototype.call/apply/bind` также отсутствуют.
- `[[Call]]` извлекает callable slot из function entry. Bare call передаёт
  `undefined`; member/element call сохраняет исходный base как receiver даже при
  inherited lookup. Bare call class constructor сначала вычисляет arguments
  слева направо, затем создаёт catchable `TypeError` и не запускает constructor
  body. Bare extracted method также получает `this=undefined`.
- `construct` получает уже вычисленные constructor и contiguous arguments и
  передаёт actual constructor как `newTarget`. Base construction читает
  `newTarget.prototype`, выбирает heap object либо `%Object.prototype%` fallback,
  создаёт receiver до defaults/body и запускает callable с initialized `this`.
  Object/array/function return заменяет receiver; primitive/null/undefined return
  оставляет receiver.
- Derived construction не создаёт receiver при входе. Frame хранит current
  function handle, explicit `newTarget`, `this_initialized=false`, `this_value`
  и construct completion policy. Defaults уже видят uninitialized `this`.
  `super(...)` получает parent из internal `constructor_parent`, вызывает его
  `[[Construct]]` с тем же `newTarget` и только успешным object result один раз
  инициализирует `this`. Throw из parent не меняет state; nested `finally`
  проходит общую completion machine.
- Derived object/array/function return заменяет initialized или uninitialized
  `this`. Implicit либо explicit `undefined` требует initialized `this` и
  возвращает его. Завершение без `super()` даёт `ReferenceError`, повторный
  успешный `super()` — `ReferenceError`, а non-undefined primitive/null return —
  `TypeError`. Ошибки catchable и используют span соответствующего `this`,
  `super(...)` или `return`.
- `new` с method target после evaluation arguments создаёт catchable `TypeError`.
  Base и derived class constructors используют разные normalization policies,
  выбранные только по verified `ConstructorKind`.
- Compiler вычисляет callee один раз и arguments один раз строго слева направо;
  runtime constructability check происходит после arguments. Member target у
  `new` потребляется как plain value и не передаёт base как `this`.
- `instanceof` вычисляет operands слева направо, требует callable/constructable
  RHS и object-valued `RHS.prototype`, затем для heap-reference LHS сравнивает
  handle с bounded internal prototype chain. Primitive LHS даёт false;
  non-callable RHS и primitive prototype создают catchable `TypeError`.
- Frame-level `newTarget` равен actual function у direct `new`, сохраняет identity
  через aliases и каждый уровень `super`, но равен `undefined` у bare/member call
  и в nested ordinary function. Parameter defaults видят тот же frame value.

## Class inheritance, evaluation и bindings

- Поддержаны class declarations, anonymous/named class expressions, optional
  runtime `extends`, explicit/default base и derived constructors, instance/static
  ordinary methods с identifier, string или numeric non-computed names.
  Heritage может быть identifier, member/call expression, `null` или generic
  instantiation текущего expression slice; type arguments erased. Ordinary
  constructable function допустима как superclass, inheritance может иметь
  несколько уровней. Duplicate ordinary methods разрешены (last wins),
  instance/static namespaces независимы. Второй constructor и static method с
  reserved name `prototype` получают stable diagnostic.
- Class declaration predeclares mutable lexical TDZ outer cell. Evaluation
  создаёт отдельную immutable inner class-name cell для declaration/named
  expression; heritage исполняется внутри этого private scope до initialization.
  Поэтому `class Self extends Self {}` получает catchable inner-name TDZ
  `ReferenceError`. Heritage captures outer variables и исполняется ровно один
  раз; последующий reassignment outer superclass variable не меняет internal
  parent handles.
- Порядок evaluation фиксирован: создать/активировать inner cell и оставить TDZ;
  вычислить heritage; проверить constructor/prototype parents; атомарно создать
  constructor/prototype graph; создать и установить methods в source order с
  HomeObject (`C.prototype` для constructor/instance method, `C` для static);
  initialize inner cell; только затем initialize outer declaration cell либо
  вернуть expression. Failed heritage/allocation/method installation не публикует
  partial class value.
- Для `D extends B`: `D.[[Prototype]] = B`,
  `D.prototype.[[Prototype]] = B.prototype`,
  `D.prototype.constructor = D`. Для `extends null` constructor остаётся на
  `%Function.prototype%`, initial prototype имеет null parent, но constructor kind
  остаётся derived; default forwarding поэтому получает catchable `TypeError`.
- Отсутствующий base constructor — verified synthetic bytecode
  `load_undefined r0; return_value r0`. Отсутствующий derived constructor —
  `super_construct_forward r0; return_value r0`; opcode использует original frame
  arguments без rest array. Оба имеют flavor `class_constructor`, соответствующий
  `ConstructorKind`, synthetic marker и exact class `SourceSpan`; text rewrite и
  host callback не используются.
- `make_class_constructor` может создать только base class function, а
  `make_derived_class_constructor` — только derived и принимает initialized
  superclass register. `make_method` сохраняет initialized HomeObject. Creation,
  super construction и super property operations имеют exceptional CFG edge; их
  destinations initialized только на normal edge. Malformed classifications,
  direct-child relation, HomeObject, argument layout/key provenance или canonical
  synthetic body отклоняются verifier до interpreter dispatch.

## References, keys и receiver calls

- Binder side table `BoundReferenceKind` различает `binding`, `property`,
  `super_constructor`, `super_property`, `new_target` и `unresolved_typeof`.
  Reference является compile-time metadata, а не особым runtime `Value`.
- Compiler `Reference` различает binding, static/computed ordinary property и
  static/computed super property.
  Для property он один раз вычисляет и сохраняет base и key registers; одна и та
  же reference затем используется read/modify/write, logical assignment или
  update. Invalid assignment target не доходит до bytecode.
- Dot property name и non-computed object-literal key не связываются как variable
  references. Shorthand связывает identifier, а computed key связывает своё
  expression.
- Primitive computed keys нормализуются `to_property_key`: string остаётся
  строкой, number/boolean/null/undefined получают стабильное primitive spelling.
  Object, array и function key потребовали бы `ToPrimitive`, поэтому создают
  `TypeError` вместо host stringification.
- Runtime string сохраняет исходное UTF-8/WTF-8 spelling, но string equality и
  property-table equality/hash определены по последовательности UTF-16 code
  units. Поэтому astral scalar и эквивалентный surrogate-pair spelling находят
  один own property; lone surrogate сохраняется как отдельный code unit.
- `call_with_receiver` использует проверяемый contiguous layout: `r[base]` —
  receiver, за ним идут `argument_count` arguments. Bare `call` создаёт frame с
  `this = undefined`; обычные functions и nested bare calls не наследуют чужой
  receiver. `load_this` читает receiver текущего frame.
- Super reference вычисляет receiver и computed key по одному разу. Lookup base
  всегда равен `current_function.[[HomeObject]].[[Prototype]]`, а receiver —
  сохранённый current `this`: instance method начинает с base prototype, static
  method — с base constructor. Поэтому `super.method()` передаёт instance/class
  receiver, но extracted method по-прежнему вызывается с `undefined`.
- Receiver-aware super Set ищет первый data property от super base, отвергает
  non-writable property и read-only array `length`, а при writable/missing
  descriptor создаёт либо обновляет own property receiver-а. Base constructor или
  base prototype непосредственно не изменяется. Accessors пока отсутствуют, но
  internal Get/Set API уже принимает explicit receiver.
- Lookup выполняет own storage, затем cycle/depth-bounded internal prototype
  traversal. Primitive boxing и host objects не имитируются; property access у
  любого non-object base,
  включая `null`/`undefined`, создаёт catchable `TypeError` с instruction span.
- `const` запрещает store в binding cell, но mutation объекта из этого cell
  использует property reference и разрешена.

## Errors, comparison и conversion boundary

- VM-created `ReferenceError` и `TypeError` являются ordinary object Values с
  own string properties `name`, `message`, `stack`. Interpreter отдельно хранит
  structured kind/source/stack metadata, а catch получает именно Error object.
- Rethrow узнаёт VM Error handle, сохраняет его identity и исходную structured
  metadata. Обычный language `throw` также переносит исходный `Value` без копии
  или string conversion; uncaught `RuntimeError::thrown_value` ссылается на тот
  же anchored value.
- Instruction limit, stack limit, исчерпание emergency Error reserve и invalid
  bytecode являются fatal VM failures. Обычный allocation-limit fault проходит
  language exception path и поэтому выполняет `catch`/`finally`.
- Object/array/function truthy; `typeof object`, `typeof array` и `typeof null`
  возвращают `"object"`, а `typeof function` — `"function"`. Strict equality
  objects, arrays и functions — identity. Loose
  equality двух reference values — identity; object с `null`/`undefined` даёт
  false.
- General object `ToPrimitive` не реализован. Arithmetic, string concatenation,
  relational comparison и loose equality с non-null primitive, которым нужна
  такая conversion, создают stable `TypeError`. Low-level runtime помечает эту
  границу `requires_object_to_primitive`; observable language code не получает
  C++ address или приблизительное `"[object Object]"`.

TDZ, scope activation, per-iteration environments, named-function self-binding
и completion/finally semantics сохраняют правила предыдущего slice. В частности,
`typeof` существующего uninitialized binding по-прежнему создаёт
`ReferenceError`, а hoisted block function с capture reactivated lexical binding
отклоняется одной lowering diagnostic на span declaration.

## Оставшиеся ограничения

- Нет произвольной prototype mutation, `__proto__` setter и
  `Object.create/getPrototypeOf/setPrototypeOf`; internal inheritance работает.
- Нет global `Object`/`Array`/`Function` constructors и prototype builtins, кроме
  внутреннего чтения array `length`.
- Нет fields и parameter properties, private elements, accessors, computed method
  definitions, decorators, static blocks, abstract/declare/export class forms и
  async/generator methods. Нет mixin/multiple-inheritance semantic feature.
- Нет modules, namespaces, async/await и generators. Нет Proxy, Symbol, public
  property descriptors API и object-literal methods.
- Нет `delete`, `in`, optional chaining, `Symbol.hasInstance`, bind/call/apply.
- Нет object/array spread, iterator semantics и записи в array `length`.
- Нет JIT и зависимости portable VM от Windows x64 machine backend.
- Нет внешнего JavaScript runtime и транспиляции TypeScript в JavaScript.
- Нет tracing GC: недостижимые slots не собираются внутри execution, allocation
  quota ограничивает arena, а вся arena освобождается вместе с последним anchor.

Следующий vertical slice — не новая class feature. Рекомендуемая цепочка:
heap-backed Promise records, per-execution FIFO job queue, explicit
suspended-frame/continuation handles, async function flavor, `await` с сохранением
registers/lexical cells/exception regions/pending finally и execution session
`start()/run_until_idle()`.

## Bytecode safety gate

Реализованная object/reference группа включает `new_object`, `new_array`,
`define_property`, `define_computed_property`, `define_array_element`,
`get_property`, `get_computed_property`, `set_property`,
`set_computed_property`, `get_super_property`,
`get_computed_super_property`, `set_super_property`,
`set_computed_super_property`, `to_property_key`, `load_this`,
`load_new_target`, `call_with_receiver`, `construct`, `super_construct`,
`super_construct_forward` и `instance_of`. Static keys находятся в string
constants и имеют отдельный operand kind `property_key_index`; computed
operations требуют проверенный
`property_key_register`, произведённый `to_property_key`; syntactic property
count служит bounded allocation-capacity hint. Literal lengths/element indices
имеют собственные проверяемые operand kinds. Каждая instruction несёт
`SourceSpan`.

Verifier ведёт для registers отдельный provenance-факт «нормализованный property
key»: `to_property_key` устанавливает его, `move` переносит, любая другая запись
сбрасывает, а CFG join оставляет только факт, истинный на всех incoming paths.
Каждый computed define/get/set обязан читать initialized register с этим фактом;
произвольную string/number загрузку нельзя выдать за готовый keyed operand.

Verifier отвергает неизвестные opcode, ненулевые unused operands, неверные
register/local/capture/constant/function/key indices, malformed allocation counts,
receiver layout, argument ranges и чтение неинициализированных registers. Для
class image он отдельно проверяет raw `FunctionFlavor`/`ConstructorKind`, их
compatibility, base/derived make pairing, direct-child relation, initialized
superclass и explicit super receiver, normalized computed key, допустимый
super/new-target context и обе canonical synthetic bodies. Отсутствие `super()`
на derived path намеренно остаётся dynamic `ReferenceError`, а не verifier proof.

Для function/prototype/object/array allocation, key conversion, prototype lookup,
get/set, calls, construct/super-construct и instanceof CFG
содержит exceptional edge к innermost catch/finally; definite initialization на
этом edge использует входное состояние instruction, а write destination считается
готовым только на normal path.

Exception regions по-прежнему проверяются до CFG analysis: интервалы обязаны
лежать в code, быть вложенными или непересекающимися, catch начинается с
`load_exception`, finally заканчивается `end_finally`, а обычный jump не может
обойти completion routing. Interpreter сначала проверяет входной image, затем
dispatch-ит только повторно проверенный immutable snapshot. `Module::dump()`
детерминированно показывает constants, literal key order, array element order,
receiver layout, `construct destination/constructor/argument_base/argument_count`,
`ConstructorKind`, superclass/super receiver, super operations, `load_new_target`,
`instance_of value/constructor` и spans, но формат намеренно остаётся внутренним
и не является persistent ABI.
