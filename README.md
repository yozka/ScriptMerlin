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

Максимальную глубину рекурсии скриптов можно настроить через `SME_MAX_RECURSION_DEPTH`
(по умолчанию `256`):

```sh
cmake -S . -B build -DSME_MAX_RECURSION_DEPTH=128
```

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
- `Engine::SetLog` подключает логгер для вывода и сообщений движка.
- `Engine::LoadSource` загружает исходный код из строки, а `Engine::Load` — из файла.
- `Engine::Call` вызывает функцию скрипта по имени.

Строки хранятся непосредственно в `Value`; при взятии ссылки строковый слот
переводится на `std::shared_ptr<std::string>`. Таблицы хранятся как разделяемый
`std::vector<Value>` в `Value` и читаются напрямую, без `Engine`:
`std::get<sme::TableHandle>(value)->at(index)`. Для разделяемой ссылки на
отдельное значение используйте `sme::Value::Shared(value)`; целевое значение доступно
через `*std::get<sme::SharedValue>(link)`. Объекты хоста также используют
разделяемое RAII-владение, поэтому значения могут безопасно пережить следующий
вызов и даже уничтожение `Engine`. Явные якоря времени жизни не нужны.

Чтобы shared ownership оставался ограниченным временем жизни внешних значений,
циклическое владение таблицами запрещено и завершается runtime-ошибкой.
`Engine::Call`, `CallIndex` и `Resume` возвращают `sme::error::Result<sme::Value>`;
первая runtime-ошибка останавливает текущую цепочку выполнения и содержит
диагностику с местом возникновения и стеком скрипта. В callback-ах сообщайте
об ошибке через `Engine::RuntimeError(code, message)`, затем возвращайте
обычное значение-заглушку: VM отбросит его и вернёт ошибочный `Result`.
