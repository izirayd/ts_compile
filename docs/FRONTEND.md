# TypeScript frontend

`tsc_frontend` — независимый от x64 и runtime C++20 frontend. Он принимает
UTF-8 source, строит arena AST, связывает executable subset и формирует
semantic lowering view. Обычные lexical, syntax и binding ошибки возвращаются
как diagnostics, а не C++ exceptions.

## Публичный pipeline

```cpp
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
    // SyntaxKind + ChildRole задают стабильную структуру узла.
}

auto syntax = std::make_shared<const tsc::frontend::SyntaxTree>(std::move(tree));
auto binding = std::make_shared<const tsc::frontend::BindingResult>(
    tsc::frontend::bind(syntax));
auto lowered = tsc::frontend::lower(binding);
```

`SyntaxTree` владеет source, токенами, диагностикой и всеми узлами. Parser-issued
`NodeId` содержит arena cookie: передача id другому tree обнаруживается как
ошибка. Id действителен, пока живёт соответствующий tree. Узлы доступны только
для чтения; методы, возвращающие `span`/`string_view`/reference, удалены для
rvalue-владельцев, поэтому view из временного `parse(...)` получить нельзя.
`SourceSpan` — полуинтервал байтов UTF-8 `[begin, end)`. `SourceText::position_at`
преобразует byte offset в zero-based line/UTF-16 column для debugger/LSP.
Cooked string/template `Token::value` сохраняет lone UTF-16 surrogates как
WTF-8. Runtime сохраняет UTF-8/WTF-8 spelling, но equality и hash вычисляет по
декодированной последовательности UTF-16 code units: UTF-8 spelling astral scalar
и эквивалентный WTF-8 surrogate-pair spelling обозначают одну строку и один
property key. `dump()` печатает lone surrogate как `\uD800` и всегда остаётся
UTF-8.
У template span с invalid escape в tagged template установлен
`NodeFlags::cooked_missing`: это соответствует cooked `undefined`, при этом raw
spelling доступен через source span.

Для отладки `SyntaxTree::dump()` выдаёт детерминированное дерево. Это формат для
диагностики и golden tests, не сериализационный ABI.

## Лексические цели

Обычный `Lexer::scan()` намеренно возвращает `/` как `slash` и первый `>` как
`greater_than`. Только parser знает, начинается ли в данной позиции regexp или
закрывается generic. Поэтому ему доступны:

- `rescan_regular_expression()` для regexp в prefix-позиции;
- `rescan_template_continuation()` после выражения `${...}`;
- `rescan_greater_than()` для `>=`, `>>`, `>>=`, `>>>`, `>>>=` в expression.

`lex()`/`scan_all()` — удобный самостоятельный проход с lexical-goal эвристикой,
а не входной token cache parser. Результат parser остаётся авторитетным для
неоднозначных `/` и составных `>`; точный низкоуровневый контракт дают
`scan()` + contextual rescan methods.

## Текущий синтаксический охват

Frontend разбирает:

- literals, regexp и вложенные template literals;
- unary/update/binary/logical/conditional/assignment/comma expressions;
- functions, async/generator и generic arrows, calls/`new`, `new.target`,
  `instanceof`, member/index access,
  optional chains, `await`, `yield`, `as`, `satisfies`, non-null и type assertions;
- arrays/objects, spread/rest и binding patterns;
- blocks, variables, `if`, loops, `switch`, jumps, labels и exceptions;
- classes с generics, inheritance, fields, methods, accessors, private/computed
  names, parameter properties, index signatures, decorators и static blocks;
- interfaces, type aliases, enums, ambient namespaces/modules;
- ES modules, type-only import/export, import-equals и export assignment;
- primitive/reference/literal, union/intersection/conditional/infer, function,
  constructor, tuple, array, object, mapped, indexed-access, query/import,
  predicate и template-literal types.

Parser выполняет recovery через `ErrorExpression`, `ErrorStatement` и
`ErrorType`; пропущенный токен даёт zero-width span. Ограничения глубины и числа
диагностик защищают последующие fuzz/corpus проходы.

## Граница совместимости

Это широкий синтаксический frontend и binder исполнимого subset, а не полный
TypeScript type checker. Наличие узла в AST не означает готовую runtime-семантику:
lowering использует закрытый whitelist, описанный в
[матрице runtime subset](RUNTIME_SUBSET.md).

Пока отдельно не реализованы:

- JSX/TSX lexical mode;
- полный Unicode `ID_Start`/`ID_Continue` table (валидные non-ASCII scalar
  принимаются permissively);
- semantic validation, declaration merging и overload compatibility;
- legacy decorator emit, namespace/enum lowering и module linking;
- полноценный type checker, статический definite-assignment analysis и live
  module bindings.

## Binder и lowering

AST сохраняет порядок children и не сворачивает конструкции, важные для
семантики: logical short-circuit, assignment target, receiver у method call,
ordered optional-chain segments и единственное вычисление base expression.
Для исполнимого object slice это означает отдельные `ChildRole::object`/
`property` и `object`/`index`, ordered object properties/array elements и
callee, не потерявший member reference до выбора receiver.

Реализованный binder:

1. строит source/function/function-name/block/loop/catch scopes, symbols и
   function-local slots;
2. связывает каждый scope с owning `NodeId`, записывает `ScopeActivation` и
   предоставляет side table `node_scopes`/`scope_for()`;
3. помечает symbol через `BindingInitialization`: builtin, hoisted `var`,
   uninitialized `let`/`const`/class declaration, parameter, hoisted function,
   named-function/class self или catch parameter;
4. поднимает `var` и function declarations, разрешает references и shadowing;
5. проверяет unknown names, duplicate lexical declarations и запись в `const`;
6. строит transitive capture descriptors для closures;
7. помечает lexical initializer classic `for` как per-iteration scope и сохраняет
   точный список bindings, которые VM должна клонировать до первого test и перед
   каждым update;
8. связывает catch parameter в собственном lexical scope и валидирует
   `break`/`continue` и loop labels, включая jumps из try regions;
9. записывает `BoundReferenceKind` (`binding`, `property`, `super_constructor`,
   `super_property`, `new_target`, `unresolved_typeof`) в `node_references`:
   reference не становится особым runtime `Value`, а compiler не распознаёт
   semantic operation по spelling `super`/`new.target`;
10. для object literal не связывает non-computed property name как identifier,
    но связывает shorthand name и выражение computed key; member/element
    assignment и update получают property-reference metadata;
11. помечает каждый `this_expression` owning function через существующую
    `node_owners` side table. Обычная function создаёт собственный strict-style
    receiver и не наследует receiver вызывающей функции;
12. для executable `new_expression` связывает callee как plain expression, затем
    arguments строго в source order; type arguments остаются type-only. Для
    `instanceof` связывает left, затем right как обычные expression operands.
    Binder не угадывает constructability по spelling или symbol kind.
13. хранит для каждой function независимые `FunctionFlavor` и `ConstructorKind`,
    structural class owner/method target и runtime `heritage_expression` у
    `BoundClass`; `super()` разрешён только direct derived constructor,
    super-property — constructor/method с HomeObject contract, а `new.target` —
    только frame-owning function/constructor/method, не nested function наследник.

Static predeclaration `let`/`const` намеренна: чтение до declaration, включая
`let value = value` и `typeof value`, разрешается на правильный symbol, а не
становится `unknown_identifier`. Runtime cell этого symbol остаётся
uninitialized, поэтому checked load создаёт `ReferenceError` с span самого
reference. `var` имеет другую initialization policy и видит `undefined` с начала
function/source activation.

Прямой unresolved identifier под unary `typeof` является отдельной binder
категорией и не создаёт `unknown_identifier`: `typeof missing` компилируется в
`"undefined"`. Обычное чтение `missing` остаётся diagnostic, а resolved binding
в TDZ проходит обычный checked load и создаёт `ReferenceError`. Compiler не
угадывает этот случай по spelling исходника.

Named function expression получает отдельный `function_name` scope между
lexical parent и parameter/function scope. Immutable self-name доступно defaults
и body, не попадает во внешний scope, а parameter с тем же именем может его
shadow-ить. Catch parameter аналогично не виден в `finally`; catch body является
дочерним block scope и может захватывать parameter обычной closure.

Lowering не клонирует immutable arena: он строит side table disposition для
каждого reachable node. Runtime nodes помечаются executable, interfaces/type
aliases/annotations — erased, assertions — identity, а синтаксис вне текущего
subset — unsupported с точным span. Bytecode compiler принимает только такой
проверенный view.

Executable whitelist включает anonymous/named function expressions, ordinary
class declarations и anonymous/named class expressions с optional `extends`,
`super(...)`, super-property read/call/write/update, `new.target`, `new`
(с/без parentheses и с erased type arguments), `instanceof`,
`try/catch`, `try/finally`, `try/catch/finally`, object/array literals,
identifier/string/numeric/computed object keys, shorthand properties,
member/element read/write/update, receiver calls и `this`, в том числе `catch {}`
без parameter. Array `omitted_expression` сохраняется как hole. Catch type
annotation стирается. Destructuring catch parameter пока не входит в runtime
subset: lowering выдаёт одну diagnostic на span pattern и помечает pattern/body
subtree unsupported, не создавая каскад diagnostics из body.

Binder predeclares class declaration как mutable lexical TDZ binding и до binding
heritage создаёт отдельный immutable class-name scope. Поэтому
`class Self extends Self {}` разрешает heritage reference на inner cell, а runtime
получает TDZ `ReferenceError`, не outer binding. Heritage call/member expression
связывается ровно один раз внутри этого scope и может capture outer variables.
Generic heritage представлен ordinary runtime expression либо identity
`instantiation_expression`; его `type_argument` children не bind-ятся и erased.
`implements` всегда type-only.

Constructor и methods — `BoundFunction` с explicit `FunctionFlavor` и независимым
`ConstructorKind`: ordinary function/base class — `base`, class с `extends` —
`derived`, method/script — `none`. Static/non-static ownership хранится
структурно, а non-computed method name не является lexical reference. Named class
expression получает только private inner class binding; outer declaration binding
и inner self-binding намеренно различны. Constructor/method closures захватывают
outer cells и class self, поэтому class в fresh block/iteration environment
получает свежий constructor/prototype/method graph.

Lowering исполняет inheritance через semantic class/super/new-target primitives,
не через class-to-function textual rewrite и не через synthetic AST. Type
parameters class/method, parameter/return annotations, heritage type arguments и
`implements` erased. Explicit/default base и derived constructors,
instance/static ordinary methods, `super(...)`, super member/element references и
`new.target` остаются executable. Default constructor передаётся compiler как
explicit synthetic metadata; derived forwarding не добавляет rest/spread syntax.

Executable class evaluation сохраняет structural order: activate inner cell,
оставить его в TDZ, вычислить heritage, создать base/derived constructor graph,
установить methods в source order, initialize inner cell и только затем initialize
outer declaration binding либо вернуть class-expression value. Ни failed heritage,
ни allocation/method fault не публикуют partial class identity.

`super_constructor` metadata находится на outer call expression,
`super_property` — на outer member/element expression, `new_target` — на exact
meta-property node. Nested ordinary function создаёт новый ownership context и не
получает lexical super/newTarget. Unsupported heritage form или invalid super use
даёт одну stable diagnostic на exact outermost span; binder не обходит его runtime
subtree и не создаёт cascade diagnostics. Field, parameter property, accessor,
private/computed name, decorator, static block, async/generator/abstract/declare/
export element и unsupported parameter pattern используют ту же opaque recovery.
Второй constructor и static non-computed `prototype` method диагностируются
стабильно. Object-literal method syntax остаётся unsupported и не является
альтернативным class lowering.

Object/array spread и iterator semantics, object methods, getters, setters,
shorthand default initializer, private/malformed member names и неподдерживаемые
property keys останавливаются на outermost unsupported construct. Для каждого
такого узла lowering выдаёт одну стабильную diagnostic с точным `SourceSpan`, не
запуская каскад binding errors из его тела. Function-valued property остаётся
поддерживаемой заменой method syntax.
Colon-form non-computed `{ __proto__: value }` и `{ "__proto__": value }`
синтаксически являются legacy prototype setter и поэтому получают одну такую
diagnostic на span property; binder не связывает их initializer и не создаёт
каскад. Computed `{ ["__proto__"]: value }` и shorthand `{ __proto__ }` не имеют
этой специальной формы: это поддерживаемые ordinary own keys, причём shorthand
по-прежнему требует разрешимого binding `__proto__`.
Hoisted block-level function declaration с capture из reactivated
block/loop/catch scope также получает одну diagnostic на span declaration: это
не позволяет stale pre-activation cell попасть в bytecode.

Type assertions, `as`, `satisfies` и non-null не преобразуют runtime value.
Lowering удаляет wrapper при выпуске bytecode; будущий checker/optimizer сможет
дополнительно использовать type evidence, не меняя runtime значение.

Async/generator syntax пока остаётся только parser coverage. Следующий runtime
slice сначала добавит heap-backed Promise records, FIFO job queue и explicit
continuation handles; лишь после этого frontend сможет сделать async function и
`await` executable без приблизительного lowering.
