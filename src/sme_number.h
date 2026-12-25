#pragma once

#include <cstddef>
#include <string>

// Дробные числа в тексте. printf и scanf берут разделитель из локали приложения: после setlocale
// это может быть запятая. В скрипте разделитель — всегда точка.
namespace sme
{
	// Число так, как его показывают print и склейка строк: 1.5, 1.23457e+06.
	std::string FloatText(float number);

	// Возвращает точку числу, которое printf напечатал в text с позиции begin до end.
	// Запятые вокруг числа принадлежат формату и остаются.
	void RestorePoint(std::string& text, size_t begin, size_t end);

	// Читает дробное число, как sscanf. В формате не больше одного преобразования, и оно дробное.
	float ScanFloat(const std::string& text, const std::string& format);
}
