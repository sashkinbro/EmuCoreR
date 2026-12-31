#pragma once
#include <array>
#include <deque>
#include <functional>
#include <initializer_list>
#include <utility>
#include <vector>

#include "common/memory/jit_code_buffer.h"

#include "core/cpu/cpu_code_cache.h"
#include "core/cpu/cpu_types.h"
#include "core/cpu/pgxp_types.h"
#include "core/cpu/gte.h"
#include "core/cpu/recompiler/cpu_recompiler_register_cache.h"
#include "core/cpu/recompiler/cpu_recompiler_thunks.h"
#include "core/cpu/recompiler/cpu_recompiler_types.h"

namespace CPU::Recompiler {

class CodeGenerator
{
public:
  using SpeculativeValue = std::optional<uint32_t>;

  CodeGenerator(JitCodeBuffer* code_buffer);
  ~CodeGenerator();

  static bool BackpatchLoadStore(const LoadStoreBackpatchInfo& lbi);
  /// At the start of every block. Who knows that there is no load delay in progress enters behind it.
  static constexpr uint32_t LOAD_DELAY_CHECK_SIZE = 12;

  static void BackpatchBranch(void* pc, const void* target);

  /// Points a conditional branch at the target, or at the other one if the target is too far away for it.
  static void BackpatchConditionalBranch(void* pc, const void* target, const void* near_target);

  bool CompileBlock(CodeBlock* block, CodeBlock::HostCodePointer* out_host_code, uint32_t* out_host_code_size);

  // The entries are where the block lookup table points for code that isn't compiled, and for addresses without code.
  CodeCache::DispatcherFunction CompileDispatcher(CodeBlock::HostCodePointer* out_compile_entry,
                                                  CodeBlock::HostCodePointer* out_invalid_entry);

  //////////////////////////////////////////////////////////////////////////
  // Code Generation
  //////////////////////////////////////////////////////////////////////////
  void EmitBeginBlock(bool allocate_registers = true);
  void EmitEndBlock(bool free_registers = true, bool emit_return = true);
  // Ends a block whose next PC is only known at run time by looking the next block up in place.
  /// Without a target the PC has been stored.
  void EmitIndirectBlockEnd(const Value& target, bool leaves_load_delay);
  void EmitLoadDelayCheck();
  void EmitLoadDelayEntry();
  void EmitReturnToDispatcher(uint32_t pc);
  /// host_branch_pc: a conditional branch that does nothing but go here.
  void EmitBlockExit(uint32_t pc, bool leaves_load_delay, void* host_branch_pc = nullptr);
  /// Goes to the block at the PC in the register. That is lost, except for its upper 30 bits in w10.
  void EmitBlockLookup(HostReg pc, bool leaves_load_delay);

  // Generated code has pending_ticks - downcount in a register, and pending_ticks in memory is out of date. A function
  // that reads or changes either of them is called between these two.
  void EmitStoreTicks();
  void EmitLoadTicks();
  void EmitAddTicks(TickCount ticks);
  void EmitAddTicks(const Value& ticks);
  void EmitClearDowncount();
  void EmitCallWithTicks(const void* ptr);
  /// AddPendingCycles() that leaves with "greater or equal" if there is an event to run.
  void EmitAddPendingCyclesAndTestEvents();
  void EmitStoreGTECompletionTick();
  void EmitCountdownSkip();
  /// Leaves the block through exit_label with the passes until the next event already counted, if it only waits.
  void EmitIdleLoopSkip(LabelType* exit_label);
  vixl::aarch64::MemOperand GetGlobalOperand(const void* ptr, RegSize size);
  void EmitLoadGlobalPage(HostReg host_reg, const void* ptr);
  void EmitExceptionExit();
  void EmitExceptionExitOnBool(const Value& value);
  void FinalizeBlock(CodeBlock::HostCodePointer* out_host_code, uint32_t* out_host_code_size);

  void EmitSignExtend(HostReg to_reg, RegSize to_size, HostReg from_reg, RegSize from_size);
  void EmitZeroExtend(HostReg to_reg, RegSize to_size, HostReg from_reg, RegSize from_size);
  void EmitCopyValue(HostReg to_reg, const Value& value);
  void EmitAdd(HostReg to_reg, HostReg from_reg, const Value& value, bool set_flags);
  void EmitSub(HostReg to_reg, HostReg from_reg, const Value& value, bool set_flags);
  void EmitCmp(HostReg to_reg, const Value& value);
  void EmitMul(HostReg to_reg_hi, HostReg to_reg_lo, const Value& lhs, const Value& rhs, bool signed_multiply);
  void EmitDiv(HostReg to_reg_quotient, HostReg to_reg_remainder, HostReg num, HostReg denom, RegSize size,
               bool signed_divide);
  void EmitShl(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
               bool assume_amount_masked = true);
  void EmitShr(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
               bool assume_amount_masked = true);
  void EmitSar(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
               bool assume_amount_masked = true);
  void EmitAnd(HostReg to_reg, HostReg from_reg, const Value& value);
  void EmitOr(HostReg to_reg, HostReg from_reg, const Value& value);
  void EmitXor(HostReg to_reg, HostReg from_reg, const Value& value);
  void EmitTest(HostReg to_reg, const Value& value);
  void EmitNot(HostReg to_reg, RegSize size);
  void EmitCountLeadingSignBits(HostReg to_reg, HostReg from_reg);
  void EmitGTECommand(const GTE::Instruction inst, GTE::InstructionImpl func);
  void EmitReadGTEColor(HostReg to_reg);
  void EmitSetConditionResult(HostReg to_reg, RegSize to_size, Condition condition);

  void EmitLoadGuestRegister(HostReg host_reg, Reg guest_reg);
  void EmitStoreGuestRegister(Reg guest_reg, const Value& value);
  void EmitStoreGuestRegisterPair(Reg first, const Value& first_value, const Value& second_value); // and the one after it
  void EmitStoreInterpreterLoadDelay(Reg reg, const Value& value);
  void EmitFlushInterpreterLoadDelay();
  void EmitMoveNextInterpreterLoadDelay();
  void EmitCancelInterpreterLoadDelayForReg(Reg reg);
  void EmitPGXPLoadDelayCancellation(Reg reg);
  void EmitICacheCheckAndUpdate();
  void EmitStallUntilGTEComplete();
  void EmitLoadCPUStructField(HostReg host_reg, RegSize size, uint32_t offset);
  void EmitStoreCPUStructField(uint32_t offset, const Value& value);
  void EmitLoadGlobal(HostReg host_reg, RegSize size, const void* ptr);
  void EmitStoreGlobal(void* ptr, const Value& value);
  void EmitLoadGlobalAddress(HostReg host_reg, const void* ptr);

  // Automatically generates an exception handler.
  Value EmitLoadGuestMemory(const CodeBlockInstruction& cbi, const Value& address, const SpeculativeValue& address_spec,
                            RegSize size, bool sign_extend = false);
  /// Loads and stores that follow each other often go through the same register. Its address in the fastmem region is
  /// worked out once for all of them, which leaves one instruction for each. Returns false if the usual way is better.
  bool EmitHostBase(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec);
  /// The address of a load or store, or nothing if it goes through a host base.
  Value EmitAddress(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec);
  void ForgetHostBase(Reg reg);
  void ForgetHostBases();
  void EmitLoadGuestRAMFastmem(const Value& address, RegSize size, Value& result, bool sign_extend = false);
  bool CanEmitScratchpadAccess(const Value& address, const SpeculativeValue& address_spec) const;
  void EmitScratchpadAccess(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend,
                            LabelType* not_scratchpad, LabelType* isolated);
  void EmitRAMAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend,
                              bool add_ticks, LabelType* not_ram);
  void EmitMemoryAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend);
  void EmitLoadGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                     Value& result, bool sign_extend);
  void EmitStoreGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                      const Value& value);
  void EmitLoadGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size, Value& result,
                                  bool sign_extend = false);
  void EmitLoadGuestMemorySlowmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size, Value& result,
                                  bool in_far_code, bool sign_extend = false);
  void EmitStoreGuestMemory(const CodeBlockInstruction& cbi, const Value& address, const SpeculativeValue& address_spec,
                            RegSize size, const Value& value);
  void EmitStoreGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                   const Value& value);
  void EmitStoreGuestMemorySlowmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                   const Value& value, bool in_far_code);
  void EmitUpdateFastmemBase();

  // Unconditional branch to pointer. May allocate a scratch register.
  void EmitBranch(const void* address, bool allow_scratch = true);
  void EmitBranch(LabelType* label);

  // Branching, generates two paths.
  void EmitConditionalBranch(Condition condition, bool invert, HostReg value, RegSize size, LabelType* label);
  void EmitConditionalBranch(Condition condition, bool invert, HostReg lhs, const Value& rhs, LabelType* label);
  void EmitConditionalBranch(Condition condition, bool invert, LabelType* label);
  void EmitBranchIfBitClear(HostReg reg, RegSize size, uint8_t bit, LabelType* label);
  void EmitBranchOnSign(HostReg reg, bool negative, LabelType* label);
  void EmitBindLabel(LabelType* label);

  uint32_t PrepareStackForCall();
  void RestoreStackAfterCall(uint32_t adjust_size);

  void EmitCall(const void* ptr);
  void EmitFunctionCallPtr(Value* return_value, const void* ptr);
  void EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1);
  void EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2);
  void EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2,
                           const Value& arg3);
  void EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2,
                           const Value& arg3, const Value& arg4);

  template<typename FunctionType>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr)
  {
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr));
  }

  template<typename FunctionType>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr, const Value& arg1)
  {
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr), arg1);
  }

  template<typename FunctionType>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr, const Value& arg1, const Value& arg2)
  {
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr), arg1, arg2);
  }

  template<typename FunctionType>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr, const Value& arg1, const Value& arg2,
                        const Value& arg3)
  {
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr), arg1, arg2, arg3);
  }

  template<typename FunctionType>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr, const Value& arg1, const Value& arg2,
                        const Value& arg3, const Value& arg4)
  {
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr), arg1, arg2, arg3, arg4);
  }

  // Host register saving.
  void EmitPushHostReg(HostReg reg, uint32_t position);
  void EmitPushHostRegPair(HostReg reg, HostReg reg2, uint32_t position);
  void EmitPopHostReg(HostReg reg, uint32_t position);
  void EmitPopHostRegPair(HostReg reg, HostReg reg2, uint32_t position);

  // Value ops
  Value AddValues(const Value& lhs, const Value& rhs, bool set_flags);
  Value SubValues(const Value& lhs, const Value& rhs, bool set_flags);
  std::pair<Value, Value> MulValues(const Value& lhs, const Value& rhs, bool signed_multiply);
  Value ShlValues(const Value& lhs, const Value& rhs, bool assume_amount_masked = true);
  Value ShrValues(const Value& lhs, const Value& rhs, bool assume_amount_masked = true);
  Value SarValues(const Value& lhs, const Value& rhs, bool assume_amount_masked = true);
  Value OrValues(const Value& lhs, const Value& rhs);
  void OrValueInPlace(Value& lhs, const Value& rhs);
  Value AndValues(const Value& lhs, const Value& rhs);
  void AndValueInPlace(Value& lhs, const Value& rhs);
  Value XorValues(const Value& lhs, const Value& rhs);
  Value NotValue(const Value& val);

  // Raising exception if condition is true.
  void GenerateExceptionExit(const CodeBlockInstruction& cbi, Exception excode,
                             Condition condition = Condition::Always);

private:
  // Host register setup
  void InitHostRegs();

  Value ConvertValueSize(const Value& value, RegSize size, bool sign_extend);
  void ConvertValueSizeInPlace(Value* value, RegSize size, bool sign_extend);

  Value GetValueInHostRegister(const Value& value, bool allow_zero_register = true);

  void SwitchToFarCode();
  void SwitchToNearCode();
  void* GetCurrentCodePointer() const;
  void* GetCurrentNearCodePointer() const;
  void* GetCurrentFarCodePointer() const;

  /// A label that leads to the far code from here on. The far code is out of reach of a conditional branch, so the
  /// label is at the end of the block, with a branch that goes on from there. The usual way has no branch to take then.
  LabelType* AddFarCodeLabel();
  void MoveFarCodeLabelHere(LabelType* label); // the far code of it starts only now
  void EmitFarCodeLabels();

  /// tbnz reaches only 32 KB, which a long block may exceed.
  void EmitBranchIfBitSetToFarCode(HostReg reg, uint32_t bit, LabelType* label);

  //////////////////////////////////////////////////////////////////////////
  // Code Generation Helpers
  //////////////////////////////////////////////////////////////////////////
  // branch target, memory address, etc
  void BlockPrologue();
  void BlockEpilogue();
  void FlushRegistersAtBlockEnd();
  void InstructionPrologue(const CodeBlockInstruction& cbi, TickCount cycles, bool force_sync = false);
  void InstructionEpilogue(const CodeBlockInstruction& cbi);
  void EmitPGXPMemoryALU(const CodeBlockInstruction& cbi, const Value& lhs, const Value& rhs);
  void EmitPGXPRegisterInvalidation(Reg reg);
  void EmitPGXPUpdateLoadDelay(const CodeBlockInstruction& cbi);
  void EmitPGXPCommitLoadDelay(Reg reg);
  void EmitPGXPFinishLoadDelay(Reg replaced_reg);
  bool CanFinishPGXPLoadNow(const CodeBlockInstruction& cbi) const;
  void EmitPGXPLoad(const CodeBlockInstruction& cbi, const Value& address, const Value& value);
  void EmitPGXPStoreWord(const CodeBlockInstruction& cbi, const Value& address, const Value& value);
  void EmitPGXPShift(const CodeBlockInstruction& cbi, const Value& rt, const Value& shamt);
  void EmitPGXPMultiplyDivide(const CodeBlockInstruction& cbi, void (*function)(uint32_t, uint32_t, uint32_t),
                              const Value& rs, const Value& rt);

  /// Emits the call of the function that does the whole of an instruction for PGXP.
  using PGXPCall = std::function<void()>;
  /// What is known of the state of a register while the block is compiled, which saves checks.
  enum class PGXPKnown : uint8_t
  {
    Nothing,
    NotPrecise,
    Integer,
    Unknown
  };
  template<typename FunctionType, typename... Values>
  void EmitPGXPFunctionCall(const FunctionType function, const Values&... values)
  {
    EmitStorePGXPStates();
    m_call_uses_ticks = false;
    EmitFunctionCall(nullptr, function, values...);
    m_call_uses_ticks = true;
    EmitLoadPGXPStates();
  }
  void EmitRaiseException(const Value& cause, const Value& epc);
  void EmitStorePGXPStates();
  void EmitLoadPGXPStates();
  void EmitPGXPThunks();
  void EmitPGXPFarCode(LabelType* label, const PGXPCall& call, const void* resume = nullptr);
  LabelType* EmitPGXPPreciseCheck(std::initializer_list<uint32_t> regs);
  void ForgetPGXPStates();
  void EmitPGXPSetInteger(uint32_t reg);
  void EmitPGXPSetUnknown(uint32_t reg);
  void EmitPGXPCopyState(uint32_t target, uint32_t source);
  void EmitPGXPOperation(std::initializer_list<uint32_t> targets, uint32_t rs, uint32_t rt, bool keep_unknown,
                         const Value* word, uint32_t lost_bits, const PGXPCall& call);
  void EmitPGXPMove(uint32_t target, uint32_t source, const Value& value);
  vixl::aarch64::MemOperand EmitPGXPMemoryState(const Value& address);
  void EmitPGXPMemoryIndex(const Value& address);
  void EmitPGXPLoadedState(uint32_t rt, const vixl::aarch64::Register& state, bool now);
  void EmitPGXPLoadedInteger(uint32_t rt, bool now);
  void EmitPGXPLoadByte(uint32_t rt, bool now);
  void EmitPGXPLoadHalfWord(uint32_t rt, const Value& address, bool now, const PGXPCall& call);
  void EmitPGXPLoadWord(uint32_t rt, const Value& address, const Value& value, bool now);
  void EmitPGXPLoadGTE(uint32_t rt, uint32_t reg, bool control, const Value& value, bool now);
  void EmitPGXPStoreGTE(uint32_t reg, bool control, bool half, uint32_t source, const Value* address,
                        const Value& value, const PGXPCall& call);
  void EmitPGXPWriteGTE(const CodeBlockInstruction& cbi, const Value* address, const Value& value);
  void EmitPGXPStorePart(uint32_t rt, const Value& address, RegSize size, const PGXPCall& call);
  void EmitPGXPStoreWord(uint32_t rt, bool from_gte, const Value& address, const Value& value, const PGXPCall& call);
  void TruncateBlockAtCurrentInstruction();
  void AddPendingCycles();
  void AddGTETicks(TickCount ticks);
  void StallUntilGTEComplete();
  void PrepareForUnknownTicks();

  Value CalculatePC(uint32_t offset = 0);
  Value GetCurrentInstructionPC(uint32_t offset = 0);
  void WriteNewPC(const Value& value, bool commit);

  Value DoGTERegisterRead(uint32_t index);
  void DoGTERegisterWrite(uint32_t index, const Value& value);

  //////////////////////////////////////////////////////////////////////////
  // Instruction Code Generators
  //////////////////////////////////////////////////////////////////////////
  bool CompileInstruction(const CodeBlockInstruction& cbi);
  bool Compile_Fallback(const CodeBlockInstruction& cbi);
  bool Compile_Bitwise(const CodeBlockInstruction& cbi);
  bool Compile_Shift(const CodeBlockInstruction& cbi);
  bool Compile_Load(const CodeBlockInstruction& cbi);
  bool Compile_Store(const CodeBlockInstruction& cbi);
  bool Compile_LoadLeftRight(const CodeBlockInstruction& cbi);
  bool Compile_StoreLeftRight(const CodeBlockInstruction& cbi);
  bool Compile_MoveHiLo(const CodeBlockInstruction& cbi);
  bool Compile_Add(const CodeBlockInstruction& cbi);
  bool Compile_Subtract(const CodeBlockInstruction& cbi);
  bool Compile_Multiply(const CodeBlockInstruction& cbi);
  bool Compile_Divide(const CodeBlockInstruction& cbi);
  bool Compile_SignedDivide(const CodeBlockInstruction& cbi);
  bool Compile_SetLess(const CodeBlockInstruction& cbi);
  bool Compile_Branch(const CodeBlockInstruction& cbi);
  bool CanKeepIndirectTarget(const CodeBlockInstruction& cbi, Reg lr_reg) const;
  bool CompileDirectBranch(const CodeBlockInstruction& cbi, Condition condition, const Value& lhs, const Value& rhs,
                           Reg lr_reg, uint32_t target);
  bool Compile_lui(const CodeBlockInstruction& cbi);
  bool Compile_cop0(const CodeBlockInstruction& cbi);
  bool Compile_cop2(const CodeBlockInstruction& cbi);

  JitCodeBuffer* m_code_buffer;
  CodeBlock* m_block = nullptr;
  const CodeBlockInstruction* m_block_start = nullptr;
  const CodeBlockInstruction* m_block_end = nullptr;
  const CodeBlockInstruction* m_current_instruction = nullptr;
  RegisterCache m_register_cache;
  CodeEmitter m_near_emitter;
  CodeEmitter m_far_emitter;
  CodeEmitter* m_emit;

  TickCount m_delayed_cycles_add = 0;

  // The registers whose address in the fastmem region is in RHOSTBASE0 and up, and which of them the access that is
  // being compiled goes through.
  static constexpr uint32_t NUM_HOST_BASES = 2;
  std::array<Reg, NUM_HOST_BASES> m_host_bases{Reg::count, Reg::count};
  uint32_t m_last_host_base = 0;
  HostReg m_access_base = HostReg_Invalid;
  bool m_call_uses_ticks = true;
  TickCount m_gte_done_cycle = 0;

  LabelType m_load_delay_entry;
  LabelType m_load_delay_done;

  struct FarCodeLabel
  {
    LabelType label;
    const void* target = nullptr;
  };
  std::deque<FarCodeLabel> m_far_code_labels;

  uint32_t m_pc = 0;
  bool m_pc_valid = false;
  bool m_block_linked = false;
  Reg m_indirect_target = Reg::count; // holds the PC of the next block, which isn't stored

  // Set for a block that jumps to itself and does the same on every pass until an event changes what it reads.
  struct IdleLoop
  {
    TickCount ticks = 0; // of one pass, 0 if the block is not such a loop
    std::vector<std::pair<Reg, uint32_t>> addresses; // base and offset of loads that have to be in RAM
  };
  void AnalyzeIdleLoop();
  IdleLoop m_idle_loop;

  // whether various flags need to be reset.
  bool m_current_instruction_in_branch_delay_slot_dirty = false;
  bool m_branch_was_taken_dirty = false;
  bool m_current_instruction_was_branch_taken_dirty = false;
  bool m_load_delay_dirty = false;
  bool m_next_load_delay_dirty = false;
  bool m_pgxp_load_delay_updated = false;
  bool m_pgxp_load_finished = false;      // the load before this instruction has its precise value already
  bool m_pgxp_next_load_finished = false; // this one has
  std::array<PGXPKnown, PGXP::NUM_CPU_REGISTERS> m_pgxp_known = {};
  bool m_gte_busy_cycles_dirty = false;

  bool m_cop2_enabled_checked = false;

  void EmitCOP2EnabledCheck(const CodeBlockInstruction& cbi);

  //////////////////////////////////////////////////////////////////////////
  // Speculative Constants
  //////////////////////////////////////////////////////////////////////////
  struct SpeculativeConstants
  {
    std::array<SpeculativeValue, static_cast<uint8_t>(Reg::count)> regs;
    std::unordered_map<PhysicalMemoryAddress, SpeculativeValue> memory;
    SpeculativeValue cop0_sr;
  };

  void InitSpeculativeRegs();
  void InvalidateSpeculativeValues();
  SpeculativeValue SpeculativeReadReg(Reg reg);
  void SpeculativeWriteReg(Reg reg, SpeculativeValue value);
  SpeculativeValue SpeculativeReadMemory(uint32_t address);
  void SpeculativeWriteMemory(VirtualMemoryAddress address, SpeculativeValue value);
  bool SpeculativeIsCacheIsolated();

  SpeculativeConstants m_speculative_constants;
};

} // namespace CPU::Recompiler
