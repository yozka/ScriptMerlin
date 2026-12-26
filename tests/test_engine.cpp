#include "sme/sme_engine.h"
#include "sme/sme_error.h"
#include "sme/sme_object.h"
#include "sme/smelib_default.h"
#include "sme/smelib_gs.h"
#include "sme/smelib_math.h"

// Спецификация языка. Каждый тест гоняет .gs через Engine и сверяет результат.
// Поведение, которое здесь зафиксировано, менять без правки теста нельзя:
// нет короткой схемы &&/||, >> логический, sizeof строки на 1 больше длины,
// блоки не создают область видимости.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <clocale>
#include <locale>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

TEST(ErrorResult, Void) {
    sme::error::Result<void> success;
    EXPECT_FALSE(success.error);
    EXPECT_TRUE(static_cast<bool>(success));

    sme::error::Result<void> failure(sme::error::Error(
        sme::error::Code::UNKNOWN, "operation failed"));
    ASSERT_TRUE(failure.error);
    EXPECT_EQ(failure.error->Message(), "operation failed");
    EXPECT_FALSE(static_cast<bool>(failure));
}

TEST(ErrorResult, Value) {
    sme::error::Result<sme::Value> success(sme::Value::Integer(42));
    EXPECT_FALSE(success.error);
    EXPECT_TRUE(static_cast<bool>(success));
    EXPECT_TRUE(success.IsInteger());
    EXPECT_EQ(success.ToInteger(), 42);

    sme::error::Result<sme::Value> failure(sme::Value::Null(), sme::error::Error(
        sme::error::Code::UNKNOWN, "operation failed"));
    ASSERT_TRUE(failure.error);
    EXPECT_FALSE(static_cast<bool>(failure));

    EXPECT_TRUE((std::is_base_of_v<sme::Value, sme::error::Result<sme::Value>>));
}

TEST(RuntimeError, CallbackErrorReturnsLocationAndStack) {
    sme::Engine engine;
    engine.RegisterFn("fail", [](sme::Engine& callbackEngine, sme::Arguments) {
        callbackEngine.RuntimeError(sme::error::Code::VM_EXECUTION_FAILURE, "callback failed");
        return sme::Value::Integer(99);
    });
    ASSERT_FALSE(engine.LoadSource("func main() {\n  fail();\n  return 42;\n}\n"));

    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_EXECUTION_FAILURE);
    EXPECT_EQ(result.error->Message(), "callback failed");
    EXPECT_EQ(result.error->Location().function, "main");
    EXPECT_EQ(result.error->Location().line, 2);
    ASSERT_FALSE(result.error->Stack().empty());
    EXPECT_EQ(result.error->Stack().back().function, "main");
}

TEST(RuntimeError, FirstErrorWinsUntilControlCheckpoint) {
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource("func main() {\n  var first = 1 / 0;\n  var second = 2 / 0;\n  return 42;\n}\n"));

    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_DIVISION_BY_ZERO);
    EXPECT_EQ(result.error->Location().line, 2);
}

TEST(RuntimeError, IgnoredNestedCallErrorStopsOuterScript) {
    sme::Engine engine;
    bool continued = false;
    engine.RegisterFn("nested", [](sme::Engine& callbackEngine, sme::Arguments) {
        (void)callbackEngine.Call("inner");
        return sme::Value::Null();
    });
    engine.RegisterFn("continued", [&continued](sme::Engine&, sme::Arguments) {
        continued = true;
        return sme::Value::Null();
    });
    ASSERT_FALSE(engine.LoadSource(R"(
        func inner() { return 1 / 0; }
        func outer() {
            nested();
            continued();
            return 42;
        }
    )"));

    auto result = engine.Call("outer");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_DIVISION_BY_ZERO);
    EXPECT_FALSE(continued);
}

TEST(RuntimeError, ResizeTableUsesRuntimeError) {
    sme::Engine engine;
    sme::library::InstallDefault(engine);
    ASSERT_FALSE(engine.LoadSource("func main() { tabresize(1, 2); return 42; }"));

    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::ENGINE_TABRESIZE_EXPECTS_TABLE);
}

TEST(Engine, HostConstantsAreReadOnlyAndSetGlobalStaysMutable) {
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.SetGlobal("counter", sme::Value::Integer(3));
    engine.RegisterInteger("APP_VERSION", 7);
    engine.RegisterString("APP_NAME", "Ecovale");
    ASSERT_FALSE(engine.LoadSource(R"(
        func main() {
            counter += 2;
            return counter + APP_VERSION;
        }
        func appName() { return APP_NAME; }
    )"));

    auto result = engine.Call("main");
    ASSERT_FALSE(result.error);
    EXPECT_EQ(result.ToInteger(), 12);
    engine.SetGlobal("counter", sme::Value::Integer(10));
    result = engine.Call("main");
    ASSERT_FALSE(result.error);
    EXPECT_EQ(result.ToInteger(), 19);

    auto appName = engine.Call("appName");
    ASSERT_FALSE(appName.error);
    EXPECT_EQ(appName.CastString(), "Ecovale");
    EXPECT_FALSE(engine.FindGlobal("APP_VERSION"));
    EXPECT_FALSE(engine.FindGlobal("APP_NAME"));
}

TEST(Engine, HostConstantsCannotBeAssigned) {
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.RegisterInteger("MAX_COUNT", 10);

    auto error = engine.LoadSource("func main() { MAX_COUNT = 11; }");
    ASSERT_TRUE(error);
    EXPECT_EQ(error->Code(), sme::error::Code::COMPILATION_INVALID_ASSIGNMENT_TARGET);
    EXPECT_NE(error->Message().find("cannot assign to constant"), std::string::npos);
}

std::string scriptPath(const char* relative) {
    return std::string(MLN_TESTS_DIR) + "/" + relative;
}

sme::Engine& cachedEngine(const char* relative)
{
    static std::unordered_map<std::string, std::unique_ptr<sme::Engine>> cache;
    auto& slot = cache[relative];
    if (!slot) {
        auto engine = std::make_unique<sme::Engine>();
        engine->SetFileSystem(sme::MakeStdFileSystem());
        sme::library::InstallDefault(*engine);
		sme::library::InstallMath(*engine);
		sme::library::InstallGS(*engine);
        EXPECT_FALSE(engine->Load(scriptPath(relative)).has_value());
        slot = std::move(engine);
    }
    return *slot;
}

struct Result {
    sme::Engine* engine = nullptr;
    sme::Value value;

    std::string Text() const { return value.CastString(); }
    int Integer() const {
        if (const auto* number = std::get_if<int>(&value)) return *number;
        ADD_FAILURE() << "expected int, got " << value.TypeName() << " " << value.CastString();
        return 0;
    }
    float Floating() const {
        if (const auto* number = std::get_if<float>(&value)) return *number;
        if (const auto* number = std::get_if<int>(&value)) return static_cast<float>(*number);
        ADD_FAILURE() << "expected float, got " << value.TypeName();
        return 0.f;
    }
    bool Boolean() const {
        if (const auto* number = std::get_if<int>(&value)) return *number != 0;
        ADD_FAILURE() << "expected int, got " << value.TypeName();
        return false;
    }
};

sme::Value callValue(sme::Engine& engine, std::string_view function) {
    auto callResult = engine.Call(function);
    if (callResult.error) {
        ADD_FAILURE() << callResult.error->Message();
        return sme::Value::Null();
    }
    return std::move(callResult);
}

Result run(const char* file, const char* function) {
    Result result;
    result.engine = &cachedEngine(file);
    result.value = callValue(*result.engine, function);
    return result;
}

class TStruct : public sme::IScriptObject {
public:
    static int alive;

    TStruct() { ++alive; }
    TStruct(std::string str, int n)
        : _testInt(n)
        , _testStr(std::move(str))
    {
        ++alive;
    }
    ~TStruct() override { --alive; }

    sme::Value GetProperty(sme::Engine& engine, std::string_view name) const override {
        if (name == "test_int") return sme::Value::Integer(_testInt);
        if (name == "test_str") return sme::Value::String(_testStr);
        if (name == "test_out") return sme::Value::String(_testOut);
        engine.RuntimeError(sme::error::Code::OBJECT_UNKNOWN_PROPERTY,
            "unknown property '" + std::string(name) + "'");
        return sme::Value::Null();
    }

    void SetProperty(sme::Engine& engine, std::string_view name, const sme::Value& value) override {
        if (name == "test_int" && value.IsInteger()) {
            _testInt = std::get<int>(value);
            return;
        }
        if ((name == "test_str" || name == "test_out") && value.IsString()) {
            std::string text = value.ToString();
            if (name == "test_str") _testStr = std::move(text);
            else _testOut = std::move(text);
            return;
        }
        engine.RuntimeError(sme::error::Code::OBJECT_UNKNOWN_PROPERTY,
            "unknown property '" + std::string(name) + "'");
    }

    sme::Value Call(sme::Engine& engine, std::string_view name, sme::Arguments args) override {
        if (name == "run") {
            _testOut = _testStr + std::to_string(_testInt);
            return sme::Value::Null();
        }
        if (name == "join" && args.size() == 2 && args[0].IsInteger() && args[1].IsString()) {
            return sme::Value::String(std::to_string(std::get<int>(args[0])) + args[1].ToString());
        }
        if (name == "add" && args.size() == 2 && args[0].IsInteger() && args[1].IsInteger()) {
            return sme::Value::Integer(std::get<int>(args[0]) + std::get<int>(args[1]));
        }
        engine.RuntimeError(sme::error::Code::OBJECT_UNKNOWN_METHOD,
            "unknown method '" + std::string(name) + "'");
        return sme::Value::Null();
    }

private:
    int _testInt = 0;
    std::string _testStr;
    std::string _testOut;
};

int TStruct::alive = 0;

std::shared_ptr<TStruct> makeTStruct(sme::Engine&, std::span<const sme::Value> args) {
    if (args.size() >= 2 && args[0].IsString() && args[1].IsInteger()) {
        return std::make_shared<TStruct>(args[0].ToString(), std::get<int>(args[1]));
    }
    return std::make_shared<TStruct>();
}

}  // анонимное пространство имён

TEST(Variables, String)
{
    Result script = run("ver2/test_script.gs", "test_VariableString");
    EXPECT_EQ(script.Text(), "Test String");
}

TEST(Variables, Integer)
{
    Result script = run("ver2/test_script.gs", "test_VariableInteger");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(Variables, Float)
{
    Result script = run("ver2/test_script.gs", "test_VariableFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 76.57f);
}

TEST(Variables, Bool)
{
    Result script = run("ver2/test_script.gs", "test_VariableBool");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(Variables, Binary)
{
    Result script = run("ver2/test_script.gs", "test_VariableBinary");
    EXPECT_EQ(script.Integer(), 0b01010110);
}

TEST(Variables, Hexadecimal)
{
    Result script = run("ver2/test_script.gs", "test_VariableHexadecimal");
    EXPECT_EQ(script.Integer(), 0xFA73);
}

TEST(Logic, NOT)
{
    Result script = run("ver2/test_script.gs", "test_LogicNOT");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(Logic, AND)
{
    Result script = run("ver2/test_script.gs", "test_LogicAND");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(Logic, OR)
{
    Result script = run("ver2/test_script.gs", "test_LogicOR");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(Logic, FusedComparisonKeepsIntegerPrecision)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.LoadSource(
        "func compare_large_integers() {\n"
        "    a = 16777217;\n"
        "    b = 16777216;\n"
        "    if (a > b) return 1;\n"
        "    return 0;\n"
        "}\n");
    EXPECT_EQ(std::get<int>(callValue(engine, "compare_large_integers")), 1);
}

TEST(Parser, FnIsNotFunctionKeyword)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    auto errors = engine.LoadSource("fn old_function() { return 1; }");
    ASSERT_TRUE(errors.has_value());
    EXPECT_EQ(errors->Code(), sme::error::Code::PARSE_EXPECTED_FUNCTION_OR_DECLARATION);
    EXPECT_EQ(errors->Location().line, 1);

    sme::Engine validEngine;
    validEngine.SetFileSystem(sme::MakeStdFileSystem());
    EXPECT_FALSE(validEngine.LoadSource("func new_function() { return 1; }").has_value());
}

TEST(LoadErrors, PreprocessorStopsAtFirstErrorBeforeLexing)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    const auto error = engine.LoadSource("#unknown\n#unknown\n@\n", "bad.gs");

    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->Code(), sme::error::Code::PREPROCESSING_UNKNOWN_DIRECTIVE);
    EXPECT_EQ(error->Location().source, "bad.gs");
    EXPECT_EQ(error->Location().line, 1);
}

TEST(LoadErrors, LexerStopsAtFirstErrorBeforeParsing)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    const auto error = engine.LoadSource("@ @ @ @ @ @ @ @ @ @ @ @", "bad.gs");

    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->Code(), sme::error::Code::LEXING_UNEXPECTED_CHARACTER);
    EXPECT_EQ(error->Location().source, "bad.gs");
    EXPECT_EQ(error->Location().line, 1);
}

TEST(LoadErrors, ParserStopsAtFirstErrorBeforeCompilation)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    const auto error = engine.LoadSource(
        "func broken() {\n"
        "  var first = ;\n"
        "  var second = ;\n"
        "}\n",
        "bad.gs");

    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->Code(), sme::error::Code::PARSE_EXPECTED_EXPRESSION);
    EXPECT_EQ(error->Location().source, "bad.gs");
}

TEST(LoadErrors, CompilerStopsAtFirstError)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    const auto error = engine.LoadSource(
        "func first() { break; }\n"
        "func second() { continue; }\n",
        "bad.gs");

    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->Code(), sme::error::Code::COMPILATION_BREAK_OUTSIDE_LOOP);
    EXPECT_EQ(error->Location().source, "bad.gs");
}

TEST(ArithmeticOperator, SIGN_Float)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSIGN_Float");
    EXPECT_FLOAT_EQ(script.Floating(), -68.14f);
}

TEST(ArithmeticOperator, SIGN_Int)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSIGN_Int");
    EXPECT_FLOAT_EQ(script.Integer(), 67);
}

TEST(ArithmeticOperator, ADD_FloatFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorADD_FloatFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 10123.36f);
}

TEST(ArithmeticOperator, ADD_FloatInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorADD_FloatInt");
    EXPECT_FLOAT_EQ(script.Floating(), 10125.12f);
}

TEST(ArithmeticOperator, ADD_IntFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorADD_IntFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 1129.24f);
}

TEST(ArithmeticOperator, ADD_IntInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorADD_IntInt");
    EXPECT_FLOAT_EQ(script.Integer(), 27);
}

TEST(ArithmeticOperator, SUB_FloatFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSUB_FloatFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 33354.17f);
}

TEST(ArithmeticOperator, SUB_FloatInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSUB_FloatInt");
    EXPECT_FLOAT_EQ(script.Floating(), 39278.1f);
}

TEST(ArithmeticOperator, SUB_IntFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSUB_IntFloat");
    EXPECT_NEAR(script.Floating(), 29.01f, 0.001f);
}

TEST(ArithmeticOperator, SUB_IntInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorSUB_IntInt");
    EXPECT_FLOAT_EQ(script.Integer(), 16);
}

TEST(ArithmeticOperator, MUL_FloatFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorMUL_FloatFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 2074.26f);
}

TEST(ArithmeticOperator, MUL_IntFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorMUL_IntFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 1561.5f);
}

TEST(ArithmeticOperator, MUL_FloatInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorMUL_FloatInt");
    EXPECT_FLOAT_EQ(script.Floating(), 1280.43f);
}

TEST(ArithmeticOperator, MUL_IntInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorMUL_IntInt");
    EXPECT_FLOAT_EQ(script.Integer(), 126);
}

TEST(ArithmeticOperator, DIV_FloatFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorDIV_FloatFloat");
    EXPECT_NEAR(script.Floating(), 7.59987f, 0.001f);
}

TEST(ArithmeticOperator, DIV_FloatInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorDIV_FloatInt");
    EXPECT_FLOAT_EQ(script.Floating(), 7.6f);
}

TEST(ArithmeticOperator, DIV_IntFloat)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorDIV_IntFloat");
    EXPECT_NEAR(script.Floating(), 3.03f, 0.001f);
}

TEST(ArithmeticOperator, DIV_IntInt)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorDIV_IntInt");
    EXPECT_FLOAT_EQ(script.Integer(), 25);
}

TEST(ArithmeticOperator, MOD)
{
    Result script = run("ver2/test_script.gs", "test_ArithmeticOperatorMOD");
    EXPECT_FLOAT_EQ(script.Floating(), 3.0f);
}

TEST(BitOperator, NOT)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorNOT");
    EXPECT_EQ(script.Integer(), 0b01010110);
}

TEST(BitOperator, AND)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorAND");
    EXPECT_EQ(script.Integer(), 0b10100111);
}

TEST(BitOperator, OR)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorOR");
    EXPECT_EQ(script.Integer(), 0b11111101);
}

TEST(BitOperator, XOR)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorXOR");
    EXPECT_EQ(script.Integer(), 0b11011000);
}

TEST(BitOperator, ShiftLeft)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorShiftLeft");
    EXPECT_EQ(script.Integer(), 26);
}

TEST(BitOperator, ShiftRight)
{
    Result script = run("ver2/test_script.gs", "test_BitOperatorShiftRight");
    EXPECT_EQ(script.Integer(), 3);
}

TEST(AssignmentOperator, Set)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSet");
    EXPECT_EQ(script.Integer(), 41);
}

TEST(AssignmentOperator, SetADD)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetADD");
    EXPECT_EQ(script.Integer(), 84);
}

TEST(AssignmentOperator, SetSUB)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetSUB");
    EXPECT_EQ(script.Integer(), 74);
}

TEST(AssignmentOperator, SetMUL)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetMUL");
    EXPECT_EQ(script.Integer(), 2048);
}

TEST(AssignmentOperator, SetDIV)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetDIV");
    EXPECT_EQ(script.Integer(), 32);
}

TEST(AssignmentOperator, SetMOD)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetMOD");
    EXPECT_EQ(script.Integer(), 84);
}

TEST(AssignmentOperator, SetBitAND)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetBitAND");
    EXPECT_EQ(script.Integer(), 0b00010101);
}

TEST(AssignmentOperator, SetBitOR)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetBitOR");
    EXPECT_EQ(script.Integer(), 0b11110111);
}

TEST(AssignmentOperator, SetBitXOR)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetBitXOR");
    EXPECT_EQ(script.Integer(), 0b11100010);
}

TEST(AssignmentOperator, SetShiftLeft)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetShiftLeft");
    EXPECT_EQ(script.Integer(), 52);
}

TEST(AssignmentOperator, SetShiftRight)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorSetShiftRight");
    EXPECT_EQ(script.Integer(), 6);
}

TEST(AssignmentOperator, Increment)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorIncrement");
    EXPECT_EQ(script.Integer(), 61);
}

TEST(AssignmentOperator, Decrement)
{
    Result script = run("ver2/test_script.gs", "test_AssignmentOperatorDecrement");
    EXPECT_EQ(script.Integer(), 59);
}

TEST(RelationalOperator, Equal)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorEqual");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(RelationalOperator, NotEqual)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorNotEqual");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(RelationalOperator, Less)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorLess");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(RelationalOperator, LessOrEqual)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorLessOrEqual");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(RelationalOperator, Greater)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorGreater");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(RelationalOperator, GreaterOrEqual)
{
    Result script = run("ver2/test_script.gs", "test_RelationalOperatorGreaterOrEqual");
    EXPECT_EQ(script.Boolean(), true);
}

TEST(TernaryOperator, True)
{
    Result script = run("ver2/test_script.gs", "test_TernaryOperatorTrue");
    EXPECT_EQ(script.Integer(), 2);
}

TEST(TernaryOperator, False)
{
    Result script = run("ver2/test_script.gs", "test_TernaryOperatorFalse");
    EXPECT_EQ(script.Integer(), 3);
}

TEST(IndexingOperator, String)
{
    Result script = run("ver2/test_script.gs", "test_IndexingOperatorString");
    EXPECT_EQ(script.Text(), "not_implemented");
}

TEST(IndexingOperator, Table)
{
    Result script = run("ver2/test_script.gs", "test_IndexingOperatorTable");
    EXPECT_EQ(script.Integer(), 99);
}

TEST(Branching, If)
{
    Result script = run("ver2/test_script.gs", "test_BranchingIf");
    EXPECT_EQ(script.Integer(), 70);
}

TEST(Branching, Else)
{
    Result script = run("ver2/test_script.gs", "test_BranchingElse");
    EXPECT_EQ(script.Integer(), 60);
}

TEST(Branching, Deeper)
{
    Result script = run("ver2/test_script.gs", "test_BranchingDeeper");
    EXPECT_EQ(script.Integer(), 50);
}

TEST(Branching, Goto)
{
    Result script = run("ver2/test_script.gs", "test_BranchingGoto");
    EXPECT_EQ(script.Integer(), 20);
}

TEST(Looping, While)
{
    Result script = run("ver2/test_script.gs", "test_LoopingWhile");
    EXPECT_EQ(script.Integer(), 1000);
}

TEST(Looping, WhileBreak)
{
    Result script = run("ver2/test_script.gs", "test_LoopingWhileBreak");
    EXPECT_EQ(script.Integer(), 1031);
}

TEST(Looping, WhileContinue)
{
    Result script = run("ver2/test_script.gs", "test_LoopingWhileContinue");
    EXPECT_EQ(script.Integer(), 1032);
}

TEST(Looping, DoWhile)
{
    Result script = run("ver2/test_script.gs", "test_LoopingDoWhile");
    EXPECT_EQ(script.Integer(), 1010);
}

TEST(Looping, For)
{
    Result script = run("ver2/test_script.gs", "test_LoopingFor");
    EXPECT_EQ(script.Integer(), 1020);
}

TEST(Looping, ForBreak)
{
    Result script = run("ver2/test_script.gs", "test_LoopingForBreak");
    EXPECT_EQ(script.Integer(), 1030);
}

TEST(Looping, ForContinue)
{
    Result script = run("ver2/test_script.gs", "test_LoopingForContinue");
    EXPECT_EQ(script.Integer(), 1040);
}

TEST(Functions, Call)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsCall");
    EXPECT_EQ(script.Integer(), 321);
}

TEST(Functions, CalllParameters)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsCallParameters");
    EXPECT_EQ(script.Integer(), 50);
}

TEST(Functions, Return)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsReturn");
    EXPECT_EQ(script.Integer(), 1060);
}

TEST(Functions, ReturnParametersZero)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsReturnParametersZero");
    EXPECT_EQ(script.Integer(), 160);
}

TEST(Functions, ReturnBrackets)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsReturnBrackets");
    EXPECT_EQ(script.Integer(), 161);
}

TEST(Functions, ChangesContent)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsChangesContent");
    EXPECT_EQ(script.Text(), "n0t1,2,3-n1t1,2,3-");
}

TEST(Functions, DifferentTypes)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsDifferentTypes");
    EXPECT_EQ(script.Text(), "first parameter is number: 1 second parameter: 2first parameter is string: 10 second parameter: 0");
}

TEST(Functions, Callback)
{
    Result script = run("ver2/test_script.gs", "test_FunctionsCallback");
    EXPECT_EQ(script.Text(), "callback_1callback_2error");
}

TEST(Variables, Globals)
{
    Result script = run("ver2/test_script.gs", "test_VariablesGlobals");
    EXPECT_EQ(script.Text(), "0,0,tab[0,0,0]1,test,tab[1,2,3]2,test,tab[1,2,3]");
}

TEST(Variables, Constants)
{
    Result script = run("ver2/test_script.gs", "test_VariablesConstants");
    EXPECT_EQ(script.Text(), "10yozka");
}

TEST(Variables, Function)
{
    Result script = run("ver2/test_script.gs", "test_VariablesFunction");
    EXPECT_EQ(script.Text(), "MyFunc1 10MyFunc2 10");
}

TEST(Variables, Acess)
{
    Result script = run("ver2/test_script.gs", "test_VariablesAcess");
    EXPECT_EQ(script.Text(), "10;test_access ok");
}

TEST(Compile, Include)
{
    Result script = run("ver2/test_script.gs", "test_Include");
    EXPECT_EQ(script.Text(), "Test Include Function");
}

TEST(Compile, Log)
{
    Result script = run("ver2/test_script.gs", "test_Include");
    EXPECT_EQ(script.Text(), "Test Include Function");
}

TEST(Converting, FloatToString)
{
    Result script = run("ver2/test_script.gs", "test_FloatToString");
    EXPECT_EQ(script.Text(), "0.50.6");
}

TEST(Converting, StringToFloat)
{
    Result script = run("ver2/test_script.gs", "test_StringToFloat");
    EXPECT_EQ(script.Floating(), 1.1f);
}

TEST(MathLibrary, SgnPositive)
{
    Result script = run("ver2/test_math.gs", "test_SgnPositive");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(MathLibrary, SgnNegative)
{
    Result script = run("ver2/test_math.gs", "test_SgnNegative");
    EXPECT_EQ(script.Integer(), -1);
}

TEST(MathLibrary, SgnZero)
{
    Result script = run("ver2/test_math.gs", "test_SgnZero");
    EXPECT_EQ(script.Integer(), 0);
}

TEST(MathLibrary, AbsPositive)
{
    Result script = run("ver2/test_math.gs", "test_AbsPositive");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(MathLibrary, AbsNegative)
{
    Result script = run("ver2/test_math.gs", "test_AbsNegative");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(MathLibrary, Floor)
{
    Result script = run("ver2/test_math.gs", "test_Floor");
    EXPECT_FLOAT_EQ(script.Floating(), 3.0f);
}

TEST(MathLibrary, Ceil)
{
    Result script = run("ver2/test_math.gs", "test_Ceil");
    EXPECT_FLOAT_EQ(script.Floating(), 4.0f);
}

TEST(MathLibrary, Round)
{
    Result script = run("ver2/test_math.gs", "test_Round");
    EXPECT_FLOAT_EQ(script.Floating(), 4.0f);
}

TEST(MathLibrary, RoundDown)
{
    Result script = run("ver2/test_math.gs", "test_RoundDown");
    EXPECT_FLOAT_EQ(script.Floating(), 3.0f);
}

TEST(MathLibrary, Trunc)
{
    Result script = run("ver2/test_math.gs", "test_Trunc");
    EXPECT_FLOAT_EQ(script.Floating(), 3.14f);
}

TEST(MathLibrary, Exp)
{
    Result script = run("ver2/test_math.gs", "test_Exp");
    EXPECT_NEAR(script.Floating(), 2.718f, 0.001f);
}

TEST(MathLibrary, Log)
{
    Result script = run("ver2/test_math.gs", "test_Log");
    EXPECT_NEAR(script.Floating(), 1.0f, 0.001f);
}

TEST(MathLibrary, Pow)
{
    Result script = run("ver2/test_math.gs", "test_Pow");
    EXPECT_FLOAT_EQ(script.Floating(), 8.0f);
}

TEST(MathLibrary, Sqrt)
{
    Result script = run("ver2/test_math.gs", "test_Sqrt");
    EXPECT_FLOAT_EQ(script.Floating(), 4.0f);
}

TEST(MathLibrary, Sin)
{
    Result script = run("ver2/test_math.gs", "test_Sin");
    EXPECT_NEAR(script.Floating(), 0.0f, 0.001f);
}

TEST(MathLibrary, Cos)
{
    Result script = run("ver2/test_math.gs", "test_Cos");
    EXPECT_NEAR(script.Floating(), 1.0f, 0.001f);
}

TEST(MathLibrary, Tan)
{
    Result script = run("ver2/test_math.gs", "test_Tan");
    EXPECT_NEAR(script.Floating(), 0.0f, 0.001f);
}

TEST(MathLibrary, Asin)
{
    Result script = run("ver2/test_math.gs", "test_Asin");
    EXPECT_NEAR(script.Floating(), 1.5708f, 0.001f);
}

TEST(MathLibrary, Acos)
{
    Result script = run("ver2/test_math.gs", "test_Acos");
    EXPECT_NEAR(script.Floating(), 0.0f, 0.001f);
}

TEST(MathLibrary, Atan)
{
    Result script = run("ver2/test_math.gs", "test_Atan");
    EXPECT_NEAR(script.Floating(), 0.7854f, 0.001f);
}

TEST(AdvancedFeatures, NestedFunctions)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_NestedFunctions");
    EXPECT_EQ(script.Integer(), 30);
}

TEST(AdvancedFeatures, RecursiveFunction)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_RecursiveFunction");
    EXPECT_EQ(script.Integer(), 120);
}

TEST(AdvancedFeatures, FunctionPointers)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_FunctionPointers");
    EXPECT_EQ(script.Integer(), 8);
}

TEST(AdvancedFeatures, DynamicFunctionCall)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_DynamicFunctionCall");
    EXPECT_EQ(script.Text(), "Dynamic call successful");
}

TEST(AdvancedFeatures, VariableArguments)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_VariableArguments");
    EXPECT_EQ(script.Integer(), 6);
}

TEST(AdvancedFeatures, DefaultParameters)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_DefaultParameters");
    EXPECT_EQ(script.Integer(), 15);
}

TEST(AdvancedFeatures, MultipleReturns)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_MultipleReturns");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(AdvancedFeatures, EarlyReturn)
{
    Result script = run("ver2/test_advanced_simple.gs", "test_EarlyReturn");
    EXPECT_EQ(script.Integer(), 10);
}

TEST(TableOperations, TableCreation)
{
    Result script = run("ver2/test_tables.gs", "test_TableCreation");
    EXPECT_EQ(script.Text(), "Table created successfully");
}

TEST(TableOperations, TableAccess)
{
    Result script = run("ver2/test_tables.gs", "test_TableAccess");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(TableOperations, TableModification)
{
    Result script = run("ver2/test_tables.gs", "test_TableModification");
    EXPECT_EQ(script.Integer(), 100);
}

TEST(TableOperations, TableIteration)
{
    Result script = run("ver2/test_tables.gs", "test_TableIteration");
    EXPECT_EQ(script.Integer(), 15);
}

TEST(TableOperations, TableSize)
{
    Result script = run("ver2/test_tables.gs", "test_TableSize");
    EXPECT_EQ(script.Integer(), 5);
}

TEST(TableOperations, TableCopy)
{
    Result script = run("ver2/test_tables.gs", "test_TableCopy");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(TableOperations, NestedTables)
{
    Result script = run("ver2/test_tables.gs", "test_NestedTables");
    EXPECT_EQ(script.Integer(), 4);
}

TEST(TableOperations, TableAsParameter)
{
    Result script = run("ver2/test_tables.gs", "test_TableAsParameter");
    EXPECT_EQ(script.Integer(), 6);
}

TEST(TableOperations, TablePushPop)
{
    Result script = run("ver2/test_tables.gs", "test_TablePushPop");
    EXPECT_EQ(script.Text(), "test1");
}

TEST(TableOperations, TablePushSize)
{
    Result script = run("ver2/test_tables.gs", "test_TablePushSize");
    EXPECT_EQ(script.Integer(), 2);
}

TEST(TableOperations, TablePushThenPopOrder)
{
    Result script = run("ver2/test_tables.gs", "test_TablePushThenPopOrder");
    EXPECT_EQ(script.Text(), "second");
}

TEST(TableOperations, TableEmptySize)
{
    Result script = run("ver2/test_tables.gs", "test_TableEmptySize");
    EXPECT_EQ(script.Integer(), 0);
}

TEST(TableOperations, PopEmptyTableIsError)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        func main() {
            selections = {};
            return selections.pop();
        }
    )"));
    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TABLE_POP_EMPTY);
}

TEST(TableOperations, UnknownTableMethodIsError)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        func main() {
            selections = {};
            selections.clear();
            return 1;
        }
    )"));
    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TABLE_UNKNOWN_METHOD);
}

TEST(TableOperations, PushSelfIsCyclic)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        func main() {
            selections = {};
            selections.push(selections);
            return 1;
        }
    )"));
    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_CYCLIC_TABLE_OWNERSHIP);
}

TEST(StringOperations, StringConcatenation)
{
    Result script = run("ver2/test_strings.gs", "test_StringConcatenation");
    EXPECT_EQ(script.Text(), "Hello World");
}

TEST(StringOperations, StringLength)
{
    Result script = run("ver2/test_strings.gs", "test_StringLength");
    EXPECT_EQ(script.Integer(), 11);
}

TEST(StringOperations, StringSubstring)
{
    Result script = run("ver2/test_strings.gs", "test_StringSubstring");
    EXPECT_EQ(script.Text(), "World");
}

TEST(StringOperations, StringSubstringEdgeCases)
{
    Result script = run("ver2/test_strings.gs", "test_StringSubstringEdgeCases");
    EXPECT_EQ(script.Text(), "Hello||World");
}

TEST(StringOperations, StringFind)
{
    Result script = run("ver2/test_strings.gs", "test_StringFind");
    EXPECT_EQ(script.Integer(), 6);
}

TEST(StringOperations, StringReplace)
{
    Result script = run("ver2/test_strings.gs", "test_StringReplace");
    EXPECT_EQ(script.Text(), "Hello Universe");
}

TEST(StringOperations, StringSplit)
{
    Result script = run("ver2/test_strings.gs", "test_StringSplit");
    EXPECT_EQ(script.Integer(), 3);
}

TEST(StringOperations, StringToUpper)
{
    Result script = run("ver2/test_strings.gs", "test_StringToUpper");
    EXPECT_EQ(script.Text(), "HELLO WORLD");
}

TEST(StringOperations, StringToLower)
{
    Result script = run("ver2/test_strings.gs", "test_StringToLower");
    EXPECT_EQ(script.Text(), "hello world");
}

TEST(StringOperations, StringTrim)
{
    Result script = run("ver2/test_strings.gs", "test_StringTrim");
    EXPECT_EQ(script.Text(), "Hello World");
}

TEST(ErrorHandling, DivisionByZero)
{
    Result script = run("ver2/test_errors_simple.gs", "test_DivisionByZero");
    EXPECT_EQ(script.Integer(), 0);
}

TEST(ErrorHandling, InvalidArrayAccess)
{
    Result script = run("ver2/test_errors_simple.gs", "test_InvalidArrayAccess");
    EXPECT_EQ(script.Integer(), 0);
}

TEST(ErrorHandling, UndefinedFunction)
{
    Result script = run("ver2/test_errors_simple.gs", "test_UndefinedFunction");
    EXPECT_EQ(script.Integer(), 0);
}

TEST(ErrorHandling, TypeMismatch)
{
    Result script = run("ver2/test_errors_simple.gs", "test_TypeMismatch");
    EXPECT_EQ(script.Text(), "Type conversion successful");
}

TEST(ErrorHandling, StackOverflow)
{
    Result script = run("ver2/test_errors_simple.gs", "test_StackOverflow");
    EXPECT_EQ(script.Integer(), 10);
}

TEST(MemoryManagement, LargeStringAllocation)
{
    Result script = run("ver2/test_memory.gs", "test_LargeStringAllocation");
    EXPECT_EQ(script.Text().size(), 10000);
}

TEST(MemoryManagement, LargeTableAllocation)
{
    Result script = run("ver2/test_memory.gs", "test_LargeTableAllocation");
    EXPECT_EQ(script.Integer(), 100);
}

TEST(MemoryManagement, MemoryLeakPrevention)
{
    Result script = run("ver2/test_memory.gs", "test_MemoryLeakPrevention");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(GameSpecific, PlayerMovement)
{
    Result script = run("ver2/test_game.gs", "test_PlayerMovement");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(GameSpecific, CollisionDetection)
{
    Result script = run("ver2/test_game.gs", "test_CollisionDetection");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(GameSpecific, InventorySystem)
{
    Result script = run("ver2/test_game.gs", "test_InventorySystem");
    EXPECT_EQ(script.Integer(), 3);
}

TEST(GameSpecific, DialogSystem)
{
    Result script = run("ver2/test_game.gs", "test_DialogSystem");
    EXPECT_EQ(script.Text(), "Dialog displayed");
}

TEST(GameSpecific, SoundSystem)
{
    Result script = run("ver2/test_game.gs", "test_SoundSystem");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(GameSpecific, InputHandling)
{
    Result script = run("ver2/test_game.gs", "test_InputHandling");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(GameSpecific, SaveLoadSystem)
{
    Result script = run("ver2/test_game.gs", "test_SaveLoadSystem");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Integration, CompleteGameFlow)
{
    Result script = run("ver2/test_integration.gs", "test_CompleteGameFlow");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Integration, MultipleSystems)
{
    Result script = run("ver2/test_integration.gs", "test_MultipleSystems");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Integration, StressTest)
{
    Result script = run("ver2/test_integration.gs", "test_StressTest");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(EdgeCases, EmptyString)
{
    Result script = run("ver2/test_edge_cases.gs", "test_EmptyString");
    EXPECT_EQ(script.Text(), "");
}

TEST(EdgeCases, VeryLargeNumbers)
{
    Result script = run("ver2/test_edge_cases.gs", "test_VeryLargeNumbers");
    EXPECT_EQ(script.Integer(), 2147483647);
}

TEST(EdgeCases, VerySmallNumbers)
{
    Result script = run("ver2/test_edge_cases.gs", "test_VerySmallNumbers");
    EXPECT_EQ(script.Integer(), -2147483648);
}

TEST(EdgeCases, IntegerArithmeticOverflow)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.LoadSource(R"(
        func add_overflow() { return 2147483647 + 1; }
        func sub_overflow() { return -2147483647 - 2; }
        func mul_overflow() { return 1073741824 * 2; }
    )");

    auto add = engine.Call("add_overflow");
    ASSERT_TRUE(add.error);
    EXPECT_EQ(add.error->Code(), sme::error::Code::VM_INTEGER_OVERFLOW);
    auto sub = engine.Call("sub_overflow");
    ASSERT_TRUE(sub.error);
    EXPECT_EQ(sub.error->Code(), sme::error::Code::VM_INTEGER_OVERFLOW);
    auto mul = engine.Call("mul_overflow");
    ASSERT_TRUE(mul.error);
    EXPECT_EQ(mul.error->Code(), sme::error::Code::VM_INTEGER_OVERFLOW);
}

TEST(EdgeCases, FloatingPointPrecision)
{
    Result script = run("ver2/test_edge_cases.gs", "test_FloatingPointPrecision");
    EXPECT_NEAR(script.Floating(), 3.14159f, 0.00001f);
}

TEST(EdgeCases, UnicodeStrings)
{
    Result script = run("ver2/test_edge_cases.gs", "test_UnicodeStrings");
    EXPECT_EQ(script.Text(), "Привет мир");
}

TEST(Regression, PreviousBug1)
{
    Result script = run("ver2/test_regression.gs", "test_PreviousBug1");
    EXPECT_EQ(script.Integer(), 42);
}

TEST(Regression, PreviousBug2)
{
    Result script = run("ver2/test_regression.gs", "test_PreviousBug2");
    EXPECT_EQ(script.Text(), "Fixed");
}

TEST(Regression, PreviousBug3)
{
    Result script = run("ver2/test_regression.gs", "test_PreviousBug3");
    EXPECT_FLOAT_EQ(script.Floating(), 3.14f);
}

TEST(IScriptObject, test_PropCtor)
{
    TStruct::alive = 0;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_PropCtor");
    EXPECT_EQ(TStruct::alive, 0);
    EXPECT_EQ(value.CastString(), "hello world42");
}

TEST(IScriptObject, ConstructorArgs)
{
    std::vector<sme::Value> received;
    sme::Engine engine;
    engine.RegisterFactory("TStruct", [&](sme::Engine& callbackEngine, std::span<const sme::Value> args) {
        received.assign(args.begin(), args.end());
        return makeTStruct(callbackEngine, args);
    });
    ASSERT_FALSE(engine.LoadSource(R"(
        func from_literals() {
            obj = newobj<TStruct>("bla bla bla", 42);
            return obj.test_str + (str)obj.test_int;
        }
        func from_exprs() {
            s = "hello";
            n = 20 + 22;
            obj = newobj<TStruct>(s, n);
            return obj.test_str + (str)obj.test_int;
        }
    )"));

    sme::Value literals = callValue(engine, "from_literals");
    ASSERT_EQ(received.size(), 2u);
    ASSERT_TRUE(received[0].IsString());
    ASSERT_TRUE(received[1].IsInteger());
    EXPECT_EQ(received[0].ToString(), "bla bla bla");
    EXPECT_EQ(std::get<int>(received[1]), 42);
    EXPECT_EQ(literals.CastString(), "bla bla bla42");

    received.clear();
    sme::Value exprs = callValue(engine, "from_exprs");
    ASSERT_EQ(received.size(), 2u);
    ASSERT_TRUE(received[0].IsString());
    ASSERT_TRUE(received[1].IsInteger());
    EXPECT_EQ(received[0].ToString(), "hello");
    EXPECT_EQ(std::get<int>(received[1]), 42);
    EXPECT_EQ(exprs.CastString(), "hello42");
}

TEST(IScriptObject, test_Prop)
{
    TStruct::alive = 0;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_Prop");
    EXPECT_EQ(TStruct::alive, 0);
    EXPECT_EQ(value.CastString(), "hello world42");
}

TEST(IScriptObject, test_PropCall)
{
    TStruct::alive = 0;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_PropCall");
    EXPECT_EQ(TStruct::alive, 0);
    EXPECT_EQ(value.CastString(), "7 items");
}

TEST(IScriptObject, test_PropAdd)
{
    TStruct::alive = 0;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_PropAdd");
    ASSERT_TRUE(value.IsInteger());
    EXPECT_EQ(TStruct::alive, 0);
    EXPECT_EQ(std::get<int>(value), 43);
}

TEST(IScriptObject, test_PropSharedLifetime)
{
    TStruct::alive = 0;
    std::shared_ptr<TStruct> kept;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", [&kept](sme::Engine& engine, std::span<const sme::Value> args) {
        kept = makeTStruct(engine, args);
        return kept;
    });
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_PropRelease");
    ASSERT_TRUE(value.IsInteger());
    EXPECT_EQ(std::get<int>(value), 0);
    EXPECT_EQ(TStruct::alive, 1);
    kept.reset();
    EXPECT_EQ(TStruct::alive, 0);
}

TEST(Value, AsNumber)
{
    const sme::Value stringValue = sme::Value::String("text");
    ASSERT_NE(stringValue.AsStringData(), nullptr);
    EXPECT_EQ(*stringValue.AsStringData(), "text");
    const sme::Value sharedString(std::in_place_type<sme::SharedString>,
        std::make_shared<std::string>("shared"));
    ASSERT_NE(sharedString.AsStringData(), nullptr);
    EXPECT_EQ(*sharedString.AsStringData(), "shared");
    EXPECT_EQ(sme::Value::Integer(42).AsStringData(), nullptr);
    EXPECT_EQ(sme::Value::Integer(42).AsInteger(), 42);
    EXPECT_EQ(sme::Value::Boolean(true).AsInteger(), 1);
    EXPECT_FALSE(sme::Value::Float(2.5f).AsInteger().has_value());
    EXPECT_EQ(sme::Value::Integer(42).AsNumber(), 42.0);
    EXPECT_EQ(sme::Value::Float(2.5f).AsNumber(), 2.5);
    EXPECT_EQ(sme::Value::Boolean(true).AsNumber(), 1.0);
    EXPECT_FALSE(sme::Value::String("42").AsNumber().has_value());
    EXPECT_EQ(sme::Value::Integer(42).ToFloat(), 42.0f);
    EXPECT_EQ(sme::Value::Float(2.5f).ToInteger(), 2);
    EXPECT_EQ(sme::Value::String("42").ToFloat(3.5f), 3.5f);
    EXPECT_EQ(sme::Value::String("42").ToInteger(7), 7);
    EXPECT_EQ(sme::Value::String("text").ToString(), "text");
    EXPECT_EQ(sme::Value::String("text").ToString("default"), "text");
    EXPECT_EQ(sme::Value::Integer(42).ToString("default"), "default");
    EXPECT_EQ(sme::Value::String("text").Length(), 4u);
    EXPECT_EQ(sme::Value::Null().TypeCode(), 0);
    EXPECT_EQ(sme::Value::Integer(42).TypeCode(), 1);
    EXPECT_EQ(sme::Value::Float(2.5f).TypeCode(), 2);
    EXPECT_EQ(sme::Value::String("text").TypeCode(), 3);

    auto table = std::make_shared<sme::Table>();
    table->emplace_back(42);
    const sme::Value valueTable(std::in_place_type<sme::TableHandle>, table);
    EXPECT_EQ(valueTable.Length(), 1u);
    EXPECT_EQ(valueTable.TypeCode(), 4);
    EXPECT_EQ(sme::Value::Pointer().TypeCode(), 6);
    EXPECT_EQ(sme::Value::Boolean(true).TypeCode(), 1);
    EXPECT_EQ(sme::Value::Shared(sme::Value::Integer(1)).TypeCode(), 0);
#if SME_TEST_ASSERTS_ENABLED
    EXPECT_DEATH(sme::Value::Integer(42).Length(), "len expects a string or a table");
#else
    EXPECT_EQ(sme::Value::Integer(42).Length(), 0u);
#endif
}

TEST(ValueOwnership, ValuesOutliveEngineAndCalls)
{
    sme::Value value;
    sme::Value table;
    {
        sme::Engine engine;
        engine.SetFileSystem(sme::MakeStdFileSystem());
        engine.LoadSource(R"(
            func text() { return "a string that exceeds inline storage"; }
            func table() { return [1, 2, 3]; }
            func other() { return 42; }
            func copy_string() {
                var original = "long enough";
                var copy = original;
                copy[[0]] = 'X';
                return original + ":" + copy;
            }
            func reference_string() {
                var text = "original string";
                var ref = &text;
                *ref = "updated string";
                return text;
            }
        )");
        value = callValue(engine, "text");
        table = callValue(engine, "table");
        EXPECT_TRUE(value.IsString());
        EXPECT_EQ(value.CastString(), "a string that exceeds inline storage");
        EXPECT_EQ(table.CastString(), "[1, 2, 3]");
        for (int i = 0; i < 100; ++i) {
            EXPECT_EQ(std::get<int>(callValue(engine, "other")), 42);
        }
        EXPECT_EQ(value.CastString(), "a string that exceeds inline storage");
        EXPECT_EQ(callValue(engine, "copy_string").CastString(), "long enough:Xong enough");
        sme::Value referenceString = callValue(engine, "reference_string");
        EXPECT_TRUE(std::holds_alternative<sme::SharedString>(referenceString));
        EXPECT_EQ(referenceString.CastString(), "updated string");
    }

    sme::Engine reader;
    EXPECT_EQ(value.CastString(), "a string that exceeds inline storage");
    EXPECT_EQ(table.CastString(), "[1, 2, 3]");
}

TEST(ValueOwnership, CyclicTableOwnershipIsRejected)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.LoadSource(R"(
        func cycle() {
            var table = [0];
            table[0] = table;
            return table;
        }
    )");

    auto result = engine.Call("cycle");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_CYCLIC_TABLE_OWNERSHIP);
}

TEST(ValueOwnership, TablesAndSharedValuesAreAccessibleDirectly)
{
    auto items = std::make_shared<sme::Table>();
    items->emplace_back(42);
    sme::Value table(std::in_place_type<sme::TableHandle>, items);
    const auto* storedTable = std::get_if<sme::TableHandle>(&table);
    ASSERT_NE(storedTable, nullptr);
    ASSERT_TRUE(*storedTable);
    ASSERT_EQ((*storedTable)->size(), 1u);
    EXPECT_EQ(std::get<int>((**storedTable)[0]), 42);

    sme::Value linked = sme::Value::Shared(sme::Value::Integer(7));
    sme::Value linkedCopy = linked;
    const auto* sharedValue = std::get_if<sme::SharedValue>(&linked);
    ASSERT_NE(sharedValue, nullptr);
    ASSERT_TRUE(*sharedValue);
    EXPECT_EQ(std::get<int>(**sharedValue), 7);
    **sharedValue = sme::Value::Integer(11);
    EXPECT_EQ(std::get<int>(*std::get<sme::SharedValue>(linkedCopy)), 11);
}

TEST(IScriptObject, test_PropCompound)
{
    TStruct::alive = 0;
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_prop.gs"));
    sme::Value value = callValue(engine, "test_PropCompound");
    EXPECT_EQ(TStruct::alive, 0);
    EXPECT_EQ(value.CastString(), "16abc");
}

int globalInt(sme::Engine& engine, const char* name) {
    const std::optional<size_t> index = engine.FindGlobal(name);
    EXPECT_NE(index, std::nullopt);
    const sme::Value value = engine.GlobalAt(index.value_or(0));
    if (const auto* number = std::get_if<int>(&value)) return *number;
    ADD_FAILURE() << name;
    return 0;
}

TEST(Language, OutParams)
{
    Result script = run("ver2/test_language.gs", "test_OutParams");
    EXPECT_EQ(script.Text(), "1:1:1");
}

TEST(Language, RefInc)
{
    Result script = run("ver2/test_language.gs", "test_RefInc");
    EXPECT_EQ(script.Integer(), 7);
}

TEST(Language, TableRef)
{
    Result script = run("ver2/test_language.gs", "test_TableRef");
    EXPECT_EQ(script.Text(), "11,7,30");
}

TEST(Language, RefAlias)
{
    Result script = run("ver2/test_language.gs", "test_RefAlias");
    EXPECT_EQ(script.Integer(), 8);
}

TEST(Language, RefIdentity)
{
    Result script = run("ver2/test_language.gs", "test_RefIdentity");
    EXPECT_EQ(script.Integer(), 10);
}

TEST(Language, DefaultParams)
{
    Result script = run("ver2/test_language.gs", "test_DefaultParams");
    EXPECT_EQ(script.Text(), "127,327,345,27");
}

TEST(Language, Typeof)
{
    Result script = run("ver2/test_language.gs", "test_Typeof");
    EXPECT_EQ(script.Text(), "132460");
}

TEST(Language, Sizeof)
{
    Result script = run("ver2/test_language.gs", "test_Sizeof");
    EXPECT_EQ(script.Text(), "3:2:4");
}

TEST(Language, CastFormat)
{
    Result script = run("ver2/test_language.gs", "test_CastFormat");
    EXPECT_EQ(script.Text(), "07|005|ff|3|-3|42|1.50");
}

TEST(Language, CastFloat)
{
    Result script = run("ver2/test_language.gs", "test_CastFloat");
    EXPECT_FLOAT_EQ(script.Floating(), 2.0f);
}

TEST(Language, CastFloatStr)
{
    Result script = run("ver2/test_language.gs", "test_CastFloatStr");
    EXPECT_EQ(script.Text(), "2.000000");
}

TEST(Language, StringIndex)
{
    Result script = run("ver2/test_language.gs", "test_StringIndex");
    EXPECT_EQ(script.Text(), "65:Abz");
}

TEST(Language, Constructors)
{
    Result script = run("ver2/test_language.gs", "test_Constructors");
    EXPECT_EQ(script.Text(), "4:0:3:0:0:3:3:7");
}

TEST(Language, StringCmp)
{
    Result script = run("ver2/test_language.gs", "test_StringCmp");
    EXPECT_EQ(script.Integer(), 5);
}

TEST(Language, NullCmp)
{
    Result script = run("ver2/test_language.gs", "test_NullCmp");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Language, Precedence)
{
    Result script = run("ver2/test_language.gs", "test_Precedence");
    EXPECT_EQ(script.Text(), "14:8:4:26");
}

TEST(Language, BitPattern)
{
    Result script = run("ver2/test_language.gs", "test_BitPattern");
    EXPECT_EQ(script.Text(), "1:3");
}

TEST(Language, DivMod)
{
    Result script = run("ver2/test_language.gs", "test_DivMod");
    EXPECT_EQ(script.Text(), "3:1:-3:-2:2147483644");
}

TEST(Language, RoomName)
{
    Result script = run("ver2/test_language.gs", "test_RoomName");
    EXPECT_EQ(script.Text(), "OpenRoom_3_12");
}

TEST(Language, Defines)
{
    Result script = run("ver2/test_language.gs", "test_Defines");
    EXPECT_EQ(script.Text(), "-1,42,90,1,ko,2,0,0,6,3,1");
    EXPECT_FALSE(script.engine->FindGlobal("LANG_EMPTY"));
    EXPECT_FALSE(script.engine->FindGlobal("LANG_NEG"));
}

TEST(Language, DefineFloat)
{
    Result script = run("ver2/test_language.gs", "test_DefineFloat");
    EXPECT_EQ(script.Integer(), 2);
}

TEST(Language, Ifdef)
{
    Result script = run("ver2/test_language.gs", "test_Ifdef");
    EXPECT_EQ(script.Text(), "11,12,0,0");
}

TEST(Language, TypedDecl)
{
    Result script = run("ver2/test_language.gs", "test_TypedDecl");
    EXPECT_EQ(script.Text(), "10,2,3,40");
}

TEST(Language, TypedAssign)
{
    Result script = run("ver2/test_language.gs", "test_TypedAssign");
    EXPECT_EQ(script.Text(), "4,1.500000,zz,9");
}

TEST(Language, DynVar)
{
    Result script = run("ver2/test_language.gs", "test_DynVar");
    EXPECT_EQ(script.Integer(), 9);
}

TEST(Language, RefGlobal)
{
    Result script = run("ver2/test_language.gs", "test_RefGlobal");
    EXPECT_EQ(script.Integer(), 9);
}

TEST(Language, PtrNull)
{
    Result script = run("ver2/test_language.gs", "test_PtrNull");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Language, MultiDecl)
{
    Result script = run("ver2/test_language.gs", "test_MultiDecl");
    EXPECT_EQ(script.Integer(), 7);
}

TEST(Language, Forward)
{
    Result script = run("ver2/test_language.gs", "test_Forward");
    EXPECT_EQ(script.Integer(), 11);
}

TEST(Language, EmptyFn)
{
    Result script = run("ver2/test_language.gs", "test_EmptyFn");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Language, EarlyReturn)
{
    Result script = run("ver2/test_language.gs", "test_EarlyReturn");
    EXPECT_EQ(script.Text(), "123");
}

TEST(Language, VoidReturn)
{
    Result script = run("ver2/test_language.gs", "test_VoidReturn");
    EXPECT_EQ(script.Text(), "1:5:3:1");
}

TEST(Language, Goto)
{
    Result script = run("ver2/test_language.gs", "test_Goto");
    EXPECT_EQ(script.Integer(), 11);
}

TEST(Language, DoWhile)
{
    Result script = run("ver2/test_language.gs", "test_DoWhile");
    EXPECT_EQ(script.Integer(), 31);
}

TEST(Language, WhileSkip)
{
    Result script = run("ver2/test_language.gs", "test_WhileSkip");
    EXPECT_EQ(script.Integer(), 5);
}

TEST(Language, WhileContinue)
{
    Result script = run("ver2/test_language.gs", "test_WhileContinue");
    EXPECT_EQ(script.Integer(), 4);
}

TEST(Language, NestedBreak)
{
    Result script = run("ver2/test_language.gs", "test_NestedBreak");
    EXPECT_EQ(script.Integer(), 4);
}

TEST(Language, IfNoBrace)
{
    Result script = run("ver2/test_language.gs", "test_IfNoBrace");
    EXPECT_EQ(script.Integer(), 4);
}

TEST(Language, BlockScope)
{
    Result script = run("ver2/test_language.gs", "test_BlockScope");
    EXPECT_EQ(script.Integer(), 45);
}

TEST(Language, LexerExtras)
{
    Result script = run("ver2/test_language.gs", "test_LexerExtras");
    EXPECT_EQ(script.Text(), "65:room:OpenRoom:3:8");
}

TEST(Language, Unary)
{
    Result script = run("ver2/test_language.gs", "test_Unary");
    EXPECT_EQ(script.Text(), "5:1:0:-1");
}

TEST(Language, NoShortCircuit)
{
    Result script = run("ver2/test_language.gs", "test_NoShortCircuit");
    EXPECT_EQ(script.Text(), "4:0:1");
}

TEST(Language, FloatInc)
{
    Result script = run("ver2/test_language.gs", "test_FloatInc");
    EXPECT_FLOAT_EQ(script.Floating(), 2.75f);
}

TEST(Language, Min)
{
    Result script = run("ver2/test_language.gs", "test_Min");
    EXPECT_EQ(script.Integer(), 32);
}

TEST(Language, HexColor)
{
    Result script = run("ver2/test_language.gs", "test_HexColor");
    EXPECT_EQ(script.Text(), "-1:-16711936");
}

TEST(Language, Scientific)
{
    Result script = run("ver2/test_language.gs", "test_Scientific");
    EXPECT_EQ(script.Text(), "150:100:-15");
}

TEST(Language, Breakpoint)
{
    Result script = run("ver2/test_language.gs", "test_Breakpoint");
    EXPECT_EQ(script.Integer(), 1);
}

TEST(Language, Include)
{
    Result script = run("ver2/test_language.gs", "test_LangInclude");
    EXPECT_EQ(script.Integer(), 7);
}

TEST(Language, BackslashPaths)
{
    std::string path = scriptPath("ver2/test_language.gs");
    std::replace(path.begin(), path.end(), '/', '\\');

    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    engine.Load(path);
    EXPECT_EQ(std::get<int>(callValue(engine, "test_LangInclude")), 7);
}

TEST(Language, Abort)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.Load(scriptPath("ver2/test_language_abort.gs"));
    EXPECT_EQ(engine.FindFunction("abort_should_not_compile"), std::nullopt);
	EXPECT_FALSE(engine.FindGlobal("ABORT_SEEN"));
	EXPECT_EQ(callValue(engine, "abort_seen_value").ToInteger(), 1);
}

TEST(Language, Stop)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.Load(scriptPath("ver2/test_language.gs"));
    auto stoppedResult = engine.Call("test_Stop");
    ASSERT_FALSE(stoppedResult.error);
    EXPECT_TRUE(engine.IsStopped());
    EXPECT_EQ(globalInt(engine, "lang_stop_mark"), 17);
    auto resumed = engine.Resume();
    ASSERT_FALSE(resumed.error);
    sme::Value value = std::move(resumed);
    EXPECT_FALSE(engine.IsStopped());
    EXPECT_EQ(globalInt(engine, "lang_stop_mark"), 99);
    ASSERT_TRUE(value.IsInteger());
    EXPECT_EQ(std::get<int>(value), 0);
}

namespace {

void installAll(sme::Engine& engine) {
    engine.SetFileSystem(sme::MakeStdFileSystem());
    sme::library::InstallDefault(engine);
    sme::library::InstallMath(engine);
    sme::library::InstallGS(engine);
}

// Загружает текст в новый движок и вызывает main. Ошибка загрузки приходит так же, как ошибка вызова.
sme::error::Result<sme::Value> runSource(std::string_view source) {
    sme::Engine engine;
    installAll(engine);
    if (auto error = engine.LoadSource(source)) return {sme::Value::Null(), std::move(error)};
    return engine.Call("main");
}

std::string sourceText(std::string_view source) {
    auto result = runSource(source);
    return result.error ? "error: " + result.error->Message() : result.CastString();
}

// То же для тела main. Результат текстом: числа, строки и таблицы сравниваются одинаково.
std::string evaluate(const std::string& body) {
    return sourceText("func main() {\n" + body + "\n}\n");
}

// Хранит свойство ровно в том виде, в каком его передал скрипт.
class Holder : public sme::IScriptObject {
public:
    sme::Value stored = sme::Value::String("abc");

    void SetProperty(sme::Engine&, std::string_view, const sme::Value& value) override { stored = value; }
    sme::Value GetProperty(sme::Engine&, std::string_view) const override { return stored; }
    sme::Value Call(sme::Engine&, std::string_view, sme::Arguments) override { return sme::Value::Null(); }
};

// Файлы в памяти. Путь ищется буквально, поэтому видно, в каком порядке их перебирает #include.
class MemoryFileSystem : public sme::files::IFileSystem {
public:
    explicit MemoryFileSystem(std::unordered_map<std::string, std::string> files) : _files(std::move(files)) {}

    sme::files::IFile::FileInfo FileInfo(const std::string& path) override {
        const auto file = _files.find(path);
        if (file == _files.end()) return std::nullopt;
        sme::files::FileInfo info;
        info.size = static_cast<int64_t>(file->second.size());
        return info;
    }
    sme::files::IFile::UPtr Open(const std::string& path, sme::files::OpenMode) override {
        const auto file = _files.find(path);
        return file == _files.end() ? nullptr : std::make_unique<File>(file->second);
    }
    bool Remove(const std::string& path) override { return _files.erase(path) != 0; }

private:
    class File : public sme::files::IFile {
    public:
        explicit File(std::string text) : _text(std::move(text)) {}

        size_t Read(std::span<std::byte> buffer) override {
            const size_t count = std::min(buffer.size(), _text.size() - _position);
            std::memcpy(buffer.data(), _text.data() + _position, count);
            _position += count;
            return count;
        }
        size_t Write(std::span<const std::byte>) override { return 0; }
        bool Seek(int64_t, sme::files::Seek) override { return false; }
        int64_t Size() override { return static_cast<int64_t>(_text.size()); }
        int64_t Tell() override { return static_cast<int64_t>(_position); }

    private:
        std::string _text;
        size_t _position = 0;
    };

    std::unordered_map<std::string, std::string> _files;
};

std::string runFiles(std::unordered_map<std::string, std::string> files, const std::string& path) {
    sme::Engine engine;
    installAll(engine);
    engine.SetFileSystem(std::make_shared<MemoryFileSystem>(std::move(files)));
    if (auto error = engine.Load(path)) return "error: " + error->Message();
    return callValue(engine, "main").CastString();
}

// Ошибка загрузки main.gs, а если он загрузился — вызова function.
sme::error::Error::Opt failFiles(std::unordered_map<std::string, std::string> files, std::string_view function = "main") {
    sme::Engine engine;
    installAll(engine);
    engine.SetFileSystem(std::make_shared<MemoryFileSystem>(std::move(files)));
    if (auto error = engine.Load("main.gs")) return error;
    return engine.Call(function).error;
}

std::string place(const sme::error::Error::Opt& error) {
    if (!error) return "no error";
    return error->Location().source + ":" + std::to_string(error->Location().line);
}

// Ошибка в коде приложения: в Release метод её возвращает, а в Debug раньше срабатывает ассерт.
void expectMisuse(const std::function<sme::error::Error::Opt()>& call, sme::error::Code code, const std::string& message) {
#if SME_TEST_ASSERTS_ENABLED
    (void)code;
    EXPECT_DEATH((void)call(), message);
#else
    const auto error = call();
    ASSERT_TRUE(error) << message;
    EXPECT_EQ(error->Code(), code) << message;
    EXPECT_EQ(error->Message(), message);
    EXPECT_EQ(error->Location().line, 0) << message;
#endif
}

// Весь стек одной строкой: "main.gs:4 main, inc.gs:2 half".
std::string stackText(const sme::error::Error::Opt& error) {
    std::string text;
    if (!error) return text;
    for (const sme::error::StackFrame& frame : error->Stack()) {
        if (!text.empty()) text += ", ";
        text += frame.source + ":" + std::to_string(frame.line) + " " + frame.function;
    }
    return text;
}

}  // анонимное пространство имён

// Формат приходит из скрипта, а printf и scanf ему верят: %s прочитал бы число как адрес,
// а при чтении записал бы строку поверх int.
TEST(Cast, UnsafeFormatIsRejected)
{
    for (const char* cast : {
        R"gs((str "%s")5)gs", R"gs((str "%n")5)gs", R"gs((str "%p")5)gs", R"gs((str "%")5)gs",
        R"gs((str "%d %d")5)gs", R"gs((str "%*d")5)gs", R"gs((str "%9999d")5)gs", R"gs((str "%.9999f")1.5)gs",
        R"gs((int "%s")"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")gs",
        R"gs((int "%64c")"AAAAAAAA")gs", R"gs((int "%[A-Z]")"AAAAAAAA")gs", R"gs((int "%d %d")"1 2")gs",
        R"gs((float "%s")"AAAAAAAA")gs"}) {
        auto result = runSource(std::string("func main() { return ") + cast + "; }");
        ASSERT_TRUE(result.error) << cast;
        EXPECT_EQ(result.error->Code(), sme::error::Code::VM_UNSUPPORTED_CAST_FORMAT) << cast;
    }
}

TEST(Cast, NumberIsConvertedToWhatFormatExpects)
{
    EXPECT_EQ(evaluate(R"gs(return (str "%.2f")5;)gs"), "5.00");
    EXPECT_EQ(evaluate(R"gs(return (str "%.0f")16777217;)gs"), "16777217");
    EXPECT_EQ(evaluate(R"gs(return (str "%d")2.7;)gs"), "2");
    EXPECT_EQ(evaluate(R"gs(return (str "%.1f")null;)gs"), "0.0");
    EXPECT_EQ(evaluate(R"gs(return (int "%f")"3.7";)gs"), "3");
    EXPECT_EQ(evaluate(R"gs(return (float "%d")"5";)gs"), "5");
}

TEST(Cast, UsualFormatsStillWork)
{
    EXPECT_EQ(evaluate(R"gs(return (str "%02i")7 + (str "%+d")5 + (str "%x")255 + (str "%u")9;)gs"), "07+5ff9");
    EXPECT_EQ(evaluate(R"gs(return (str "%c")65 + (str "%.2lf")1.5 + (str "%5.1f|")2.25;)gs"), "A1.50  2.2|");
    EXPECT_EQ(evaluate(R"gs(return (str "%d%%")50 + (str "id=%d;")5 + (str "none")5;)gs"), "50%id=5;none");
    EXPECT_EQ(evaluate(R"gs(return (int "%x")"ff" + (int "id=%d")"id=42" + (int "%2d")"123" + (int "%c")"A";)gs"), "374");
    // У строки формат не используется.
    EXPECT_EQ(evaluate(R"gs(return (str "%s")"text";)gs"), "text");
    // Результат обрезается до 126 символов, даже если до числа дело не дошло.
    EXPECT_EQ(evaluate("return (str \"" + std::string(200, 'x') + "%.1f\")1.5;"), std::string(126, 'x'));
}

TEST(Cast, IntAndFloatWorkAsFunctions)
{
    EXPECT_EQ(evaluate(R"(return int("42") + 1;)"), "43");
    EXPECT_EQ(evaluate(R"(return float("1.5") + int(2.9);)"), "3.5");

    // Функция приложения с таким именем важнее.
    sme::Engine engine;
    engine.RegisterFn("int", [](sme::Engine&, sme::Arguments) { return sme::Value::Integer(-1); });
    ASSERT_FALSE(engine.LoadSource(R"(func main() { return int("42"); })"));
    EXPECT_EQ(callValue(engine, "main").ToInteger(), -1);
}

// Вызвавший скрипт ждёт результат сразу, продолжить такой вызов потом некому.
TEST(Stop, NestedCallCannotStop)
{
    sme::Engine engine;
    installAll(engine);
    ASSERT_FALSE(engine.LoadSource(R"(
        func p() {
            stop;
            return 7;
        }
        func main() { a = 1; b = 2; c = 3; d = 4; e = 5; x = call(gs_fid("p")); return 100 + a; }
    )"));

    auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_STOP_IN_NESTED_CALL);
    EXPECT_EQ(result.error->Location().function, "p");
    EXPECT_EQ(result.error->Location().line, 3);
    EXPECT_FALSE(engine.IsStopped());

    // На стеке ничего не осталось: движок загружает и выполняет дальше.
    ASSERT_FALSE(engine.LoadSource("func main() { return 3; }"));
    EXPECT_EQ(callValue(engine, "main").ToInteger(), 3);
}

TEST(Stop, ErrorDuringPauseBelongsToItsOwnCall)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        func paused() { stop; return 5; }
        func bad() { return 1 / 0; }
        func good() { return 2; }
    )"));
    ASSERT_FALSE(engine.Call("paused").error);
    ASSERT_TRUE(engine.IsStopped());

    ASSERT_TRUE(engine.Call("bad").error);
    EXPECT_EQ(callValue(engine, "good").ToInteger(), 2);
    ASSERT_TRUE(engine.Call("missing").error);
    auto good = engine.CallIndex(*engine.FindFunction("good"), {});
    ASSERT_FALSE(good.error);
    EXPECT_EQ(good.ToInteger(), 2);

    EXPECT_TRUE(engine.IsStopped());
    auto resumed = engine.Resume();
    ASSERT_FALSE(resumed.error);
    EXPECT_EQ(resumed.ToInteger(), 5);
    EXPECT_FALSE(engine.IsStopped());

    // И когда Resume идёт сразу за ошибкой.
    for (int i = 0; i < 3; ++i) {
        ASSERT_FALSE(engine.Call("paused").error);
        const auto failed = i == 0 ? engine.Call("bad") : i == 1 ? engine.Call("missing") : engine.CallIndex(100, {});
        ASSERT_TRUE(failed.error) << i;
        const auto next = engine.Resume();
        ASSERT_FALSE(next.error) << i << ": " << next.error->Message();
        EXPECT_EQ(next.ToInteger(), 5);
    }
}

// Нативная функция не проверила ошибку вложенного вызова, но скрипт всё равно останавливается.
TEST(Engine, MissingFunctionInNestedCallStopsScript)
{
    sme::Engine engine;
    engine.RegisterFn("byName", [](sme::Engine& self, sme::Arguments) { (void)self.Call("missing"); return sme::Value::Integer(1); });
    engine.RegisterFn("byIndex", [](sme::Engine& self, sme::Arguments) { (void)self.CallIndex(100, {}); return sme::Value::Integer(1); });
    ASSERT_FALSE(engine.LoadSource("func name() { return byName(); }\nfunc index() { return byIndex(); }"));
    const auto byName = engine.Call("name");
    ASSERT_TRUE(byName.error);
    EXPECT_EQ(byName.error->Code(), sme::error::Code::ENGINE_UNKNOWN_FUNCTION);
    const auto byIndex = engine.Call("index");
    ASSERT_TRUE(byIndex.error);
    EXPECT_EQ(byIndex.error->Code(), sme::error::Code::ENGINE_FUNCTION_INDEX_OUT_OF_RANGE);
}

// Вызов неизвестной функции даёт 0 и ошибкой не считается. Опечатку в имени видно по логу.
TEST(Engine, UnknownFunctionCallIsLogged)
{
    struct Logger : sme::log::ILogging {
        std::vector<std::pair<sme::log::Level, std::string>> messages;
        sme::Engine* strict = nullptr; // в этом движке предупреждение останавливает скрипт
        void Message(sme::log::Level level, const std::string& text) override {
            messages.emplace_back(level, text);
            if (strict) strict->RuntimeError(sme::error::Code::ENGINE_UNKNOWN_FUNCTION, text);
        }
    };
    const auto logger = std::make_shared<Logger>();
    sme::Engine engine;
    engine.SetLog(logger);
    engine.SetFileSystem(std::make_shared<MemoryFileSystem>(std::unordered_map<std::string, std::string>{
        {"main.gs", "#include \"inc.gs\"\nfunc main() { g = 5; return greet(); }\nfunc known() { return late() + int(\"42\"); }"},
        {"inc.gs", "int g;\nfunc greet() {\n  g = prnitln(\"hello\");\n  return g + 7;\n}\n"}}));
    ASSERT_FALSE(engine.Load("main.gs"));
    EXPECT_EQ(callValue(engine, "main").ToInteger(), 7);
    ASSERT_EQ(logger->messages.size(), 1u);
    EXPECT_EQ(logger->messages[0].first, sme::log::Level::Warning);
    EXPECT_EQ(logger->messages[0].second, "inc.gs:3: unknown function 'prnitln', the result is 0");

    // Функция, которую зарегистрировали после загрузки, известна.
    engine.RegisterFn("late", [](sme::Engine&, sme::Arguments) { return sme::Value::Integer(1); });
    EXPECT_EQ(callValue(engine, "known").ToInteger(), 43);
    EXPECT_EQ(logger->messages.size(), 1u);

    logger->strict = &engine;
    const auto stopped = engine.Call("main");
    ASSERT_TRUE(stopped.error);
    EXPECT_EQ(place(stopped.error), "inc.gs:3");
    EXPECT_EQ(globalInt(engine, "g"), 5);
}

// Чтение переменной, которой нигде нет, даёт null. Предупреждение одно на место в коде, при загрузке.
TEST(Engine, UnknownVariableIsLoggedOnLoad)
{
    struct Logger : sme::log::ILogging {
        std::vector<std::pair<sme::log::Level, std::string>> messages;
        void Message(sme::log::Level level, const std::string& text) override { messages.emplace_back(level, text); }
    };
    const auto logger = std::make_shared<Logger>();
    sme::Engine engine;
    engine.SetLog(logger);
    engine.SetConstant("SPEED", sme::Value::Integer(2));
    engine.SetFileSystem(std::make_shared<MemoryFileSystem>(std::unordered_map<std::string, std::string>{
        {"main.gs", "#include \"inc.gs\"\nfunc main() { for i = 1 .. 3 { r = list(i); } return r; }"},
        {"inc.gs", "#def LIMIT 5\nint g;\nfunc list(count) {\n  if (?typo) return 0;\n  sum = count + LIMIT + SPEED + g;\n  return [sum, coutn];\n}\n"}}));
    ASSERT_FALSE(engine.Load("main.gs"));
    ASSERT_EQ(logger->messages.size(), 1u);
    EXPECT_EQ(logger->messages[0].first, sme::log::Level::Warning);
    EXPECT_EQ(logger->messages[0].second, "inc.gs:6: unknown variable 'coutn', its value is null");
    EXPECT_EQ(callValue(engine, "main").CastString(), "[10, null]");
    EXPECT_EQ(logger->messages.size(), 1u);
}

TEST(Stop, PausedCallsResumeFromTheLast)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        func first() { stop; stop; return 1; }
        func second() { stop; return 2; }
    )"));
    ASSERT_FALSE(engine.Call("first").error);
    ASSERT_FALSE(engine.Call("second").error);
    EXPECT_EQ(engine.Resume().ToInteger(), 2);
    EXPECT_TRUE(engine.IsStopped());
    ASSERT_FALSE(engine.Resume().error);
    EXPECT_TRUE(engine.IsStopped());
    EXPECT_EQ(engine.Resume().ToInteger(), 1);
    EXPECT_FALSE(engine.IsStopped());
}

TEST(Stop, CancelDropsPausedCall)
{
    const int alive = TStruct::alive;
    sme::Engine engine;
    engine.RegisterFactory("Item", [](sme::Engine&, std::span<const sme::Value>) { return std::make_shared<TStruct>(); });
    ASSERT_FALSE(engine.LoadSource(R"(
        int g;
        func main() { item = newobj<Item>(); t = [item]; g = 5; stop; g = 6; return 1; }
        func get() { return g; }
    )"));
    EXPECT_FALSE(engine.Cancel()); // отменять ещё нечего

    ASSERT_FALSE(engine.Call("main").error);
    ASSERT_TRUE(engine.IsStopped());
    EXPECT_EQ(TStruct::alive, alive + 1);
    EXPECT_TRUE(engine.Cancel());
    EXPECT_FALSE(engine.IsStopped());
    EXPECT_FALSE(engine.Cancel());
    EXPECT_EQ(TStruct::alive, alive);                    // локальные переменные освобождены
    EXPECT_EQ(callValue(engine, "get").ToInteger(), 5);  // глобальные остались, код после stop не выполнялся

    ASSERT_FALSE(engine.Call("main").error);
    ASSERT_TRUE(engine.Cancel());
    ASSERT_FALSE(engine.LoadSource("func main() { return 3; }"));
    EXPECT_EQ(callValue(engine, "main").ToInteger(), 3);
}

TEST(Stop, CancelStartsFromTheLast)
{
    sme::Engine engine;
    engine.RegisterFn("cancel", [](sme::Engine& self, sme::Arguments) { return sme::Value::Integer(self.Cancel() ? 1 : 0); });
    ASSERT_FALSE(engine.LoadSource(R"(
        func first() { stop; return 1; }
        func second() { stop; return 2; }
        func running() { return 10 + cancel(); }
    )"));
    ASSERT_FALSE(engine.Call("first").error);
    ASSERT_FALSE(engine.Call("second").error);
    EXPECT_EQ(callValue(engine, "running").ToInteger(), 10); // пока скрипт выполняется, вызовы под ним не отменить
    EXPECT_TRUE(engine.Cancel());
    EXPECT_TRUE(engine.IsStopped());
    EXPECT_EQ(engine.Resume().ToInteger(), 1);
    EXPECT_FALSE(engine.IsStopped());

    ASSERT_FALSE(engine.Call("first").error);
    ASSERT_FALSE(engine.Call("second").error);
    int cancelled = 0;
    while (engine.Cancel()) ++cancelled;
    EXPECT_EQ(cancelled, 2);
    EXPECT_FALSE(engine.IsStopped());
}

// При отмене разрушаются объекты хоста, и их деструкторы могут снова обратиться к движку.
TEST(Stop, HostDestructorMayUseEngineDuringCancel)
{
    class UsesEngine : public Holder {
    public:
        UsesEngine(sme::Engine& engine, std::string& log) : _engine(engine), _log(log) {}
        ~UsesEngine() override
        {
            _log += callValue(_engine, "seven").CastString();
            _engine.RuntimeError(sme::error::Code::VM_EXECUTION_FAILURE, "destroyed");
        }

    private:
        sme::Engine& _engine;
        std::string& _log;
    };
    std::string log;
    sme::Engine engine;
    engine.RegisterFactory("Item", [&log](sme::Engine& owner, std::span<const sme::Value>) {
        return std::make_shared<UsesEngine>(owner, log);
    });
    ASSERT_FALSE(engine.LoadSource(R"(
        func below() { stop; return 5; }
        func above() { item = newobj<Item>(); stop; return 6; }
        func seven() { return 7; }
    )"));
    ASSERT_FALSE(engine.Call("below").error);
    ASSERT_FALSE(engine.Call("above").error);
    EXPECT_TRUE(engine.Cancel());
    EXPECT_EQ(log, "7");

    // Ошибка из деструктора относится к отменённому вызову, а не к тому, что ждёт под ним.
    const auto resumed = engine.Resume();
    ASSERT_FALSE(resumed.error) << resumed.error->Message();
    EXPECT_EQ(resumed.ToInteger(), 5);
}

TEST(RuntimeError, NothingRunsAfterError)
{
    sme::Engine engine;
    engine.SetGlobal("t", sme::Value::Table({sme::Value::Integer(0)}));
    ASSERT_FALSE(engine.LoadSource(R"(
        int g;
        func write_global() { x = 1 / 0; g = 7; return 1; }
        func write_table() { x = 1 / 0; t[0] = 7; return 1; }
        func overflow() { g = 2147483647; g = g + 1; return 1; }
    )"));

    ASSERT_TRUE(engine.Call("write_global").error);
    EXPECT_EQ(globalInt(engine, "g"), 0);
    ASSERT_TRUE(engine.Call("write_table").error);
    EXPECT_EQ(engine.GlobalAt(*engine.FindGlobal("t")).CastString(), "[0]");
    auto overflow = engine.Call("overflow");
    ASSERT_TRUE(overflow.error);
    EXPECT_EQ(overflow.error->Code(), sme::error::Code::VM_INTEGER_OVERFLOW);
    EXPECT_EQ(globalInt(engine, "g"), 2147483647);
}

// Ошибку возвращает сама инструкция, общей проверки в цикле машины нет. Поэтому здесь есть случай
// на каждую: арифметика с двумя переменными и с числом, унарные операции, каст.
TEST(RuntimeError, FailingInstructionStopsAtOnce)
{
    using sme::error::Code;
    const std::pair<std::string, Code> cases[] = {
        {"a = 1; b = 0; x = a / b;", Code::VM_DIVISION_BY_ZERO},
        {"a = 2147483647; b = 1; x = a + b;", Code::VM_INTEGER_OVERFLOW},
        {"a = \"a\"; b = 2; x = a * b;", Code::VM_OPERATOR_EXPECTS_NUMBERS},
        {"a = \"a\"; b = 2; x = a < b;", Code::VM_COMPARISON_EXPECTS_NUMBERS},
        {"a = 1; x = a / 0;", Code::VM_DIVISION_BY_ZERO},
        {"a = \"a\"; x = a * 2;", Code::VM_OPERATOR_EXPECTS_NUMBERS},
        {"a = \"a\"; x = -a;", Code::VM_NEGATION_EXPECTS_NUMBER},
        {"a = 1.5; x = ~a;", Code::VM_BITWISE_NOT_EXPECTS_INT},
        {"a = 5; x = (str \"%s\")a;", Code::VM_UNSUPPORTED_CAST_FORMAT},
        {"a = 3000000000.0; x = (int)a;", Code::VM_INTEGER_OVERFLOW},
    };
    for (const auto& [body, code] : cases) {
        SCOPED_TRACE(body);
        sme::Engine engine;
        ASSERT_FALSE(engine.LoadSource("int g;\nfunc main() { " + body + " g = 7; return 1; }"));
        auto result = engine.Call("main");
        ASSERT_TRUE(result.error);
        EXPECT_EQ(result.error->Code(), code);
        EXPECT_EQ(globalInt(engine, "g"), 0);
    }
}

// Из деструктора объекта хоста сообщать об ошибке нельзя: в Debug это ловит ассерт.
// В Release ошибка всё равно не теряется, её вернёт return или stop.
TEST(RuntimeError, HostDestructorErrorIsNotLost)
{
    class FailsWhenDestroyed : public Holder {
    public:
        explicit FailsWhenDestroyed(sme::Engine& engine) : _engine(engine) {}
        ~FailsWhenDestroyed() override
        {
            _engine.RuntimeError(sme::error::Code::VM_EXECUTION_FAILURE, "destroyed");
        }

    private:
        sme::Engine& _engine;
    };
    for (const std::string ending : {"return 1;", "stop; return 1;"}) {
        SCOPED_TRACE(ending);
        sme::Engine engine;
        engine.RegisterFactory("Item", [](sme::Engine& owner, std::span<const sme::Value>) {
            return std::make_shared<FailsWhenDestroyed>(owner);
        });
        ASSERT_FALSE(engine.LoadSource("func main() { a = newobj<Item>(); a = 1; " + ending + " }"));
#if SME_TEST_ASSERTS_ENABLED
        EXPECT_DEATH((void)engine.Call("main"), "raised in a host destructor");
#else
        auto result = engine.Call("main");
        ASSERT_TRUE(result.error);
        EXPECT_EQ(result.error->Message(), "destroyed");
        EXPECT_FALSE(engine.IsStopped());
#endif
    }
}

// Локал читается прямо из регистра, поэтому следующий операнд не должен успеть его изменить.
TEST(EvaluationOrder, OperandIsReadBeforeNextChangesIt)
{
    EXPECT_EQ(evaluate("i = 1; x = i + i++; return x;"), "2");
    EXPECT_EQ(evaluate("i = 1; return i + i++;"), "2");
    EXPECT_EQ(evaluate("i = 1; return i + (i = 5) + i;"), "11");
    EXPECT_EQ(evaluate("i = 0; return i || i++;"), "0");
    EXPECT_EQ(evaluate("i = 0; x = i or i++; return x;"), "0");
    EXPECT_EQ(evaluate("i = 1; if (i == i++) return 1; return 0;"), "1");
    EXPECT_EQ(evaluate("i = 1; return [i, i++, i];"), "[1, 1, 2]");
    EXPECT_EQ(evaluate("t = [1, 2]; return t[t = 0];"), "1");
    EXPECT_EQ(evaluate(R"(s = "a"; return s + (s[[0]] = 'b') + s;)"), "a98b");
    EXPECT_EQ(sourceText(R"(
        func pair(a, b) { return [a, b]; }
        func main() { i = 1; return pair(i, i++); }
    )"), "[1, 1]");
}

TEST(EvaluationOrder, CompoundAssignmentKeepsItsTarget)
{
    EXPECT_EQ(evaluate("x = 1; x += x++; return x;"), "2");
    EXPECT_EQ(evaluate("t = [10, 20]; i = 0; t[i] += i++; return t;"), "[10, 20]");
    EXPECT_EQ(evaluate("t = [10, 20]; i = 0; t[i] += (i = 1) + 4; return t;"), "[15, 20]");
}

TEST(EvaluationOrder, CallCanChangeLocalOnlyThroughReference)
{
    const std::string inc = "func inc(p) { *p += 1; return 10; }\n";
    EXPECT_EQ(sourceText(inc + "func main() { x = 1; return x + inc(&x); }"), "11");
    EXPECT_EQ(sourceText(inc + "func main() { x = 1; x += inc(&x); return x; }"), "11");
    EXPECT_EQ(sourceText(inc + "func main() { x = 1; p = &x; return [x, inc(p), x]; }"), "[1, 10, 2]");
    EXPECT_EQ(sourceText(inc + "func main() { x = 1; p = &x; return x + (*p = 5); }"), "6");
}

TEST(EvaluationOrder, MethodObjectComesBeforeArguments)
{
    sme::Engine engine;
    std::string order;
    engine.RegisterFn("target", [&order](sme::Engine&, sme::Arguments) {
        order += 'a';
        return sme::Value(sme::Handle(std::make_shared<Holder>()));
    });
    engine.RegisterFn("argument", [&order](sme::Engine&, sme::Arguments) {
        order += 'b';
        return sme::Value::Integer(1);
    });
    ASSERT_FALSE(engine.LoadSource("func main() { target().run(argument()); }"));
    callValue(engine, "main");
    EXPECT_EQ(order, "ab");

    EXPECT_EQ(evaluate("t = [1]; old = t; t.push(t = [5, 6]); return [old, t];"), "[[1, [5, 6]], [5, 6]]");
}

// if (x) ++i; — это условие и оператор, а не (x)++.
TEST(Parser, StatementAfterConditionInParens)
{
    EXPECT_EQ(evaluate("x = 1; i = 10; if (x) ++i; return [x, i];"), "[1, 11]");
    EXPECT_EQ(evaluate("a = 1; i = 0; if (a > 0) ++i; return i;"), "1");
    EXPECT_EQ(evaluate("i = 5; if (0) ++i; else if (1) --i; return i;"), "4");
    EXPECT_EQ(evaluate("x = 0; p = &x; if (1) *p = 5; return x;"), "5");
    EXPECT_EQ(evaluate("x = 0; p = &x; if (1)\n*p += 5;\nreturn x;"), "5");
    EXPECT_EQ(evaluate("x = 5; p = &x; if (1) *p++; return x;"), "6");
    EXPECT_EQ(evaluate("x = 5; p = [&x]; k = [0]; if (1) *p[k[0]] = 7; return x;"), "7");
    EXPECT_EQ(evaluate("t = [0]; if (1) (t)[0] = 5; return t;"), "[5]");
    EXPECT_EQ(evaluate("s = \"ab\"; if (1) (s)[[0]] = 'X'; return s;"), "Xb");
    EXPECT_EQ(evaluate("t = [[1]]; p = &t; if (1) ++t[0][0]; if (1) { if (2) ++(*p)[0][0] } return t;"), "[[3]]");
    EXPECT_EQ(sourceText("int g;\nfunc main() { if (1) ++*var(0); a = 1\n*var(0) += 5; return [a, g]; }"), "[1, 6]");
    EXPECT_EQ(evaluate("i = 0; while (i < 3) ++i; return i;"), "3");
    EXPECT_EQ(evaluate("x = 3; while (x) --x; return x;"), "0");
    EXPECT_EQ(evaluate("x = 0; n = 2; for i = 0..(n) ++x; return [x, n];"), "[3, 2]");
}

// Условие можно писать и без скобок, поэтому после ')' оно имеет право продолжиться.
TEST(Parser, ConditionContinuesAfterParens)
{
    for (const char* condition : {
        "a > 4", "(a) - 1 > 3", "(a) & 1", "(a) * 2 > 9", "(a) * b++ > 9", "(a) && b == 2", "(a)\n&& (b)", "(t)[0] == 7",
        "(a) ? b : 0", "(int)\"5\" == a", "(int)(a) == 5", "(str)(a) == \"5\"", "((a) + 1) * 2 == 12", "(int)(9) == 9"}) {
        EXPECT_EQ(evaluate(std::string("a = 5; b = 2; t = [7]; if ") + condition + " { return 1; } return 0;"), "1") << condition;
    }
    EXPECT_EQ(evaluate("x = 5; while (x) - 1 > 0 { x -= 1; } return x;"), "1");
    EXPECT_EQ(evaluate("a = 5; b = 2; c = 0; if (a) * b c = 1; return c;"), "1");
    EXPECT_EQ(evaluate("n = 3; c = 0; while (n)-- { c += 1; } return [n, c];"), "[-1, 3]");
    EXPECT_EQ(evaluate("n = 3; c = 0; while (n)-- c += 1; return [n, c];"), "[-1, 3]");
    EXPECT_EQ(evaluate("n = 3; c = 0; while (n)--\nc += 1;\nreturn [n, c];"), "[-1, 3]");
    EXPECT_EQ(sourceText("func twice(x) { return x * 2; }\nfunc main() { if (twice)(4) == 8 { return 1; } return 0; }"), "1");
}

// *p++ меняет значение по ссылке, у остальных префиксных операторов x++ — обычный операнд.
TEST(Parser, PrefixOperators)
{
    EXPECT_EQ(evaluate("x = 5; y = ++x; z = --x; return [x, y, z];"), "[5, 6, 5]");
    EXPECT_EQ(evaluate("x = 5; y = -x++; z = (int)x++; return [x, y, z, !x--, ~x];"), "[7, -5, 6, 0, -7]");
    EXPECT_EQ(evaluate("x = 5; p = &x; y = *p++; return [x, y];"), "[6, 5]");
}

TEST(Parser, DereferenceOnNewLineIsStatement)
{
    EXPECT_EQ(evaluate("x = 0; p = &x; a = 2\n*p = 3\nreturn [a, x];"), "[2, 3]");
    EXPECT_EQ(evaluate("x = 0; p = [&x]; a = 2\n*p[0] += 3\nreturn [a, x];"), "[2, 3]");
    EXPECT_EQ(evaluate("b = 4; a = 2\n    * b\nreturn a;"), "8");
    EXPECT_EQ(evaluate("b = 4; a = 2\n    * b++\nreturn [a, b];"), "[8, 5]");
    EXPECT_EQ(evaluate("b = 4; a = (2\n    * (b = 5))\nreturn a;"), "10");
}

TEST(Parser, NestedBrackets)
{
    EXPECT_EQ(evaluate("t = [10, 20, 30]; idx = [2]; return t[idx[0]];"), "30");
    EXPECT_EQ(evaluate("t = [1, 2, 0]; return t[t[t[2]]];"), "2");
    EXPECT_EQ(evaluate("t = [10, 20]; idx = [1]; t[idx[0]] = 5; return t;"), "[10, 5]");
    EXPECT_EQ(evaluate("return [[1, 2], [3, 4]];"), "[[1, 2], [3, 4]]");
    EXPECT_EQ(evaluate("return [[], [[]], [[[1]]]];"), "[[], [[]], [[[1]]]]");
    EXPECT_EQ(evaluate("return [\n[1,\n2],\n[3]\n];"), "[[1, 2], [3]]");
    // [[ ]] после строки остаётся байтом строки.
    EXPECT_EQ(evaluate(R"(s = "abc"; t = [1, 0]; return [s[[2]], s[[t[0]]], s[[t[t[0]]]], t[s[[0]] - 97]];)"),
        "[99, 98, 97, 1]");
}

TEST(Parser, TypeWordInParensIsNotAlwaysCast)
{
    EXPECT_EQ(evaluate(R"(x = 1.5; if (str(x) == "1.5") return 1; return 0;)"), "1");
    EXPECT_EQ(evaluate(R"(return (int("5") + 1) * 2;)"), "12");
    EXPECT_EQ(sourceText("func sum(a, b) { return a + b; }\nfunc main() { return sum(1,\n(int)\"5\"); }"), "6");
    EXPECT_EQ(evaluate(R"(return (str "%d" 5);)"), "error: expected ')' in script, got integer");
}

TEST(Parser, DeclarationWordsAreUsualNames)
{
    EXPECT_EQ(evaluate("ref = 2; ptr = 3; tab = [1]; tab[0] = 5; return [ref, ptr, tab];"), "[2, 3, [5]]");
    EXPECT_EQ(evaluate("tab t; ref r; ptr p; t.push(1); return [t, r == null, p == NULL];"), "[[1], 1, 1]");
}

// После &x строка лежит в разделяемом буфере. Копии не должны делить его с оригиналом.
TEST(StringIndexing, CopyDoesNotShareReferencedString)
{
    const std::string referenced = R"(x = "abc"; p = &x; )";
    EXPECT_EQ(evaluate(referenced + "y = x; y[[0]] = 'Z'; return [x, y];"), "[abc, Zbc]");
    EXPECT_EQ(evaluate(referenced + "y = *p; y[[0]] = 'Z'; return [x, y];"), "[abc, Zbc]");
    EXPECT_EQ(evaluate(referenced + "y = (str)x; y[[0]] = 'Z'; return [x, y];"), "[abc, Zbc]");
    EXPECT_EQ(evaluate(referenced + "t = [x]; x[[0]] = 'Z'; return [x, t];"), "[Zbc, [abc]]");
    EXPECT_EQ(evaluate(referenced + "t = [0]; t[0] = x; x[[0]] = 'Z'; return [x, t];"), "[Zbc, [abc]]");
    EXPECT_EQ(evaluate(referenced + "y = 0; q = &y; *q = x; x[[0]] = 'Z'; return [x, y];"), "[Zbc, abc]");
    EXPECT_EQ(sourceText(R"(
        var g;
        func change(s) { s[[0]] = 'Z'; }
        func main() { x = "abc"; p = &x; g = x; change(x); g[[1]] = 'Y'; return [x, g]; }
    )"), "[abc, aYc]");

    sme::Engine engine;
    auto holder = std::make_shared<Holder>();
    engine.Bind("obj", holder);
    ASSERT_FALSE(engine.LoadSource(R"(func main() { x = "old"; p = &x; obj.text = x; x[[0]] = 'Z'; return x; })"));
    EXPECT_EQ(callValue(engine, "main").CastString(), "Zld");
    EXPECT_EQ(holder->stored.CastString(), "old");
}

TEST(StringIndexing, WriteReachesOriginalString)
{
    EXPECT_EQ(evaluate(R"(x = "abc"; p = &x; (*p)[[0]] = 'X'; return x;)"), "Xbc");
    EXPECT_EQ(evaluate(R"(t = ["abc"]; t[0][[0]] = 'X'; t[0][[1]]++; t[0][[2]] += 2; return t;)"), "[Xce]");
    EXPECT_EQ(evaluate(R"(t = [["abc"]]; t[0][0][[1]] = 'X'; return t;)"), "[[aXc]]");
    EXPECT_EQ(evaluate(R"(t = ["ab", "cd"]; i = 0; t[i][[i++]] = 'X'; return t;)"), "[Xb, cd]");
    EXPECT_EQ(sourceText(R"(
        str g;
        func last() { g[[2]] = 'Z'; return 1; }
        func main() {
            g = "abc";
            g[[0]] = 'X';
            g[[1]] += last();
            ++g[[1]];
            return g;
        }
    )"), "XdZ");

    sme::Engine engine;
    auto holder = std::make_shared<Holder>();
    engine.Bind("obj", holder);
    ASSERT_FALSE(engine.LoadSource("func main() { obj.text[[0]] = 'X'; obj.text[[1]]++; }"));
    callValue(engine, "main");
    EXPECT_EQ(holder->stored.CastString(), "Xcc");
}

TEST(StringIndexing, HostConstantCannotBeChanged)
{
    sme::Engine engine;
    engine.RegisterString("NAME", "abc");
    const auto error = engine.LoadSource("func main() { NAME[[0]] = 'X'; }");
    ASSERT_TRUE(error);
    EXPECT_EQ(error->Code(), sme::error::Code::COMPILATION_INVALID_ASSIGNMENT_TARGET);
}

TEST(MathLibrary, FractionsKeepTheirSign)
{
    EXPECT_EQ(evaluate("return [abs(-3.5), gs_abs(-3.5), abs(2.5), abs(-3)];"), "[3.5, 3.5, 2.5, 3]");
    EXPECT_EQ(evaluate("return [gs_sgn(0.5), gs_sgn(-0.5), gs_sgn(0.0), gs_sgn(-7)];"), "[1, -1, 0, -1]");
}

TEST(Variables, TypedLocalStartsWithDefaultValue)
{
    EXPECT_EQ(evaluate("int n; n += 1; return n;"), "1");
    EXPECT_EQ(evaluate("float f; f += 0.5; return f;"), "0.5");
    EXPECT_EQ(evaluate(R"(str s; s += "abc"; return s;)"), "abc");
    EXPECT_EQ(evaluate("int a, b = 2, c; return [a, b, c];"), "[0, 2, 0]");
    EXPECT_EQ(evaluate("var v; return ?v;"), "0");
    EXPECT_EQ(sourceText(R"(
        func fill() { tab t; int n; n += 1; t.push(n); return t; }
        func main() { return [fill(), fill()]; }
    )"), "[[1], [1]]");
}

// Блок не создаёт область видимости, поэтому объявление в цикле переменную не обнуляет.
TEST(Variables, TypedLocalInLoopKeepsValue)
{
    EXPECT_EQ(evaluate("for i = 1..3 { int total; total += i; } return total;"), "6");
}

// Присваивание null не меняет переменную. Для глобальной это делает своя инструкция, не та, что для локальной.
TEST(Variables, NullDoesNotOverwriteGlobal)
{
    sme::Engine engine;
    ASSERT_FALSE(engine.LoadSource(R"(
        int number;
        str text;
        func nothing() { return; }
        func main() {
            number = 5; number = nothing();
            text = "abc"; text = nothing();
            return 1;
        }
    )"));
    ASSERT_FALSE(engine.Call("main").error);
    EXPECT_EQ(globalInt(engine, "number"), 5);
    EXPECT_EQ(engine.GlobalAt(*engine.FindGlobal("text")).ToString(), "abc");
}

TEST(Looping, NullLimitIsError)
{
    auto result = runSource(R"(
        func nothing() { return; }
        func main() {
            count = 0;
            unused = [10, 10, 10, 10];
            for i = 1..nothing() count += 1;
            return count;
        }
    )");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_COMPARISON_EXPECTS_NUMBERS);
}

TEST(Preprocessor, MacroIsNotExpandedInQuotes)
{
    EXPECT_EQ(sourceText("#def A 5\nfunc main() { return ['A', A]; }"), "[65, 5]");
    EXPECT_EQ(sourceText("#def room 5\nfunc main() { return `room` + room; }"), "room5");
    EXPECT_EQ(sourceText("#def A 5\nfunc main() { return ['\\'', '\"', A]; }"), "[39, 34, 5]");
}

TEST(Preprocessor, MacroValueDoesNotStickToNeighbours)
{
    EXPECT_EQ(sourceText("#def N -1\nfunc main() { x = 5; return [x-N, -N]; }"), "[6, 1]");
}

TEST(Preprocessor, NestedConditions)
{
    // B не определён: пропускается только #abort, а не остаток файла.
    EXPECT_EQ(sourceText("#def A 1\n#ifdef A\n#ifdef B\n#abort\nfunc main() { return 1; }"), "1");
    EXPECT_EQ(sourceText("#def A 1\n#ifdef A\n\n#ifndef B\n#def C 7\nfunc main() { return C; }"), "7");
    EXPECT_EQ(sourceText("#ifdef A\n#ifndef B\n#def C 7\n#ifndef C\n#def C 8\nfunc main() { return C; }"), "8");
}

TEST(Preprocessor, DirectivesDoNotShiftLineNumbers)
{
    auto divided = runSource("#def A 1\n#def B 2\n#def C 3\nfunc main() {\n  x = 1;\n  return 1 / 0;\n}\n");
    ASSERT_TRUE(divided.error);
    EXPECT_EQ(divided.error->Location().line, 6);

    auto skipped = runSource("#ifdef A\n\n#ifdef B\nint skipped;\n#ifndef A\nint used;\nfunc main() {\n  return ;;\n  x = ;\n}\n");
    ASSERT_TRUE(skipped.error);
    EXPECT_EQ(skipped.error->Code(), sme::error::Code::PARSE_EXPECTED_EXPRESSION);
    EXPECT_EQ(skipped.error->Location().line, 9);
}

TEST(Preprocessor, DirectivesAllowTabsAndWindowsLineEnds)
{
    EXPECT_EQ(sourceText("\t#def A\t5\t\r\n#ifdef\tA\r\n \t#def B 2 \r\n#ifndef\tA\t\r\n#def B 3\r\nfunc main() { return A + B; }\r\n"), "7");
    const auto glued = runSource("#defined A 5\nfunc main() { return A; }"); // это не #def
    ASSERT_TRUE(glued.error);
    EXPECT_EQ(glued.error->Code(), sme::error::Code::PREPROCESSING_UNKNOWN_DIRECTIVE);
}

TEST(Preprocessor, ByteOrderMarkBeforeDirective)
{
    EXPECT_EQ(sourceText("\xEF\xBB\xBF#def A 5\nfunc main() { return A; }"), "5");
}

TEST(Preprocessor, IncludeLooksNextToCurrentFileFirst)
{
    const std::string main = "#include \"part.gs\"\nfunc main() { return part(); }";
    EXPECT_EQ(runFiles({{"game/main.gs", main},
        {"game/part.gs", "func part() { return 1; }"}, {"part.gs", "func part() { return 2; }"}}, "game/main.gs"), "1");
    // Файла рядом нет: остаётся путь как есть, от рабочего каталога.
    EXPECT_EQ(runFiles({{"game/main.gs", main}, {"part.gs", "func part() { return 2; }"}}, "game/main.gs"), "2");
    // Из вложенного файла: сначала его каталог, потом каталог главного.
    EXPECT_EQ(runFiles({{"game/main.gs", "#include \"ui/menu.gs\"\nfunc main() { return part(); }"},
        {"game/ui/menu.gs", "#include \"part.gs\""},
        {"game/part.gs", "func part() { return 3; }"}, {"part.gs", "func part() { return 2; }"}}, "game/main.gs"), "3");
}

TEST(ErrorLocation, RuntimeErrorNamesIncludedFile)
{
    const auto error = failFiles({
        {"main.gs", "#include \"inc.gs\"\n\nfunc main() {\n  return half(0);\n}\n"},
        {"inc.gs", "\nfunc half(x) {\n  y = 1;\n  return y / x;\n}\n"}});
    EXPECT_EQ(place(error), "inc.gs:4");
    EXPECT_EQ(stackText(error), "main.gs:4 main, inc.gs:4 half");
    ASSERT_TRUE(error);
    EXPECT_TRUE(error->Location().instruction);
}

TEST(ErrorLocation, LoadErrorNamesIncludedFile)
{
    struct Case { const char* included; const char* place; const char* message; };
    for (const Case& item : {
        Case{"func a() {\n\n  x = \"abc;\n}\n", "inc.gs:3", "unterminated string in inc.gs"},
        Case{"func a() {\n  x = ;\n}\n", "inc.gs:2", "expected expression in inc.gs, got ';'"},
        Case{"\nfunc a() {\n  break;\n}\n", "inc.gs:3", "break outside of a loop"},
        Case{"\n\n#def A 99999999999\n", "inc.gs:3", "invalid define 'A': integer literal out of range in inc.gs"},
        // Вторая main стоит в главном файле.
        Case{"\nfunc main() { }\n", "main.gs:3", "duplicate function 'main'"}}) {
        const auto error = failFiles({{"main.gs", "#include \"inc.gs\"\n\nfunc main() { }\n"}, {"inc.gs", item.included}});
        ASSERT_TRUE(error) << item.included;
        EXPECT_EQ(place(error), item.place) << item.included;
        EXPECT_EQ(error->Message(), item.message);
    }
}

// После #include строки снова считаются в том файле, где он стоит.
TEST(ErrorLocation, EveryFileCountsItsOwnLines)
{
    const std::unordered_map<std::string, std::string> files{
        {"main.gs",
            "#include \"empty.gs\"\n"
            "#include \"tail.gs\"\n"
            "#include \"twice.gs\"\n"
            "#include \"twice.gs\"\n"
            "#ifdef NO\n"
            "#include \"skipped.gs\"\n"
            "#ifndef NO\n"
            "\n"
            "#include \"outer.gs\"\n"
            "func last() {\n"
            "  return 1 / 0;\n"
            "}\n"},
        {"empty.gs", ""},
        {"tail.gs", "\nfunc tail() { return 1 / 0; }"}, // в конце нет перевода строки
        {"twice.gs", "func twice() {\n  return 1 / 0;\n}\n"},
        {"skipped.gs", "\n\n\n"},
        {"outer.gs", "#include \"inner.gs\"\n\nfunc outer() { return 1 / 0; }\n"},
        {"inner.gs", "\n\n\nfunc inner() { return 1 / 0; }\n"}};
    EXPECT_EQ(place(failFiles(files, "tail")), "tail.gs:2");
    EXPECT_EQ(place(failFiles(files, "twice")), "twice.gs:2");
    EXPECT_EQ(place(failFiles(files, "inner")), "inner.gs:4");
    EXPECT_EQ(place(failFiles(files, "outer")), "outer.gs:3");
    EXPECT_EQ(place(failFiles(files, "last")), "main.gs:11");
    // Такой функции нет, поэтому и строки нет: остаётся имя главного файла.
    EXPECT_EQ(place(failFiles(files, "nothing")), "main.gs:0");
}

TEST(ErrorLocation, UnfinishedTextEndsInTheRightFile)
{
    const auto open = failFiles({{"main.gs", "func main() {\n#include \"inc.gs\"\n"}, {"inc.gs", "x = 1;\n"}});
    EXPECT_EQ(place(open), "main.gs:3");

    // #abort обрывает весь текст, поэтому он кончается во включённом файле.
    const auto aborted = failFiles({{"main.gs", "#include \"inc.gs\"\nfunc main() { }\n"},
        {"inc.gs", "func a() {\n  x = 1;\n#abort\n}\n"}});
    EXPECT_EQ(place(aborted), "inc.gs:4");
}

TEST(ErrorLocation, LinesBeyond65535)
{
    const std::string far(70000, '\n');
    for (const char* body : {"return 1 / 0;", "break;", "x = ;", "x = @;"}) {
        const auto result = runSource(far + "func main() {\n  " + body + "\n}\n");
        ASSERT_TRUE(result.error) << body;
        EXPECT_EQ(result.error->Location().line, 70002) << body;
    }
    const auto error = failFiles({{"main.gs", "#include \"long.gs\"\nfunc main() { return far(); }\n"},
        {"long.gs", far + "func far() { return 1 / 0; }\n"}});
    EXPECT_EQ(stackText(error), "main.gs:2 main, long.gs:70001 far");
}

// Кадр, на котором кончился предел, ещё ничего не выполнил: у него строка первой инструкции.
TEST(ErrorLocation, RecursionLimitHasLine)
{
    const auto result = runSource("func main() {\n  x = 1;\n  return main();\n}\n");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_RECURSION_DEPTH_EXCEEDED);
    EXPECT_EQ(result.error->Location().line, 2);
    ASSERT_FALSE(result.error->Stack().empty());
    EXPECT_EQ(result.error->Stack().front().line, 3);
}

TEST(Registration, SuccessReturnsNoError)
{
    sme::Engine engine;
    EXPECT_FALSE(engine.RegisterFn("three", [](sme::Engine&, sme::Arguments) { return sme::Value::Integer(3); }));
    EXPECT_FALSE(engine.RegisterFactory("Item", makeTStruct));
    EXPECT_FALSE(engine.SetConstant("RATIO", sme::Value::Float(0.5f)));
    EXPECT_FALSE(engine.RegisterString("NAME", "abc"));
    EXPECT_FALSE(engine.SetGlobal("level", sme::Value::Integer(1)));
    EXPECT_FALSE(engine.Bind("item", makeTStruct(engine, {})));
    // Константа и глобал с тем же именем — не ошибка: новое значение заменяет прежнее.
    EXPECT_FALSE(engine.RegisterInteger("SIZE", 1));
    EXPECT_FALSE(engine.RegisterInteger("SIZE", 5));
    EXPECT_FALSE(engine.SetGlobal("level", sme::Value::Integer(2)));
    ASSERT_FALSE(engine.LoadSource("func main() { return [three(), RATIO, NAME, SIZE, level]; }"));
    EXPECT_EQ(callValue(engine, "main").CastString(), "[3, 0.5, abc, 5, 2]");
    EXPECT_FALSE(engine.SetGlobal("level", sme::Value::Integer(4)));
    EXPECT_EQ(callValue(engine, "main").CastString(), "[3, 0.5, abc, 5, 4]");
}

TEST(Registration, MistakeIsReturnedAndChangesNothing)
{
    using sme::error::Code;
    sme::Engine engine;
    const auto object = makeTStruct(engine, {});
    const auto returning = [](int number) {
        return [number](sme::Engine&, sme::Arguments) { return sme::Value::Integer(number); };
    };
    ASSERT_FALSE(engine.RegisterFn("f", returning(1)));
    ASSERT_FALSE(engine.RegisterInteger("SIZE", 5));
    ASSERT_FALSE(engine.SetGlobal("level", sme::Value::Integer(7)));

    expectMisuse([&] { return engine.RegisterFn("g", {}); }, Code::ENGINE_NATIVE_EMPTY, "native 'g' is empty");
    expectMisuse([&] { return engine.RegisterFn("f", returning(2)); },
        Code::ENGINE_NATIVE_ALREADY_REGISTERED, "native 'f' is already registered");
    expectMisuse([&] { return engine.RegisterFactory("Item", {}); }, Code::ENGINE_FACTORY_EMPTY, "factory 'Item' is empty");
    expectMisuse([&] { return engine.Bind("item", nullptr); }, Code::ENGINE_BIND_EXPECTS_OBJECT, "bind expects an object");
    expectMisuse([&] { return engine.Bind("SIZE", object); },
        Code::ENGINE_GLOBAL_CONFLICTS_WITH_CONSTANT, "global 'SIZE' conflicts with a constant");
    expectMisuse([&] { return engine.SetGlobal("SIZE", sme::Value::Integer(1)); },
        Code::ENGINE_GLOBAL_CONFLICTS_WITH_CONSTANT, "global 'SIZE' conflicts with a constant");
    expectMisuse([&] { return engine.SetConstant("level", sme::Value::Integer(1)); },
        Code::ENGINE_CONSTANT_CONFLICTS_WITH_GLOBAL, "constant 'level' conflicts with a global");
    expectMisuse([&] { return engine.SetConstant("LIST", sme::Value::Table({})); },
        Code::ENGINE_CONSTANT_NOT_SCALAR, "constant 'LIST' must be a scalar value");

    ASSERT_FALSE(engine.LoadSource("func main() { return [f(), SIZE, level, g(), LIST]; }"));
    expectMisuse([&] { return engine.Bind("main", object); },
        Code::ENGINE_GLOBAL_SHADOWS_FUNCTION, "global 'main' shadows function 'main'");
    expectMisuse([&] { return engine.SetGlobal("main", sme::Value::Integer(1)); },
        Code::ENGINE_GLOBAL_SHADOWS_FUNCTION, "global 'main' shadows function 'main'");
    expectMisuse([&] { return engine.RegisterInteger("SIZE", 6); },
        Code::ENGINE_CONSTANT_AFTER_LOAD, "constants must be registered before loading scripts");
    expectMisuse([&] { return engine.RegisterString("LATE", "x"); },
        Code::ENGINE_CONSTANT_AFTER_LOAD, "constants must be registered before loading scripts");
    EXPECT_EQ(callValue(engine, "main").CastString(), "[1, 5, 7, 0, null]");
}

TEST(DefaultLibrary, LenRejectsOtherTypes)
{
    EXPECT_EQ(evaluate(R"(return [len("abc"), len([1, 2])];)"), "[3, 2]");
    for (const char* argument : {"5", "1.5", "null"}) {
        auto result = runSource(std::string("func main() { return len(") + argument + "); }");
        ASSERT_TRUE(result.error) << argument;
        EXPECT_EQ(result.error->Code(), sme::error::Code::FUNCTION_ARGUMENTS) << argument;
    }
}

TEST(DefaultLibrary, StrexplodeAcceptsStringDelimiter)
{
    EXPECT_EQ(evaluate(R"(return strexplode("a,b,c", ",");)"), "[a, b, c]");
    EXPECT_EQ(evaluate(R"(return strexplode("a,b,c", ',');)"), "[a, b, c]");
    EXPECT_EQ(evaluate(R"(return strexplode("a::b:c::", "::");)"), "[a, b:c, ]");
    EXPECT_EQ(evaluate(R"(return strexplode("abc", "");)"), "[abc]");
}

// call выполняет функцию в новом вызове, но кадр с переменной под ним жив.
TEST(Reference, LocalIsReachableThroughCall)
{
    EXPECT_EQ(sourceText(R"(
        func inc(p) { *p += 1; }
        func main() { v = 1; call(&v, gs_fid("inc")); return v; }
    )"), "2");

    sme::Engine engine;
    installAll(engine);
    engine.RegisterFn("read", [](sme::Engine& engine, sme::Arguments args) { return engine.Follow(args[0]); });
    ASSERT_FALSE(engine.LoadSource(R"(
        func show(p) { return read(p); }
        func main() { v = 5; return call(&v, gs_fid("show")); }
        func make() { local = 1; return &local; }
        func dangling() { p = make(); return *p; }
    )"));
    EXPECT_EQ(callValue(engine, "main").ToInteger(), 5);
    auto dangling = engine.Call("dangling");
    ASSERT_TRUE(dangling.error);
    EXPECT_EQ(dangling.error->Code(), sme::error::Code::VM_DANGLING_REFERENCE);
}

TEST(Lexer, FloatLiterals)
{
    auto literal = [](const char* text) { return runSource(std::string("func main() { return ") + text + "; }"); };
    EXPECT_EQ(literal("0.1").ToFloat(), 0.1f);
    EXPECT_EQ(literal("1.").ToFloat(), 1.f);
    EXPECT_EQ(literal(".5e3").ToFloat(), 500.f);
    EXPECT_EQ(literal("3.4028235e38").ToFloat(), std::numeric_limits<float>::max());
    EXPECT_EQ(literal("1e-40").ToFloat(), 1e-40f);
    EXPECT_EQ(literal("0e-99").ToFloat(), 0.f);
    for (const char* text : {"1e39", "1e999", "1e-50"}) {
        auto result = literal(text);
        ASSERT_TRUE(result.error) << text;
        EXPECT_EQ(result.error->Code(), sme::error::Code::LEXING_NUMERIC_LITERAL_OUT_OF_RANGE) << text;
    }
}

namespace {

// Русская локаль для C и C++, какую приложение включает ради своего текста: 1 234,5. Потом возвращает прежнюю.
class RussianLocale {
public:
    RussianLocale() : _previousC(std::setlocale(LC_ALL, nullptr))
    {
        struct Comma : std::numpunct<char> {
            char do_decimal_point() const override { return ','; }
            char do_thousands_sep() const override { return ' '; }
            std::string do_grouping() const override { return "\3"; }
        };
        _previousCpp = std::locale::global(std::locale(std::locale::classic(), new Comma));
        for (const char* name : {"ru_RU.UTF-8", "ru_RU.utf8", "ru-RU.UTF-8", "de_DE.UTF-8", "de_DE.utf8"}) {
            if (std::setlocale(LC_ALL, name)) break;
        }
    }
    ~RussianLocale()
    {
        std::locale::global(_previousCpp);
        std::setlocale(LC_ALL, _previousC.c_str());
    }
    // Есть ли в системе подходящая локаль. Для C++ она своя, а для C берётся системная.
    static bool HasComma() { return std::string_view(std::localeconv()->decimal_point) == ","; }

private:
    std::string _previousC;
    std::locale _previousCpp;
};

}  // анонимное пространство имён

TEST(Lexer, FloatLiteralDoesNotDependOnLocale)
{
    const RussianLocale locale;
    const auto result = runSource("func main() { return 1.5; }");
    ASSERT_FALSE(result.error);
    EXPECT_EQ(result.ToFloat(), 1.5f);
}

TEST(Locale, NumbersKeepPoint)
{
    const std::pair<const char*, const char*> cases[] = {
        {"1.5", "1.5"}, {"[1.5, 1234567.0, 100000.0]", "[1.5, 1.23457e+06, 100000]"},
        {"(str)1.5", "1.500000"}, {"\"a\" + 1.5", "a1.5"}, {"(str)1234567", "1234567"},
        {"(str \"%e\")1234.5", "1.234500e+03"}, {"(str \"%6.1f|%%\")1.5", "   1.5|%"}, {"(str \"%#.0f\")5.0", "5."},
        // Запятые из самого формата остаются запятыми.
        {"(str \"x, %.1f, y\")2.5", "x, 2.5, y"}, {"(str \"%.0f, ok\")5.0", "5, ok"}, {"(str \"%%,%-5.1f,\")2.5", "%,2.5  ,"},
        {"(float)\"1.5\"", "1.5"}, {"(float)\"-1.5e2,7\"", "-150"}, {"(float)\"1,5\"", "1"}, {"(int \"%f\")\"7.9\"", "7"},
        {"(float \"a,%f\")\"a,1.5\"", "1.5"}, {"(float \"a.%3f\")\"a.1.55\"", "1.5"}, {"(float \"a,%f\")\"a.1.5\"", "0"}};
    for (const auto& [expression, expected] : cases) {
        EXPECT_EQ(evaluate(std::string("return ") + expression + ";"), expected) << expression;
    }

    const RussianLocale locale;
    if (!locale.HasComma()) GTEST_SKIP() << "в системе нет локали с запятой в дробных числах";
    for (const auto& [expression, expected] : cases) {
        EXPECT_EQ(evaluate(std::string("return ") + expression + ";"), expected) << expression;
    }
}

// В UTF-8 на macOS функции вроде std::toupper и std::isspace принимают байты русских букв за отдельные символы.
TEST(Locale, RussianTextIsNotDamaged)
{
    auto check = [] {
        EXPECT_EQ(evaluate("return strupr(\"привет, Рх, abc\");"), "привет, Рх, ABC");
        EXPECT_EQ(evaluate("return strlwr(\"ПРИВЕТ, Рх, ABC\");"), "ПРИВЕТ, Рх, abc");
        EXPECT_EQ(sourceText("#def ЦЕХ Р\n#def A страх\nfunc main() { Р = 7; страх = 8; return [ЦЕХ, A]; }"), "[7, 8]");
    };
    check();
    const RussianLocale locale;
    check();
}

// Читает готовый файл проекта и ничего не создаёт: временный файл параллельные запуски делили бы между собой.
TEST(FileSystem, ReadToEndKeepsPosition)
{
    auto file = sme::MakeStdFileSystem()->Open(std::string(MLN_TESTS_DIR) + "/CMakeLists.txt", sme::files::OpenMode::Read);
    ASSERT_TRUE(file);
    const auto size = file->Size();
    ASSERT_GT(size, 2);

    std::vector<std::byte> buffer(static_cast<size_t>(size) + 1); // на байт больше файла, чтобы чтение дошло до конца
    EXPECT_EQ(file->Read(buffer), static_cast<size_t>(size));
    EXPECT_EQ(file->Tell(), size);
    EXPECT_EQ(file->Size(), size);
    EXPECT_EQ(file->Read(buffer), 0u);
    ASSERT_TRUE(file->Seek(size - 2, sme::files::Seek::Set));
    EXPECT_EQ(file->Read(buffer), 2u);
}

TEST(FileSystem, DirectoryIsNotFile)
{
    EXPECT_FALSE(sme::MakeStdFileSystem()->Open(MLN_TESTS_DIR, sme::files::OpenMode::Read));

    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
    const auto error = engine.Load(MLN_TESTS_DIR);
    ASSERT_TRUE(error);
    EXPECT_EQ(error->Code(), sme::error::Code::PREPROCESSING_FILE_OPEN_FAILED);
}

namespace {

std::string repeat(std::string_view text, size_t count) {
    std::string result;
    result.reserve(text.size() * count);
    while (count-- > 0) result += text;
    return result;
}

void expectError(const std::string& body, sme::error::Code code) {
    const auto result = runSource("func main() { " + body + " }");
    ASSERT_TRUE(result.error) << body.substr(0, 80);
    EXPECT_EQ(result.error->Code(), code) << body.substr(0, 80) << ": " << result.error->Message();
}

}  // анонимное пространство имён

// Пределы приходят из CMake, поэтому тесты считают от SME_MAX_*, а не от готовых чисел.
TEST(Limits, NestingBeyondLimitIsLoadError)
{
    // Конструкция вкладывается сама в себя: начало повторяется, потом середина, потом повторяется конец.
    struct Nested {
        const char* open;
        const char* middle;
        const char* close;
    };
    const Nested expressions[] = {
        {"(", "1", ")"}, {"[ ", "1", " ]"}, {"{", "1", "}"}, {"f(", "1", ")"}, {"t[", "0", "]"},
        {"newobj<T>(", "1", ")"}, {"- ", "1", ""}, {"(int)", "1", ""}, {"++", "x", ""}, {"x = ", "1", ""},
        {"x ? 1 : ", "1", ""}, {"x ? ", "1", " : 0"}, {"1 || 2 && (", "1", ")"}, {"", "1", " + x"}, {"", "x", " && x"},
        {"", "t", "[0]"}, {"", "s", "[[0]]"}, {"", "t", ".a"}, {"", "f", "()"}, {"", "x", "++"}};
    const Nested statements[] = {
        {"{ ", "x = 1;", " }"}, {"if (x) { ", "x = 1;", " }"}, {"if (x) ", "x = 1;", ""},
        {"if (x) { } else { ", "x = 1;", " }"}, {"while (x) { ", "x = 0;", " }"}, {"do { ", "x = 0;", " } while (x);"},
        {"for i = 1 .. 2 { ", "x = 1;", " }"}, {"for (i = 0; i < 2; i++) { ", "x = 1;", " }"}};

    auto check = [](const Nested& nested, const char* prefix, const char* suffix) {
        auto load = [&](size_t levels) {
            sme::Engine engine;
            installAll(engine);
            return engine.LoadSource("func main() { x = 1; t = [1]; s = \"a\";\n" + std::string(prefix) +
                repeat(nested.open, levels) + nested.middle + repeat(nested.close, levels) + suffix + "\n}");
        };
        // ++++x и f()() языком не разрешены, но и в них до предела ошибка своя.
        const auto shallow = load(SME_MAX_NESTING_DEPTH / 4);
        EXPECT_FALSE(shallow && shallow->Code() == sme::error::Code::PARSE_NESTING_TOO_DEEP) << nested.open << nested.close;
        for (size_t levels : {SME_MAX_NESTING_DEPTH + 1, SME_MAX_NESTING_DEPTH * 20}) {
            const auto error = load(levels);
            ASSERT_TRUE(error) << nested.open << nested.close << " x" << levels;
            EXPECT_EQ(error->Code(), sme::error::Code::PARSE_NESTING_TOO_DEEP) << nested.open << nested.close << ": " << error->Message();
            EXPECT_EQ(error->Location().line, 2) << nested.open << nested.close;
            EXPECT_NE(error->Message().find(std::to_string(SME_MAX_NESTING_DEPTH)), std::string::npos) << error->Message();
        }
    };
    for (const Nested& nested : expressions) check(nested, "y = ", ";");
    for (const Nested& nested : statements) check(nested, "", "");

    // Скобки и цепочка операторов внутри них складываются, хотя по отдельности каждая в пределах.
    const size_t part = SME_MAX_NESTING_DEPTH * 3 / 4;
    expectError("y = " + repeat("(", part) + "1" + repeat(" + 1", part) + repeat(")", part) + ";",
        sme::error::Code::PARSE_NESTING_TOO_DEEP);
    // Здесь на каждую скобку приходится ещё по уровню на правый операнд || и &&.
    const size_t third = SME_MAX_NESTING_DEPTH / 3 + 1;
    expectError("y = " + repeat("1 || 2 && (", third) + "1" + repeat(")", third) + ";", sme::error::Code::PARSE_NESTING_TOO_DEEP);
}

TEST(Limits, NestingWithinLimitWorks)
{
    auto blocks = [](size_t levels) { return repeat("{ ", levels) + repeat("} ", levels) + "return 7;"; };
    EXPECT_EQ(evaluate(blocks(SME_MAX_NESTING_DEPTH)), "7");
    expectError(blocks(SME_MAX_NESTING_DEPTH + 1), sme::error::Code::PARSE_NESTING_TOO_DEEP);

    const size_t levels = SME_MAX_NESTING_DEPTH / 2;
    EXPECT_EQ(evaluate("return " + repeat("(", levels) + "7" + repeat(")", levels) + ";"), "7");
    EXPECT_EQ(evaluate("return 0" + repeat(" + 1", levels) + ";"), std::to_string(levels));
    EXPECT_EQ(evaluate("x = 0; " + repeat("if (x >= 0) { x += 1; ", levels) + repeat("}", levels) + " return x;"),
        std::to_string(levels));
}

// Оставшиеся лексемы не должны уводить разбор в рекурсию ни после ошибки, ни после самого предела.
TEST(Limits, TokensAfterErrorDoNotRecurse)
{
    // Начало оператора, лексемы, которые за ним повторяются.
    const std::pair<const char*, const char*> cases[] = {
        {"y = ", "? "}, {"y = ", "= "}, {"y = ", "!"}, {"y = ", "("}, {"y = ", "[ "}, {"y = ", "f("}, {"y = ", "(int)"},
        {"", "{"}, {"", "do "}, {"", "if ("}, {"", "if (x) "}, {"if (x) { } ", "else if "}};
    for (const auto& [start, token] : cases) {
        const std::string tokens = start + repeat(token, 50000) + " }";
        sme::Engine engine;
        EXPECT_TRUE(engine.LoadSource("func main() { " + tokens)) << token;
        const auto error = engine.LoadSource("func main() { y = ); " + tokens);
        ASSERT_TRUE(error) << token;
        EXPECT_EQ(error->Code(), sme::error::Code::PARSE_EXPECTED_EXPRESSION) << token << ": " << error->Message();
    }
}

// switch в языке нет, поэтому длинная цепочка else if — обычное дело, а не вложенность.
TEST(Limits, ElseIfChainIsNotNesting)
{
    std::string source = "func pick(x) { if (x == 0) { return 0; }";
    for (int i = 1; i < 5000; ++i) {
        source += " else if (x == " + std::to_string(i) + ") { return " + std::to_string(i * 2) + "; }";
    }
    source += " else { return -1; } }\nfunc main() { return [pick(0), pick(1), pick(4999), pick(5000)]; }";
    EXPECT_EQ(sourceText(source), "[0, 2, 9998, -1]");
}

// Вложенность таблиц не ограничена. Освобождение длинной цепочки t = [t] переполняло стек.
TEST(Limits, DeepTablesAreReleased)
{
    // Вложенную таблицу может держать и ссылка на её элемент, и общее значение хоста.
    sme::Value direct = sme::Value::Table({sme::Value::Integer(0)});
    sme::Value byReference = direct;
    sme::Value byShared = direct;
    for (int i = 0; i < 100000; ++i) {
        direct = sme::Value::Table({sme::Value::Integer(1), direct, sme::Value::Integer(2)});
        byReference = sme::Value::Table({sme::Value{sme::IndexedReference{std::get<sme::TableHandle>(byReference), 0}}});
        byShared = sme::Value::Table({sme::Value::Shared(byShared)});
    }
    direct = byReference = byShared = sme::Value::Null();
    EXPECT_EQ(evaluate("t = [0]; for i = 1 .. 20000 { t = [t]; } t = 5; return t;"), "5");
}

// Освобождается только то, чем больше никто не владеет.
TEST(Limits, SharedTableSurvivesRelease)
{
    EXPECT_EQ(evaluate("a = [1, 2]; b = [a, [a, 3]]; t = [b, [b], &a[1]]; b = 0; t = 0; return a;"), "[1, 2]");
    EXPECT_EQ(evaluate("a = [[1], [2, [3]]]; t = [a[1], a]; a = 0; b = t[0]; t = 0; return b;"), "[2, [3]]");

    const sme::Value shared = sme::Value::Shared(sme::Value::Table({sme::Value::Integer(1)}));
    { const sme::Value holder = sme::Value::Table({shared, sme::Value::Table({shared})}); }
    EXPECT_EQ(std::get<sme::SharedValue>(shared)->CastString(), "[1]");
}

TEST(Limits, CycleIsFoundInDeepTable)
{
    const std::string deep = "a = [0]; t = a; for i = 1 .. 3000 { t = [7, t]; } ";
    expectError(deep + "a[0] = t; return 1;", sme::error::Code::VM_CYCLIC_TABLE_OWNERSHIP);
    expectError(deep + "a.push(&t[1]); return 1;", sme::error::Code::VM_CYCLIC_TABLE_OWNERSHIP);
    EXPECT_EQ(evaluate(deep + "b = [0]; b[0] = t; return len(b[0]);"), "2");

    // К таблице [1] ведёт 2^40 путей, но каждая таблица проверяется один раз.
    EXPECT_EQ(evaluate("t = [1]; for i = 1 .. 40 { t = [t, t]; } b = []; b.push(t); return len(b);"), "1");

    // Общее значение хоста, которое ссылается само на себя, — не таблица внутри таблицы.
    auto loop = std::make_shared<sme::Value>();
    *loop = sme::Value{loop};
    sme::Engine engine;
    installAll(engine);
    ASSERT_FALSE(engine.LoadSource("func main(x) { b = []; b.push([x]); return len(b); }"));
    const sme::Value argument[] = {*loop};
    const auto result = engine.Call("main", argument);
    *loop = sme::Value::Null();
    ASSERT_FALSE(result.error) << result.error->Message();
    EXPECT_EQ(result.Value().CastString(), "1");
}

TEST(Limits, TableTextStopsAtDepthLimit)
{
    const std::string levels = std::to_string(SME_MAX_NESTING_DEPTH + 10);
    EXPECT_EQ(evaluate("t = []; for i = 1 .. " + levels + " { t = [t]; } return str(t);"),
        repeat("[", SME_MAX_NESTING_DEPTH) + "[...]" + repeat("]", SME_MAX_NESTING_DEPTH));
}

// t = [t, t] удваивает текст: после сорока шагов он не поместился бы ни в какую память.
TEST(Limits, RepeatedTableTextIsTooLong)
{
    const std::string table = "s = str(" + std::to_string(SME_MAX_STRING_SIZE / 64 + 1) +
        "); t = [s]; for i = 1 .. 40 { t = [t, t]; } ";
    for (const char* text : {"\"\" + t", "t + \"\"", "(str)t", "str(t)"}) {
        expectError(table + "return " + text + ";", sme::error::Code::VM_STRING_TOO_LONG);
    }
    EXPECT_EQ(evaluate(table + "print(t); return 1;"), "1"); // в лог уходит начало текста
}

TEST(Limits, StringSize)
{
    const std::string limit = std::to_string(SME_MAX_STRING_SIZE);
    const std::string longest = "s = str(" + limit + "); ";
    EXPECT_EQ(evaluate(longest + "return len(s);"), limit);
    EXPECT_EQ(evaluate(longest + "return len(s + \"\");"), limit);
    for (const std::string& body : {"return str(" + limit + " + 1);", std::string("return str(2147483647);"),
        longest + "return s + \"x\";", longest + "return 1 + s;", longest + "s += 1; return s;"}) {
        expectError(body, sme::error::Code::VM_STRING_TOO_LONG);
    }
}

TEST(Limits, TableSize)
{
    const std::string limit = std::to_string(SME_MAX_TABLE_SIZE);
    sme::Engine engine;
    installAll(engine);
    ASSERT_FALSE(engine.LoadSource("tab t;\n"
        "func main() { if (len(t) == 0) t = tab(" + limit + "); return len(t); }\n"
        "func create() { return tab(" + limit + " + 1); }\n"
        "func createHuge() { return tab(2147483647); }\n"
        "func push() { t.push(1); }\n"
        "func join() { return t + [1]; }\n"
        "func resize() { tabresize(&t, " + limit + " + 1); }\n"
        "func resizeHuge() { tabresize(&t, 2147483647); }\n"
        "func explode() { return strexplode(str(" + limit + "), 0); }\n"));
    EXPECT_EQ(callValue(engine, "main").CastString(), limit);
    for (const char* function : {"create", "createHuge", "push", "join", "resize", "resizeHuge", "explode"}) {
        const auto result = engine.Call(function);
        ASSERT_TRUE(result.error) << function;
        EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TABLE_TOO_LARGE) << function << ": " << result.error->Message();
    }
    EXPECT_EQ(callValue(engine, "main").CastString(), limit); // отказ не меняет таблицу
}

TEST(Limits, MacroTextIsBounded)
{
    // Каждый макрос удваивает предыдущий: A30 раскрылся бы в миллиард слагаемых.
    std::string source = "#def A0 1\n";
    for (int i = 1; i <= 30; ++i) {
        const std::string previous = "A" + std::to_string(i - 1);
        source += "#def A" + std::to_string(i) + " " + previous + "+" + previous + "\n";
    }
    EXPECT_EQ(sourceText(source + "func main() { return A3; }"), "8");

    const auto result = runSource(source + "func main() { return A30; }");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::PREPROCESSING_MACRO_EXPANSION_LIMIT);
    EXPECT_EQ(result.error->Location().line, 32);

    // Счёт общий на весь скрипт: строку с длинным макросом можно повторить сколько угодно раз.
    const std::string quarter = "#def LONG 1" + std::string(SME_MAX_MACRO_SIZE / 4 - 3, ' ') + "+1\nfunc main() {\n";
    EXPECT_EQ(sourceText(quarter + repeat("x = LONG;\n", 4) + "return x; }"), "2");
    const auto repeated = runSource(quarter + repeat("x = LONG;\n", 5) + "return x; }");
    ASSERT_TRUE(repeated.error);
    EXPECT_EQ(repeated.error->Code(), sme::error::Code::PREPROCESSING_MACRO_EXPANSION_LIMIT);
    EXPECT_EQ(repeated.error->Location().line, 7);
}

TEST(Limits, IncludeDepth)
{
    // 0.gs включает 1.gs, тот включает 2.gs и так далее. main лежит в последнем файле.
    auto load = [](int includes) {
        std::unordered_map<std::string, std::string> files;
        for (int i = 0; i < includes; ++i) files[std::to_string(i) + ".gs"] = "#include \"" + std::to_string(i + 1) + ".gs\"\n";
        files[std::to_string(includes) + ".gs"] = "func main() { return 1; }\n";
        return runFiles(std::move(files), "0.gs");
    };
    EXPECT_EQ(load(SME_MAX_INCLUDE_DEPTH), "1");
    EXPECT_EQ(load(SME_MAX_INCLUDE_DEPTH + 1), "error: includes are nested too deeply, the limit is " +
        std::to_string(SME_MAX_INCLUDE_DEPTH) + " files");

    // Файлы, включённые подряд, друг в друга не вложены.
    std::unordered_map<std::string, std::string> flat;
    for (int i = 0; i <= SME_MAX_INCLUDE_DEPTH; ++i) {
        flat[std::to_string(i) + ".gs"] = "func f" + std::to_string(i) + "() { return 1; }\n";
        flat["main.gs"] += "#include \"" + std::to_string(i) + ".gs\"\n";
    }
    flat["main.gs"] += "func main() { return f" + std::to_string(SME_MAX_INCLUDE_DEPTH) + "(); }\n";
    EXPECT_EQ(runFiles(std::move(flat), "main.gs"), "1");
}

namespace {

// main с этим телом под пределом steps. Тело стоит на пятой строке.
sme::error::Result<sme::Value> runWithSteps(const std::string& body, size_t steps) {
    sme::Engine engine;
    installAll(engine);
    engine.SetMaxSteps(steps);
    if (auto error = engine.LoadSource(
            "int g;\n"
            "func one() { return 1; }\n"
            "func down(n) { if (n > 1) down(n - 1); }\n"
            "func fork(n) { if (n < 12) { m = n + 1; call(m, gs_fid(\"fork\")); call(m, gs_fid(\"fork\")); call(m, gs_fid(\"fork\")); } }\n" + body +
            "\nfunc good() { return 7; }\n")) {
        return {sme::Value::Null(), std::move(error)};
    }
    auto result = engine.Call("main");
    EXPECT_EQ(callValue(engine, "good").ToInteger(), 7) << body; // ошибка не ломает движок
    return result;
}

}  // анонимное пространство имён

// Скрипт, который сам не закончится, получает ошибку, а не подвешивает приложение.
TEST(Limits, EndlessScriptIsError)
{
    for (const char* body : {
             "while (1) { }", "while (1) { continue; }", "while (1) { while (0) { } }", "while (1) { s = \"a\" + g; }",
             "for (;;) { }", "for (;;) { continue; }", "for (i = 0; i < 1; i++) { i = -1; }",
             "do { } while (1);", "do { continue; } while (1);",
             "for i = 0 .. 1 { i = 0; }", "for i = 0 .. 1 { i = 0; continue; }", "for g = 0 .. 1 { g = 0; }",
             "again: goto again;", "while (1) { for i = 1 .. 3 { if (i == 2) break; } }", "while (1) { one(); }"}) {
        const auto result = runWithSteps(std::string("func main() { ") + body + " }", 1000);
        ASSERT_TRUE(result.error) << body;
        EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TOO_MANY_STEPS) << body << ": " << result.error->Message();
        EXPECT_EQ(result.error->Location().line, 5) << body;
        EXPECT_NE(result.error->Message().find("1000"), std::string::npos) << result.error->Message();
    }

    // Глубина здесь небольшая, но вызовов вышло бы больше ста тысяч.
    const auto result = runWithSteps("func main() { fork(1); }", 1000);
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TOO_MANY_STEPS) << result.error->Message();
    EXPECT_EQ(result.error->Location().function, "fork");
}

// Шаг — итерация любого цикла или вызов скриптовой функции. Каждое тело тратит ровно 100 шагов.
TEST(Limits, StepsAreCountedExactly)
{
    for (const char* body : {
             "i = 0; while (i < 100) i += 1;", "for (i = 0; i < 100; i++) { }", "i = 0; do { i += 1; } while (i < 100);",
             "for i = 1 .. 100 { }", "for g = 1 .. 100 { }", "i = 0; again: i += 1; if (i <= 100) goto again;",
             "for i = 1 .. 100 { if (i % 2) continue; g = i; }", "for i = 1 .. 10 { for k = 1 .. 9 { } }",
             "for i = 1 .. 50 { one(); }", "for i = 1 .. 50 { call(gs_fid(\"one\")); }", "down(50); down(50);",
             // Переходы вперёд, break и нативные функции шагов не тратят.
             "if (g == 0) { g = 1; } else { g = 2; } goto next; g = 3; next: for (;;) { break; } while (0) { }"
             " t = [1, 2]; g = len(t) ? 1 : 2; for i = 1 .. 100 { }"}) {
        const std::string source = std::string("func main() { ") + body + " }";
        const auto enough = runWithSteps(source, 100);
        EXPECT_FALSE(enough.error) << body << ": " << enough.error->Message();
        const auto few = runWithSteps(source, 99);
        ASSERT_TRUE(few.error) << body;
        EXPECT_EQ(few.error->Code(), sme::error::Code::VM_TOO_MANY_STEPS) << body << ": " << few.error->Message();
    }
}

// Запас шагов даётся на один вызов хоста: следующий Call и каждый Resume начинают с полного.
TEST(Limits, StepsRestartForEveryHostCall)
{
    sme::Engine engine;
    engine.SetMaxSteps(100);
    ASSERT_FALSE(engine.LoadSource(R"(
        func work() { for i = 1 .. 90 { } return 1; }
        func game() { for (;;) { for i = 1 .. 90 { } stop; } }
    )"));
    for (int i = 0; i < 5; ++i) EXPECT_EQ(callValue(engine, "work").ToInteger(), 1);

    // Главный цикл игры бесконечный, но на каждом кадре отдаёт управление через stop.
    ASSERT_FALSE(engine.Call("game").error);
    for (int frame = 0; frame < 20; ++frame) {
        ASSERT_TRUE(engine.IsStopped());
        EXPECT_EQ(callValue(engine, "work").ToInteger(), 1);
        const auto resumed = engine.Resume();
        ASSERT_FALSE(resumed.error) << resumed.error->Message();
    }
}

TEST(Limits, NestedCallsShareSteps)
{
    sme::Engine engine;
    int calls = 0;
    engine.RegisterFn("host", [&](sme::Engine& self, sme::Arguments) {
        ++calls;
        (void)self.Call("work"); // ошибку не проверяет, но скрипт всё равно остановится
        return sme::Value::Integer(1);
    });
    engine.SetMaxSteps(100);
    ASSERT_FALSE(engine.LoadSource(R"(
        func work() { for i = 1 .. 40 { } }
        func main() { host(); host(); host(); host(); return 1; }
    )"));
    const auto result = engine.Call("main");
    ASSERT_TRUE(result.error);
    EXPECT_EQ(result.error->Code(), sme::error::Code::VM_TOO_MANY_STEPS) << result.error->Message();
    EXPECT_EQ(result.error->Location().function, "work");
    EXPECT_EQ(calls, 3); // два вызова по 41 шагу помещаются, третий нет
}

TEST(Limits, MaxStepsCanBeChanged)
{
    sme::Engine engine;
    engine.RegisterFn("limit50", [](sme::Engine& self, sme::Arguments) {
        self.SetMaxSteps(50);
        return sme::Value::Integer(1);
    });
    ASSERT_FALSE(engine.LoadSource(R"(
        func endless() { for (;;) { } }
        func thousand() { for i = 1 .. 1000 { } return 1; }
        func enough() { for i = 1 .. 90 { } limit50(); for i = 1 .. 50 { } return 1; }
        func few() { for i = 1 .. 90 { } limit50(); for i = 1 .. 51 { } return 1; }
    )"));
    auto message = [&](const char* function, size_t steps) {
        engine.SetMaxSteps(steps);
        const auto result = engine.Call(function);
        return result.error ? result.error->Message() : "ok";
    };
    auto tooLong = [](size_t steps) { return "script runs too long, the limit is " + std::to_string(steps) + " steps"; };

    const auto byDefault = engine.Call("endless"); // SetMaxSteps ещё не вызывали
    ASSERT_TRUE(byDefault.error);
    EXPECT_EQ(byDefault.error->Message(), tooLong(SME_MAX_STEPS));

    EXPECT_EQ(message("thousand", 999), tooLong(999));
    EXPECT_EQ(message("thousand", 1000), "ok");
    EXPECT_EQ(message("thousand", 0), "ok"); // 0 — без предела

    // Нативная функция меняет предел посреди вызова: скрипт получает новый запас, а ошибка называет новый предел.
    EXPECT_EQ(message("enough", 100), "ok");
    EXPECT_EQ(message("few", 100), tooLong(50));
}

// Сьют регистрируется последним, поэтому эти тесты идут после остальных.
TEST(Performance, LargeLoop)
{
    Result script = run("ver2/test_performance.gs", "test_LargeLoop");
    EXPECT_EQ(script.Integer(), 100000);
}

TEST(Performance, StringOperations)
{
    Result script = run("ver2/test_performance.gs", "test_StringOperations");
    EXPECT_EQ(script.Text().size(), 1000);
}

TEST(Performance, TableOperations)
{
    Result script = run("ver2/test_performance.gs", "test_TableOperations");
    EXPECT_EQ(script.Integer(), 100);
}

TEST(Performance, FunctionCalls)
{
    Result script = run("ver2/test_performance.gs", "test_FunctionCalls");
    EXPECT_EQ(script.Integer(), 1000);
}

// 1000 смешанных итераций: арифметика, биты, строки, таблицы, ссылки, вызовы,
// нативы и объект хоста. В Debug около 90 мс на вызов. Потолок в 1 с
// оставляет запас и ловит сильное замедление.
TEST(Performance, WorkloadSpeed)
{
    sme::Engine engine;
    engine.SetFileSystem(sme::MakeStdFileSystem());
	sme::library::InstallDefault(engine);
	sme::library::InstallMath(engine);
	sme::library::InstallGS(engine);
    engine.RegisterFactory("TStruct", makeTStruct);
    engine.Load(scriptPath("ver2/test_performance.gs"));

    constexpr int kRepeats = 5;
    constexpr int kIterations = 1000;
    std::array<double, kRepeats> samples{};
    int checksum = 0;
    for (int i = 0; i < kRepeats; ++i) {
        const auto start = std::chrono::steady_clock::now();
        sme::Value value = callValue(engine, "test_Workload");
        samples[i] = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        ASSERT_TRUE(value.IsInteger());
        const int got = std::get<int>(value);
        if (i == 0) checksum = got;
        ASSERT_EQ(got, checksum);
    }
    EXPECT_EQ(checksum, 517233);

    const double minUs = *std::min_element(samples.begin(), samples.end());
    const double maxUs = *std::max_element(samples.begin(), samples.end());
    double sumUs = 0;
    for (double sample : samples) sumUs += sample;
    const double avgUs = sumUs / kRepeats;

    std::cout << std::fixed << std::setprecision(3)
              << "[perf] test_Workload, " << kIterations << " iterations, " << kRepeats << " calls, checksum " << checksum << "\n"
              << "[perf]   min " << minUs << " us  (" << (minUs / 1000.0) << " ms, "
              << (minUs / kIterations) << " us/iteration)\n"
              << "[perf]   avg " << avgUs << " us  (" << (avgUs / 1000.0) << " ms, "
              << (avgUs / kIterations) << " us/iteration)\n"
              << "[perf]   max " << maxUs << " us  (" << (maxUs / 1000.0) << " ms, "
              << (maxUs / kIterations) << " us/iteration)\n";
    RecordProperty("workload_avg_us", std::to_string(avgUs));
    EXPECT_LT(avgUs, 1000000.0);
}
