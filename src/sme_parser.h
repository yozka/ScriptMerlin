#pragma once

#include "sme_ast.h"
#include "sme/sme_error.h"
#include "sme_source_map.h"

#include <string_view>

namespace sme {

// Рекурсивный спуск: программа = глобалы и функции.
// Перевод строки внутри (...), [...] и {...} в выражениях не заканчивает оператор.
error::Result<Program> parse(std::string_view source, const SourceMap& sources);

}  // пространство имён sme
