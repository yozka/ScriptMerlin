#include "sme/sme_value.h"
#include "sme_assert.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace sme
{
	namespace
	{

		// Текст всего, кроме таблицы.
		std::string renderScalar(const Value& value)
		{
			if (std::holds_alternative<std::monostate>(value) ||
				std::holds_alternative<std::nullptr_t>(value)) {
				return "null";
			}
			if (const auto* integer = std::get_if<int>(&value)) return std::to_string(*integer);
			if (const auto* real = std::get_if<float>(&value)) {
				char buffer[32];
				const int size = std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(*real));
				std::replace(buffer, buffer + size, ',', '.'); // в локали приложения может быть запятая
				return buffer;
			}
			if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "true" : "false";
			if (const auto* text = std::get_if<std::string>(&value)) return *text;
			if (const auto* text = std::get_if<SharedString>(&value)) return *text ? **text : "invalid";
			if (value.IsReference()) return "ref";
			return value.IsObject() ? "object" : "invalid";
		}

		// Дописывает таблицу в out. Таблица, на которую ссылаются дважды, дважды попадает и в текст:
		// t = [t, t] удваивает его каждый раз, поэтому за пределом длины вывод прекращается.
		void renderTable(const Table& table, std::string& out, std::vector<const Table*>& seen)
		{
			if (seen.size() == SME_MAX_NESTING_DEPTH || std::find(seen.begin(), seen.end(), &table) != seen.end()) {
				out += "[...]";
				return;
			}
			seen.push_back(&table);
			out += "[";
			for (size_t i = 0; i < table.size() && out.size() <= SME_MAX_STRING_SIZE; ++i) {
				if (i != 0) out += ", ";
				if (table[i].IsTable()) renderTable(*std::get<TableHandle>(table[i]), out, seen);
				else out += renderScalar(table[i]);
			}
			out += "]";
			seen.pop_back();
		}
	}
	//------


	Table::~Table()
	{
		const auto nested = [](const Value& value) {
			return std::holds_alternative<TableHandle>(value) || std::holds_alternative<IndexedReference>(value) ||
				std::holds_alternative<SharedValue>(value);
		};
		// Очередь на освобождение — сама эта таблица. Если вложенной таблицей больше никто не владеет,
		// всё, что вложено в неё, переезжает сюда, и её деструктору спускаться уже некуда.
		while (!empty()) {
			if (!nested(back())) {
				pop_back();
				continue;
			}
			Value last = std::move(back());
			pop_back();
			if (auto* link = std::get_if<SharedValue>(&last)) {
				if (link->use_count() == 1) push_back(std::move(**link));
				continue;
			}
			auto* table = std::get_if<TableHandle>(&last);
			if (auto* reference = std::get_if<IndexedReference>(&last)) table = &reference->container;
			if (!table || table->use_count() != 1) continue;
			for (Value& item : **table) {
				if (nested(item)) push_back(std::move(item));
			}
			(*table)->clear();
		}
	}


	std::string Value::CastString() const
	{
		if (!IsTable()) return renderScalar(*this);
		std::string text;
		std::vector<const sme::Table*> seen;
		renderTable(*std::get<TableHandle>(*this), text, seen);
		return text;
	}


	Value Value::Integer(int value)
	{
		return Value(std::in_place_type<int>, value);
	}


	Value Value::Float(float value)
	{
		return Value(std::in_place_type<float>, value);
	}


	Value Value::Boolean(bool value)
	{
		return Value(std::in_place_type<bool>, value);
	}


	Value Value::String(std::string value)
	{
		return Value(std::in_place_type<std::string>, std::move(value));
	}


	Value Value::Null()
	{
		return Value{};
	}


	Value Value::Pointer()
	{
		return Value(std::in_place_type<std::nullptr_t>, nullptr);
	}


	Value Value::Shared(Value value)
	{
		return Value(std::in_place_type<SharedValue>, std::make_shared<Value>(std::move(value)));
	}

	Value Value::Table(std::vector<Value> items)
	{
		auto table = std::make_shared<sme::Table>();
		table->assign(std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
		return Value(std::in_place_type<TableHandle>, std::move(table));
	}


	bool Value::IsNull() const
	{
		return std::holds_alternative<std::monostate>(*this);
	}


	bool Value::IsReference() const
	{
		return std::holds_alternative<SharedValue>(*this) ||
		std::holds_alternative<LocalReference>(*this) ||
		std::holds_alternative<GlobalReference>(*this) ||
		std::holds_alternative<IndexedReference>(*this);
	}


	bool Value::IsInteger() const
	{
		return std::holds_alternative<int>(*this);
	}


	bool Value::IsFloat() const
	{
		return std::holds_alternative<float>(*this);
	}


	bool Value::IsBool() const
	{
		return std::holds_alternative<bool>(*this);
	}


	bool Value::IsString() const
	{
		if (std::holds_alternative<std::string>(*this)) return true;
		const auto* string = std::get_if<SharedString>(this);
		return string && static_cast<bool>(*string);
	}


	bool Value::IsTable() const
	{
		const auto* table = std::get_if<TableHandle>(this);
		return table && static_cast<bool>(*table);
	}


	bool Value::IsObject() const
	{
		const auto* object = std::get_if<Handle>(this);
		return object && static_cast<bool>(*object);
	}


	bool Value::IsPointer() const
	{
		return std::holds_alternative<std::nullptr_t>(*this);
	}


	bool Value::IsInvalid() const
	{
		if (const auto* object = std::get_if<Handle>(this)) return !*object;
		if (const auto* string = std::get_if<SharedString>(this)) return !*string;
		if (const auto* table = std::get_if<TableHandle>(this)) return !*table;
		if (const auto* value = std::get_if<SharedValue>(this)) return !*value;
		return false;
	}

	const std::string* Value::AsStringData() const
	{
		if (const auto* text = std::get_if<std::string>(this)) return text;
		if (const auto* text = std::get_if<SharedString>(this); text && *text) return text->get();
		return nullptr;
	}


	std::optional<int> Value::AsInteger() const
	{
		if (const auto* integer = std::get_if<int>(this)) return *integer;
		if (const auto* flag = std::get_if<bool>(this)) return *flag ? 1 : 0;
		return std::nullopt;
	}


	std::optional<float> Value::AsNumber() const
	{
		if (const auto* integer = std::get_if<int>(this)) return static_cast<float>(*integer);
		if (const auto* real = std::get_if<float>(this)) return *real;
		if (const auto* flag = std::get_if<bool>(this)) return *flag ? 1.0f : 0.0f;
		return std::nullopt;
	}


	float Value::ToFloat(const float def) const
	{
		if (const auto* real = std::get_if<float>(this)) return *real;
		if (const auto* integer = std::get_if<int>(this)) return static_cast<float>(*integer);
		return def;
	}


	int Value::ToInteger(const int def) const
	{
		if (const auto* integer = std::get_if<int>(this)) return *integer;
		if (const auto* real = std::get_if<float>(this)) return static_cast<int>(*real);
		return def;
	}


	std::string Value::ToString(const std::string& def) const
	{
		if (const auto* text = std::get_if<std::string>(this)) return *text;
		if (const auto* text = std::get_if<SharedString>(this); text && *text) return **text;
		return def;
	}


	size_t Value::Length() const {
		if (IsString()) return ToString().size();
		if (IsTable()) return std::get<TableHandle>(*this)->size();
		SME_ASSERT_FAIL("len expects a string or a table");
		return 0;
	}


	Type Value::TypeOf() const
	{
		const auto kind = index();
		if (kind == VT_INT) return Type::Int;
		if (kind == VT_FLOAT) return Type::Float;
		if (kind == VT_STRING) return Type::String;
		if (kind == VT_SHARED_STRING) return std::get<SharedString>(*this) ? Type::String : Type::Invalid;
		if (kind == VT_NULL) return Type::Null;
		if (kind == VT_TABLE) return std::get<TableHandle>(*this) ? Type::Table : Type::Invalid;
		if (kind == VT_HANDLE) return std::get<Handle>(*this) ? Type::Object : Type::Invalid;
		if (kind == VT_SHARED_VALUE) return std::get<SharedValue>(*this) ? Type::Ref : Type::Invalid;
		if (kind == VT_LOCAL_REF || kind == VT_GLOBAL_REF || kind == VT_INDEXED_REF) return Type::Ref;
		if (kind == VT_BOOL) return Type::Bool;
		if (kind == VT_PTR) return Type::Pointer;
		return Type::Invalid;
	}


	int Value::TypeCode() const
	{
		//Для совместимости со старым движком
		switch (TypeOf()) {
			case Type::Pointer: return 6;
			case Type::Int:
			case Type::Bool: return 1;
			case Type::Float: return 2;
			case Type::String: return 3;
			case Type::Table: return 4;
			case Type::Null:
			case Type::Ref:
			case Type::Object:
			case Type::Invalid: return 0;
		}
		return 0;
	}


	std::string_view Value::TypeName() const
	{
		switch (TypeOf()) {
			case Type::Null: return "null";
			case Type::Int: return "int";
			case Type::Float: return "float";
			case Type::Bool: return "bool";
			case Type::String: return "string";
			case Type::Table: return "table";
			case Type::Ref: return "ref";
			case Type::Object: return "object";
			case Type::Pointer: return "pointer";
			case Type::Invalid: return "invalid";
		}
		return "invalid";
	}



}
