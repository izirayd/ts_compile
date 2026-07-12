# TSVM foundation

Основа runtime для прямого исполнения TypeScript без LLVM, транспиляции в
JavaScript и внешнего JS-движка. Репозиторий содержит portable путь
`source -> parser -> binder -> lowering -> verified bytecode -> interpreter -> Value`
и независимый proof of concept машинного backend-а под Windows x64.

Frontend:

- UTF-8 source с byte spans и координатами line/UTF-16 column;
- лексер TypeScript с regexp/template/generic rescans;
- recursive-descent + Pratt parser с recovery и arena AST;
- основной ES/TS syntax: functions/classes/modules/control flow и богатая
  грамматика типов;
- отдельная структура member/element references, assignment targets и call
  receivers; optional chains остаются синтаксически разобранными, но не
  исполняются.

Portable VM:

- lexical binder с hoisting, `SymbolId`/`SlotId`, capture descriptors,
  `BindingInitialization` и metadata активации scopes;
- whitelist-based lowering, стирающий type-only syntax и сохраняющий assertions
  как runtime identity;
- register bytecode с local/key descriptors, object/array/function/property,
  receiver, `construct`/`super_construct`, super-property, `load_new_target` и
  `instance_of` operations, exception regions, source spans, детерминированным
  dump и verifier, учитывающим exceptional CFG edges;
- portable `Value` для primitives, functions, ordinary objects и arrays;
  вся reference identity задаётся одним stable handle `{heap_id, index, kind}`, а
  не C++ pointer или отдельным callable sidecar;
- execution `Heap` с insertion-ordered own properties, nullable handle-only
  `[[Prototype]]`, intrinsic Object/Array/Function prototype roots, holey arrays,
  UTF-16-code-unit equality/hash строковых ключей, настраиваемым allocation limit
  и lifetime anchor у значений, вышедших из execution;
- closures над captured `Cell`, TDZ-состояние lexical cells, fresh block
  activations и clone per-iteration bindings у classic `for`; function entry
  strongly владеет callable payload, а captures/property/prototype edges остаются
  handle-only без `shared_ptr` cycles;
- named function self-binding, `try`/`catch`/`finally` и раздельные completion
  kinds для normal/return/throw/break/continue;
- binding/property references с single evaluation, strict-style `this` у
  receiver calls и `undefined` у bare calls;
- ordinary construction с writable `F.prototype`, inherited receiver calls,
  exact constructor return normalization и simplified `instanceof`;
- ordinary classes с single inheritance: declarations и anonymous/named
  expressions, runtime heritage, base/derived constructors, `super(...)`,
  instance/static super properties и `new.target`; `FunctionFlavor` и отдельный
  `ConstructorKind` являются explicit verifier-visible metadata;
- catchable object-valued `ReferenceError`/`TypeError`, instruction/heap budgets,
  source locations и TypeScript stack traces;
- единый `tsc::vm::Engine` для вызова `.ts -> result`.

Machine backend:

- обычный `CodeBuffer` для байтов и склейки фрагментов;
- собственный encoder нескольких x86-64 инструкций (`REX`, `ModRM`, immediate);
- метки и fixup-ы для near `jmp`, `jcc`, `call` через `rel32`;
- RAII-обёртку над `VirtualAlloc`: память создаётся как `RW`, затем навсегда
  переключается в `RX`; `RWX` не используется;
- типизированное получение точки входа по сигнатуре C++.

## Проектная документация

- [TSVM: технический проект прямого TypeScript runtime](docs/TSVM_TECHNICAL_DESIGN.md) —
  целевая архитектура frontend, bytecode interpreter, tiered JIT, быстрого
  `any`, GC, async и многопоточности.
- [TypeScript frontend](docs/FRONTEND.md) — parser/binder/lowering API,
  синтаксический охват и semantic boundary.
- [Матрица runtime subset](docs/RUNTIME_SUBSET.md) — точная граница между тем,
  что parser понимает, lowering стирает, VM исполняет и явно диагностирует.

## Прямое исполнение TypeScript

```cpp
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
```

Compile diagnostics находятся в `result.diagnostics` (исходник для форматирования
сохранён в `result.source`), а uncaught `throw`, TDZ `ReferenceError`, instruction
limit и ошибки вызова — в `result.runtime_error` вместе с source location и stack
trace. Catchable VM faults являются ordinary object Values с own properties
`name`, `message` и `stack`. Полученный verified image доступен как
`result.module` и имеет детерминированный `dump()` для golden tests; этот dump не
является persistent bytecode ABI.

Object/array/function Values, скопированные из `Engine::execute`, продолжают владеть
lifetime anchor всего execution heap. Embedding может безопасно читать их own
properties через `get_own_property()` и различать array hole от записанного
`undefined` через `array_has_element()`. Пока жив хотя бы один такой anchor,
arena сохраняется целиком; после последнего anchor она освобождается одним шагом.

## Быстрый пример frontend

```cpp
#include <tsc/frontend/parser.hpp>

auto tree = tsc::frontend::parse(R"TS(
    export function add(a: number, b: number): number { return a + b; }
)TS", "add.ts");

if (!tree.has_errors()) {
    std::cout << tree.dump();
}
```

AST хранит `SyntaxKind`, именованные `ChildRole`, точные source spans, modifiers
и operators. Type-only узлы остаются в дереве до semantic lowering.

## Быстрый пример machine backend

```cpp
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
```

`ExecutableMemory` должен жить дольше всех полученных из него указателей на функции.
На Win64 первые четыре целочисленных аргумента находятся в `RCX`, `RDX`, `R8`,
`R9`, результат — в `RAX`.

## Сборка

Preset `debug-o1` использует Visual Studio 2022, x64, `/Zi` и `/O1`.
Стандартный `/RTC1`, несовместимый с `/O1`, в этом preset не включён.

```powershell
cmake --preset debug-o1
cmake --build --preset debug-o1
ctest --preset debug-o1
```

Полная multi-config сборка machine и portable частей в обычных Debug и Release:

```powershell
cmake -S . -B build/full -G "Visual Studio 17 2022" -A x64
cmake --build build/full --config Debug --parallel
ctest --test-dir build/full -C Debug --output-on-failure
cmake --build build/full --config Release --parallel
ctest --test-dir build/full -C Release --output-on-failure
```

Portable-конфигурация без Windows x64 backend и с warnings-as-errors для всех
C++ targets:

```powershell
cmake -S . -B build/portable-wx -G "Visual Studio 17 2022" -A x64 `
  -DTSC_BUILD_MACHINE=OFF -DCMAKE_CXX_FLAGS="/EHsc /WX"
cmake --build build/portable-wx --config Debug --parallel
ctest --test-dir build/portable-wx -C Debug --output-on-failure
cmake --build build/portable-wx --config Release --parallel
ctest --test-dir build/portable-wx -C Release --output-on-failure
```

Если CMake из Visual Studio не находится в `PATH`, та же последовательность с
автоматическим поиском toolchain запускается одной командой:

```powershell
.\build.cmd
```

Запуск примера:

```powershell
.\build\debug-o1\Debug\tsc_frontend_demo.exe
.\build\debug-o1\Debug\tsc_vm_demo.exe
.\build\debug-o1\Debug\tsc_machine_demo.exe
```

`tsc_vm_demo` выполняет полный inheritance/super/new.target сценарий с arrays,
loop activations, `finally` и `instanceof`; ожидаемый итог — `result = 1522`,
после которого печатается deterministic bytecode dump.

Portable-сборка frontend, bytecode, runtime и VM на другой платформе также
конфигурируется с `-DTSC_BUILD_MACHINE=OFF`; эквивалент `/WX` там задаётся
флагом компилятора, например `-Werror`.

## Benchmark

Компактный benchmark собирается preset-ом `debug-o1` и запускается отдельно от CTest:

```powershell
.\build\debug-o1\Debug\tsc_machine_bench.exe
```

Формат вывода содержит не менее семи прогонов и автоматически подобранный пакет
длительностью не короче 200 мс:

```text
native noinline baseline      median=... ns/call     min=...  max=...  iterations=...  checksum=...
ExecutableMemory::entry      median=... ns/call     min=...  max=...  iterations=...  checksum=...
PublishedFunction            median=... ns/call     min=...  max=...  iterations=...  checksum=...
FunctionSlot stable call     median=... ns/call     min=...  max=...  iterations=...  checksum=...
FunctionSlot::update         median=... ns/update   min=...  max=...  iterations=...  checksum=...
CodeArena::publish           median=... µs/publish  min=...  max=...  iterations=...  checksum=...
concurrent calls             median=.../s           min=...  max=...
concurrent updates           median=.../s           min=...  max=...
```

`FunctionSlot` хранит atomic `shared_ptr`, поэтому эта строка измеряет не только
косвенный вызов, но и удержание lifetime выбранной версии. Результат одного запуска
не следует считать общим выводом о производительности; benchmark стоит повторять.

Полноценный TypeScript type checker по-прежнему не входит в проект. Portable VM
использует единую handle identity для ordinary object, array и heap-backed
function object. У каждой entry есть nullable internal `[[Prototype]]`; доступны
own/inherited lookup, writable `F.prototype`, `F.prototype.constructor`, ordinary
`[[Call]]`/`[[Construct]]`, `new` (включая erased type arguments) и simplified
prototype-identity `instanceof`. Intrinsic `%Object.prototype%`,
`%Array.prototype%` и `%Function.prototype%` принадлежат execution heap, но
global `Object`/`Array`/`Function` constructors и их builtin methods отсутствуют.
Class slice использует тот же heap-backed function object и две независимые
классификации. `FunctionFlavor` задаёт call policy и форму function object:
`ordinary_constructor`, `class_constructor`, `method`, `script`.
`ConstructorKind` отдельно задаёт момент появления receiver-а: `base`, `derived`
или `none`. Ordinary function и class без `extends` имеют kind `base`, class с
`extends` — `derived`, method/script — `none`; поведение не выводится из имени,
наличия `super` или свойства `prototype`.

Heritage expression исполняется ровно один раз внутри private class-name scope,
пока inner name остаётся в TDZ. После проверки superclass одна атомарная 4-unit
транзакция создаёт derived constructor header, prototype header, non-writable
`D.prototype` и writable `D.prototype.constructor`. Для constructable `B`
устанавливаются handle-only edges `D.[[Prototype]] = B` и
`D.prototype.[[Prototype]] = B.prototype`; `extends null` оставляет constructor
на `%Function.prototype%`, делает parent initial prototype равным null и всё равно
создаёт derived constructor. Methods устанавливаются в source order, затем
инициализируется inner cell и только после полного успеха публикуется outer class
binding. Reassignment исходной переменной superclass не меняет сохранённые edges.

Base construction создаёт receiver до defaults/body и выбирает его prototype
через actual `newTarget.prototype`. Derived frame начинает с uninitialized `this`:
`this` до успешного `super()` и второй `super()` дают catchable `ReferenceError`.
`super(...)` берёт constructor parent из internal handle class constructor-а,
вызывает его `[[Construct]]` с тем же most-derived `newTarget` и только после
успеха инициализирует `this`. Object/array/function return из derived constructor
заменяет `this`; implicit/`undefined` return требует initialized `this`, а
non-undefined primitive/null return создаёт `TypeError`. Completion/finally
сохраняет эти правила и identity.

Каждый frame хранит explicit `newTarget`: direct `new F()` передаёт actual `F`,
bare/member call — `undefined`, а многоуровневый super chain сохраняет один
most-derived value. Super property начинает lookup с
`HomeObject.[[Prototype]]`, но использует текущий `this` как receiver. Поэтому
instance и static super calls сохраняют receiver, extracted method — нет, а
receiver-aware super Set проверяет writable descriptor на base chain и создаёт
или обновляет own property receiver-а, не изменяя base object.

Fields, parameter properties, accessors, private/computed elements, decorators,
static blocks, abstract/declare/export classes и async/generator methods остаются
unsupported наряду с modules/namespaces, async/await, generators, Proxy, Symbol,
descriptor API, `delete`, `in` и optional chaining.
Нет JIT, зависимости portable VM от machine backend, внешнего JavaScript runtime,
транспиляции в JavaScript и tracing GC. Spread/iterator semantics, object methods,
getters и setters получают стабильную lowering diagnostic, а не приблизительное
поведение. Object-to-primitive conversion также не имитируется: arithmetic,
concatenation и сравнение, где она потребовалась бы, создают catchable `TypeError`.
Legacy prototype-setter syntax `{ __proto__: value }` и
`{ "__proto__": value }` получает такую же стабильную lowering diagnostic;
computed `{ ["__proto__"]: value }` и shorthand `{ __proto__ }` создают обычное
own property и не меняют prototype.
Function/prototype/object/HomeObject edges являются stable handles, поэтому
constructor cycles не создают `shared_ptr` cycles. Ordinary function allocation
считает header, initial prototype и две initial properties как четыре units.
Class allocation отдельно учитывает constructor header, prototype header,
`prototype`/`constructor` properties, method headers и их installation properties;
inheritance edges не требуют allocation units, method не получает prototype
allocation. Три intrinsic roots и emergency Error reserve ограничены отдельно.
Prototype traversal обнаруживает cycles и ограничен `maximum_prototype_depth`.
Отсутствующий base constructor — canonical synthetic bytecode
`load_undefined r0; return_value r0`; отсутствующий derived constructor —
`super_construct_forward r0; return_value r0`, использующий original frame
arguments без rest array. Оба имеют class `SourceSpan`, flavor
`class_constructor`, соответствующий `ConstructorKind` и проверяются verifier-ом;
ни textual rewrite, ни host callback не используются.

Следующий рекомендуемый фундаментальный slice не расширяет class syntax: это
heap-backed Promise records, per-execution FIFO job queue, explicit
suspended-frame/continuation handles, затем async function flavor, `await` и
execution session `start()/run_until_idle()`.
Block-level function declarations пока следуют function-scope hoisting rule;
форма, захватывающая reactivated block/loop/catch lexical, диагностируется как
unsupported до bytecode. В machine backend пока отсутствуют memory operands,
SSE, стековые кадры, unwind
metadata и линкер секций. Синтаксический и runtime-охват учитываются раздельно;
JSX/TSX пока не входит в lexer mode.
