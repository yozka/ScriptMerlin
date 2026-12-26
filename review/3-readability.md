# Читаемость, документация, тесты

Разделы идут от самых полезных к мелким. Если правка меняет поведение, это сказано отдельно. Номера строк соответствуют коду после исправления ошибок.

Кое-что стоит сохранить как есть: описание инструкций в [sme_state.h:26](../src/sme_state.h#L26-L87), комментарии, которые объясняют причину, а не повторяют код, и структуру `Place` в компиляторе, где адрес цели присваивания вычисляется один раз.

## 1. Разбить Machine::Execute

Весь интерпретатор — одна функция на 647 строк ([sme_machine.cpp:766](../src/sme_machine.cpp#L766-L1412)). Понять одну инструкцию мешают соседние, а одинаковый код уже разошёлся по нескольким местам.

| Что вынести | Где сейчас |
|---|---|
| `PushFrame`: создать кадр вызываемой функции | один и тот же код в [1080](../src/sme_machine.cpp#L1080-L1094) и [1372](../src/sme_machine.cpp#L1372-L1386) |
| `CompareNumbers`: сравнить два числа | четыре копии: [922](../src/sme_machine.cpp#L922-L962), [972](../src/sme_machine.cpp#L972-L997), [1005](../src/sme_machine.cpp#L1005-L1016), [1027](../src/sme_machine.cpp#L1027-L1054) |
| Отдельные `case` для `GetProp`, `SetProp` и `CallMethod` | общий `case` с пятью проверками `ins.op`: [1158](../src/sme_machine.cpp#L1158-L1204) |

Например:

```cpp
// Новый кадр скриптовой функции: для Call и для CallName.
void Machine::PushFrame(size_t function, Arguments args, uint16_t dest) {
    const Chunk& callee = _state.functions[function];
    Frame next;
    next.function = function;
    next.generation = _state.FreshFrameId();
    next.writesParent = true;
    next.parentDest = dest;
    next.regs.resize(callee.registerCount);
    const size_t count = std::min<size_t>(args.size(), callee.parameterCount);
    std::copy_n(args.begin(), count, next.regs.begin());
    _state.runStack.back().frames.push_back(std::move(next));
}
```

## 2. Убрать вторую копию арифметики

`Machine::Binary` повторяет для целых всё, что уже делает `IntBinary` ([sme_machine.cpp:309](../src/sme_machine.cpp#L309-L411) и [68](../src/sme_machine.cpp#L68-L116)). После проверки, что оба операнда числа, хватит одной строки, и около 60 строк ниже не нужны:

```cpp
if (!lhs.IsFloat() && !rhs.IsFloat()) return IntBinary(op, *lhs.AsInteger(), *rhs.AsInteger());
```

Три функции проверки переполнения ([33](../src/sme_machine.cpp#L33-L66)) заменяет одна, если считать в `int64_t`:

```cpp
Value Machine::CheckedInt(int64_t result) {
    if (result < std::numeric_limits<int>::min() || result > std::numeric_limits<int>::max()) {
        _state.RecordRuntimeError(error::Code::VM_INTEGER_OVERFLOW, "integer overflow");
        return Value::Null();
    }
    return Value::Integer(static_cast<int>(result));
}

case Op::Add: return CheckedInt(int64_t{x} + y);
```

Поведение не изменится: при переполнении вернётся null вместо 0, но после ошибки скрипт останавливается, и этого значения никто не увидит.

## 3. Хранить паузу явно

Сделано вместе с исправлением ошибок [1.2](1-errors.md#12-stop-во-вложенном-вызове-портит-стек) и [3.2](1-errors.md#32-ошибка-одного-скрипта-достаётся-другому): пауза хранится в поле `RunState::paused`.

Осталось объединить `Run` и `Resume`: структура `Guard` и обработка результата в них почти совпадают ([sme_machine.cpp:450](../src/sme_machine.cpp#L450-L475), [483](../src/sme_machine.cpp#L483-L504)).

## 4. Проверять ошибку там, где она возникает

Сделано вместе с исправлением [ошибки 2.1](1-errors.md#21-после-ошибки-скрипт-выполняется-дальше): ошибку возвращает та инструкция, в которой она возникла. На переходах и в циклах проверки больше нет. Забытую проверку в Debug поймает ассерт в начале цикла: [sme_machine.cpp:775](../src/sme_machine.cpp#L775).

Одна проверка в начале цикла была бы короче, но она выполнялась бы на каждой инструкции. По замерам это в среднем 1% времени, а на сортировке таблицы почти 4%.

Осталось убрать поле `hasRuntimeError`: оно дублирует `runtimeError.has_value()` ([sme_state.h:158](../src/sme_state.h#L158-L159)).

## 5. Компилировать выражение сразу в нужный регистр

`CompileAssign` повторяет `CompileBinary` и `CompileUnary`, отличается только регистр результата ([sme_compiler.cpp:530](../src/sme_compiler.cpp#L530-L560)). Если завести `CompileInto(expr, dest)`, обычная компиляция станет вызовом `CompileInto(expr, AllocTemp())`, а копии исчезнут.

Проверка «число помещается в 16 бит» написана четыре раза: [429](../src/sme_compiler.cpp#L429), [538](../src/sme_compiler.cpp#L538), [727](../src/sme_compiler.cpp#L727), [786](../src/sme_compiler.cpp#L786). Ей нужна своя функция.

## 6. Имена вместо чисел

| Сейчас | Где | Лучше |
|---|---|---|
| `65535` значит «формата нет» | [sme_compiler.cpp:811](../src/sme_compiler.cpp#L811), [sme_machine.cpp:1345](../src/sme_machine.cpp#L1345) | `constexpr uint16_t kNoFormat` |
| Вид каста 0, 1, 2 | [sme_compiler.cpp:808](../src/sme_compiler.cpp#L808-L810), [sme_machine.cpp:643](../src/sme_machine.cpp#L643) | `enum class CastKind { Int, Float, Str }` |
| `Kind::Null` с `intValue == 1` значит указатель | [sme_parser.cpp:829](../src/sme_parser.cpp#L829-L832), [sme_compiler.cpp:248](../src/sme_compiler.cpp#L248) | отдельный `Kind::Pointer` |
| Метод `BinaryOp` принимает тип `BinaryOp` | [sme_compiler.cpp:1113](../src/sme_compiler.cpp#L1113) | `ToOpcode` |
| `Emit(Op::Copy, slot, arg, 0, 0, 0, line)` | весь компилятор | `Emit(line, Op::Copy, slot, arg)`, остальные поля по умолчанию |

## 7. Общая проверка аргументов в библиотеках

Проверка числа аргументов написана 46 раз: 15 в `smelib_default.cpp`, 21 в `smelib_gs.cpp`, 10 в `smelib_math.cpp`. Десять функций (`abs`, `floor`, `ceil`, `round`, `sqrt`, `sin`, `cos`, `pow`, `min`, `max`) есть в двух копиях, с префиксом `gs_` и без. Поэтому ошибку в `abs` пришлось исправлять в двух местах.

```cpp
// Функция от одного числа. Проверка аргументов одна на всех.
void RegisterUnary(Engine& engine, const std::string& name, float (*fn)(float)) {
    engine.RegisterFn(name, [name, fn](Engine& engine, Arguments args) {
        const auto number = args.size() == 1 ? args[0].AsNumber() : std::nullopt;
        if (!number) {
            engine.RuntimeError(error::Code::FUNCTION_ARGUMENTS, name + " expects 1 number");
            return Value::Null();
        }
        return Value::Float(fn(*number));
    });
}

void RegisterCommonMath(Engine& engine, const std::string& prefix) {
    RegisterUnary(engine, prefix + "sin", [](float x) { return std::sin(x); });
    RegisterUnary(engine, prefix + "floor", [](float x) { return std::floor(x); });
}
```

Поведение меняется: `sqrt("16")` станет ошибкой, а не нулём, как и предлагает [ошибка 2.10](1-errors.md#210-неверные-типы-и-опечатки-в-именах-не-видны).

Функции `print` и `println` тоже совпадают полностью: [smelib_default.cpp:91](../src/smelib_default.cpp#L91-L112).

## 8. Публичный API, о который легко споткнуться

- **`Result<T>` наследуется от `T`** ([sme_error.h:188](../include/sme/sme_error.h#L188)). Из-за этого в коде появляется `std::move(static_cast<Value&>(result))` ([smelib_default.cpp:312](../src/smelib_default.cpp#L312)). Обычное поле с методом `Value()` читается проще.
- **`Location` и `StackFrame` совпадают поле в поле** ([sme_error.h:147](../include/sme/sme_error.h#L147-L162)). Хватит одного типа.
- **Результат загрузки можно забыть проверить.** `[[nodiscard]]` у `Load`, `LoadSource`, `Call` и `Resume` подскажет это при компиляции.

Первый пункт ломает совместимость с кодом, который уже использует библиотеку.

## 9. Документация расходится с кодом

Сделано: примеры в [README.md:117](../README.md#L117) и [console/main.cpp:85](../console/main.cpp#L85) переведены на `CastString()` и печатают 42 и 43, а не пустую строку. Имена методов в README теперь те же, что в коде: `Engine::Bind`, `Engine::SetFileSystem`, `Engine::SetLog`, `sme::Value::Shared`. Таблицы и ссылки README советует читать через `std::get_if`: прежние `std::get` и `at()` завершали приложение, если тип чужой или индекс неверный. Остальное ещё расходится.

| Где | Написано | На самом деле |
|---|---|---|
| [README.md:121](../README.md#L121) | нативная функция получает разыменованные аргументы | ссылка приходит как есть, её раскрывает `engine.Follow` |
| [sme_parser.cpp:209](../src/sme_parser.cpp#L209), [sme_engine.h:96](../include/sme/sme_engine.h#L96), [sme_engine.cpp:171](../src/sme_engine.cpp#L171-L172) | начальное значение глобала задаёт `#def` | так не работает, см. [ошибки, раздел 4](1-errors.md#4-правильный-код-не-загружается) |
| [sme_compiler.cpp:8](../src/sme_compiler.cpp#L8) | временные регистры обнуляются перед каждым оператором | не обнуляются, об этом же говорит [комментарий ниже](../src/sme_compiler.cpp#L928-L930) |

В комментариях остались старые имена функций: `execute`, `collect`, `parseBinary`, `callIndex`, `loadSource`. Места: [sme_machine.cpp:6](../src/sme_machine.cpp#L6), [sme_compiler.cpp:5](../src/sme_compiler.cpp#L5), [sme_parser.cpp:7](../src/sme_parser.cpp#L7), [sme_engine.cpp:266](../src/sme_engine.cpp#L266), [smelib_default.cpp:300](../src/smelib_default.cpp#L300), [console/main.cpp:60](../console/main.cpp#L60).

## 10. Неиспользуемый код

- `Frame::supplied` записывается, но не читается: [sme_state.h:124](../src/sme_state.h#L124).
- `Expr::Kind::Bool` и `boolValue` парсер не создаёт: [sme_ast.h:40](../src/sme_ast.h#L40), [sme_compiler.cpp:241](../src/sme_compiler.cpp#L241-L245).
- Четыре кода ошибок никто не возвращает: `PREPROCESSING_FAILURE`, `LEXING_FAILURE`, `PARSE_SYNTAX`, `COMPILATION_FAILURE`.
- `gs_rand` всегда возвращает 0: [smelib_gs.cpp:276](../src/smelib_gs.cpp#L276). Если это заглушка для совместимости, нужен комментарий.

## 11. Единое оформление

- Отступы табами в 24 файлах, пробелами в 12, вперемешку в трёх: `console/main.cpp`, `src/sme_state.h`, `tests/test_engine.cpp`. Поможет `.clang-format` и отдельный коммит только с форматированием.
- Свободные функции названы по-разному: `compile`, `parse`, `trim`, но `PreprocessFile`, `JoinPath`. Стоит выбрать один стиль.
- `smelib_filesystem` — не библиотека для скриптов, а реализация `IFileSystem`. Имя `sme_filesystem.cpp` не сбивало бы с толку.
- Опечатка в параметре сборки: `SME_STANDART23` вместо `SME_STANDARD23` ([CMakeLists.txt:8](../CMakeLists.txt#L8)).
- Неверное число аргументов в сообщениях: `tabresize` ждёт 2, а пишет 1 ([smelib_default.cpp:280](../src/smelib_default.cpp#L280)), `gs_atan2` тоже ([smelib_gs.cpp:219](../src/smelib_gs.cpp#L219)). Ещё в десяти сообщениях ошибка в числе: «1 arguments», «2 argument».

## 12. Тесты проверяют не то, что обещают

| Тест | Что делает на самом деле |
|---|---|
| `ErrorHandling.DivisionByZero` | выходит до деления: [test_errors_simple.gs:12](../tests/ver2/test_errors_simple.gs#L12-L14) |
| `ErrorHandling.UndefinedFunction` | никого не вызывает, возвращает 0: [test_errors_simple.gs:33](../tests/ver2/test_errors_simple.gs#L33) |
| `ErrorHandling.StackOverflow` | считает до 10 в цикле: [test_errors_simple.gs:48](../tests/ver2/test_errors_simple.gs#L48) |
| `IndexingOperator.String` | сравнивает с текстом `not_implemented`: [test_script.gs:440](../tests/ver2/test_script.gs#L440) |

- Из 105 кодов ошибок, которые возвращает движок, 68 в тестах не упоминаются.
- В 14 местах из 63 тесты не проверяют, что скрипт загрузился.
- Файлы `test_errors.gs` и `test_math_fixed.gs` не запускаются. В первом используется `try/catch`, которого в языке нет.
- Тесты выполняют 83% строк. Меньше всего покрыты `smelib_math.cpp` (63%), `sme_state.cpp` (65%) и `sme_machine.cpp` (74%).

На исправленные ошибки из [списка](1-errors.md) тесты уже есть.

## 13. Сборка как подпроект

- Пример и тесты включены по умолчанию даже при `add_subdirectory`, поэтому README просит отключать их вручную. Значение по умолчанию лучше брать из `PROJECT_IS_TOP_LEVEL` (CMake 3.21 и новее).
- Архив GoogleTest скачивается без `URL_HASH` ([CMakeLists.txt:168](../CMakeLists.txt#L168-L172)), подмена останется незамеченной.
