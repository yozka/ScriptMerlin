#include "sme_source_map.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace sme
{
	SourceMap::SourceMap(std::string file, int line)
	{
		Add(1, std::move(file), line);
	}

	void SourceMap::Add(int joined, std::string file, int line)
	{
		_parts.push_back({joined, line, std::move(file)});
	}

	error::Location SourceMap::Locate(int line) const
	{
		error::Location location;
		location.line = line;
		// Нужен последний кусок, который начинается не позже line.
		const auto next = std::upper_bound(_parts.begin(), _parts.end(), line,
			[](int value, const Part& part) { return value < part.joined; });
		if (next != _parts.begin()) {
			const Part& part = *std::prev(next);
			location.source = part.file;
			location.line = line - part.joined + part.line;
		} else if (!_parts.empty()) {
			location.source = _parts.front().file;
		}
		return location;
	}
}
