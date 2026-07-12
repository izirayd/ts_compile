# TSVM: технический проект прямого TypeScript runtime

Статус: Draft 0.2; portable vertical slice реализован  
Дата: 2026-07-11  
Начальная платформа: Windows x64  
Текущая низкоуровневая основа: `tsc_machine`

## 1. Назначение

TSVM — runtime для прямого исполнения TypeScript без генерации и последующего
исполнения JavaScript. Исходный `.ts`-код разбирается собственным frontend,
преобразуется во внутренний bytecode/IR и исполняется интерпретатором либо
компилируется JIT непосредственно в машинный код.

Целевая схема:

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

Промежуточного `.js`, JavaScript bytecode или внешнего JavaScript-движка в
runtime pipeline нет. Совпадающая с ECMAScript семантика реализуется напрямую
операциями bytecode и runtime helpers.

Основной принцип производительности:

> Динамические возможности всегда корректны, но платят полную цену только
> реально динамические пути. Стабильные типы и формы объектов специализируются
> JIT-компилятором и выполняются как unboxed машинные операции.

## 2. Цели

Проект должен:

- исполнять TypeScript напрямую, сохраняя `any`, type assertions и динамические
  объекты;
- обеспечивать точную runtime-семантику `number`, строк, объектов, массивов,
  функций, исключений и модулей;
- быстро запускать холодный код через bytecode interpreter;
- специализировать горячий `any` по наблюдаемым типам без изменения результата;
- поддерживать deoptimization при нарушении предположений JIT;
- поддерживать `async`/`await`, Promise-compatible microtasks и неблокирующий I/O;
- использовать несколько CPU-ядер через isolates/actors и общий scheduler;
- предоставлять явно ограниченную shared memory с атомарными операциями;
- сохранять W^X: страницы кода никогда не должны одновременно быть writable и
  executable;
- предоставлять embedding API для C++ и диагностические привязки к исходному
  TypeScript;
- начинать с Windows x64, не связывая frontend и runtime с конкретным backend.

## 3. Не-цели первой версии

В первую production-версию не входят:

- исполнение JavaScript source как отдельного входного формата;
- общий изменяемый object heap между несколькими isolates;
- JIT-компиляция во время разбора исходника;
- нативный persistent code cache с абсолютными адресами;
- ARM64 и другие ОС до стабилизации backend ABI;
- совместный проход C++ exceptions через JIT frames;
- sandbox для недоверенного кода в одном процессе;
- гарантированная статическая скорость для любого мегаморфного `any`.

`eval`, `with`, `Proxy`, legacy decorators, namespaces и редкие исторические
конструкции TypeScript должны иметь отдельные compatibility decisions. Их
наличие не должно блокировать вертикальный срез ядра.

## 4. Семантический контракт

### 4.1 Прямой TypeScript, а не транспиляция

Frontend обязан разбирать синтаксис TypeScript и сразу выполнять semantic
lowering. Конструкции, существующие только во время компиляции, не создают
runtime-объектов:

- interfaces и type aliases;
- generic constraints;
- `keyof`, conditional и mapped types;
- type annotations;
- type assertions.

Конструкции с runtime-эффектом — классы, enums, parameter properties,
decorators выбранного стандарта, async functions и modules — lowering-уются во
внутренние операции TSVM, а не в JavaScript source.

Официальные инструменты TypeScript и существующий JavaScript runtime могут
использоваться как oracle в differential tests, но не являются runtime
зависимостями TSVM.

### 4.2 Доверие к типам

TypeScript type checker полезен для ранней специализации, но его вывод нельзя
безусловно считать runtime-гарантией на границах `any`, FFI, десериализации,
dynamic import и type assertion.

Каждый факт о типе имеет один из трёх уровней:

| Уровень | Источник | Использование |
|---|---|---|
| Proven | локальный data flow без динамической границы | машинная операция без guard |
| Guarded | annotation или межпроцедурное предположение | специализация с runtime guard |
| Observed | feedback конкретного call/property site | версия JIT с guard и deopt |

Type assertion не выполняет преобразование значения. Например, `value as
number` не равнозначно `Number(value)`. Оптимизатор может использовать assertion
только как Guarded evidence.

### 4.3 `any`

`any` означает отсутствие статического ограничения, а не отдельный runtime
тип. Значение `any` хранится в обычном `Value` и может содержать primitive,
heap reference или callable.

Операция над `any` должна иметь:

1. универсальную семантическую реализацию;
2. один или несколько специализированных fast paths;
3. guards предположений;
4. путь восстановления через generic stub либо deoptimization.

Нельзя удалять проверку только потому, что source annotation содержит
конкретный тип, если значение могло пройти через динамическую границу.

### 4.4 Числа и преобразования

`number` имеет семантику IEEE-754 binary64, включая `NaN`, `Infinity`, `-0` и
правила округления. Внутренний `Int32` является оптимизацией представления, а не
новым видимым типом.

Для `+` должны различаться как минимум:

- Int32 + Int32 с проверкой overflow;
- Number + Number;
- String concatenation после ToPrimitive;
- BigInt + BigInt;
- смешение BigInt и Number с исключением;
- полный generic path с пользовательскими conversion hooks.

`===`, `==`, `Object.is` и relational comparison являются разными bytecode
операциями или разными runtime helpers.

## 5. Компоненты системы

| Компонент | Ответственность |
|---|---|
| Frontend | source text, parser, binder, lowering, diagnostics; checker развивается отдельно |
| Module loader | граф модулей, live bindings, dynamic import, cache |
| Bytecode compiler | register allocation bytecode-регистров, constants, handlers |
| Interpreter | холодное исполнение, profiling, точка fallback/deopt |
| Runtime | Value semantics, objects, strings, calls, exceptions, built-ins |
| Heap/GC | allocation, roots, barriers, collection, weak references |
| Baseline JIT | быстрый bytecode-to-x64 lowering |
| Optimizing JIT | SSA, specialization, inlining, guards, OSR, deopt |
| Code heap | W^X publication, metadata, reclamation, entry cells |
| Scheduler | isolates, tasks, microtasks, timers, I/O completion |
| Host layer | filesystem/network capabilities, IOCP, embedding API |

Предлагаемое разбиение исходников:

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

Frontend выполняет:

1. UTF source decoding и сохранение byte/line offsets.
2. Lexing и parsing с error recovery.
3. Построение immutable syntax tree.
4. Binding lexical scopes, symbols, slots, captures и labels.
5. Semantic lowering TypeScript-конструкций по executable whitelist.
6. Опциональный полный type checking и формирование TypeEvidence в будущей итерации.
7. Построение control flow непосредственно при выпуске bytecode.
8. Выпуск verified register bytecode и source metadata.

Parser, binder, lowering и checker не должны зависеть от x64 или GC. Syntax tree может
освобождаться после получения bytecode и диагностической информации.

В реализованном portable binder static scope descriptor имеет owning `NodeId` и
`ScopeActivation` (`frame_entry`, `block_entry`, `loop_entry`, `catch_entry`).
`BindingInitialization` различает `var`/`let`/`const`, parameters, hoisted
functions, named-function self и catch parameters. `let`/`const` объявляются до
обхода references, но runtime cell остаётся uninitialized: это позволяет
правильно связать `let x = x` и `typeof x`, оставляя TDZ проверкой runtime.

Classic `for` scope хранит точный список per-iteration symbols. Named function
expression вставляет private function-name scope между lexical parent и
parameter scope; catch parameter получает отдельный catch scope. Эти metadata
не являются x64 ABI и одинаково используются portable bytecode compiler и
interpreter.

### 6.2 Module semantics

Модуль имеет стабильный `ModuleId` и проходит состояния:

`Parsed -> Linked -> Instantiated -> Evaluating -> Evaluated/Failed`.

Live bindings представлены ячейками, а не копиями значений. Cyclic imports
разрешаются на этапе linking. Top-level await переводит evaluation модуля в
асинхронное состояние.

Первый cache должен хранить platform-independent bytecode:

~~~text
cache key =
  source hash
  + compiler version
  + language options
  + bytecode format version
  + semantic feature flags
~~~

Нативный код первоначально не персистится.
Persistent bytecode image хранит сериализуемые literal descriptors, а не
процессные HeapRefs. При instantiation модуля они превращаются в per-isolate
traced constant values.

### 6.3 Закрытый и открытый мир

Для локальной функции без dynamic import и FFI checker может доказать типы
аргументов по всем call sites. Экспортируемые функции, virtual calls и значения,
прошедшие через `any`, считаются открытой границей и требуют entry guards.

Изменение module graph или host binding инвалидирует зависимый optimized code
через dependency tokens.

## 7. Runtime Value

### 7.1 Представление

Portable vertical slice использует явный `std::variant`: отдельные tags для
`undefined` и `null`, `bool`, IEEE-754 `double`, owned UTF-8/WTF-8 string,
и `ObjectHandle` для ordinary object/array/function. Handle имеет
платформенно-независимую форму
`{heap_id, index, kind}` и не содержит C++ pointer. Это переносимое представление
не является 64-bit runtime ABI и не просачивается в bytecode: constant pool
содержит только descriptors `number|string`, в том числе static property keys.
Truthiness, nullish checks, primitive conversions и equality централизованы в
`tsc_runtime`.

Строка хранит исходное UTF-8/WTF-8 spelling, но observable equality, relational
порядок и hash для own-property index работают по декодированной
последовательности UTF-16 code units. Поэтому UTF-8 astral scalar и WTF-8
surrogate-pair spelling равны и попадают в один hash bucket; lone surrogate
сохраняется как самостоятельный code unit.

Heap storage хранит stripped Values без strong lifetime anchor. Для
object/array/function Value anchor добавляется только к result/uncaught value,
вышедшему из execution, и удерживает arena целиком;
поэтому internal object-to-object edges не создают `shared_ptr` cycles. Следующее
описание после portable arena фиксирует целевую оптимизированную форму с shapes и
tracing GC.

Opaque `CallableRef` существует только как internal slot function heap entry и
никогда не является `Value` либо второй identity. Object/array/function truthy;
`typeof` object/array возвращает `"object"`, `typeof function` — `"function"`;
equality reference values сравнивает единый identity handle. General
`ToPrimitive` намеренно отсутствует:
interpreter проверяет `requires_object_to_primitive` и создаёт catchable
`TypeError` для arithmetic, concatenation, relational/loose comparison boundary.
`to_string` объекта не выдаёт C++ address или host spelling.

На Windows x64 базовый `Value` занимает 64 бита. Рекомендуемое начальное
представление — NaN-boxing с канонизацией NaN:

- обычные незарезервированные bit patterns представляют binary64;
- зарезервированное quiet-NaN пространство содержит tag и payload;
- Int32 хранится inline;
- undefined, null и boolean используют immediate tags;
- heap values используют проверяемый HeapRef;
- BigInt, Symbol и сложные строки являются heap objects.

Точное распределение битов является внутренним ABI и фиксируется отдельным
`value_layout.hpp` с compile-time tests.

HeapRef нельзя строить усечением произвольного C++ pointer. Допустимы два
безопасных варианта:

- зарезервированный heap cage и compressed offset;
- доказанно помещающийся canonical pointer с runtime validation.

До выбора стабильного layout debug build должен иметь альтернативный
расширенный tagged representation, используемый для cross-check.

### 7.2 Инварианты

- Любой `Value` имеет ровно одну валидную интерпретацию.
- Все NaN, выходящие из floating-point операций, канонизируются перед boxing.
- `-0` всегда хранится как binary64 и никогда не сворачивается в inline Int32
  zero.
- Unboxed references в JIT registers и stack slots описываются stack map.
- C++ host code удерживает heap values только через `Handle` или
  `PersistentHandle`.
- Необработанный pointer не переживает safepoint.
- Представление не наблюдается пользовательским TypeScript-кодом.

### 7.3 Основные структуры

Упрощённо:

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

Layout hot objects должен проверяться `static_assert` и benchmark-ами cache
locality.

## 8. Objects, shapes, arrays и strings

### 8.1 Portable arena

Реализованный interpreter создаёт отдельный `Heap` на execution. Arena не
переиспользует slots, поэтому `ObjectHandle {heap_id,index,kind}` стабилен. Один
allocation unit соответствует object header, named property, array slot или hole;
limit настраивается через `InterpreterOptions`. Heap helpers возвращают status,
а не допускают partial mutation при превышении limit.

Три intrinsic roots создаются в отдельном fixed bootstrap reserve и не входят в
main allocation quota: `%Object.prototype%` имеет null `[[Prototype]]`, а
`%Array.prototype%` и `%Function.prototype%` указывают на Object prototype.
Каждая ordinary heap entry имеет `kind`, nullable handle-only `[[Prototype]]`,
named property table, array elements либо opaque callable slot. Error objects
также наследуют Object prototype. Traversal обнаруживает cycles и ограничен
`InterpreterOptions::maximum_prototype_depth`.

Ordinary object использует insertion-ordered vector own properties и hash-index
key -> slot. Duplicate key
заменяет value существующей записи после left-to-right evaluation. Array хранит
`vector<optional<Value>>`: `nullopt` — hole, engaged `undefined` — записанный
element. Named properties находятся отдельно; `length` синтезируется из vector и
read-only. Exact canonical decimal indices `0..2^32-2` разделяют elements и named
properties.

Returned object/array/function предоставляет embedding own-only inspection и
передаёт свой anchor nested values. Language property Get выполняет own lookup,
затем bounded prototype traversal. `DefineOwnDataProperty` служит literal/class
initialization; ordinary `Set` обновляет writable own data property, отвергает
non-writable own/inherited data property и создаёт own property receiver-а при
inherited writable data property. `length` array остаётся read-only. Descriptors,
accessors, arbitrary prototype mutation и builtins здесь не моделируются.
Отдельный bounded emergency reserve создаёт Error object даже после исчерпания
основного allocation budget.

Function entry strongly владеет opaque callable payload. Captured `Cell`, named
self-binding, properties и prototype/constructor cycles содержат только handles,
поэтому граф `Heap -> callable -> Cell -> handle` не имеет `shared_ptr` back-edge.
Weak registry и ручной cleanup captures отсутствуют. Escaped
object/array/function удерживает arena anchor; tracing collection отдельных
недостижимых slots в Stage 1 отсутствует.

Ordinary function allocation является атомарной 4-unit транзакцией: function
entry, initial prototype object, writable `F.prototype` и writable
`F.prototype.constructor === F`. Function internal prototype равен Function
prototype, initial `F.prototype` наследует Object prototype. Замена property
влияет только на будущие instances.

Class не создаёт отдельную observable identity: constructor является той же
unified heap-backed function entry. Две explicit классификации решают разные
задачи и присутствуют в binder, bytecode и runtime metadata:

- `FunctionFlavor` задаёт форму object и call policy: `ordinary_constructor`,
  `class_constructor`, `method`, `script`;
- `ConstructorKind` задаёт receiver timing: ordinary function и class без
  `extends` — `base`, class с `extends` — `derived`, method/script — `none`.

Поведение не выводится из имени, AST spelling, наличия `super` или свойства
`prototype`. Ordinary function callable/constructable с writable own prototype;
class constructor constructable, но отвергает bare language call и имеет
non-writable own prototype; method callable, non-constructable, без initial
prototype allocation и с handle-only `[[HomeObject]]`. `CallableRef` остаётся
internal payload той же entry.

Base и derived class allocation — одна атомарная 4-unit транзакция: constructor
header, initial prototype header, non-writable own `C.prototype` и writable
`C.prototype.constructor === C`. Для base class parents равны
`%Function.prototype%` и `%Object.prototype%`. Для `D extends B` constructor
parent равен handle `B`, prototype parent — handle `B.prototype`; `extends null`
сохраняет `%Function.prototype%` у constructor и null у initial prototype, но kind
остаётся derived, поэтому default forwarding получает catchable `TypeError` при
попытке вызвать отсутствующий parent. Inheritance/HomeObject/property edges
содержат только handles и не требуют дополнительных units. Method header и
installation property
учитываются quota, но method не получает prototype object. Allocation fault
проходит language exception path, а outer class binding до полной publication не
получает value.

Legacy colon-form `{ __proto__: value }`/`{ "__proto__": value }` не
приближается обычным property store: lowering выдаёт одну stable diagnostic на
span property. Computed `{ ["__proto__"]: value }` и shorthand `{ __proto__ }`
являются ordinary own properties и не меняют prototype.

#### 8.1.1 Portable `[[Call]]`, `[[Construct]]` и `instanceof`

`make_closure` создаёт ordinary-constructor heap function entry и публикует только
её handle. `make_class_constructor` atomically создаёт base class graph,
`make_derived_class_constructor` принимает уже вычисленный superclass register и
создаёт derived graph; `make_method` создаёт method entry, проверяемо принимает
initialized HomeObject register и не может быть заменён `make_closure`. Call
проверяет entry/callable slot и создаёт frame; bare call использует
`this=undefined`, receiver call сохраняет исходный base даже если method найден
на prototype.

Bare call ordinary function разрешён. Bare call class constructor оценивает callee
и arguments ровно один раз слева направо, затем выдаёт catchable `TypeError` на
span call expression и не исполняет body. `new method(...)` аналогично сначала
вычисляет arguments, затем выдаёт `TypeError` на span new expression. Extracted
method остаётся callable с `this=undefined`; receiver call передаёт base.

Compiler выпускает `construct destination, constructor, argument_base,
argument_count`: callee вычисляется один раз, arguments — один раз слева направо,
после чего копируются в contiguous layout. Runtime check выполняется после
arguments. Direct `new F()` вызывает `Construct(F, args, newTarget=F)`; alias
сохраняет handle identity. Base constructor читает `newTarget.prototype`,
выбирает object handle либо Object prototype fallback, создаёт receiver до
defaults/body и вызывает body с initialized `this`. Object/array/function return
заменяет receiver, primitive/null/undefined return оставляет receiver.

Derived constructor создаёт frame без receiver: `this_initialized=false`, а
defaults уже видят uninitialized `this`. `load_this` до успешного `super()` даёт
catchable `ReferenceError`. `super_construct` берёт parent из internal
`constructor_parent` current function, не из lexical superclass variable и не из
`prototype.constructor`, и вызывает `Construct(parent, args, current newTarget)`.
Успешный object result один раз инициализирует `this`; throw не меняет state,
повторный successful super даёт `ReferenceError`. Многоуровневая цепочка сохраняет
один most-derived `newTarget`, поэтому receiver base constructor-а наследует
`Derived.prototype`.

Derived completion нормализуется отдельно. Object/array/function return заменяет
initialized или uninitialized `this`; implicit/explicit `undefined` требует
initialized `this` и возвращает его; non-undefined primitive/null даёт
`TypeError`. Missing super поэтому является dynamic language `ReferenceError`, а
не статически запрещённым bytecode path. Return/throw/break/continue и nested
finally используют общую completion machine, не теряя `this`/`newTarget` state.

Каждый call frame хранит current function handle и explicit `newTarget` Value.
Bare/member call и nested ordinary function получают `undefined`; parameter
defaults видят frame value. `load_new_target` запрещён только в script image.
Изменение writable `C.prototype.constructor` не меняет ни `[[Construct]]`, ни
`super()`, ни `instanceof`; assignment `C.prototype = value` отклоняется как
запись non-writable property.

Super property использует реальный HomeObject: lookup base равен
`HomeObject.[[Prototype]]`, receiver — current `this`. Для instance method
HomeObject равен `D.prototype`, для static — `D`; constructor использует
`D.prototype`. Get/Set opcodes принимают explicit saved receiver, computed key
нормализуется один раз. Receiver-aware Set проверяет первый descriptor на base
chain, отвергает non-writable property/array length и определяет own property на
receiver, не меняя `B` или `B.prototype`. API уже готов к будущим accessors, хотя
сам accessor syntax пока unsupported.

`instance_of destination, value, constructor` реализует упрощённый ECMAScript
boundary без `Symbol.hasInstance`: RHS должен быть callable/constructable, его
`prototype` — heap reference; primitive LHS даёт false, а heap LHS проходит
cycle/depth-safe chain с identity comparison handles. Ошибки non-callable RHS,
primitive prototype и traversal limit материализуются как catchable `TypeError`.

Construct/super/property operations имеют полный `SourceSpan` и exceptional CFG
edge. Verifier отдельно проверяет constructor/value/destination roles,
contiguous construct range и
overflow; `make_closure`, обе class creation operations, `make_method`,
`super_construct`, super Get/Set и `load_this` также potentially throwing.
Exceptional successor получает incoming register state, поэтому destination
class/method/super result считается initialized только на normal edge.

#### 8.1.2 Heritage evaluation и lexical publication

Class declaration predeclares mutable lexical TDZ outer cell. Class body получает
другую immutable inner name cell для declaration и named expression; она видима
constructor/method closures, но не outer scope. Последующий assignment outer name
разрешён и не меняет self identity methods. Anonymous class expression inner cell
не создаёт.

Evaluation имеет единственный порядок: создать/активировать inner cell и оставить
его в TDZ; вычислить runtime heritage expression ровно один раз внутри private
name scope; проверить superclass и inherited `prototype`; атомарно создать base
или derived constructor/prototype graph; создать и define instance/static methods
в source order; initialize inner cell значением C; только затем initialize outer
declaration cell или вернуть value expression. Поэтому
`class Self extends Self {}` получает inner-name `ReferenceError`, а fault heritage,
allocation или method installation не публикует partial class value.

Heritage принимает expression текущего runtime slice: identifier, member/call,
`null` и generic instantiation. Type arguments erased без runtime references,
`implements` также type-only. Constructable ordinary function является допустимым
parent. Для non-null superclass требуется constructable function текущего heap и
object/array/function/null `prototype`. Static lookup идёт через constructor edge,
instance lookup — через prototype edge. Reassignment исходной outer variable
после evaluation не меняет сохранённый handle graph.

Отсутствующий base constructor — synthetic function metadata flavor
`class_constructor`, kind `base`, exact class span и canonical verified body:

~~~text
load_undefined r0
return_value r0
~~~

Отсутствующий derived constructor имеет kind `derived` и canonical forwarding,
который читает original argument vector frame без rest array:

~~~text
super_construct_forward r0
return_value r0
~~~

Это bytecode, не textual rewrite и не host callback. Verifier требует exact
body/metadata, direct-child target relation, valid
`FunctionFlavor`/`ConstructorKind`, initialized/in-range superclass/HomeObject/
receiver/key registers и resource limits; повреждённый image отклоняется до
dispatch. Он не пытается доказать, что каждый derived path вызывает `super()`:
это проверяет dynamic this state.

`Module::dump()` остаётся deterministic internal test format и показывает flavor,
constructor kind, superclass, HomeObject, super operations и `load_new_target`.
Например semantic sequence для derived class имеет следующий смысл (точные
register/constant indices принадлежат compiler):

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

### 8.2 Shapes (целевая GC-модель)

Shape является immutable описанием layout объекта:

- ordered property descriptors;
- offsets inline/out-of-line storage;
- prototype identity;
- attributes accessors;
- transition table;
- version/epoch для invalidation.

Добавление обычного свойства переводит объект по shape transition. Частое
удаление, нестабильные descriptors или большое число свойств переводят объект в
dictionary mode.

Изменение prototype либо descriptor увеличивает соответствующий epoch и
инвалидирует optimized code, который зависел от старой цепочки.

### 8.3 Inline caches

Каждый dynamic site имеет `FeedbackSlot`:

~~~text
Uninitialized
    -> Monomorphic(shape/type)
    -> Polymorphic(up to N entries)
    -> Megamorphic(global lookup cache)
~~~

Monomorphic property load выполняет:

1. guard HeapRef;
2. guard ShapeId;
3. direct load по известному offset;
4. optional result-type guard только если этого требует последующий код.

IC data хранится в RW metadata, а executable pages остаются RX. Обновление IC не
требует переписывания опубликованного машинного кода.

### 8.4 Оптимизированные arrays

Минимальный набор element kinds:

- PackedInt32;
- PackedDouble;
- PackedValue;
- HoleyInt32;
- HoleyDouble;
- HoleyValue;
- Dictionary.

Переход element kind монотонен в сторону более общего представления. Запись
HeapRef в старое поколение выполняет write barrier.

Bounds check удаляется только при доказательстве диапазона или под guard,
связанным с deopt point.

### 8.5 Strings

Наблюдаемая индексация строк соответствует UTF-16 code units. MVP использует
flat UTF-16 и interned strings. Далее допускаются Latin-1 storage, slices и
ropes, если flattening и indexing сохраняют семантику.

String interning не должен удерживать недостижимые строки навсегда: таблица
использует weak references либо отдельную политику lifetime для symbols/module
names.

## 9. Bytecode и interpreter

### 9.1 Формат

Выбирается register-based bytecode. Bytecode function содержит:

- число virtual registers и arguments;
- constant pool;
- instruction stream;
- exception handler table;
- source position table;
- scope/debug table;
- FeedbackVector layout;
- loop headers и OSR metadata;
- flags async/generator/strict/module.

Реализованный Stage 1 image использует четыре фиксированных `uint32` operands,
per-function constant pool, `local_count`, `parameter_slots`, named-function
`self_slot`, transitive capture descriptors, parent function, `FunctionFlavor`,
independent `ConstructorKind`, synthetic-default-constructor marker и `SourceSpan`
у каждой instruction.
`LocalDescriptor` сохраняет имя и kind
`var/let/const/function/parameter/self/catch/class/class-self`. `dump()` — детерминированный
тестовый формат, а не persistent bytecode ABI. Static property keys адресуются
как проверенные string constant indices; runtime object handles в image
отсутствуют.

`ExceptionRegion` содержит half-open try interval, optional catch interval,
optional finally interval и исходный span. Try interval включает normal leave,
finally защищает try и catch, но не собственное тело. Regions могут быть
вложенными; частично пересекающиеся regions недопустимы.

Базовые инструкции:

| Группа | Примеры |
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

Instructions не содержат raw pointers. Все ссылки идут через indexes в constant
pool, module cells или metadata tables.

### 9.2 Verifier

Перед исполнением verifier проверяет:

- границы registers/constants/feedback slots;
- targets переходов только на instruction boundaries;
- корректность handler regions;
- definite initialization registers;
- согласованность async suspension points;
- допустимость privileged runtime opcodes;
- лимиты размера и глубины.

Для class image gate дополнительно проверяет raw enums `FunctionFlavor` и
`ConstructorKind`, compatibility matrix, pairing base/derived creation opcode с
target metadata, direct-child parent relation, initialized superclass/HomeObject/
super receiver, normalized computed key, super/new-target context, explicit super
argument range и обе canonical default-constructor bodies. `make_method` не может
создать ordinary function, `make_closure` — method/class constructor,
`super_construct` допустим только в derived class constructor, а forwarding —
только в synthetic derived default.

Stage 1 verifier уже проверяет raw opcode range, точную форму и нулевые unused
operands, register/local/capture/constant/function bounds, local kind для lexical
activation/initialization, direct-parent closure creation, capture sources,
property-key constants, literal property/array counts и indices, overflow-safe
call arguments, receiver layout, source spans, jumps и отсутствие fallthrough.
Для lexical cells дополнительно проверяются статически очевидные double initialize
и clone-before-initialize; динамически зависящий TDZ остаётся runtime check.

Exception regions проверяются до исполнения: границы и порядок intervals,
nesting без crossings, уникальные handler entries, обязательные
`load_exception`/`end_finally` и запрет обычных jumps через handler/protected
boundaries. CFG включает exceptional edges потенциально бросающих instructions,
return/break/continue edges через finally и все возможные resume edges
`end_finally`. Reachability, terminal paths и definite register initialization
считаются на этом расширенном CFG. Interpreter повторяет verification перед
каждым запуском. Allocation, key conversion, property get/set, receiver calls и
object-coercing arithmetic/comparison входят в throwing set. На exceptional edge
распространяется входное register state: destination throwing instruction
инициализируется только на normal edge.

Computed property operands имеют отдельный `property_key_register` kind и
dataflow provenance. Только normal result `to_property_key` устанавливает этот
факт; `move` переносит его, остальные записи сбрасывают, CFG join пересекает
incoming facts. Поэтому каждый define/get/set computed key доказанно читает
initialized, уже нормализованную строку, в том числе после branches и exceptional
edges.

JIT принимает только verified bytecode.

### 9.3 Interpreter

Interpreter является эталонной runtime реализацией и точкой fallback. Его
главная задача — корректность и быстрый startup, а не максимальная steady-state
скорость.

`InterpreterFrame` содержит current function handle, pc, registers, lexical
environment, explicit `newTarget`, `this` value + initialization state, construct
completion policy, original argument vector, caller destination и текущий handler
state. Heap handles в registers разрешаются только execution heap-ом; frame и
pending super continuation не хранят raw pointer на reallocate-able stack element.
Tracing GC в portable slice отсутствует.

Stage 1 реализует explicit frame с function/ip/registers/local cells/captures.
`Cell` хранит `Value`, `initialized` и mutability. `activate_lexical` создаёт
fresh uninitialized cell при block/loop/catch entry, declaration выполняет
`initialize_local`, а checked loads/stores создают TDZ `ReferenceError`.
Parameters сначала переводятся в uninitialized staging state, затем raw argument
value/default обрабатывается и binding инициализируется слева направо; defaults
не могут читать себя или более поздний parameter до initialization.
`clone_lexical` после initializer до первого test и затем перед каждым update
classic `for` копирует cell в новую iteration activation; ранее созданная closure
продолжает владеть старой cell.

Compiler не материализует reference как `Value`. Binder различает
`binding/property/super_constructor/super_property/new_target/unresolved_typeof`,
а bytecode compiler строит временный `Reference` вида binding, ordinary или super
static/computed property. Base/receiver и computed key вычисляются один раз и
сохраняются в registers для read/modify/write, update и call. `to_property_key`
принимает только primitive key boundary; object/function keys не проходят
приблизительную host conversion.

Member/element call сначала получает callee из той же reference, затем упаковывает
contiguous layout `receiver, arguments...` для `call_with_receiver`. Verifier
проверяет весь диапазон и definite initialization. Bare call передаёт
`undefined`; nested functions не наследуют receiver caller-а. Array literals
создают заранее известную holey length и определяют только присутствующие
elements, поэтому hole отличается от explicit `undefined`.

Control flow не кодируется special runtime values. `CompletionKind` различает
normal, return, throw, break и continue; frame хранит stack `PendingFinally`.
При выходе из protected interval pending completion сохраняется, выполняется
innermost finally, а `end_finally` возобновляет его. Abrupt completion из finally
сбрасывает заменённую запись, поэтому nested finally не теряют и не смешивают
completion kinds.

Общий instruction counter ограничивает всё call tree; отдельный quota ограничивает
heap allocation. Uncaught throw и runtime fault сохраняют source position и
TypeScript stack trace; `ReferenceError`/`TypeError` materialize ordinary Error
object, а их span указывает на checked operation. Interpreter не включает и не
вызывает x64 assembler.

На call sites и loop backedges обновляются saturating hot counters. Feedback
пишется в отдельный `FeedbackVector`, поэтому bytecode остаётся immutable и
может безопасно кэшироваться.

Generic semantic helpers общие для interpreter и JIT. Нельзя иметь две
расходящиеся реализации ToPrimitive, property lookup или Promise resolution.

## 10. Tiered JIT

### 10.1 Уровни

| Tier | Вход | Назначение |
|---|---|---|
| Interpreter | verified bytecode | минимальная latency, profiling, fallback |
| Baseline JIT | bytecode | быстрый машинный код, generic helpers, простые IC |
| Optimizing JIT | SSA IR + feedback | unboxing, inlining, specialization, LICM |

Переход в baseline инициируется invocation/backedge threshold. Optimizing tier
запускается только при достаточной стабильности feedback и ожидаемой окупаемости
компиляции.

Компиляция может выполняться background threads по immutable snapshot
bytecode/feedback. Публикация версии происходит только после validation
dependencies и полного seal кода.

Snapshot не содержит movable HeapRefs и не разрешает compiler thread
разыменовывать isolate heap. В нём допустимы type classes, ShapeId/epochs,
serializable literals, stable atom/function ids и rooted handle ids. Разрешение
CodeRoots и финальная повторная проверка dependencies выполняются owner-worker
isolate в safepoint перед публикацией EntryVersion.

### 10.2 Быстрый `any`

Для `AddAny dst, left, right` baseline path может быть:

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

Optimizing JIT при стабильном Number feedback строит:

~~~text
GuardNumber(left)  [deopt id 41]
GuardNumber(right) [deopt id 42]
l = UnboxF64(left)
r = UnboxF64(right)
sum = F64Add(l, r)
...
BoxF64 only when value escapes optimized region
~~~

Таким образом, `any` внутри monomorphic hot loop не требует boxing и повторных
tag checks на каждой операции. Guards остаются на границах специализации.

### 10.3 SSA IR

Optimizing IR имеет:

- basic blocks и phi nodes;
- value, effect и control dependencies;
- type lattice: Undefined, Null, Bool, Int32, Double, Number, String, BigInt,
  Object(ShapeSet), Callable и Any;
- explicit Guard, Convert, Box и Unbox nodes;
- calls с side-effect summaries;
- allocation nodes, допускающие escape analysis;
- FrameState у каждой потенциально deoptimizing операции.

Минимальные passes:

1. CFG simplification.
2. Constant folding с точной language semantics.
3. Type propagation.
4. Representation selection.
5. Guard elimination/dominance.
6. Inlining по budget.
7. Common subexpression elimination.
8. Bounds-check elimination.
9. Loop-invariant code motion.
10. Escape analysis и scalar replacement.
11. Linear-scan register allocation.
12. Code generation и metadata emission.

### 10.4 Deoptimization

Каждый guard имеет `DeoptId`. `DeoptTable` отображает native PC/DeoptId в:

- bytecode function и resume pc;
- значения virtual registers;
- locations в machine registers/stack/constants;
- recipes boxing и materialization;
- inline call stack;
- активный exception/async state.

Каждая запись содержит `ResumeKind`:

| Kind | Смысл |
|---|---|
| Before | видимый эффект ещё не произошёл; bytecode-операцию можно выполнить |
| After | эффект уже произошёл; продолжение начинается с successor |
| Exception | `pending_exception` уже установлен; запускается поиск handler |
| Continuation | многостадийный helper продолжает с сохранённого внутреннего state |

При guard failure runtime:

1. сохраняет GPR/XMM в `DeoptContext`;
2. по stack map публикует все machine-state roots до первой allocation;
3. восстанавливает неаллоцирующие Value recovery recipes;
4. материализует virtual objects;
5. восстанавливает один или несколько InterpreterFrame;
6. понижает confidence feedback;
7. продолжает согласно `ResumeKind`.

Deopt не является исключением и не должен быть видим программе.
Call, store, ToPrimitive и другая операция с наблюдаемым эффектом никогда не
повторяется после того, как эффект уже произошёл.

### 10.5 OSR

`LoopHeader` хранит OSR counter и карту interpreter registers в ожидаемые
representations optimized loop. Вход разрешён только после guards. При failure
исполнение остаётся в текущем tier.

Выход из optimized loop использует обычный deopt metadata. OSR запрещён в
участках без полной FrameState.

### 10.6 Invalidation

Optimized `CodeObject` хранит dependency tokens:

- shape/prototype epoch;
- module cell version;
- builtin identity/version;
- callee entry generation;
- runtime feature flags.

Semantic dependency change сначала помечает версию invalid, затем атомарно
переключает stable entry на baseline. Активные frames удерживают байты от
reclamation и обязаны выйти через deopt protocol. Обычный tier replacement без
изменения семантики может сразу пометить старую версию retired и разрешить
активным frames закончить её.

Lifetime retirement и semantic invalidation — разные операции. Если изменение
prototype/module/builtin делает предположение активного frame неверным, такой
frame не имеет права просто завершить старый код. Потенциально reentrant runtime
calls и safepoints проверяют invalidation epoch и выполняют deopt. Между такими
точками операция либо защищена локальным guard, либо compiler должен доказать,
что зависимость не может измениться. Новые вызовы после invalidation входят в
baseline/generic entry.

## 11. Calling convention и code metadata

### 11.1 Generic entry ABI

Первый ABI должен быть простым и проверяемым:

~~~cpp
RawValue JitEntry(
    ThreadState* thread,
    RawValue callee,
    RawValue this_value,
    const RawValue* argv,
    std::uint32_t argc) noexcept;
~~~

На границе host/JIT используется Win64 ABI. Внутри optimized code разрешён
собственный fast-call ABI с unboxed arguments, но каждая такая версия имеет
generic entry trampoline с guards.

До первого safepoint trampoline регистрирует `callee`, `this_value` и диапазон
`argv` как roots либо копирует их в полностью инициализированный VM frame.
`argv` не может ссылаться на неописанную область native stack.

Runtime helpers не бросают C++ exceptions через JIT frames. Ошибка записывается
в `ThreadState::pending_exception`, а helper возвращает отдельный tagged status
или переходит по явному control edge; language `RawValue` не используется как
exception sentinel.

### 11.2 Stable entry

Каждая callable function имеет неподвижную `EntryCell`, которая публикует target
и generation как одну immutable версию:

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

Calls идут через entry cell либо immutable trampoline. Tier-up публикует новый
`EntryVersion*` release-store, а caller читает acquire-load. Target и generation
никогда не наблюдаются из разных версий.

Caller входит в thread-local code-read epoch/hazard до загрузки `current` и
остаётся в нём до регистрации callee frame либо возврата. Это закрывает окно, в
котором target уже загружен, но return address/frame ещё не виден reclaimer-у.
Для доказанно стабильных direct calls optimizing JIT регистрирует dependency и
удерживает code-lifetime edge на callee; MVP использует только stable entries.

Это дешевле `atomic<shared_ptr>` на каждом вызове. Lifetime кода обеспечивается
epoch/safepoint reclamation.

### 11.3 CodeObject

`CodeObject` содержит:

- RX code range;
- native constant pool без GC pointers;
- relocation records до публикации;
- entry offsets;
- safepoints и stack maps;
- PC-to-source map;
- exception/landing metadata;
- DeoptTable и FrameStates;
- dependency tokens;
- unwind metadata;
- список RW IC/entry cells;
- lifecycle state: Building, Published, Retired, Reclaimed;
- отдельный semantic-valid/invalidation epoch.

После Published байты и метаданные, читаемые signal/crash machinery, immutable.
GC-managed literals не встраиваются в RX code как raw pointers. Они находятся в
трассируемом RW `CodeRoots` sidecar, а машинный код обращается к ним через
стабильную indirection/index. Moving GC обновляет sidecar, не переписывая код.

## 12. Развитие текущей `tsc_machine`

Текущее состояние подтверждается непосредственно реализацией:

- [`CodeBuffer` и минимальный x64 assembler](../include/tsc/machine.hpp);
- [`ExecutableMemory`, W^X publication и cache flush](../src/machine.cpp);
- [`FunctionSlot` и concurrent lifetime tests](../tests/machine_tests.cpp);
- [явный список отсутствующих frontend/backend-возможностей](../README.md).

Сегодня pipeline начинается с ручных вызовов assembler из C++, а не с `.ts`.
`CodeArena` создаёт отдельную executable allocation для каждой версии, а
`FunctionSlot` выполняет atomic `shared_ptr` load на каждом вызове. Это
корректные PoC-механизмы, но не окончательные code heap и JIT dispatch.

### 12.1 Что сохраняется

Текущие компоненты полезны:

- `CodeBuffer` и little-endian emission;
- labels и rel32 fixups;
- `ExecutableMemory` с RW -> RX и `FlushInstructionCache`;
- RAII lifetime опубликованного кода;
- тесты page protection и concurrent version replacement;
- `raw()` как временный escape hatch для bring-up tests.

### 12.2 Что расширяется или заменяется

| Сейчас | Требуемое состояние |
|---|---|
| Несколько GPR register-register ops | memory addressing, shifts, bit ops, multiply/divide |
| Нет floating point | SSE2 scalar double, conversions, comparisons |
| Локальные rel32 labels | relocations, external symbols, RIP-relative pools, thunks |
| Ручной stack adjustment | frame builder, spills, Win64 shadow space/alignment |
| Нет unwind | unwind info и регистрация function tables |
| Один fresh allocation на версию | slab/chunk code heap и size classes |
| `FunctionSlot` с shared_ptr pin | EntryCell + epoch/safepoint reclamation |
| Immutable code без IC model | RX code + отдельные RW IC cells |
| Typed C++ function pointer | generic VM ABI и guarded fast-call ABI |

Минимальный x64 backend API должен добавить:

- `Mem{base,index,scale,disp}`;
- byte/word/dword/qword loads и stores;
- `lea`, `test`, shifts, `imul`, checked arithmetic primitives;
- `movsd/addsd/subsd/mulsd/divsd/ucomisd/cvtsi2sd/cvttsd2si`;
- indirect `call/jmp`;
- push/pop либо формальный prologue/epilogue builder;
- constant pools и relocation kinds;
- register sets и clobber descriptions;
- safepoint labels;
- unwind emission;
- CPU feature detection.

`raw()` не используется production compiler-ом: любое требуемое кодирование
получает типизированный assembler API и unit tests.

### 12.3 Code heap и W^X

MVP может продолжать публиковать один immutable allocation на `CodeObject`.
Production code heap использует page-aligned chunks, которые заполняются в RW,
после чего целиком и навсегда seal-ятся RX.

Patchable state находится в отдельных RW data pages. Самомодифицирующийся код и
RWX запрещены. Старые chunks освобождаются только после того, как ни один thread
не может иметь instruction pointer внутри них.

На Windows необходимо дополнительно учитывать CFG/CET policy и регистрировать
валидные indirect targets и unwind tables там, где это требуется конфигурацией
процесса.

## 13. Garbage collector

### 13.1 Модель heap

У каждого isolate собственный GC heap. MVP:

- bump-pointer nursery;
- stop-the-isolate minor copying collection;
- old generation mark-sweep;
- remembered set/card table;
- large object space;
- precise roots для interpreter и JIT;
- handle scopes для C++.

Production evolution:

- concurrent marking old generation;
- incremental marking с bounded slices;
- selective compaction;
- parallel sweeping;
- weak references и finalization;
- allocation sampling и heap snapshots.

При переходе к concurrent marking базовой схемой является SATB pre-write
barrier для старого поколения вместе с generational card post-write barrier.
Root snapshot начинается только через safepoint handshake owner-worker isolate.

### 13.2 Safepoints и roots

Safepoints находятся:

- перед/после runtime calls, способных выделять память;
- на loop backedges;
- в function prologues по interrupt budget;
- перед suspension/await;
- в explicit `CheckInterrupt`.

Stack map описывает для каждого safepoint:

- boxed Values;
- compressed/unboxed HeapRefs;
- spill slots;
- inline frames/materialization roots.

JIT code не может вызвать allocation helper без stack map.
Decoded raw и derived heap pointers не могут быть live через safepoint; адрес
после него повторно вычисляется из обновлённого HeapRef.

Полный root set isolate включает globals и module cells, interpreter/JIT frames,
handle chains, pending exception, task/microtask queues, Promise reactions,
async frames, scheduler-owned continuations и traced CodeRoots/IC sidecars.
Внешние inbox/IO records не содержат GC pointers.

### 13.3 Write barriers

Store HeapRef выполняет:

- generational barrier old -> young;
- incremental marking barrier при активной marking phase;
- shape/element-kind transition до публикации нового значения;
- release semantics только для явно shared runtime cells.

Обычные объекты isolate не требуют atomic fields, поскольку одновременно имеют
не более одного mutator thread.

## 14. Многопоточность

### 14.1 Isolate model

Основная единица параллелизма — `Isolate`:

- собственный heap и GC;
- globals/module instances;
- FeedbackVectors и JIT dependencies;
- microtask queue;
- pending exceptions и async frames;
- один mutator thread в каждый момент времени.

Isolate может мигрировать между worker threads только на scheduler boundary, где
на OS stack исходного worker нет C++/JIT frames этого isolate. Внутренний
safepoint сам по себе недостаточен. Досрочная миграция требует deopt и
материализации переносимой interpreter continuation.

Общий work-stealing pool запускает runnable isolates/tasks. Два worker-а никогда
не исполняют один isolate одновременно.

Планировщик использует явные состояния:

~~~text
Idle -> Queued -> Running -> Queued/Idle
                         \-> Stopping -> Terminated
~~~

Переход `Running -> Idle` обязан после CAS повторно проверить external inbox:
иначе событие, опубликованное между последней проверкой очереди и переходом в
Idle, может потерять wakeup. Внешний поток имеет право менять только inbox и
run-state token; прямой доступ к heap запрещён.

Очереди и поздние I/O completions адресуют isolate через
`IsolateToken{id,generation}` либо strong runtime pin. После termination старый
token не может выбрать новый isolate с тем же числовым id.

### 14.2 Actors и channels

Параллельная работа создаётся host/library API без нового синтаксиса TypeScript:

~~~ts
const worker = await Isolate.spawn("./worker.ts", initData);
await worker.channel.send(message);
const result = await worker.channel.receive();
~~~

Передача допускает:

- structured clone;
- immutable shared blobs;
- transfer ownership для ArrayBuffer/ресурсов;
- handles на host capabilities по явной политике.

Обычный HeapRef, Promise, closure или mutable object не пересекает isolate
boundary.

Channel гарантирует FIFO для одной пары sender/receiver. Backpressure задаётся
bounded capacity; `send` возвращает Promise и не блокирует системный поток.
Успешная публикация сообщения выполняет release, а получение — acquire.
Transferable backing store отсоединяется у отправителя до release и становится
доступным получателю только после acquire.

### 14.3 Shared memory

Общая память ограничена `SharedBuffer` и typed views. Она не содержит HeapRef.

MVP разрешает shared mutation только через `Atomics` с sequentially-consistent
операциями. Позднее API может явно добавить acquire/release/relaxed variants,
если memory model будет формально описан.

Обычный mutable доступ к `SharedBuffer` в MVP запрещён verifier/runtime API.
Если позднее появятся non-atomic reads/writes, их tear/race semantics сначала
фиксируется отдельным ADR и реализуется без неопределённого поведения C++.

MVP предоставляет `Atomics.waitAsync`, который паркует continuation, а не
scheduler worker. Синхронный `Atomics.wait` до появления stack/yield maps
разрешён только в явно выделенном blocking isolate либо отвергается runtime-ом.
Сравнение ожидаемого значения и регистрация waiter имеют одну linearization
point, чтобы notification между этими действиями не терялся.

### 14.4 Отказ от общего object heap

Concurrent shared object heap не входит в основной дизайн, потому что потребует:

- atomic object fields либо data-race rules;
- синхронизацию shape transitions и prototype epochs;
- cross-thread write barriers;
- global safepoints или значительно более сложный GC;
- межпоточное invalidation inline caches;
- защиту Promise/closure/module state.

Если такой режим появится, он будет отдельным opt-in memory domain, а не
изменением семантики обычных объектов.

## 15. Async runtime

### 15.1 Lowering `async`/`await`

Async function lowering-уется в heap-resident state machine:

- program counter/state;
- сохранённые locals;
- lexical environment;
- result promise capability;
- exception state;
- cancellation observation token как extension;
- ссылка на isolate.

Вызов async function синхронно исполняет тело до первой реальной suspension
point и сразу возвращает result Promise. Синхронный throw внутри тела превращает
result Promise в rejected, а не выходит C++/host exception через вызывающий
frame.

`Await` выполняет PromiseResolve semantics, сохраняет live state и всегда ставит
continuation в microtask queue. Даже уже fulfilled promise никогда не продолжает
async function синхронно.

JIT рассматривает suspension point как полный safepoint. Все live unboxed values
имеют boxing/materialization recipes.

### 15.2 Event loop

В каждом isolate существуют:

- FIFO microtask queue;
- очередь runnable tasks;
- timers;
- inbound actor messages;
- I/O completions;
- interrupt/cancellation flags.

Promise принадлежит ровно одному isolate. Его state и reaction list не требуют
атомиков; IO/actor thread публикует только completion record во внешний inbox,
а settlement выполняет текущий owner-worker isolate.

После task runtime дренирует microtasks согласно выбранному compatibility
contract, затем возвращает isolate scheduler-у. Бесконечная microtask chain
ограничивается fairness budget с диагностикой/starvation policy.

Fairness yield может отдать физический worker другому isolate, но текущий
isolate остаётся в состоянии microtask checkpoint. Следующий macrotask этого
isolate не начинается, пока его microtask queue не опустеет.

### 15.3 I/O

Windows host backend использует IOCP. Platform-independent интерфейс:

~~~cpp
struct IoReactor {
    virtual OperationId submit(IoRequest, IsolateId, ContinuationId) = 0;
    virtual bool cancel(OperationId) = 0;
    virtual void poll(CompletionBatch&) = 0;
};
~~~

Completion никогда не исполняет пользовательский код на reactor thread. Она
только публикует runnable continuation соответствующему isolate.

Буфер активной I/O операции размещается в стабильном off-heap backing store:
pointer внутрь moving heap нельзя передавать Windows kernel. Completion и
cancellation соревнуются через один terminal state; ровно один путь публикует
continuation, а проигравший только освобождает native resources.
`CancelIoEx` не означает немедленное освобождение `IoRequest`: request и backing
store живут до фактического completion packet. Reactor хранит только
generation-safe continuation id, но не GC pointer.

### 15.4 Cancellation и structured concurrency

Стандартный Promise сам по себе не становится отменяемым. TSVM предоставляет
library-level `CancellationToken` и `TaskGroup`:

- отмена кооперативна;
- наблюдается на await, interrupt checks и cancellable host operations;
- завершение TaskGroup ждёт или отменяет дочерние tasks по политике;
- unhandled rejection и detached task имеют явную diagnostic policy.

Это расширение не должно менять поведение обычного `async`/`await`.

## 16. Exceptions

Portable bytecode хранит проверенные `ExceptionRegion`, а interpreter направляет
`ControlCompletion` в innermost catch/finally по текущему pc. Language `throw`
несёт исходный runtime `Value`; return, break и continue проходят через тот же
dispatcher как отдельные completion kinds, но не становятся исключениями.

Runtime faults (`ReferenceError`, `TypeError`, instruction/stack limits) имеют
typed `RuntimeError`, точный `SourceSpan`, line/UTF-16 position и stack trace.
`ReferenceError` и `TypeError` направляются в language handlers; защитные
instruction/stack limits остаются фатальными для запуска. Перехватываемый fault
материализуется как ordinary Error object с own string properties `name`,
`message`, `stack`; catch parameter получает этот object Value. Hidden map
interpreter-а связывает Error handle со structured kind/source/frames, поэтому
rethrow сохраняет identity и исходную metadata. Для обычного language `throw`
catch также получает исходный `Value` без преобразования, включая object/array.

Error objects выделяются из отдельного bounded emergency reserve: исчерпание
основного heap budget само может пройти catch/finally path. Instruction limit,
stack limit, invalid bytecode и исчерпание emergency reserve остаются fatal.
`RuntimeError::thrown_value` у uncaught fault/throw получает тот же anchored
handle, который наблюдал бы language handler.

В целевой JIT-модели `ThreadState` содержит pending exception, а compiled code
создаёт exception edges к landing/deopt blocks.

Правила:

- language throw не реализуется C++ throw через JIT frames;
- runtime helper сообщает ошибку отдельным tagged status/completion, никогда не
  подменяя её специальным runtime `Value`;
- interpreter ищет handler по bytecode pc и validated exception regions;
- optimized code либо переходит в локальный handler, либо deopt-ится с точным
  inline stack;
- при переходе к tracing GC текущий arena Error object станет обычным
  GC-managed value без изменения language shape;
- stack trace строится из PC/source и inline-frame metadata;
- rejection async function сохраняет исходный cause/stack policy.

Win64 unwind metadata всё равно обязательно для profiler, debugger, crash
handling и корректного unwinding host frames.

## 17. Embedding и FFI

Embedding API должен оперировать:

- `Runtime` — общий scheduler/code services;
- `Isolate` — независимый language world;
- `Context` — globals/capabilities;
- `HandleScope`;
- `Local<T>` и `Persistent<T>`;
- compile/evaluate/call results без C++ exception по умолчанию.

FFI boundary всегда считается dynamic boundary:

- arguments проверяются или конвертируются;
- callbacks входят через generic entry trampoline;
- host не хранит raw HeapRef;
- неблокирующий host call публикует Promise/continuation;
- синхронный blocking call разрешён только в pinned blocking isolate/worker либо
  запрещён политикой;
- capability object явно ограничивает filesystem/network/process access.

Прозрачно отправить синхронный FFI call в pool и продолжить тот же native stack
нельзя без fibers или полной materialization continuation. Основной shared
scheduler принимает blocking операции только через async host API.

Нельзя выполнять GC или user callback, пока host удерживает незафиксированный
pointer во внутренность movable object.

## 18. Scheduler

Runtime содержит:

- N CPU worker threads;
- один IO reactor thread или интеграцию с host loop;
- optional blocking-call pool;
- global injection queue;
- per-worker work-stealing deque;
- timer service;
- compile workers с более низким приоритетом.

Scheduling unit — runnable isolate continuation. Приоритеты компиляции не должны
вытеснять latency-sensitive microtasks.

Длинный CPU-код получает cooperative budget polls в function prologue, loop
backedges и interpreter dispatch. По исчерпании бюджета interpreter сохраняет
`pc` и возвращает isolate scheduler-у. JIT использует yield map либо deopt в
resumable interpreter frame. Runtime helper обязан быть коротким. В ограниченный
blocking pool с backpressure отправляются только async host jobs, которые
возвращают completion; синхронный вызов требует pinned dedicated worker.

Состояние разделяется на:

- непереносимый `WorkerThreadState`: OS thread, native stack, platform TLS;
- переносимый `ExecutionState` isolate: VM stack, handles, pending exception,
  async context и safepoint/interrupt state.

Для воспроизводимых тестов предоставляется deterministic single-thread
scheduler с виртуальным временем.

## 19. Compilation и code cache

### 19.1 Compilation jobs

`CompileJob` содержит immutable:

- FunctionId и bytecode version;
- snapshot feedback;
- target tier;
- CPU feature set;
- dependency candidates;
- cancellation/generation token.

Перед публикацией runtime повторно проверяет generation и dependencies. Устаревший
job уничтожается без изменения EntryCell.
Feedback snapshot содержит только копии и стабильные ids, но не raw/HeapRef
pointers. Создание traced CodeRoots, разрешение ids и entry publication
выполняет owner isolate после safepoint validation.

### 19.2 Reclamation

CodeObject после замены переходит в Retired. Освобождение разрешено, когда:

- все mutator threads прошли safepoint epoch;
- ни один active frame/return address не указывает в code range;
- profiler/debugger не удерживает metadata handle;
- background symbolization завершена.

`shared_ptr` pin на каждый JIT-вызов не используется в hot path.

### 19.3 Persistent cache

Первая версия кэширует только bytecode. Persistent native cache допускается
после стабилизации:

- CodeObject format;
- relocations;
- CPU feature mask;
- runtime ABI;
- security policy;
- dependency validation.

Промах или ошибка native cache всегда безопасно откатывается к bytecode.

## 20. Debugging и observability

Каждая instruction/IR node/PC при необходимости связана с:

- SourceId;
- UTF-16 source span;
- FunctionId;
- inline call chain;
- bytecode pc;
- tier и CodeObjectId.

Runtime предоставляет:

- TypeScript stack traces;
- sampling profiler;
- события tier-up/deopt/OSR/IC transition;
- GC pause/allocation metrics;
- async causal links;
- scheduler/actor tracing;
- JIT disassembly в debug build;
- deterministic event log для тестов.

В portable slice каждая bytecode instruction уже несёт byte `SourceSpan`.
`RuntimeError` сохраняет этот span, вычисленную line/UTF-16 column и frames с
function name/call-site position. Поэтому TDZ `ReferenceError`, ошибки вызова и
uncaught throw форматируются без зависимости от machine backend.

Deopt reason и invalidation reason имеют стабильные enum identifiers, а не
только строки.

## 21. Безопасность

- W^X обязателен, RWX запрещён.
- JIT никогда не исполняет непроверенный bytecode.
- Размеры code/heap/stack/module graph ограничиваются configuration quotas.
- Arithmetic адресов и relocation проверяется на overflow/range.
- Indirect targets проходят platform policy CFG/CET.
- Generated stack frames имеют unwind metadata.
- Background compiler не получает mutable pointers в isolate heap.
- Host capabilities deny-by-default.
- Нативный sandbox для недоверенного кода требует process boundary.
- Fuzzing frontend, verifier, bytecode interpreter, decoder и deopt metadata
  является release gate.

## 22. Тестовая стратегия

### 22.1 Уровни

1. Unit tests Value bits, assembler encodings, shapes, bytecode verifier.
2. Semantic tests каждой операции и edge cases.
3. Cross-tier tests: interpreter, baseline и optimizing tier дают одинаковый
   result/exception/side effects.
4. Differential tests относительно зафиксированного TypeScript/ECMAScript
   oracle вне production runtime.
5. Property-based generation корректных программ.
6. GC stress: collection на каждой allocation/safepoint.
7. Deopt stress: принудительный failure каждого guard.
8. IC stress: mono -> poly -> mega, prototype invalidation.
9. Async ordering tests с виртуальным временем.
10. Concurrency linearizability tests channels/atomics.
11. Long-running soak tests code reclamation и isolate migration.
12. Fuzzing parser, bytecode image и host boundary.

Code-lifetime stress отдельно задерживает caller после загрузки EntryVersion, но
до jump/frame registration, одновременно retire-ит версию и проверяет, что
hazard/epoch не допускает reclamation. Side-effect tests принудительно
deopt-ятся до/после accessor, ToPrimitive и host callback и требуют ровно одного
наблюдаемого вызова.

Для portable lexical/control slice обязательны отдельные binder/lowering,
compiler/verifier, interpreter и E2E cases: TDZ и `typeof`, fresh block cells,
per-iteration closures и continue/update, named self scope, catch shadowing,
normal и abrupt finally completions, nested replacement, повреждённые exception
regions, source spans и stack traces. Object/reference slice дополнительно
проверяет literal evaluation order и duplicate keys, identity, holes/explicit
undefined, canonical indices и length growth, single-evaluation compound/update,
receiver calls/strict `this`, object throw/rethrow identity, Error object shape,
heap quota и malformed property/allocation/receiver bytecode.

### 22.2 Обязательные semantic cases `any`

- смена Number -> String на одном call site;
- Int32 overflow в Double;
- NaN, Infinity и -0;
- BigInt mixing exception;
- object ToPrimitive с side effects;
- property addition/deletion/prototype mutation;
- accessor, Proxy и dictionary fallback согласно выбранному scope;
- FFI возвращает значение, противоречащее annotation;
- deopt внутри inlined function и loop;
- GC во время generic helper и deopt materialization.

### 22.3 Performance suites

Измеряются как минимум:

- startup и first-call latency;
- baseline/optimizing compile time;
- monomorphic и megamorphic `any` arithmetic;
- property/element IC hit latency;
- numeric loops без allocation/boxing;
- async task и Promise throughput;
- actor message throughput/latency;
- minor/major GC pause percentiles;
- code size и retired-code memory;
- deopt rate и причины;
- scheduler fairness.

Результаты публикуются с median, p95/p99, warmup policy, CPU/OS/build config и
checksum. Один benchmark run не является выводом.

### 22.4 Build matrix portable slice

Команды release gate не зависят от заранее сохранённых build artifacts:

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

На non-MSVC portable build `/WX` заменяется соответствующим warnings-as-errors
флагом, например `-Werror`.

## 23. Этапы реализации

### Этап 0. Machine backend foundation

Статус: базовая часть реализована. Текущий результат:

- `CodeBuffer` и собственный subset x64 encoder;
- labels/rel32 fixups и typed entry point;
- RW -> RX publication без RWX;
- существующие machine tests и benchmark.

До полного gate этапа остаются:

- typed memory operands;
- SSE2 scalar double;
- indirect calls;
- Win64 frame builder;
- relocations и constant pools;
- CodeObject/EntryCell prototype;
- stack map labels;
- stack map labels.

Gate: assembler больше не требует `raw()` для runtime helper call.

### Этап 1. Прямой vertical slice

Статус: реализован.

Поддержка:

- native parser небольшого TS core;
- lexical binder, TDZ metadata, scope activations, hoisting, captures и
  const/duplicate/unknown diagnostics;
- functions, defaults, recursion, closures, named self scope, locals и calls;
- fresh blocks, per-iteration classic `for`, break/continue/labels;
- `try/catch`, `try/finally`, `try/catch/finally` и distinct completion model;
- undefined, null, boolean, IEEE double, string и unified handle-backed
  function/object/array values;
- execution arena со stable handles, escaped lifetime anchors, holey arrays,
  own/inherited properties, intrinsic prototypes, handle-only cycles и allocation quota;
- binding/static/computed references, assignment/update single evaluation,
  receiver calls и strict-style `this`;
- ordinary `[[Call]]`/`[[Construct]]`, writable function prototype cycles, `new`
  и simplified handle-identity `instanceof`;
- ordinary classes с single inheritance: class declaration/expression, runtime
  heritage, base/derived constructors, `extends null`, explicit/default `super`,
  instance/static inheritance, super properties, class TDZ/self binding,
  FunctionFlavor/ConstructorKind/HomeObject и `new.target`;
- arithmetic/comparison/equality с явной object-to-primitive boundary;
- type-only erasure и runtime-identity assertions;
- register bytecode, deterministic dump, exception regions, exceptional-CFG
  verifier и interpreter;
- direct `.ts -> bytecode -> result` без JavaScript;
- source diagnostics, object-valued catchable `ReferenceError`/`TypeError`, spans
  и stack traces.

Граница Stage 1 намеренно исключает arbitrary prototype mutation, public
Object/Array/Function constructors и builtins, descriptors, fields, parameter
properties, accessors, private/computed elements, decorators/static blocks,
abstract/declare/export classes, modules/namespaces, async/await, generators, Proxy/Symbol,
`delete`/`in`/optional chaining, JIT, tracing GC
и внешний JavaScript runtime. Spread/iterator semantics, object-literal methods
и accessors не исполняются приблизительно. Colon-form non-computed `__proto__`
также отклоняется,
а computed/shorthand `__proto__` остаётся ordinary own property. Block-level
function declarations используют единое
function-scope hoisting rule и не обещают точный capture reactivated lexical
scope. Differential suite с зафиксированным внешним oracle остаётся отдельным
pre-release gate и не входит в production runtime dependency.

Следующий рекомендуемый foundation slice: heap-backed Promise records,
per-execution FIFO job queue, explicit suspended-frame/continuation handles,
async function flavor, `await` с registers/lexical cells/exception regions/
pending finally и session API `start()/run_until_idle()`. Он строится поверх
готового synchronous frame/completion/newTarget state и не расширяет class syntax.

### Этап 2. Dynamic core и GC

Поддержка:

- оптимизированный 64-bit Value;
- `any`;
- optimized strings и расширенные array element kinds;
- shapes, prototype semantics и FeedbackVector;
- cycle-aware closure ownership и GC-managed arena/Error objects;
- generational GC;
- generic runtime helpers.

Gate: все dynamic edge cases корректны при GC-stress.

### Этап 3. Baseline и optimizing JIT

Поддержка:

- baseline compilation;
- stable entries;
- property/call IC;
- SSA optimizing tier;
- guards/deopt/OSR;
- background compilation;
- code retirement.

Gate: cross-tier/deopt-stress tests проходят; monomorphic numeric loop не
содержит boxing/allocation внутри тела.

### Этап 4. Async

Поддержка:

- Promise runtime;
- async state machines;
- microtask ordering;
- timers и IOCP reactor;
- cancellation extension;
- deterministic scheduler tests.

Gate: async ordering и exception propagation совпадают с semantic contract.

### Этап 5. Многопоточность

Поддержка:

- worker pool и isolate migration;
- spawn/channels/structured clone/transfer;
- shared buffers и Atomics;
- per-isolate GC;
- background JIT coordination.

Gate: отсутствие одновременных mutators одного isolate доказано assertions и
stress tests; actor/atomic tests проходят под длительной нагрузкой.

### Этап 6. Compatibility и production hardening

- расширение TypeScript syntax/runtime coverage;
- modules, top-level await и dynamic import;
- debugger/profiler;
- concurrent old-generation GC;
- CFG/CET/unwind hardening;
- quotas/capabilities;
- bytecode cache;
- fuzz/soak/performance release gates.

## 24. Первый доказательный сценарий

Первый end-to-end прототип теперь исполняет:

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

Последовательность проверки:

1. Parser сохраняет type syntax и evaluation order.
2. Binder разрешает recursion и строит transitive captures.
3. Lowering стирает annotations/assertions и допускает только runtime subset.
4. Compiler выпускает closure/default/call/control-flow instructions со spans.
5. Verifier доказывает безопасность image.
6. Interpreter получает `720`, сохраняет capture `text` и возвращает строку.

Следующий доказательный сценарий для JIT — специализировать dynamic `add(a, b)`
для Number, затем безопасно deopt-нуться на String без расхождения с interpreter.

## 25. Критерии архитектурной готовности

Архитектура считается подтверждённой, когда:

- ни один production path не генерирует и не исполняет JavaScript;
- interpreter является полным fallback для всех поддержанных операций;
- JIT не меняет наблюдаемую семантику;
- каждый speculative assumption имеет guard и корректный deopt;
- каждый allocating JIT point имеет stack map;
- опубликованный код соблюдает W^X;
- tier replacement не использует shared_ptr/lock в каждом hot call;
- один isolate никогда не имеет двух mutators;
- async continuation всегда возвращается в правильный isolate;
- shared memory не содержит movable HeapRefs;
- differential, GC-stress, deopt-stress и concurrency tests являются зелёными;
- ограничения совместимости задокументированы как feature matrix.

## 26. Основные риски

| Риск | Последствие | Снижение |
|---|---|---|
| Полный TypeScript frontend слишком велик | долгий путь до runtime | vertical subsets, compatibility matrix |
| Ошибка NaN-boxing/pointer assumptions | corruption/security | heap cage, validation, debug representation |
| Deopt metadata неполна | неверное состояние | FrameState verifier, deopt-everywhere tests |
| GC/JIT рассогласованы | use-after-free | precise stack maps, safepoint assertions |
| Мегаморфный `any` | низкая скорость | PIC/global cache/generic stub, честные метрики |
| Prototype/shape invalidation | неверная оптимизация | immutable shapes, epochs, dependency tokens |
| Shared object concurrency | гонки и сложный GC | isolates + shared buffers only |
| Async starvation | высокая tail latency | fairness budget, tracing, structured concurrency |
| Compile overhead выше выигрыша | регрессия | tier budgets, profiling, cancellation |
| Page-per-function memory waste | рост RSS | CodeObject chunks/slabs |

## 27. Нерешённые решения

До стабилизации публичного runtime ABI необходимо отдельно принять ADR:

1. Точный 64-bit Value layout и heap cage strategy.
2. Feature matrix TypeScript/ECMAScript первой совместимой версии.
3. Политика `eval`, `Proxy` и legacy decorators.
4. Семантика non-atomic shared-buffer access.
5. Формат bytecode и versioning.
6. Internal fast-call ABI.
7. Old-generation GC: mark-sweep или ранняя compaction.
8. Допустимость sharing immutable native code между isolates.
9. Persistent cache trust/signing policy.
10. Public actor/cancellation API без нового синтаксиса языка.

Эти решения не блокируют Этапы 0–1, но не должны приниматься неявно внутри
частных реализаций.
