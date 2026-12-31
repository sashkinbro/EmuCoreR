#pragma once
#include "core/cpu/cpu_code_cache.h"
#include "core/cpu/cpu_types.h"

namespace CPU {
struct CodeBlock;
struct CodeBlockInstruction;
struct CountdownLoop;

namespace Recompiler::Thunks {

//////////////////////////////////////////////////////////////////////////
// Trampolines for calling back from the JIT
// Needed because we can't cast member functions to void*...
// TODO: Abuse carry flag or something else for exception
//////////////////////////////////////////////////////////////////////////
bool InterpretInstruction();
bool InterpretInstructionPGXP();

// Memory access functions for the JIT - MSB is set on exception.
ECR_JIT_CALL uint64_t ReadMemoryByte(uint32_t address);
ECR_JIT_CALL uint64_t ReadMemoryHalfWord(uint32_t address);
ECR_JIT_CALL uint64_t ReadMemoryWord(uint32_t address);
ECR_JIT_CALL uint32_t WriteMemoryByte(uint32_t address, uint32_t value);
ECR_JIT_CALL uint32_t WriteMemoryHalfWord(uint32_t address, uint32_t value);
ECR_JIT_CALL uint32_t WriteMemoryWord(uint32_t address, uint32_t value);

// Unchecked memory access variants. No alignment or bus exceptions.
ECR_JIT_CALL uint32_t UncheckedReadMemoryByte(uint32_t address);
ECR_JIT_CALL uint32_t UncheckedReadMemoryHalfWord(uint32_t address);
ECR_JIT_CALL uint32_t UncheckedReadMemoryWord(uint32_t address);
ECR_JIT_CALL void UncheckedWriteMemoryByte(uint32_t address, uint32_t value);
ECR_JIT_CALL void UncheckedWriteMemoryHalfWord(uint32_t address, uint32_t value);
ECR_JIT_CALL void UncheckedWriteMemoryWord(uint32_t address, uint32_t value);

/// Counts the passes that end before the next event at once. Called with all registers in the state.
void SkipCountdown(const CountdownLoop* loop);

void ResolveBranch(CodeBlock* block, uint32_t exit_index);

} // namespace Recompiler::Thunks

} // namespace CPU
