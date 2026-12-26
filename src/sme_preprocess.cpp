#include "sme_preprocess.h"

#include "sme_assert.h"
#include "sme_lexer.h"
#include "smelib_filesystem.h"
#include "sme/sme_error.h"

// Препроцессор. Директивы — отдельные строки: #include, #def, #ifdef/#ifndef,
// #abort. #ifdef однострочный: берётся следующая непустая строка,
// блока и #else нет. #def задаёт compile-time макрос. Текст значения разбирает
// тот же лексер, что и скрипт, чтобы 0b, 1e2 и ведущий ноль не разъехались.
// #include ищет файл в переданной IFileSystem: рядом с текущим, в корне юнита и
// последним — по пути как есть, от рабочего каталога приложения.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sme
{
	namespace {

	bool isIdentStart(unsigned char c) {
		return std::isalpha(c) || c == '_' || c >= 128;
	}

	bool isIdentCont(unsigned char c) {
		return std::isalnum(c) || c == '_' || c >= 128;
	}

	// Снимает // и /* */ до разбора директив. Строками считаются ", ' и `.
	// Иначе URL в обратных кавычках `http://...` обрежется комментарием.
	error::Result<std::string> stripComments(std::string_view source, std::string_view name) {
		error::Result<std::string> result;
		std::string& out = result;
		// Из-за BOM директива в первой строке не начиналась бы с '#'.
		if (source.starts_with("\xEF\xBB\xBF")) source.remove_prefix(3);
		out.reserve(source.size());
		int line = 1;
		for (size_t i = 0; i < source.size();) {
			char c = source[i];
			if (c == '"' || c == '\'' || c == '`') {
				char quote = c;
				out.push_back(c);
				++i;
				while (i < source.size()) {
					char body = source[i];
					out.push_back(body);
					++i;
					if (body == '\n') {
						++line;
						break;
					}
					if (body == '\\' && i < source.size()) {
						if (source[i] == '\n') ++line;
						out.push_back(source[i]);
						++i;
						continue;
					}
					if (body == quote) break;
				}
				continue;
			}
			if (c == '\n') {
				++line;
				out.push_back(c);
				++i;
				continue;
			}
			if (c == '/' && i + 1 < source.size() && source[i + 1] == '/') {
				while (i < source.size() && source[i] != '\n') ++i;
				continue;
			}
			if (c == '/' && i + 1 < source.size() && source[i + 1] == '*') {
				int start = line;
				i += 2;
				bool ateCode = false;
				bool closed = false;
				while (i < source.size()) {
					if (source[i] == '*' && i + 1 < source.size() && source[i + 1] == '/') {
						i += 2;
						closed = true;
						break;
					}
					if (source[i] == '\n') {
						out.push_back('\n');
						++line;
					} else if (source[i] != ' ' && source[i] != '\t' && source[i] != '\r') {
						ateCode = true;
					}
					++i;
				}
				if (!closed && ateCode) {
					if (!result.error) {
						error::Location location;
						location.source = name;
						location.line = start;
						result.error.emplace(error::Code::PREPROCESSING_UNTERMINATED_COMMENT,
							"unterminated comment", std::move(location));
					}
				}
				continue;
			}
			out.push_back(c);
			++i;
		}
		return result;
	}

	error::Result<std::string> readText(const files::IFileSystem::Ptr& fileSystem, const std::string& path)
	{
		if (!fileSystem) {
			error::Location location;
			location.source = path;
			return {std::string{}, error::Error(error::Code::PREPROCESSING_FILE_SYSTEM_EMPTY,
				"file system is empty", std::move(location))};
		}
		auto file = fileSystem->Open(path, files::OpenMode::Read);
		if (!file) {
			error::Location location;
			location.source = path;
			return {std::string{}, error::Error(error::Code::PREPROCESSING_FILE_OPEN_FAILED,
				"cannot open '" + path + "'", std::move(location))};
		}
		// Читается сразу в строку: буфер на стеке занимал бы место на каждом уровне #include.
		constexpr size_t portion = 4096;
		std::string text;
		for (;;) {
			const size_t size = text.size();
			text.resize(size + portion);
			const size_t n = file->Read(std::as_writable_bytes(std::span(text).subspan(size)));
			text.resize(size + n);
			if (n == 0) {
				break;
			}
		}
		return {std::move(text)};
	}

	// std::isspace зависит от локали приложения: в UTF-8 на macOS для него пробелы и байты 0x85 и 0xA0,
	// а на них кончаются русские «х» и «Р».
	constexpr std::string_view spaces = " \t\n\v\f\r";

	bool startsWithWord(const std::string& text, const char* word) {
		const size_t n = std::char_traits<char>::length(word);
		if (text.compare(0, n, word) != 0) {
			return false;
		}
		return text.size() == n || spaces.find(text[n]) != std::string_view::npos;
	}

	std::string trim(std::string text) {
		size_t begin = 0;
		while (begin < text.size() && spaces.find(text[begin]) != std::string_view::npos) {
			++begin;
		}
		size_t end = text.size();
		while (end > begin && spaces.find(text[end - 1]) != std::string_view::npos) {
			--end;
		}
		return text.substr(begin, end - begin);
	}

	class Preprocessor
	{
	public:
		Preprocessor(const files::IFileSystem::Ptr& fileSystem, std::string root)
		: _files(fileSystem), _root(std::move(root)) {
			_defines.emplace("TYPE_NUL", "0");
			_defines.emplace("TYPE_INT", "1");
			_defines.emplace("TYPE_FLT", "2");
			_defines.emplace("TYPE_STR", "3");
			_defines.emplace("TYPE_TAB", "4");
		}
		
		error::Result<SourceUnit> Run(const std::string& file) {
			Process(file);
			return Finish();
		}
		
		error::Result<SourceUnit> RunText(std::string_view source, std::string_view name) {
			auto comments = stripComments(source, name);
			if (comments.error) {
				_error = std::move(comments.error);
				return Finish();
			}
			ExpandStream(comments, std::string(name));
			return Finish();
		}
		
	private:
		const files::IFileSystem::Ptr& _files;
		std::string _root;
		std::string _current;
		std::unordered_map<std::string, std::string> _defines;
		std::unordered_set<std::string> _included;
		std::unordered_set<std::string> _emptyDefines;
		std::vector<Literal> _literals;
		error::Error::Opt _error;
		int _includeDepth = 0;
		size_t _macroSize = 0; // сколько текста уже дали макросы, счёт общий на весь скрипт
		bool _abort = false;
		std::string _out;
		int _line = 1; // какая строка _out сейчас пишется
		SourceMap _sources;
		
		error::Result<SourceUnit> Finish() const {
			return {SourceUnit{_out, _literals, _sources}, _error};
		}

		void AddError(error::Code code, std::string message, const std::string& source, int line = 0) {
			if (_error) return;
			error::Location location;
			location.source = source;
			location.line = line;
			_error.emplace(code, std::move(message), std::move(location));
		}
		
		bool Defined(const std::string& name) const {
			return _defines.contains(name) || _emptyDefines.contains(name);
		}
		
		std::optional<std::string> Resolve(const std::string& current, const std::string& spec) const {
			if (!_files) return std::nullopt;
			const std::string candidates[] = {
				JoinPath(ParentPath(current), spec),
				JoinPath(_root, spec),
				spec
			};
			for (const std::string& candidate : candidates) {
				if (_files->FileInfo(candidate)) {
					return candidate;
				}
			}
			return std::nullopt;
		}
		
		void Process(const std::string& file) {
			if (!_included.insert(NormalizePath(file)).second) {
				return;
			}
			const std::string previous = _current;
			_current = file;
			auto read = readText(_files, file);
			if (read.error) {
				_error = std::move(read.error.value());
				_current = previous;
				return;
			}
			auto comments = stripComments(read, file);
			if (comments.error) {
				_error = std::move(comments.error);
				_current = previous;
				return;
			}
			ExpandStream(comments, file);
			_current = previous;
		}
		
		// Каждой строке файла соответствует строка результата, пустая вместо директивы. Поэтому
		// _sources достаточно знать, где начинается файл и где он продолжается после #include.
		void ExpandStream(const std::string& text, const std::string& name) {
			std::stringstream stream(text);
			std::string line;
			int lineNo = 0;
			_sources.Add(_line, name, 1);
			while (!_error && !_abort && std::getline(stream, line)) {
				++lineNo;
				line = trim(line);
				if (!PassConditions(stream, line, lineNo)) continue;
				if (line.empty() || line[0] != '#') {
					auto expanded = Expand(line, 0, name, lineNo);
					if (!expanded) continue;
					_out += *expanded;
					_out.push_back('\n');
					++_line;
					continue;
				}
				_out.push_back('\n');
				++_line;
				if (startsWithWord(line, "#include")) {
					if (_current.empty()) {
						AddError(error::Code::PREPROCESSING_INCLUDE_NOT_AVAILABLE,
							"include is not available in " + name, name, lineNo);
						continue;
					}
					IncludeLine(_current, line, lineNo);
					// После #abort во включённом файле этот уже не продолжится: текст кончился там.
					if (!_abort) _sources.Add(_line, name, lineNo + 1);
				} else if (startsWithWord(line, "#def")) {
					DefineLine(line, name, lineNo);
				} else if (startsWithWord(line, "#abort")) {
					_abort = true;
				} else {
					AddError(error::Code::PREPROCESSING_UNKNOWN_DIRECTIVE,
						"unknown directive in " + name, name, lineNo);
				}
			}
		}
		
		void IncludeLine(const std::string& current, const std::string& line, int lineNo) {
			std::string rest = trim(line.substr(8));
			if (rest.size() < 2 || rest.front() != '"') {
				AddError(error::Code::PREPROCESSING_INCLUDE_PATH_NOT_QUOTED,
					"include expects a quoted path", current, lineNo);
				return;
			}
			size_t end = rest.find('"', 1);
			if (end == std::string::npos) {
				AddError(error::Code::PREPROCESSING_UNTERMINATED_INCLUDE_PATH,
					"unterminated include path", current, lineNo);
				return;
			}
			if (!_files) {
				AddError(error::Code::PREPROCESSING_FILE_SYSTEM_EMPTY,
					"file system is empty", current, lineNo);
				return;
			}
			auto path = Resolve(current, rest.substr(1, end - 1));
			if (!path) {
				AddError(error::Code::PREPROCESSING_INCLUDE_NOT_FOUND,
					"cannot include '" + rest.substr(1, end - 1) + "' from " + current, current, lineNo);
				return;
			}
			if (_includeDepth == SME_MAX_INCLUDE_DEPTH) {
				AddError(error::Code::PREPROCESSING_INCLUDE_TOO_DEEP, "includes are nested too deeply, the limit is " +
					std::to_string(SME_MAX_INCLUDE_DEPTH) + " files", current, lineNo);
				return;
			}
			++_includeDepth;
			Process(*path);
			--_includeDepth;
		}
		
		void DefineLine(const std::string& line, const std::string& name, int lineNo) {
			std::string rest = trim(line.substr(4));
			if (rest.empty() || !isIdentStart(static_cast<unsigned char>(rest[0]))) {
				AddError(error::Code::PREPROCESSING_DEFINE_NAME_MISSING,
					"define expects a name in " + name, name, lineNo);
				return;
			}
			size_t i = 1;
			while (i < rest.size() && isIdentCont(static_cast<unsigned char>(rest[i]))) {
				++i;
			}
			std::string ident = rest.substr(0, i);
			std::string value = trim(rest.substr(i));
			if (value.empty()) {
				_defines.erase(ident);
				_literals.erase(std::remove_if(_literals.begin(), _literals.end(), [&](const Literal& item) {
					return item.name == ident;
				}), _literals.end());
				_emptyDefines.insert(ident);
				Literal literal;
				literal.name = ident;
				_literals.push_back(std::move(literal));
				return;
			}
			_emptyDefines.erase(ident);
			_defines[ident] = value;
			RememberLiteral(ident, value, name, lineNo);
		}
		
		// Для не-литерального выражения значение остаётся null; макрос при этом
		// по-прежнему раскрывается в исходный текст выражения.
		void RememberLiteral(const std::string& name, const std::string& value, const std::string& file, int lineNo) {
			auto lexed = lex(value, SourceMap(file, lineNo));
			if (lexed.error) {
				_error.emplace(lexed.error->Code(),
					"invalid define '" + name + "': " + lexed.error->Message(), lexed.error->Location());
				return;
			}
			const std::vector<Token>& tokens = lexed;
			Literal literal;
			literal.name = name;
			literal.kind = Literal::Kind::Null;
			size_t index = 0;
			bool negative = false;
			if (!tokens.empty() && tokens[index].kind == Token::Kind::Minus) {
				negative = true;
				++index;
			}
			const bool single = index < tokens.size() && tokens[index].kind != Token::Kind::End &&
			index + 1 < tokens.size() && tokens[index + 1].kind == Token::Kind::End;
			if (single) {
				const Token& token = tokens[index];
				if (negative && token.kind != Token::Kind::Int && token.kind != Token::Kind::Float) {
					AddError(error::Code::PREPROCESSING_INVALID_DEFINE,
						"invalid define '" + name + "' in " + file, file, lineNo);
					return;
				}
				switch (token.kind) {
					case Token::Kind::Int:
						literal.kind = Literal::Kind::Int;
						if (token.text == "2147483648") {
							if (!negative) {
								AddError(error::Code::PREPROCESSING_INTEGER_OUT_OF_RANGE,
									"integer literal out of range in " + file, file, lineNo);
								return;
							}
							literal.integer = std::numeric_limits<int>::min();
						} else if (negative) {
							if (token.intValue == std::numeric_limits<int>::min()) {
								AddError(error::Code::PREPROCESSING_INTEGER_OUT_OF_RANGE,
									"integer literal out of range in " + file, file, lineNo);
								return;
							}
							literal.integer = -token.intValue;
						} else {
							literal.integer = token.intValue;
						}
						break;
					case Token::Kind::Float:
						literal.kind = Literal::Kind::Float;
						literal.real = negative ? -token.floatValue : token.floatValue;
						break;
					case Token::Kind::String:
						literal.kind = Literal::Kind::String;
						literal.text = token.text;
						break;
					case Token::Kind::KwTrue:
						literal.kind = Literal::Kind::Int;
						literal.integer = 1;
						break;
					case Token::Kind::KwFalse:
						literal.kind = Literal::Kind::Int;
						literal.integer = 0;
						break;
					case Token::Kind::KwNull:
						literal.kind = Literal::Kind::Null;
						break;
					case Token::Kind::KwPointer:
						literal.kind = Literal::Kind::Pointer;
						break;
					case Token::Kind::KwVoid:
						literal.kind = Literal::Kind::String;
						break;
					default:
						break;
				}
			}
			_literals.erase(std::remove_if(_literals.begin(), _literals.end(), [&](const Literal& item) {
				return item.name == name;
			}), _literals.end());
			_literals.push_back(std::move(literal));
		}
		
		// Ветка #ifdef — одна следующая непустая строка. Если это снова #ifdef, то и его строка.
		// После вызова line — строка, которую надо обработать. false: строка пропущена или файл кончился.
		bool PassConditions(std::stringstream& stream, std::string& line, int& lineNo) {
			bool take = true;
			while (startsWithWord(line, "#ifdef") || startsWithWord(line, "#ifndef")) {
				const bool negate = startsWithWord(line, "#ifndef");
				if (Defined(trim(line.substr(negate ? 7 : 6))) == negate) take = false;
				do {
					_out.push_back('\n');
					++_line;
					if (!std::getline(stream, line)) return false;
					++lineNo;
					line = trim(line);
				} while (line.empty());
			}
			if (!take) {
				_out.push_back('\n');
				++_line;
			}
			return take;
		}
		
		// Глубина больше 32 — ошибка. Раньше хвост вроде #def A A молча оставался нераскрытым.
		std::optional<std::string> Expand(std::string_view text, int depth,
			const std::string& name, int lineNo) {
			if (depth > 32) {
				AddError(error::Code::PREPROCESSING_MACRO_EXPANSION_LIMIT,
					"macro expanded too many times", name, lineNo);
				return std::nullopt;
			}
			std::string out;
			char quote = 0; // внутри ", ' и ` макросы не раскрываются
			for (size_t i = 0; i < text.size();) {
				char c = text[i];
				if (quote != 0) {
					out.push_back(c);
					if (c == '\\' && i + 1 < text.size()) {
						out.push_back(text[++i]);
						++i;
						continue;
					}
					if (c == quote) {
						quote = 0;
					}
					++i;
					continue;
				}
				if (c == '"' || c == '\'' || c == '`') {
					quote = c;
					out.push_back(c);
					++i;
					continue;
				}
				if (isIdentStart(static_cast<unsigned char>(c))) {
					size_t begin = i;
					++i;
					while (i < text.size() && isIdentCont(static_cast<unsigned char>(text[i]))) {
						++i;
					}
					std::string ident(text.substr(begin, i - begin));
					auto it = _defines.find(ident);
					if (it != _defines.end() && !it->second.empty()) {
						auto expanded = Expand(it->second, depth + 1, name, lineNo);
						if (!expanded) return std::nullopt;
						// Одной глубины мало: #def B A+A, #def C B+B и дальше каждый раз удваивают текст.
						_macroSize += expanded->size();
						if (_macroSize > SME_MAX_MACRO_SIZE) {
							AddError(error::Code::PREPROCESSING_MACRO_EXPANSION_LIMIT, "macros expand to too much text, the limit is " +
								std::to_string(SME_MAX_MACRO_SIZE) + " bytes", name, lineNo);
							return std::nullopt;
						}
						// Пробелы не дают значению склеиться с соседями: при #def N -1 запись x-N
						// превратилась бы в x--1.
						out.push_back(' ');
						out += *expanded;
						out.push_back(' ');
					} else {
						out += ident;
					}
					continue;
				}
				out.push_back(c);
				++i;
			}
			return out;
		}
	};

	}  // анонимное пространство имён

	error::Result<SourceUnit> PreprocessFile(const files::IFileSystem::Ptr& files, const std::string& path)
	{
		SME_ASSERT(files, "file system is empty");
		return Preprocessor(files, ParentPath(path)).Run(path);
	}

	error::Result<SourceUnit> PreprocessSource(const files::IFileSystem::Ptr& files, std::string_view source, std::string_view name, const std::string& includeRoot)
	{
		return Preprocessor(files, includeRoot).RunText(source, name);
	}

}
