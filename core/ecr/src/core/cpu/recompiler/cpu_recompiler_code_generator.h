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

/// Registers that a function saves itself although they are the caller's: x9 to x15 with ECR_JIT_CALL.
template<typename FunctionType>
inline constexpr uint32_t REGISTERS_PRESERVED_BY_CALL = 0;
template<typename Result, typename... Args>
inline constexpr uint32_t REGISTERS_PRESERVED_BY_CALL<Result (ECR_JIT_CALL*)(Args...)> = 0xFE00;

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
  static void BackpatchInstruction(void* pc, uint32_t bits);

  /// Points a conditional branch at the target, or at the other one if the target is too far away for it.
  static void BackpatchConditionalBranch(void* pc, const void* target, const void* near_target);
  static void InvertConditionalBranch(void* pc);
  /// The test between the conditional branch and the exits, if the branch has compared unless there is an event.
  static bool IsEventTest(const void* pc);
  static bool IsBranchTo(const void* pc, const void* target);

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
  void EmitBlockExit(uint32_t pc, bool leaves_load_delay, void* host_branch_pc = nullptr, const Value& load = Value());
  /// Goes to the block at the PC in the register. That is lost, except for its upper 30 bits in w10.
  void EmitBlockLookup(HostReg pc, bool leaves_load_delay);

  // Generated code has pending_ticks - downcount in a register, and pending_ticks in memory is out of date. A function
  // that reads or changes either of them is called between these two.
  void EmitStoreTicks();
  void EmitLoadTicks();
  void EmitAddTicks(TickCount ticks);
  void EmitAddTicks(const Value& ticks);
  void EmitClearDowncount();
  /// The registers of PINNED_REGISTERS to or from the CPU structure, around functions that use guest registers.
  void EmitStorePinnedRegisters();
  void EmitLoadPinnedRegisters();
  void EmitCopyPinnedRegisters(bool store);
  void EmitCommitLoadDelay();
  void EmitPinnedRegisterThunks();
  /// Lets the last instruction write its result to another register, if from_reg is its result.
  bool ChangeTargetOfLastInstruction(HostReg from_reg, HostReg to_reg);
  void EmitCallWithTicks(const void* ptr);
  /// AddPendingCycles() that leaves with "greater or equal" if there is an event to run.
  void EmitAddPendingCyclesAndTestEvents();
  /// The branch at the end of a block and the test for events in one: the branch isn't taken if there is an event, and the
  /// way that goes on tests for it. Returns where the conditional branch is.
  static bool CanCompareUnlessEvent(Condition condition, const Value& rhs);
  void* EmitCompareUnlessEvent(Condition condition, HostReg lhs, const Value& rhs, LabelType* taken, LabelType* event);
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
  void EmitNot(HostReg to_reg, HostReg from_reg, RegSize size);
  /// The part of lwl, lwr, swl and swr between the memory access and the end. Before it, mem has the aligned word from the
  /// memory, and after it the new value of the register, or the word to store.
  void EmitMergeLeftRight(Instruction instruction, HostReg mem, const Value& base, const Value& reg);
  void EmitCountLeadingSignBits(HostReg to_reg, HostReg from_reg);
  void EmitGTECommand(const GTE::Instruction inst, GTE::InstructionImpl func);
  void EmitReadGTEColor(HostReg to_reg);
  void EmitSetConditionResult(HostReg to_reg, RegSize to_size, Condition condition);

  void EmitLoadGuestRegister(HostReg host_reg, Reg guest_reg);
  void EmitStoreGuestRegister(Reg guest_reg, const Value& value);
  bool HasInterpreterLoadDelay() const { return m_load_delay_dirty; }
  void EmitLoadGuestRegisterPair(Reg first, HostReg first_host_reg, HostReg second_host_reg); // and the one after it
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

  Value AllocateLoadResult(RegSize size);

  // Automatically generates an exception handler.
  Value EmitLoadGuestMemory(const CodeBlockInstruction& cbi, const Value& address, const SpeculativeValue& address_spec,
                            RegSize size, bool sign_extend = false);
  /// Loads and stores that follow each other often go through the same register. Its address in the fastmem region is
  /// worked out once for all of them, which leaves one instruction for each. Returns false if the usual way is better.
  bool EmitHostBase(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec);
  /// The address of a load or store, or nothing if it goes through a host base.
  Value EmitAddress(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec);
  /// The same for an address in the RAM that is known already: one base for the variables in a page of 4 KB.
  vixl::aarch64::MemOperand EmitConstantRAMOperand(uint32_t address);
  /// How many instructions from here on don't need the value of the register, counted from the one that is being compiled.
  uint32_t GetDistanceToNextRead(Reg reg) const;
  void ForgetHostBase(Reg reg);
  void ForgetHostBases();
  void EmitLoadGuestRAMFastmem(const Value& address, RegSize size, Value& result, bool sign_extend = false);
  /// Whether it is an access to the scratchpad that needs no checks: it faults if the address is another one.
  bool CanUseScratchpadRegion(const SpeculativeValue& address_spec) const;
  void EmitSlowAddressFromHostBase(const CodeBlockInstruction& cbi, HostReg base, bool scratchpad);
  bool CanEmitScratchpadAccess(const Value& address, const SpeculativeValue& address_spec) const;
  void EmitScratchpadAccess(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend,
                            LabelType* not_scratchpad, LabelType* isolated);
  void EmitRAMAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend,
                              bool add_ticks, LabelType* not_ram);
  void EmitMemoryAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store, bool sign_extend,
                                 bool ram_ticks_counted);
  void EmitLoadGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                     Value& result, bool sign_extend);
  void EmitStoreGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                      const Value& value);
  void EmitLoadGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size, Value& result,
                                  bool sign_extend, bool scratchpad);
  void EmitLoadGuestMemorySlowmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size, Value& result,
                                  bool in_far_code, bool sign_extend = false);
  void EmitStoreGuestMemory(const CodeBlockInstruction& cbi, const Value& address, const SpeculativeValue& address_spec,
                            RegSize size, const Value& value);
  void EmitStoreGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                   const Value& value, bool scratchpad);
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

  template<typename FunctionType, typename... Values>
  void EmitFunctionCall(Value* return_value, const FunctionType ptr, const Values&... args)
  {
    m_register_cache.SetPreservedByCall(REGISTERS_PRESERVED_BY_CALL<FunctionType>);
    EmitFunctionCallPtr(return_value, reinterpret_cast<const void**>(ptr), args...);
    m_register_cache.SetPreservedByCall(0);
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
  /// Adds or subtracts, and raises an exception if it overflows. If the result replaces one of the operands in a host
  /// register that belongs to the guest register, it goes there at once, and the exception puts the operand back.
  Value EmitOverflowingOperation(const CodeBlockInstruction& cbi, bool subtract, Reg dest, const Value& lhs,
                                 const Value& rhs);
  void EmitExceptionInFarCode(const CodeBlockInstruction& cbi, Exception excode,
                              const std::function<void()>& before = {});
  void GenerateExceptionExit(const CodeBlockInstruction& cbi, Exception excode,
                             Condition condition = Condition::Always,
                             const std::function<void()>& before = {});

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
  bool EmitFarCodeLabels(); // false if the block has become too large for its branches

  /// tbnz reaches only 32 KB, which a long block may exceed.
  void EmitBranchIfBitSetToFarCode(HostReg reg, uint32_t bit, LabelType* label);
  void EmitBranchIfBitToFarCode(HostReg reg, uint32_t bit, bool set, LabelType* label);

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
  /// The states of registers that are known while the block is compiled are written later, many of them never: before
  /// something else reads them, and at the end of the block. m_pgxp_known has them until then.
  struct PGXPPendingStates
  {
    uint64_t integer = 0; // all bits of the state in PGXP::Data::register_states
    uint64_t unknown = 0; // the lower bit of it
  };
  void EmitPGXPPendingStates(const PGXPPendingStates& states);
  /// Writes all of them. A path that only some of the runs of a block take must not be the only one that does.
  void FlushPGXPStates();
  void FlushPGXPState(uint32_t reg);
  void DropPendingPGXPState(uint32_t reg);
  LabelType* AddPGXPFarCodeLabel();
  void EmitStorePGXPStates();
  void EmitLoadPGXPStates();
  void EmitPGXPThunks();
  void EmitPGXPFarCode(LabelType* label, const PGXPCall& call, const void* resume = nullptr);
  LabelType* EmitPGXPPreciseCheck(std::initializer_list<uint32_t> regs);
  void FindUsedPGXPStates();
  bool IsPGXPStateUsed(uint32_t reg) const;
  void ForgetPGXPStates();
  /// at_once: there is far code that writes the state of the same register and comes back.
  void EmitPGXPSetInteger(uint32_t reg, bool at_once = false);
  void EmitPGXPSetUnknown(uint32_t reg, bool at_once = false);
  void EmitPGXPCopyState(uint32_t target, uint32_t source, bool at_once);
  void EmitPGXPOperation(std::initializer_list<uint32_t> targets, uint32_t rs, uint32_t rt, bool keep_unknown,
                         const Value* word, uint32_t lost_bits, const PGXPCall& call);
  void EmitPGXPMove(uint32_t target, uint32_t source, const Value& value);
  vixl::aarch64::MemOperand EmitPGXPMemoryState(const Value& address);
  void EmitReturnFromFarCode(const void* resume = nullptr);

  /// The last fastmem access to a word through a host base, which the next instruction can be merged with: ldp or stp.
  struct MergeableAccess
  {
    const void* host_pc = nullptr; // of its only instruction, null if there is none
    int32_t offset;
    HostReg base;
    HostReg value;
    bool store;
    std::vector<void*> far_returns; // the jumps from the slow path back to the block
  };
  MergeableAccess m_mergeable_access;
  bool m_collect_far_returns = false;
  /// Makes one instruction of the last access and of this one if they are next to each other. The slow path of the first
  /// then goes on with that of the second, which has to be emitted right after this.
  bool MergeWithLastAccess(HostReg base, int32_t offset, HostReg value, bool store);
  void StartMergeableAccess(HostReg base, int32_t offset, HostReg value, bool store, const void* host_pc);
  bool IsFollowedByNeighbour(const CodeBlockInstruction& cbi) const;
  void EmitPGXPMemoryIndex(const Value& address);

  /// Calls a function for a memory access.
  template<typename FunctionType>
  void EmitPGXPMemoryCall(const FunctionType function, uint32_t bits, const Value& value, const Value& address)
  {
    if (m_pgxp_access_base != HostReg_Invalid)
      EmitPGXPFunctionCall(function, Value::FromConstantU32(bits), value, EmitPGXPSlowAddress());
    else
      EmitPGXPFunctionCall(function, Value::FromConstantU32(bits), value, address);
  }
  Value EmitPGXPSlowAddress();
  void EmitPGXPLoadedState(uint32_t rt, const vixl::aarch64::Register& state, bool now);
  void EmitPGXPLoadedInteger(uint32_t rt, bool now, bool at_once);
  vixl::aarch64::Register EmitPGXPReadState(uint32_t reg);
  void EmitBranchIfPGXPPrecise(uint32_t reg, LabelType* label);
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
  bool IsSignedHalf(Reg reg) const;
  void DoGTERegisterWrite(uint32_t index, const Value& value, bool is_signed_half = false);

  //////////////////////////////////////////////////////////////////////////
  // Instruction Code Generators
  //////////////////////////////////////////////////////////////////////////
  bool CompileInstruction(const CodeBlockInstruction& cbi);
  bool Compile_Fallback(const CodeBlockInstruction& cbi);
  bool Compile_Bitwise(const CodeBlockInstruction& cbi);
  bool Compile_Shift(const CodeBlockInstruction& cbi);

  // Some bits of a register, which end up at another place. A shift by a constant is that, an AND with a run of ones too,
  // and so are several of them in a row. They are done together with the instruction that needs the result, if nothing
  // else looks at it.
  struct FusedShift
  {
    Reg source = Reg::count;
    Reg target = Reg::count; // has an old value until something else writes it
    uint32_t first_bit = 0;
    uint32_t num_bits = 32;
    uint32_t shift = 0;       // to the left
    bool sign_extend = false; // above the bits; there is something above them if this is set
    bool IsOneInstruction() const { return first_bit == 0 || shift == 0 || (first_bit == shift && !sign_extend); }
  };
  static uint32_t CalculateFusedShift(const FusedShift& shift, uint32_t value);
  static bool AddToFusedShift(FusedShift* shift, const Instruction instruction);
  bool CanFuseOperand(const Instruction instruction, Reg operand) const;
  bool Compile_FusedShift(const CodeBlockInstruction& cbi);
  bool DelayShift(const CodeBlockInstruction& cbi, const FusedShift& shift, const SpeculativeValue& result_spec);
  void EmitFusedShift(HostReg to_reg, HostReg from_reg, const FusedShift& shift);
  void EmitFusedOperation(HostReg to_reg, HostReg lhs_reg, HostReg source_reg, InstructionFunct operation,
                          const FusedShift& shift);
  std::vector<FusedShift> m_fused_shifts; // of the operand of each instruction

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
  bool CanWriteLoadNow(Reg reg) const;
  void EmitStoreLoadAtBlockEnd(Reg reg, HostReg value);
  /// The one instruction that writes a value to a guest register that is not in the cache.
  uint32_t GetWriteInstruction(Reg reg, HostReg value) const;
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
  std::array<bool, NUM_HOST_BASES> m_host_base_is_scratchpad{};
  // Of the address for a base of a page, which has Reg::pc, otherwise the upper part of the offsets. The base of the
  // scratchpad region itself has Reg::npc.
  std::array<int32_t, NUM_HOST_BASES> m_host_base_pages{};
  bool IsHostBaseUsedLater(uint32_t index) const;
  /// Makes the base to replace the last one: one that nothing needs any more, otherwise the one used longest ago.
  bool ReplaceHostBase(bool only_if_unused);
  HostReg EmitScratchpadRegionBase();
  uint32_t m_last_host_base = 0;
  HostReg m_access_base = HostReg_Invalid;
  int32_t m_access_page = 0; // which part of the offset is in the base already

  // The same for what PGXP does with the access, before it or after it.
  HostReg m_pgxp_access_base = HostReg_Invalid;
  bool m_pgxp_access_is_scratchpad = false;

  // The guest register whose value RARG4 has turned into a pointer to the state, or Reg::count. See EmitPGXPMemoryState().
  Reg m_pgxp_state_base = Reg::count;
  uint32_t m_pgxp_aligned_registers = 0; // the ones that have been the address of a word
  bool IsPGXPStateBaseUsedLater(Reg reg) const;
  HostReg m_load_result_reg = HostReg_Invalid; // where the load that is being compiled puts its value, if not in a new one
  bool m_call_uses_ticks = true;
  TickCount m_gte_done_cycle = 0;


  struct FarCodeLabel
  {
    LabelType label;
    const void* target = nullptr;
  };
  std::deque<FarCodeLabel> m_far_code_labels;
  ptrdiff_t m_first_short_branch = -1; // the offset of the first branch to them that doesn't reach far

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
  PGXPPendingStates m_pgxp_pending;
  std::vector<uint32_t> m_pgxp_used; // the registers with a state that something looks at after each instruction
  std::vector<std::pair<LabelType*, PGXPPendingStates>> m_pgxp_far_labels; // with what was pending at the branch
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
