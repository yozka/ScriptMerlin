#include "sme_state.h"

#include "sme/sme_error.h"
#include "sme_assert.h"

namespace sme {

// Кадр ищется во всех вызовах, а не только в верхнем: call(&v, fid) выполняет fid в новом
// RunState, а v живёт в кадре под ним. generation уникален, чужой кадр не подойдёт.
Value* State::FindLocal(const LocalReference& reference) {
    for (auto run = runStack.rbegin(); run != runStack.rend(); ++run) {
        if (reference.frame >= run->frames.size()) continue;
        Frame& frame = run->frames[reference.frame];
        if (frame.generation == reference.frameGeneration && reference.slot < frame.regs.size()) {
            return &frame.regs[reference.slot];
        }
    }
    return nullptr;
}

size_t State::FreshFrameId() {
    size_t id = frameSerial++;
    if (frameSerial == 0) {
        frameSerial = 1;
    }
    return id;
}

size_t State::FreshReferenceId() {
    if (referenceSerial == 0) {
        RecordRuntimeError(error::Code::VM_REFERENCE_IDENTITY_EXHAUSTED, "reference identity exhausted");
        return 0;
    }
    return referenceSerial++;
}

error::Error State::MakeRuntimeError(error::Code code, std::string text) const {
    error::Location location = sources.Locate(0);
    std::vector<error::StackFrame> stack;
    for (const RunState& run : runStack) {
        for (const Frame& frame : run.frames) {
            if (frame.function >= functions.size()) {
                continue;
            }
            const Chunk& chunk = functions[frame.function];
            const bool known = frame.currentInstruction < chunk.code.size();
            error::Location place = sources.Locate(known ? chunk.code[frame.currentInstruction].line : 0);
            place.function = chunk.name;
            if (known) place.instruction = frame.currentInstruction;
            stack.push_back({place.source, place.function, place.line, place.instruction});
            if (&run == &runStack.back() && &frame == &run.frames.back()) location = std::move(place);
        }
    }
    return error::Error(code, std::move(text), std::move(location), std::move(stack));
}

void State::RecordRuntimeError(error::Code code, const std::string& text) {
    if (runStack.empty()) {
        SME_ASSERT_FAIL("runtime error raised outside an active script call");
        return;
    }
    if (!hasRuntimeError) {
        runtimeError = MakeRuntimeError(code, text);
        hasRuntimeError = true;
    }
}

void State::ClearRuntimeError() {
    runtimeError.reset();
    hasRuntimeError = false;
}

const error::Error& State::GetRuntimeError() const {
    SME_ASSERT(hasRuntimeError && runtimeError.has_value());
    return runtimeError.value();
}

void State::RecordRuntimeError(const error::Error& error) {
    if (runStack.empty()) {
        SME_ASSERT_FAIL("runtime error raised outside an active script call");
        return;
    }
    if (!hasRuntimeError) {
        runtimeError = error;
        hasRuntimeError = true;
    }
}


bool State::OutOfSteps() {
    RecordRuntimeError(error::Code::VM_TOO_MANY_STEPS,
        "script runs too long, the limit is " + std::to_string(maxSteps) + " steps");
    return false;
}

// Ссылка истинна сама по себе, независимо от значения, на которое указывает.
bool State::Truthy(const Value& value) const {
    if (const auto* integer = std::get_if<int>(&value)) return *integer != 0;
    switch (value.TypeOf()) {
    case Type::Int: return std::get<int>(value) != 0;
    case Type::Float: return std::get<float>(value) != 0.f;
    case Type::Bool: return std::get<bool>(value);
    case Type::String: return !value.ToString().empty();
    case Type::Null:
    case Type::Pointer:
    case Type::Invalid:
        return false;
    case Type::Table:
    case Type::Ref:
    case Type::Object:
        return true;
    }
    return false;
}

std::string_view State::ConstantString(const Chunk& chunk, size_t index) {
    if (index >= chunk.constants.size()) {
        RecordRuntimeError(error::Code::VM_INTERNAL_CONSTANT_FAULT, "internal constant fault");
        return {};
    }
    const auto* text = std::get_if<std::string>(&chunk.constants[index]);
    if (!text) {
        RecordRuntimeError(error::Code::VM_INTERNAL_CONSTANT_FAULT, "internal constant fault");
        return {};
    }
    return *text;
}

}  // namespace sme
