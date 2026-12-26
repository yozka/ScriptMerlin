#pragma once

#include <memory>
#include <string>

namespace sme::log {

// Уровни сообщений, которые хост может принять через SetLog. Сейчас в лог попадают вывод print
// и println (Output), вызов неизвестной функции и чтение неизвестной переменной (Warning).
enum class Level {
    Output,
    Info,
    Warning,
    Error,
    Halt
};

class ILogging {
public:
    using Ptr = std::shared_ptr<ILogging>;

    virtual ~ILogging() = default;
    virtual void Message(Level level, const std::string& text) = 0;
};

}  // пространство имён sme::log
