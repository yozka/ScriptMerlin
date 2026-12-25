#pragma once

#include "sme/sme_engine.h"

#include <cstddef>

// Пределы размера для значений, которые создаёт скрипт. Сами числа задаются при сборке, см. CMakeLists.txt.
// Проверка нужна до выделения памяти: исключений в движке нет, и её нехватка уронила бы приложение.

namespace sme
{

	// Запись ошибки вынесена в .cpp, чтобы при склейке строк и push оставалось одно сравнение.
	void ReportTableTooLarge(Engine& engine);
	void ReportStringTooLong(Engine& engine);

	// false — таблица больше предела, ошибка выполнения уже записана.
	inline bool TableFits(Engine& engine, size_t size)
	{
		if (size <= SME_MAX_TABLE_SIZE) return true;
		ReportTableTooLarge(engine);
		return false;
	}

	// false — строка длиннее предела, ошибка выполнения уже записана.
	inline bool StringFits(Engine& engine, size_t size)
	{
		if (size <= SME_MAX_STRING_SIZE) return true;
		ReportStringTooLong(engine);
		return false;
	}

}
