#include "sme_number.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace sme
{
	namespace
	{

		// Разделитель, которого сейчас ждёт scanf. localeconv короче, но небезопасен в потоках.
		std::string scannedPoint()
		{
			if (std::strtof(".5", nullptr) != 0.f) return ".";
			char zero[16];
			std::snprintf(zero, sizeof zero, "%.1f", 0.0); // 0,0
			std::string point = zero;
			std::erase(point, '0');
			return point;
		}

		// Меняет местами точку и разделитель. Если сделать это и в тексте, и в формате, число прочитается
		// с точкой, а запятая из формата по-прежнему совпадёт с запятой в тексте.
		std::string swapPoint(std::string_view text, std::string_view point)
		{
			std::string swapped;
			for (size_t i = 0; i < text.size(); ++i) {
				if (text[i] == '.') {
					swapped += point;
				} else if (text.substr(i, point.size()) == point) {
					swapped += '.';
					i += point.size() - 1;
				} else {
					swapped += text[i];
				}
			}
			return swapped;
		}

	}
	//------


	std::string FloatText(float number)
	{
		char buffer[32];
		std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(number));
		std::string text = buffer;
		RestorePoint(text, 0, text.size());
		return text;
	}


	void RestorePoint(std::string& text, size_t begin, size_t end)
	{
		if (text.find('.', begin) < end) return;
		// Кроме разделителя в числе бывают только эти символы, в том числе у 1e+06, 0x1p-3, inf и nan.
		constexpr std::string_view others = "0123456789abcdefABCDEFxXpPinIN+- ";
		end = std::min(end, text.size());
		const size_t point = std::min(text.find_first_not_of(others, begin), end);
		const size_t next = std::min(text.find_first_of(others, point), end);
		if (point < next) text.replace(point, next - point, ".");
	}


	float ScanFloat(const std::string& text, const std::string& format)
	{
		float number = 0.f;
		if (const std::string point = scannedPoint(); point == ".") {
			std::sscanf(text.c_str(), format.c_str(), &number);
		} else {
			std::sscanf(swapPoint(text, point).c_str(), swapPoint(format, point).c_str(), &number);
		}
		return number;
	}

}
