#pragma once

#include "sme/sme_error.h"

#include <string>
#include <vector>

// Препроцессор склеивает главный файл и все #include в один текст, и строки в лексемах, дереве
// и инструкциях — это строки склейки. SourceMap переводит такую строку в файл и строку в нём.
// Перевод нужен только для сообщения об ошибке, поэтому работающий скрипт он не замедляет.
namespace sme
{
	class SourceMap
	{
	public:
		SourceMap() = default;
		// Текст из одного файла, который начинается с его строки line.
		explicit SourceMap(std::string file, int line = 1);

		// Со строки joined в склейке идёт файл file, начиная с его строки line. Куски добавляют
		// по порядку. Если два начинаются с одной строки, действует последний: первый пуст.
		void Add(int joined, std::string file, int line);

		// Файл и строка в нём. Строка 0 значит «неизвестна»: она остаётся нулём, а файл — главный.
		error::Location Locate(int line) const;

	private:
		struct Part
		{
			int joined;
			int line;
			std::string file;
		};
		std::vector<Part> _parts;
	};
}
