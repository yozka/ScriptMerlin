# ScriptMerlin

ScriptMerlin — встраиваемая скриптовая библиотека на C++20. Она позволяет загружать и выполнять скрипты в приложении, регистрировать доступные скрипту C++-функции и передавать в скрипт объекты хоста.

## Возможности

- компиляция и выполнение скриптов через виртуальную машину;
- функции, переменные, числа, строки, таблицы и ссылки;
- препроцессор с директивами `#def` и `#include`;
- регистрация нативных функций и объектов приложения;
- передача глобальных значений и констант от хоста;
- RAII-владение строками, таблицами, ссылками и объектами хоста;
- собственные файловая система и логгер;
- встроенные библиотеки стандартных и игровых функций.

## Требования

- CMake 3.20 или новее;
- компилятор с поддержкой C++20.

## Сборка

```sh
cmake -S . -B build
cmake --build build
```

Пример приложения и юнит-тесты включены по умолчанию. Чтобы собрать только библиотеку:

```sh
cmake -S . -B build -DSME_EXAMPLE=OFF -DSME_TEST=OFF
cmake --build build
```

По умолчанию используется C++20. Для сборки с поддержкой C++23 включите
параметр `SME_STANDART23`:

```sh
cmake -S . -B build -DSME_STANDART23=ON
```

Юнит-тесты используют GoogleTest, который CMake загружает при включённой опции `SME_TEST`.

### Пределы для скриптов

За пределом скрипт получает ошибку, а приложение продолжает работать. Пределы задаются при сборке:

| Настройка | По умолчанию | Что ограничивает |
|---|---|---|
| `SME_MAX_RECURSION_DEPTH` | `256` | глубину вызовов скриптовых функций друг из друга |
| `SME_MAX_CALL_DEPTH` | `64` | глубину вызовов через C++: `call()` в скрипте, `Engine::Call` в нативной функции |
| `SME_MAX_STEPS` | `10000000` | сколько шагов скрипт может сделать за один `Call` или `Resume` |
| `SME_MAX_NESTING_DEPTH` | `200` | вложенность скобок, блоков и операторов в тексте скрипта |
| `SME_MAX_INCLUDE_DEPTH` | `64` | глубину `#include` внутри подключённых файлов |
| `SME_MAX_MACRO_SIZE` | `1048576` | сколько байт текста макросы `#def` могут добавить в один скрипт |
| `SME_MAX_TABLE_SIZE` | `1048576` | число элементов в одной таблице |
| `SME_MAX_STRING_SIZE` | `16777216` | размер одной строки в байтах |

```sh
cmake -S . -B build -DSME_MAX_TABLE_SIZE=100000 -DSME_MAX_STRING_SIZE=1000000
```

- Шаг — итерация любого цикла или вызов скриптовой функции. Вложенные `call()` тратят запас внешнего
  вызова. Бесконечный главный цикл со `stop` внутри разрешён: каждый `Resume` начинает с полного запаса.
- `Engine::SetMaxSteps` меняет предел шагов для одного движка, `0` его снимает. По умолчанию бесконечный
  цикл в Release обычно останавливается за 0,1–2 секунды (замеры на Apple M2 Pro), в Debug примерно
  в 20 раз дольше. Если скрипт выполняется каждый кадр, задайте меньше.
- Шаги не измеряют время: работа нативных функций и склейка длинных строк отдельно не считаются.
- Каждый оператор в `a + b + c` — уровень вложенности. Ветки `else if` уровнями не считаются.
- `SME_MAX_CALL_DEPTH`, `SME_MAX_NESTING_DEPTH` и `SME_MAX_INCLUDE_DEPTH` берегут стек потока. Если
  увеличиваете их, увеличьте и стек. Значениям по умолчанию в Release хватает 512 КБ, а в Debug
  64 вложенным `call()` нужно около 830 КБ (замеры на macOS, arm64).
- Размер ограничен у каждой таблицы и строки отдельно. Общую память скрипта движок не ограничивает.
  Литералы в тексте скрипта и значения, которые создаёт приложение, не проверяются.

## Быстрый старт

```cpp
#include <sme/sme.h>

#include <iostream>
#include <span>

int main()
{
    sme::Engine engine;

    engine.RegisterFn("add", [](sme::Engine& engine, sme::Arguments args) {
        if (args.size() != 2) {
            engine.RuntimeError(sme::error::Code::FUNCTION_ARGUMENTS, "add expects 2 arguments");
            return sme::Value::Null();
        }
        const auto* left = std::get_if<int>(&args[0]);
        const auto* right = std::get_if<int>(&args[1]);
        if (!left || !right) {
            engine.RuntimeError(sme::error::Code::FUNCTION_ARGUMENTS, "add expects integer arguments");
            return sme::Value::Null();
        }
        return sme::Value::Integer(*left + *right);
    });

    const auto error = engine.LoadSource(R"(
        func main() {
            return add(20, 22);
        }
    )");
    if (error) {
        std::cerr << error->Message() << '\n';
        return 1;
    }

    auto result = engine.Call("main");
    if (result.error) {
        std::cerr << result.error->Message() << '\n';
        return 1;
    }
    std::cout << result.Value().CastString() << '\n';
}
```

В примере скрипт вызывает зарегистрированную C++-функцию и возвращает `42`. `LoadSource` возвращает `std::optional<sme::error::Error>`: пустое значение означает успешную загрузку и компиляцию, а при первой ошибке дальнейшая обработка останавливается. Нативная функция получает вычисленные и разыменованные аргументы в `sme::Arguments`; проверяйте их количество и типы перед чтением.

## Подключение в CMake

### Как подпроект

```cmake
add_subdirectory(path/to/ScriptMerlin)
target_link_libraries(my_app PRIVATE ScriptMerlin::ScriptMerlin)
```

Чтобы при добавлении проекта не собирать его пример и тесты:

```cmake
set(SME_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SME_TEST OFF CACHE BOOL "" FORCE)
add_subdirectory(path/to/ScriptMerlin)
```

[Пределы для скриптов](#пределы-для-скриптов) задаются там же, до `add_subdirectory`:

```cmake
set(SME_MAX_TABLE_SIZE 100000)
```

### Установка и `find_package`

Установите библиотеку:

```sh
cmake -S . -B build -DSME_EXAMPLE=OFF -DSME_TEST=OFF
cmake --build build
cmake --install build --prefix /path/to/install
```

Затем подключите установленный пакет в CMake-проекте:

```cmake
find_package(ScriptMerlin CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE ScriptMerlin::ScriptMerlin)
```

Если пакет установлен в нестандартный каталог, укажите его при конфигурации:

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/install
```

Основной публичный заголовок — `<sme/sme.h>`. Для отдельных частей API можно подключать заголовки из каталога `include/sme`.

## Интеграция с приложением

- `Engine::RegisterFn` регистрирует C++-функцию, вызываемую из скрипта.
- `Engine::SetGlobal` задаёт изменяемый глобал, доступный скрипту.
- `Engine::SetConstant` задаёт скалярную неизменяемую константу; регистрируйте её до `Load` / `LoadSource`.
- `Engine::RegisterInteger` и `Engine::RegisterString` регистрируют целочисленные и строковые константы.
- `#def` задаёт compile-time константы препроцессора; они не являются глобальными переменными.
- `Engine::Bind` передаёт объект приложения как глобальную переменную скрипта. Для интеграции объект реализует интерфейс `sme::IScriptObject`.
- `Engine::SetFileSystem` позволяет задать файловую систему, используемую для загрузки скриптов и `#include`.
- `Engine::SetLog` подключает логгер для вывода и сообщений движка; задавайте его до `Load`. Опечатки в именах ошибкой не считаются, но о них пишутся предупреждения:
  - о переменной, которой нигде нет, — при загрузке, один раз на каждое место в коде: `main.gs:5: unknown variable 'coutn', its value is null`;
  - о неизвестной функции — при каждом вызове: `main.gs:3: unknown function 'prnitln', the result is 0`. Если логгер в ответ вызовет `Engine::RuntimeError`, скрипт остановится. При загрузке так делать нельзя: скрипт ещё не выполняется.
- `Engine::SetMaxSteps` задаёт, сколько шагов скрипт может сделать за один вызов; `0` снимает предел.
- `Engine::LoadSource` загружает исходный код из строки, а `Engine::Load` — из файла.
- `Engine::Call` вызывает функцию скрипта по имени.
- `stop` в скрипте приостанавливает вызов. `Engine::IsStopped` об этом сообщает, `Engine::Resume` продолжает скрипт, а `Engine::Cancel` отменяет его. Пока на паузе есть хоть один вызов, новый скрипт не загрузить. Отменить все: `while (engine.Cancel()) {}`.

`RegisterFn`, `RegisterFactory`, `Bind`, `SetGlobal`, `SetConstant`, `RegisterInteger` и `RegisterString`
возвращают ошибку так же, как `Load`: пустое значение означает, что всё в порядке. После ошибки
в движке остаётся то, что было зарегистрировано раньше. В Debug такая ошибка ещё и останавливает
приложение ассертом.

```cpp
if (const auto error = engine.RegisterFn("add", add)) {
    std::cerr << error->Message() << '\n'; // native 'add' is already registered
}
```

Локаль приложения на скрипты не влияет: в дробных числах всегда точка, `strupr` и `strlwr`
меняют только латинские буквы. Исключение — локали, где дробная часть отделяется не точкой
и не запятой, например персидская.

Строки хранятся непосредственно в `Value`; при взятии ссылки строковый слот
переводится на `std::shared_ptr<std::string>`. Таблицы хранятся как разделяемый
`std::vector<Value>` в `Value` и читаются напрямую, без `Engine`:

```cpp
const auto* table = std::get_if<sme::TableHandle>(&value);
if (table && *table && index < (*table)->size()) {
    const sme::Value& item = (**table)[index];
}
```

Для разделяемой ссылки на отдельное значение используйте `sme::Value::Shared(value)`.
Целевое значение доступно так же:

```cpp
const auto* link = std::get_if<sme::SharedValue>(&value);
if (link && *link) {
    const sme::Value& target = **link;
}
```

Не читайте значения через `std::get` и `at()`: при чужом типе или неверном индексе
они бросают исключение C++, и приложение завершается.

Объекты хоста также используют разделяемое RAII-владение, поэтому значения могут
безопасно пережить следующий вызов и даже уничтожение `Engine`. Явные якоря времени
жизни не нужны.

Чтобы shared ownership оставался ограниченным временем жизни внешних значений,
циклическое владение таблицами запрещено и завершается runtime-ошибкой.
`Engine::Call`, `CallIndex` и `Resume` возвращают `sme::error::Result<sme::Value>`;
первая runtime-ошибка останавливает текущую цепочку выполнения и содержит
диагностику с местом возникновения и стеком скрипта. Место — это файл и строка в нём:
для кода из `#include` это включённый файл, а не главный. В callback-ах сообщайте
об ошибке через `Engine::RuntimeError(code, message)`, затем возвращайте
обычное значение-заглушку: VM отбросит его и вернёт ошибочный `Result`.
