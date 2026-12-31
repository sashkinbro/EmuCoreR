#include "core/cpu/cpu_code_cache.h"
#include "common/memory/page_fault_handler.h"
#include "common/util/log.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/cpu/pgxp.h"
#include "core/system/bus.h"
#include "core/system/debug_stats.h"
#include "core/system/settings.h"
#include "core/system/system.h"
#include "core/system/timing_event.h"
#include <algorithm>
#include <cstring>
#include <map>
Log_SetChannel(CPU::CodeCache);

#include "core/cpu/recompiler/cpu_recompiler_code_generator.h"

namespace CPU::CodeCache {

static constexpr bool USE_BLOCK_LINKING = true;

// Fall blocks back to interpreter if we recompile more than 20 times within 100 frames.
static constexpr uint32_t RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER = 100;
static constexpr uint32_t RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER = 20;

// Other code may be loaded to the same address, so what is left to the interpreter is tried again after this long.
static constexpr uint32_t INTERPRETED_FRAMES_TO_TRY_AGAIN = 300;
static constexpr uint32_t INVALIDATE_THRESHOLD_TO_DISABLE_LINKING = 10;
static constexpr uint32_t INVALIDATE_THRESHOLD_TO_ENABLE_LINKING = 300;

static constexpr uint32_t RECOMPILER_CODE_CACHE_SIZE = 32 * 1024 * 1024;
static constexpr uint32_t RECOMPILER_FAR_CODE_CACHE_SIZE = 16 * 1024 * 1024;
#define CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM 10

// Kept free for the next block: 512 bytes for each instruction of the longest one.
static constexpr uint32_t MAX_BLOCK_INSTRUCTIONS = 1024;
static constexpr uint32_t MAX_BLOCK_CODE_SIZE = MAX_BLOCK_INSTRUCTIONS * 512;

static constexpr uint32_t RECOMPILER_GUARD_SIZE = HOST_PAGE_SIZE;
alignas(Recompiler::CODE_STORAGE_ALIGNMENT) static uint8_t
  s_code_storage[RECOMPILER_CODE_CACHE_SIZE + RECOMPILER_FAR_CODE_CACHE_SIZE];

static JitCodeBuffer s_code_buffer;
static FastMapTable s_fast_map[FAST_MAP_TABLE_COUNT];

// Most 64 KiB slots never hold a block, so they share one of two tables that are never written once filled: every
// entry of the first interprets, every entry of the second compiles. A slot gets a table of its own with its first block.
static std::unique_ptr<CodeBlock::HostCodePointer[]> s_fast_map_shared_tables;
static std::unordered_map<uint32_t, std::unique_ptr<CodeBlock::HostCodePointer[]>> s_fast_map_tables;

static DispatcherFunction s_asm_dispatcher;

// What the lookup table holds for code that isn't compiled, and for addresses without code.
static CodeBlock::HostCodePointer s_compile_entry;
static CodeBlock::HostCodePointer s_invalid_entry;

static FastMapTable DecodeFastMapPointer(uint32_t slot, FastMapTable ptr)
{
  return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) + (static_cast<uint64_t>(slot) << 17));
}

static FastMapTable EncodeFastMapPointer(uint32_t slot, FastMapTable ptr)
{
  return reinterpret_cast<FastMapTable>(reinterpret_cast<uint8_t*>(ptr) - (static_cast<uint64_t>(slot) << 17));
}

static CodeBlock::HostCodePointer* OffsetFastMapPointer(FastMapTable fake_ptr, uint32_t pc)
{
  uint8_t* fake_byte_ptr = reinterpret_cast<uint8_t*>(fake_ptr);
  return reinterpret_cast<CodeBlock::HostCodePointer*>(fake_byte_ptr + (static_cast<uint64_t>(pc) << 1));
}

static void CompileDispatcher();

static FastMapTable GetInvalidFastMapTable()
{
  return s_fast_map_shared_tables.get();
}

static FastMapTable GetCompileFastMapTable()
{
  return s_fast_map_shared_tables.get() + FAST_MAP_TABLE_SIZE;
}

static void FillSharedFastMapTables()
{
  std::fill_n(GetInvalidFastMapTable(), FAST_MAP_TABLE_SIZE, s_invalid_entry);
  std::fill_n(GetCompileFastMapTable(), FAST_MAP_TABLE_SIZE, s_compile_entry);
}

static void AllocateFastMap()
{
  static constexpr VirtualMemoryAddress ranges[][2] = {
    {0x00000000, 0x00800000}, // RAM
    {0x1F000000, 0x1F800000}, // EXP1
    {0x1FC00000, 0x1FC80000}, // BIOS

    {0x80000000, 0x80800000}, // RAM
    {0x9F000000, 0x9F800000}, // EXP1
    {0x9FC00000, 0x9FC80000}, // BIOS

    {0xA0000000, 0xA0800000}, // RAM
    {0xBF000000, 0xBF800000}, // EXP1
    {0xBFC00000, 0xBFC80000}  // BIOS
  };

  if (!s_fast_map_shared_tables)
  {
    s_fast_map_shared_tables = std::make_unique<CodeBlock::HostCodePointer[]>(FAST_MAP_TABLE_SIZE * 2);
  }
  FillSharedFastMapTables();

  // Everything outside the ranges is unreachable.
  s_fast_map_tables.clear();
  for (uint32_t i = 0; i < FAST_MAP_TABLE_COUNT; i++)
    s_fast_map[i] = EncodeFastMapPointer(i, GetInvalidFastMapTable());

  for (const auto& range : ranges)
  {
    for (uint32_t slot = range[0] >> FAST_MAP_TABLE_SHIFT; slot <= (range[1] >> FAST_MAP_TABLE_SHIFT); slot++)
      s_fast_map[slot] = EncodeFastMapPointer(slot, GetCompileFastMapTable());
  }
}

static void ResetFastMap()
{
  for (const auto& it : s_fast_map_tables)
    s_fast_map[it.first] = EncodeFastMapPointer(it.first, GetCompileFastMapTable());
  s_fast_map_tables.clear();
}

static void FreeFastMap()
{
  std::memset(s_fast_map, 0, sizeof(s_fast_map));
  s_fast_map_tables.clear();
  s_fast_map_shared_tables.reset();
}

static void SetFastMap(uint32_t pc, void* entry)
{
  const CodeBlock::HostCodePointer function = reinterpret_cast<CodeBlock::HostCodePointer>(entry);
  if (!s_fast_map_shared_tables)
    return;

  const uint32_t slot = pc >> FAST_MAP_TABLE_SHIFT;
  const FastMapTable table = DecodeFastMapPointer(slot, s_fast_map[slot]);
  if (table == GetInvalidFastMapTable())
    return;

  if (table == GetCompileFastMapTable())
  {
    if (function == s_compile_entry)
      return;

    std::unique_ptr<CodeBlock::HostCodePointer[]> new_table(new CodeBlock::HostCodePointer[FAST_MAP_TABLE_SIZE]);
    std::fill_n(new_table.get(), FAST_MAP_TABLE_SIZE, s_compile_entry);
    s_fast_map[slot] = EncodeFastMapPointer(slot, new_table.get());
    s_fast_map_tables[slot] = std::move(new_table);
  }

  *OffsetFastMapPointer(s_fast_map[slot], pc) = function;
}

using BlockMap = std::unordered_map<uint32_t, CodeBlock*>;
using HostCodeMap = std::map<CodeBlock::HostCodePointer, CodeBlock*>;

/// Returns the block key for the current execution state.
static CodeBlockKey GetNextBlockKey();

/// Looks up the block in the cache if it's already been compiled.
static CodeBlock* LookupBlock(CodeBlockKey key, bool allow_flush);

/// Can the current block execute? This will re-validate the block if necessary.
/// The block can also be flushed if recompilation failed, so ignore the pointer if false is returned.
static bool RevalidateBlock(CodeBlock* block, bool allow_flush);

static bool CompileBlock(CodeBlock* block, bool allow_flush);

/// Collects the instructions of the block. Returns false if they can't be compiled.
static bool ReadBlock(CodeBlock* block);

/// The instruction cache for a block at the PC that is about to be interpreted, the same as for a compiled one.
static void ChargeInterpretedBlock();
static void RemoveReferencesToBlock(CodeBlock* block);
static void AddBlockToPageMap(CodeBlock* block);
static void RemoveBlockFromPageMap(CodeBlock* block, uint32_t page_to_skip = UINT32_MAX);

/// Link block from to to. Returns the successor index.
static void LinkBlock(CodeBlock* from, CodeBlock* to, const CodeBlock::Exit* exit);

/// Unlink all blocks which point to this block, and any that this block links to.
static void UnlinkBlock(CodeBlock* block);

static void ClearState();

static BlockMap s_blocks;
static std::unordered_map<uint32_t, uint32_t> s_interpreted_frame_numbers; // of the null blocks
static std::array<std::vector<CodeBlock*>, Bus::RAM_8MB_CODE_PAGE_COUNT> m_ram_block_map;

// A bit for every word of RAM that a valid block was compiled from. Pages are too coarse for this: games keep data next to
// their code.
static std::array<uint64_t, Bus::RAM_8MB_SIZE / sizeof(uint32_t) / 64> s_ram_code_words = {};

static HostCodeMap s_host_code_map;

static void AddBlockToHostCodeMap(CodeBlock* block);
static void RemoveBlockFromHostCodeMap(CodeBlock* block);

static bool InitializeFastmem();
static void ShutdownFastmem();
static Common::PageFaultHandler::HandlerResult LUTPageFaultHandler(void* exception_pc, void* fault_address,
                                                                   bool is_write);
static Common::PageFaultHandler::HandlerResult MMapPageFaultHandler(void* exception_pc, void* fault_address,
                                                                    bool is_write);

void Initialize()
{
  if (!g_settings.IsUsingRecompiler())
    return;

  if (!s_code_buffer.Initialize(s_code_storage, sizeof(s_code_storage), RECOMPILER_FAR_CODE_CACHE_SIZE,
                                RECOMPILER_GUARD_SIZE))
  {
    Log_ErrorPrintf("Failed to make the code buffer executable, using the interpreter");
    g_settings.cpu_execution_mode = CPUExecutionMode::CachedInterpreter;
    return;
  }

  // Generated code relies on the mode, so without the handler there has to be none.
  if (g_settings.IsUsingFastmem() && !InitializeFastmem())
    g_settings.cpu_fastmem_mode = CPUFastmemMode::Disabled;

  CompileDispatcher();
  AllocateFastMap();
}

void ClearState()
{
  Bus::ClearRAMCodePageFlags();
  s_ram_code_words.fill(0);
  for (auto& it : m_ram_block_map)
    it.clear();

  for (const auto& it : s_blocks)
    delete it.second;

  s_blocks.clear();
  s_interpreted_frame_numbers.clear();
  s_host_code_map.clear();
  s_code_buffer.Reset();
  ResetFastMap();
}

void Shutdown()
{
  ClearState();
  ShutdownFastmem();
  FreeFastMap();
  s_code_buffer.Destroy();
}

template<PGXPMode pgxp_mode>
static void ExecuteImpl()
{
  CodeBlockKey next_block_key;

  FinishBranchDelaySlot();

  g_using_interpreter = false;
  g_state.frame_done = false;

  while (!g_state.frame_done)
  {
    if (HasPendingInterrupt())
    {
      SafeReadInstruction(g_state.regs.pc, &g_state.next_instruction.bits);
      DispatchInterrupt();
    }

    TimingEvents::UpdateCPUDowncount();

    next_block_key = GetNextBlockKey();
    while (g_state.pending_ticks < g_state.downcount)
    {
      CodeBlock* block = LookupBlock(next_block_key, true);
      if (!block)
      {
        ChargeInterpretedBlock();
        InterpretUncachedBlock<pgxp_mode>();
        next_block_key = GetNextBlockKey();
        continue;
      }

    reexecute_block:
      if (g_settings.cpu_recompiler_icache)
        CheckAndUpdateICacheTags(block->icache_line_count, block->uncached_fetch_ticks);

      InterpretCachedBlock<pgxp_mode>(*block);

      if (g_state.pending_ticks >= g_state.downcount)
        break;
      else if (!USE_BLOCK_LINKING)
        continue;

      next_block_key = GetNextBlockKey();
      if (next_block_key.bits == block->key.bits)
      {
        // we can jump straight to it if there's no pending interrupts
        // ensure it's not a self-modifying block
        if (!block->invalidated || RevalidateBlock(block, true))
          goto reexecute_block;
      }
      else if (!block->invalidated)
      {
        // Try to find an already-linked block.
        // TODO: Don't need to dereference the block, just store a pointer to the code.
        for (const CodeBlock::LinkInfo& li : block->link_successors)
        {
          CodeBlock* linked_block = li.block;
          if (linked_block->key.bits == next_block_key.bits)
          {
            if (linked_block->invalidated && !RevalidateBlock(linked_block, true))
            {
              // CanExecuteBlock can result in a block flush, so stop iterating here.
              break;
            }

            // Execute the linked block
            block = linked_block;
            goto reexecute_block;
          }
        }

        // No acceptable blocks found in the successor list, try a new one.
        CodeBlock* next_block = LookupBlock(next_block_key, false);
        if (next_block)
        {
          // Link the previous block to this new block if we find a new block.
          LinkBlock(block, next_block, nullptr);
          block = next_block;
          goto reexecute_block;
        }
      }
    }

    TimingEvents::RunEvents();
  }

  // in case we switch to interpreter...
  g_state.regs.npc = g_state.regs.pc;
}

void Execute()
{
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      ExecuteImpl<PGXPMode::CPU>();
    else
      ExecuteImpl<PGXPMode::Memory>();
  }
  else
  {
    ExecuteImpl<PGXPMode::Disabled>();
  }
}

void CompileDispatcher()
{
  const CodeBlock::HostCodePointer old_compile_entry = s_compile_entry;
  const CodeBlock::HostCodePointer old_invalid_entry = s_invalid_entry;
  Recompiler::CodeGenerator cg(&s_code_buffer);
  s_asm_dispatcher = cg.CompileDispatcher(&s_compile_entry, &s_invalid_entry);

  // After a flush the dispatcher is generated again at the same place, so this isn't expected to change.
  if (s_fast_map_shared_tables && (s_compile_entry != old_compile_entry || s_invalid_entry != old_invalid_entry))
    FillSharedFastMapTables();
}

FastMapTable* GetFastMapPointer()
{
  return s_fast_map;
}

void ExecuteRecompiler()
{
  FinishBranchDelaySlot();

  g_using_interpreter = false;
  g_state.frame_done = false;

  s_asm_dispatcher();

  // in case we switch to interpreter...
  g_state.regs.npc = g_state.regs.pc;
}

void Reinitialize()
{
  ClearState();

  ShutdownFastmem();
  s_code_buffer.Destroy();

  Initialize();
}

void Flush()
{
  ClearState();
  if (g_settings.IsUsingRecompiler())
    CompileDispatcher();
}

CodeBlockKey GetNextBlockKey()
{
  CodeBlockKey key = {};
  key.SetPC(g_state.regs.pc);
  key.user_mode = InUserMode();
  return key;
}

// assumes it has already been unlinked
static void FallbackExistingBlockToInterpreter(CodeBlock* block)
{
  DEBUG_COUNT(BlocksToInterpreter);

  // Replace with null so we don't try to compile it again.
  s_blocks.emplace(block->key.bits, nullptr);
  s_interpreted_frame_numbers[block->key.bits] = System::GetFrameNumber();
  delete block;
}

CodeBlock* LookupBlock(CodeBlockKey key, bool allow_flush)
{
  BlockMap::iterator iter = s_blocks.find(key.bits);
  if (iter != s_blocks.end())
  {
    // ensure it hasn't been invalidated
    CodeBlock* existing_block = iter->second;
    if (existing_block)
    {
      if (!existing_block->invalidated)
        return existing_block;

      // if compilation fails or we're forced back to the interpreter, bail out
      return RevalidateBlock(existing_block, allow_flush) ? existing_block : nullptr;
    }

    if ((System::GetFrameNumber() - s_interpreted_frame_numbers[key.bits]) < INTERPRETED_FRAMES_TO_TRY_AGAIN)
      return nullptr;

    s_blocks.erase(iter);
    s_interpreted_frame_numbers.erase(key.bits);
  }

  CodeBlock* block = new CodeBlock(key);
  block->recompile_frame_number = System::GetFrameNumber();

  if (CompileBlock(block, allow_flush))
  {
    // add it to the page map if it's in ram
    AddBlockToPageMap(block);

    SetFastMap(block->GetPC(), block->GetLinkEntry(false));
    AddBlockToHostCodeMap(block);
  }
  else
  {
    Log_ErrorPrintf("Failed to compile block at PC=0x%08X", key.GetPC());
    delete block;
    block = nullptr;
  }

  if (block || allow_flush)
  {
    s_blocks.emplace(key.bits, block);
    if (!block)
      s_interpreted_frame_numbers[key.bits] = System::GetFrameNumber();
  }

  return block;
}

bool RevalidateBlock(CodeBlock* block, bool allow_flush)
{
  for (const CodeBlockInstruction& cbi : block->instructions)
  {
    uint32_t new_code = 0;
    SafeReadInstruction(cbi.pc, &new_code);
    if (cbi.instruction.bits != new_code)
      goto recompile;
  }

  // re-add it to the page map since it's still up-to-date
  block->invalidated = false;
  AddBlockToPageMap(block);
  SetFastMap(block->GetPC(), block->GetLinkEntry(false));
  return true;

recompile:
  // remove any references to the block from the lookup table.
  // this is an edge case where compiling causes a flush-all due to no space,
  // and we don't want to nuke the block we're compiling...
  RemoveReferencesToBlock(block);

  RemoveBlockFromHostCodeMap(block);

  const uint32_t frame_number = System::GetFrameNumber();
  const uint32_t frame_diff = frame_number - block->recompile_frame_number;
  if (frame_diff <= RECOMPILE_FRAMES_TO_FALL_BACK_TO_INTERPRETER)
  {
    block->recompile_count++;

    if (block->recompile_count >= RECOMPILE_COUNT_TO_FALL_BACK_TO_INTERPRETER)
    {
      FallbackExistingBlockToInterpreter(block);
      return false;
    }
  }
  else
  {
    // It's been a while since this block was modified, so it's all good.
    block->recompile_frame_number = frame_number;
    block->recompile_count = 0;
  }

  block->instructions.clear();
  block->loadstore_backpatch_info.clear();
  block->exits.clear();

  if (!CompileBlock(block, allow_flush))
  {
    FallbackExistingBlockToInterpreter(block);
    return false;
  }

  AddBlockToPageMap(block);

  // re-add to page map again
  SetFastMap(block->GetPC(), block->GetLinkEntry(false));
  AddBlockToHostCodeMap(block);

  // block is valid again
  block->invalidated = false;

  // re-insert into the block map since we removed it earlier.
  s_blocks.emplace(block->key.bits, block);
  return true;
}

void ChargeInterpretedBlock()
{
  if (!g_settings.cpu_recompiler_icache)
    return;

  CodeBlock block(GetNextBlockKey());
  ReadBlock(&block);
  CheckAndUpdateICacheTags(block.icache_line_count, block.uncached_fetch_ticks);
}

bool ReadBlock(CodeBlock* block)
{
  uint32_t pc = block->GetPC();
  bool is_branch_delay_slot = false;

  block->icache_line_count = 0;
  block->uncached_fetch_ticks = 0;
  block->contains_loadstore_instructions = false;

  uint32_t last_cache_line = ICACHE_LINES;

  for (;;)
  {
    CodeBlockInstruction cbi = {};
    if (!SafeReadInstruction(pc, &cbi.instruction.bits))
      break;

    cbi.pc = pc;
    cbi.is_branch_delay_slot = is_branch_delay_slot;
    cbi.is_branch_instruction = IsBranchInstruction(cbi.instruction);
    cbi.is_direct_branch_instruction = IsDirectBranchInstruction(cbi.instruction);
    cbi.is_load_instruction = IsMemoryLoadInstruction(cbi.instruction);
    cbi.is_store_instruction = IsMemoryStoreInstruction(cbi.instruction);
    cbi.has_load_delay = InstructionHasLoadDelay(cbi.instruction);

    if (g_settings.cpu_recompiler_icache)
    {
      const uint32_t icache_line = GetICacheLine(pc);
      if (icache_line != last_cache_line)
      {
        block->icache_line_count++;
        last_cache_line = icache_line;
      }
      block->uncached_fetch_ticks += GetInstructionReadTicks(pc);
    }

    block->contains_loadstore_instructions |= cbi.is_load_instruction;
    block->contains_loadstore_instructions |= cbi.is_store_instruction;

    pc += sizeof(cbi.instruction.bits);

    if (is_branch_delay_slot && (cbi.is_branch_instruction || IsExitBlockInstruction(cbi.instruction)))
    {
      // The delay slot of a branch here is the instruction at the target of the first one, outside of the block. And after
      // a syscall the block would still go on to the target of the branch instead of the exception handler.
      Log_WarningPrintf("Branch in the delay slot at %08X, interpreting the block", cbi.pc);
      return false;
    }

    // instruction is decoded now
    block->instructions.push_back(cbi);

    // if we're in a branch delay slot, the block is now done
    if (is_branch_delay_slot)
      break;

    // if this is a branch, we grab the next instruction (delay slot), and then exit
    is_branch_delay_slot = cbi.is_branch_instruction;

    // is this a non-branchy exit? (e.g. syscall)
    if (IsExitBlockInstruction(cbi.instruction))
      break;

    // Interrupts are only looked for between blocks, and a game may let them in for just a few instructions.
    if (!is_branch_delay_slot && CanInstructionUnmaskInterrupt(cbi.instruction))
      break;

    /* Code without branches has to end somewhere: a jump into zero-filled RAM runs megabytes of NOPs,
     * more than the code buffer holds. The next block carries on from here. */
    if (!is_branch_delay_slot && block->instructions.size() >= MAX_BLOCK_INSTRUCTIONS)
      break;
  }

  // A failed fetch can leave a branch at the end without its delay slot.
  // The recompiler consumes that slot while compiling a linked branch, so
  // leave incomplete blocks to the uncached interpreter instead of reading
  // past the instruction vector.
  return !block->instructions.empty() && !block->instructions.back().is_branch_instruction;
}

bool CompileBlock(CodeBlock* block, bool allow_flush)
{
  DEBUG_COUNT(BlocksCompiled);
  if (!ReadBlock(block))
    return false;

  if (g_settings.IsUsingRecompiler())
  {
    // Ensure we're not going to run out of space while compiling this block.
    if (s_code_buffer.GetFreeCodeSpace() < MAX_BLOCK_CODE_SIZE ||
        s_code_buffer.GetFreeFarCodeSpace() < MAX_BLOCK_CODE_SIZE)
    {
      if (allow_flush)
      {
        Log_WarningPrintf("Out of code space, flushing all blocks.");
        Flush();
      }
      else
      {
        Log_ErrorPrintf("Out of code space and cannot flush while compiling %08X.", block->GetPC());
        return false;
      }
    }

    // Nearly every jump goes behind the check for a load delay.
    s_code_buffer.AlignCode(16, Recompiler::CodeGenerator::LOAD_DELAY_CHECK_SIZE);
    Recompiler::CodeGenerator codegen(&s_code_buffer);
    const bool compile_result = codegen.CompileBlock(block, &block->host_code, &block->host_code_size);

    if (!compile_result)
    {
      Log_ErrorPrintf("Failed to compile host code for block at 0x%08X", block->key.GetPC());
      return false;
    }
  }

  return true;
}

static void InterpretBlockAtPC()
{
  if (g_settings.gpu_pgxp_enable)
  {
    if (g_settings.gpu_pgxp_cpu)
      InterpretUncachedBlock<PGXPMode::CPU>();
    else
      InterpretUncachedBlock<PGXPMode::Memory>();
  }
  else
  {
    InterpretUncachedBlock<PGXPMode::Disabled>();
  }
}

const void* CompileOrInterpretBlock()
{
  if (const CodeBlock* block = LookupBlock(GetNextBlockKey(), true))
  {
    return reinterpret_cast<const void*>(block->host_code);
  }

  ChargeInterpretedBlock();
  InterpretBlockAtPC();
  return nullptr;
}

const void* InterpretInvalidBlock()
{
  Log_ErrorPrintf("Trying to execute invalid code at 0x%08X", g_state.regs.pc);
  ChargeInterpretedBlock();
  InterpretBlockAtPC();
  return nullptr;
}

const void* FinishLoadDelay(const CodeBlock* block)
{
  const Instruction first = block->instructions.front().instruction;
  const uint32_t pending = UINT32_C(1) << static_cast<uint32_t>(g_state.load_delay_reg);
  uint32_t reads, writes;
  const bool can_trap = CanInstructionTrap(first, block->key.user_mode) &&
                        (g_settings.cpu_recompiler_memory_exceptions || !IsMemoryLoadInstruction(first));
  if (!GetInstructionRegisters(first, &reads, &writes) || (reads & pending) != 0 ||
      ((writes & pending) != 0 && can_trap))
  {
    // The first instruction gets the value from before the load, and the others the new one.
    g_state.regs.pc = block->GetPC();
    if (g_settings.cpu_recompiler_icache)
      CheckAndUpdateICacheTags(block->icache_line_count, block->uncached_fetch_ticks);
    InterpretBlockAtPC();
    return nullptr;
  }

  if ((writes & pending) != 0)
  {
    // The loaded value is never seen.
    if (g_settings.gpu_pgxp_enable)
      PGXP::CPU_CancelLoadDelay(static_cast<uint32_t>(g_state.load_delay_reg));
  }
  else
  {
    if (g_settings.gpu_pgxp_enable)
      PGXP::CPU_CommitLoadDelay();
    g_state.regs.r[static_cast<uint32_t>(g_state.load_delay_reg)] = g_state.load_delay_value;
  }
  g_state.load_delay_reg = Reg::count;
  return block->GetLinkEntry(false);
}

static void InvalidateBlock(CodeBlock* block, bool allow_frame_invalidation)
{
  // Invalidate forces the block to be checked again.
  DEBUG_COUNT(BlocksInvalidated);
  block->invalidated = true;

  if (block->can_link)
  {
    const uint32_t frame_number = System::GetFrameNumber();
    if (allow_frame_invalidation)
    {
      const uint32_t frame_diff = frame_number - block->invalidate_frame_number;
      if (frame_diff <= INVALIDATE_THRESHOLD_TO_DISABLE_LINKING)
        block->can_link = false;
      else
      {
        // It's been a while since this block was modified, so it's all good.
        block->invalidate_frame_number = frame_number;
      }
    }
    else
    {
      // don't trigger frame number based invalidation for this block (e.g. memory save states)
      block->invalidate_frame_number = frame_number - INVALIDATE_THRESHOLD_TO_DISABLE_LINKING - 1;
    }
  }
  else if (System::GetFrameNumber() - block->invalidate_frame_number > INVALIDATE_THRESHOLD_TO_ENABLE_LINKING)
  {
    // Its code was changing back then only.
    block->can_link = true;
    block->invalidate_frame_number = System::GetFrameNumber();
  }

  UnlinkBlock(block);

  SetFastMap(block->GetPC(), reinterpret_cast<void*>(s_compile_entry));
}

static constexpr uint32_t WORDS_PER_PAGE = HOST_PAGE_SIZE / sizeof(uint32_t);

// Calls the function with the index of every page of RAM the block has code in.
template<typename T>
static void ForEachPage(const CodeBlock* block, const T& func)
{
  const uint32_t page_mask = Bus::g_ram_mask / HOST_PAGE_SIZE;
  const uint32_t first_word = block->GetFirstRAMWord();
  const uint32_t first_page = first_word / WORDS_PER_PAGE;
  const uint32_t last_page = (first_word + static_cast<uint32_t>(block->instructions.size()) - 1) / WORDS_PER_PAGE;
  for (uint32_t page = first_page; page <= last_page; page++)
    func(page & page_mask);
}

static void SetCodeWords(const CodeBlock* block)
{
  const uint32_t word_mask = Bus::g_ram_mask / sizeof(uint32_t);
  const uint32_t first_word = block->GetFirstRAMWord();
  for (uint32_t i = 0; i < static_cast<uint32_t>(block->instructions.size()); i++)
  {
    const uint32_t word = (first_word + i) & word_mask;
    s_ram_code_words[word / 64] |= UINT64_C(1) << (word % 64);
  }
}

// After blocks were removed from the page.
static void UpdateCodePage(uint32_t page)
{
  static_assert(WORDS_PER_PAGE % 64 == 0);
  std::fill_n(s_ram_code_words.begin() + page * (WORDS_PER_PAGE / 64), WORDS_PER_PAGE / 64, UINT64_C(0));
  for (const CodeBlock* block : m_ram_block_map[page])
    SetCodeWords(block);

  if (m_ram_block_map[page].empty())
    Bus::ClearRAMCodePage(page);
}

bool IsCode(uint32_t ram_address, uint32_t word_count)
{
  uint32_t word = ram_address / sizeof(uint32_t);
  while (word_count > 0)
  {
    const uint32_t count = std::min(word_count, 64 - (word % 64));
    if (((s_ram_code_words[word / 64] >> (word % 64)) & (~UINT64_C(0) >> (64 - count))) != 0)
      return true;

    word += count;
    word_count -= count;
  }
  return false;
}

const void* GetRAMCodeWords()
{
  return s_ram_code_words.data();
}

static bool HasCodeInRange(const CodeBlock* block, uint32_t word, uint32_t word_count)
{
  const uint32_t word_mask = Bus::g_ram_mask / sizeof(uint32_t);
  const uint32_t first_word = block->GetFirstRAMWord();
  return ((word - first_word) & word_mask) < block->instructions.size() ||
         ((first_word - word) & word_mask) < word_count;
}

void InvalidateCode(uint32_t ram_address, uint32_t word_count, bool allow_frame_invalidation)
{
  const uint32_t word_mask = Bus::g_ram_mask / sizeof(uint32_t);
  uint32_t word = (ram_address & Bus::g_ram_mask) / sizeof(uint32_t);
  while (word_count > 0)
  {
    const uint32_t page = word / WORDS_PER_PAGE;
    const uint32_t count = std::min(word_count, WORDS_PER_PAGE - (word % WORDS_PER_PAGE));
    if (Bus::m_ram_code_pages[page] && IsCode(word * sizeof(uint32_t), count))
    {
      // The blocks beside the written words stay.
      std::vector<CodeBlock*>& blocks = m_ram_block_map[page];
      size_t num_left = 0;
      for (CodeBlock* block : blocks)
      {
        if (HasCodeInRange(block, word, count))
        {
          InvalidateBlock(block, allow_frame_invalidation);
          RemoveBlockFromPageMap(block, page);
        }
        else
        {
          blocks[num_left++] = block;
        }
      }
      blocks.resize(num_left);
      UpdateCodePage(page);
    }

    word = (word + count) & word_mask;
    word_count -= count;
  }
}

// For a store that can only be done if the page is writable.
[[maybe_unused]] static void InvalidateCodePage(uint32_t ram_address)
{
  DEBUG_COUNT(CodePagesInvalidated);
  const uint32_t word = ram_address / sizeof(uint32_t);
  const uint32_t page = word / WORDS_PER_PAGE;
  for (CodeBlock* block : m_ram_block_map[page])
  {
    InvalidateBlock(block, HasCodeInRange(block, word, 1));
    RemoveBlockFromPageMap(block, page);
  }
  m_ram_block_map[page].clear();
  UpdateCodePage(page);
}

void InvalidateAll()
{
  for (auto& it : s_blocks)
  {
    CodeBlock* block = it.second;
    if (block && !block->invalidated)
      InvalidateBlock(block, false);
  }

  Bus::ClearRAMCodePageFlags();
  s_ram_code_words.fill(0);
  for (auto& it : m_ram_block_map)
    it.clear();
}

void RemoveReferencesToBlock(CodeBlock* block)
{
  BlockMap::iterator iter = s_blocks.find(block->key.bits);

  SetFastMap(block->GetPC(), reinterpret_cast<void*>(s_compile_entry));

  // if it's been invalidated it won't be in the page map
  if (!block->invalidated)
    RemoveBlockFromPageMap(block);

  UnlinkBlock(block);
  if (!block->invalidated)
    RemoveBlockFromHostCodeMap(block);

  s_blocks.erase(iter);
}

void AddBlockToPageMap(CodeBlock* block)
{
  if (!block->IsInRAM())
    return;

  SetCodeWords(block);
  ForEachPage(block, [block](uint32_t page) {
    m_ram_block_map[page].push_back(block);
    Bus::SetRAMCodePage(page);
  });
}

void RemoveBlockFromPageMap(CodeBlock* block, uint32_t page_to_skip)
{
  if (!block->IsInRAM())
    return;

  ForEachPage(block, [block, page_to_skip](uint32_t page) {
    if (page == page_to_skip)
      return;

    std::vector<CodeBlock*>& blocks = m_ram_block_map[page];
    blocks.erase(std::find(blocks.begin(), blocks.end(), block));
    UpdateCodePage(page);
  });
}

void LinkBlock(CodeBlock* from, CodeBlock* to, const CodeBlock::Exit* exit)
{
  CodeBlock::LinkInfo li = {};
  li.block = to;
  if (exit)
  {
    li.host_pc = exit->host_pc;
    li.host_branch_pc = exit->host_branch_pc;
    li.host_resolve_pc = exit->host_resolve_pc;
    li.leaves_load_delay = exit->leaves_load_delay;

    uint32_t reads, writes;
    if (exit->load.host_pc && GetInstructionRegisters(to->instructions.front().instruction, &reads, &writes) &&
        ((reads | writes) & (UINT32_C(1) << static_cast<uint32_t>(exit->load.reg))) == 0)
    {
      li.load = exit->load;
    }
  }
  from->link_successors.push_back(li);

  li.block = from;
  to->link_predecessors.push_back(li);

  // apply in code
  if (li.load.host_pc)
  {
    Recompiler::CodeGenerator::BackpatchBranch(static_cast<uint8_t*>(li.load.host_pc) + sizeof(uint32_t),
                                               to->GetLinkEntry(false));
    Recompiler::CodeGenerator::BackpatchInstruction(li.load.host_pc, li.load.write_instruction);
  }
  else if (exit)
  {
    void* const entry = to->GetLinkEntry(li.leaves_load_delay);
    Recompiler::CodeGenerator::BackpatchBranch(li.host_pc, entry);

    // One jump instead of two, if it reaches that far.
    if (li.host_branch_pc)
      Recompiler::CodeGenerator::BackpatchConditionalBranch(li.host_branch_pc, entry, li.host_pc);
  }
}

static void RestoreLink(const CodeBlock::LinkInfo& li)
{
  if (!li.host_pc)
    return;

  if (li.load.host_pc)
  {
    Recompiler::CodeGenerator::BackpatchBranch(li.load.host_pc, li.load.host_store_pc);
    return;
  }

  Recompiler::CodeGenerator::BackpatchBranch(li.host_pc, li.host_resolve_pc);
  if (li.host_branch_pc)
    Recompiler::CodeGenerator::BackpatchConditionalBranch(li.host_branch_pc, li.host_pc, li.host_pc);
}

void UnlinkBlock(CodeBlock* block)
{
  if (block->link_predecessors.empty() && block->link_successors.empty())
    return;

  for (CodeBlock::LinkInfo& li : block->link_predecessors)
  {
    auto iter = std::find_if(li.block->link_successors.begin(), li.block->link_successors.end(),
                             [block](const CodeBlock::LinkInfo& succ) { return succ.block == block; });

    // Restore blocks linked to this block back to the resolver
    RestoreLink(li);

    li.block->link_successors.erase(iter);
  }
  block->link_predecessors.clear();

  for (CodeBlock::LinkInfo& li : block->link_successors)
  {
    auto iter = std::find_if(li.block->link_predecessors.begin(), li.block->link_predecessors.end(),
                             [block](const CodeBlock::LinkInfo& pred) { return pred.block == block; });

    // Restore blocks we're linking to back to the resolver, since the successor won't be linked to us to backpatch if
    // it changes.
    RestoreLink(li);

    // Don't have to do anything special for successors - just let the successor know it's no longer linked.
    li.block->link_predecessors.erase(iter);
  }
  block->link_successors.clear();
}

void AddBlockToHostCodeMap(CodeBlock* block)
{
  if (!g_settings.IsUsingRecompiler())
    return;

  s_host_code_map.emplace(block->host_code, block);
}

void RemoveBlockFromHostCodeMap(CodeBlock* block)
{
  if (!g_settings.IsUsingRecompiler())
    return;

  HostCodeMap::iterator hc_iter = s_host_code_map.find(block->host_code);
  s_host_code_map.erase(hc_iter);
}

bool InitializeFastmem()
{
  const CPUFastmemMode mode = g_settings.cpu_fastmem_mode;

  const Common::PageFaultHandler::Callback handler =
    (mode == CPUFastmemMode::MMap) ? MMapPageFaultHandler : LUTPageFaultHandler;

  if (!Common::PageFaultHandler::InstallHandler(&s_host_code_map, s_code_buffer.GetCodePointer(),
                                                s_code_buffer.GetTotalSize(), handler))
  {
    Log_ErrorPrintf("Failed to install page fault handler");
    return false;
  }

  Bus::UpdateFastmemViews(mode);
  CPU::UpdateFastmemBase();
  return true;
}

void ShutdownFastmem()
{
  Common::PageFaultHandler::RemoveHandler(&s_host_code_map);
  Bus::UpdateFastmemViews(CPUFastmemMode::Disabled);
  CPU::UpdateFastmemBase();
}

Common::PageFaultHandler::HandlerResult MMapPageFaultHandler(void* exception_pc, void* fault_address, bool is_write)
{
  const auto is_in_region = [](ptrdiff_t offset) {
    return offset >= -static_cast<ptrdiff_t>(Bus::FASTMEM_GUARD_SIZE) &&
           offset < static_cast<ptrdiff_t>(Bus::FASTMEM_REGION_SIZE + Bus::FASTMEM_GUARD_SIZE);
  };
  const ptrdiff_t fastmem_offset = static_cast<uint8_t*>(fault_address) - g_state.fastmem_base;
  const bool is_scratchpad_access = !is_in_region(fastmem_offset);
  if (is_scratchpad_access &&
      (!g_state.scratchpad_base || !is_in_region(static_cast<uint8_t*>(fault_address) - g_state.scratchpad_base)))
  {
    return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;
  }

  // An offset that leads out of the region comes back in at the other end.
  const PhysicalMemoryAddress fastmem_address = static_cast<PhysicalMemoryAddress>(fastmem_offset);

  // Some games keep their stack in a mirror and use it all the time.
  if (!is_scratchpad_access && Bus::MapFastmemMirror(fastmem_address))
    return Common::PageFaultHandler::HandlerResult::ContinueExecution;

  // use upper_bound to find the next block after the pc
  HostCodeMap::iterator upper_iter =
    s_host_code_map.upper_bound(reinterpret_cast<CodeBlock::HostCodePointer>(exception_pc));
  if (upper_iter == s_host_code_map.begin())
    return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;

  // then decrement it by one to (hopefully) get the block we want
  upper_iter--;

  // find the loadstore info in the code block
  CodeBlock* block = upper_iter->second;
  for (auto bpi_iter = block->loadstore_backpatch_info.begin(); bpi_iter != block->loadstore_backpatch_info.end();
       ++bpi_iter)
  {
    Recompiler::LoadStoreBackpatchInfo& lbi = *bpi_iter;
    if (lbi.host_pc == exception_pc)
    {
      if (is_write && !is_scratchpad_access && !g_state.cop0_regs.sr.Isc && Bus::IsRAMAddress(fastmem_address))
      {
        // this is probably a code page, since we aren't going to fault due to requiring fastmem on RAM.
        const uint32_t code_page_index = Bus::GetRAMCodePageIndex(fastmem_address);
        if (Bus::IsRAMCodePage(code_page_index))
        {
          if (++lbi.fault_count < CODE_WRITE_FAULT_THRESHOLD_FOR_SLOWMEM)
          {
            InvalidateCodePage(fastmem_address & Bus::g_ram_mask);
            return Common::PageFaultHandler::HandlerResult::ContinueExecution;
          }
        }
      }

      // found it, do fixup
      const bool backpatch_result = Recompiler::CodeGenerator::BackpatchLoadStore(lbi);
      if (backpatch_result)
      {
        // remove the backpatch entry since we won't be coming back to this one
        block->loadstore_backpatch_info.erase(bpi_iter);
        return Common::PageFaultHandler::HandlerResult::ContinueExecution;
      }
      else
      {
        Log_ErrorPrintf("Failed to backpatch %p in block 0x%08X", exception_pc, block->GetPC());
        return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;
      }
    }
  }

  // we didn't find the pc in our list..
  Log_ErrorPrintf("Loadstore PC not found for %p in block 0x%08X", exception_pc, block->GetPC());
  return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;
}

Common::PageFaultHandler::HandlerResult LUTPageFaultHandler(void* exception_pc, void* fault_address, bool is_write)
{
  // use upper_bound to find the next block after the pc
  HostCodeMap::iterator upper_iter =
    s_host_code_map.upper_bound(reinterpret_cast<CodeBlock::HostCodePointer>(exception_pc));
  if (upper_iter == s_host_code_map.begin())
    return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;

  // then decrement it by one to (hopefully) get the block we want
  upper_iter--;

  // find the loadstore info in the code block
  CodeBlock* block = upper_iter->second;
  for (auto bpi_iter = block->loadstore_backpatch_info.begin(); bpi_iter != block->loadstore_backpatch_info.end();
       ++bpi_iter)
  {
    Recompiler::LoadStoreBackpatchInfo& lbi = *bpi_iter;
    if (lbi.host_pc == exception_pc)
    {
      // found it, do fixup
      const bool backpatch_result = Recompiler::CodeGenerator::BackpatchLoadStore(lbi);
      if (backpatch_result)
      {
        // remove the backpatch entry since we won't be coming back to this one
        block->loadstore_backpatch_info.erase(bpi_iter);
        return Common::PageFaultHandler::HandlerResult::ContinueExecution;
      }
      else
      {
        Log_ErrorPrintf("Failed to backpatch %p in block 0x%08X", exception_pc, block->GetPC());
        return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;
      }
    }
  }

  // we didn't find the pc in our list..
  Log_ErrorPrintf("Loadstore PC not found for %p in block 0x%08X", exception_pc, block->GetPC());
  return Common::PageFaultHandler::HandlerResult::ExecuteNextHandler;
}

} // namespace CPU::CodeCache

void CPU::Recompiler::Thunks::SkipCountdown(const CountdownLoop* loop)
{
  const uint32_t* const regs = g_state.regs.r;
  const uint32_t address = regs[static_cast<uint32_t>(loop->base)] + loop->offset;
  if ((address & UINT32_C(0x7F800003)) != 0 || g_state.cop0_regs.sr.Isc ||
      CodeCache::IsCode(address & Bus::g_ram_mask))
  {
    return;
  }

  const uint32_t ram_address = address & Bus::g_ram_mask;
  for (const uint32_t read_address : loop->read_addresses)
  {
    if ((read_address & Bus::g_ram_mask & ~UINT32_C(3)) == ram_address)
      return;
  }

  // The first block can have been rewritten since the second one was compiled.
  for (uint32_t i = 0; i < CountdownLoop::INSTRUCTION_COUNT; i++)
  {
    uint32_t bits;
    if (!SafeReadInstruction(loop->pc + i * sizeof(bits), &bits) || bits != loop->code[i])
      return;
  }

  uint32_t count;
  std::memcpy(&count, Bus::g_ram + ram_address, sizeof(count));
  const uint32_t passes_to_event = static_cast<uint32_t>(g_state.downcount - g_state.pending_ticks - 1) /
                                   static_cast<uint32_t>(loop->ticks);
  const uint32_t passes_to_limit = count - regs[static_cast<uint32_t>(loop->limit)] - 1;
  const uint32_t passes = std::min(passes_to_event, passes_to_limit);
  if (passes == 0)
    return;

  // The clock stays before the event, so the first block follows and stores the word once more, as PGXP has to see it.
  count -= passes;
  std::memcpy(Bus::g_ram + ram_address, &count, sizeof(count));
  g_state.pending_ticks += static_cast<TickCount>(passes) * loop->ticks;
  DEBUG_COUNT_ADD(IdleTicksSkipped, passes * static_cast<uint32_t>(loop->ticks));
}

// The way a block goes first is most likely the usual one, and should be the one with a single jump:
//   b.eq taken; b not_taken; taken: b target  ->  b.ne not_taken; b target; not_taken: b not_taken
// There can be the test for events after the branch, which is for both ways.
static void PreferExit(CPU::CodeBlock* block, uint32_t exit_index)
{
  using CPU::CodeBlock;
  using CPU::Recompiler::CodeGenerator;
  if (exit_index != 0 || block->exits.size() != 2)
    return;

  CodeBlock::Exit& not_taken = block->exits[0];
  CodeBlock::Exit& taken = block->exits[1];
  if (!taken.host_branch_pc || not_taken.host_branch_pc || not_taken.load.host_pc)
    return;
  uint32_t* const branch = static_cast<uint32_t*>(taken.host_branch_pc);
  const uint32_t* const first_exit = branch + (CodeGenerator::IsEventTest(branch + 1) ? 2 : 1);
  if (not_taken.host_pc != first_exit || taken.host_pc != first_exit + 1 ||
      !CodeGenerator::IsBranchTo(taken.host_pc, taken.host_resolve_pc))
  {
    return; // something between them, or it has gone the other way already
  }

  std::swap(not_taken.host_pc, taken.host_pc);
  std::swap(not_taken.host_branch_pc, taken.host_branch_pc);
  CodeGenerator::BackpatchBranch(taken.host_pc, taken.host_resolve_pc);
  CodeGenerator::BackpatchBranch(not_taken.host_pc, not_taken.host_resolve_pc);
  CodeGenerator::InvertConditionalBranch(branch);
}

void CPU::Recompiler::Thunks::ResolveBranch(CodeBlock* block, uint32_t exit_index)
{
  using namespace CPU::CodeCache;

  CodeBlockKey key = {};
  key.SetPC(block->exits[exit_index].pc);
  key.user_mode = InUserMode();
  const CodeBlockKey block_key = block->key;
  const CodeBlock::HostCodePointer host_code = block->host_code;
  CodeBlock* successor_block = LookupBlock(key, false);

  // A block that has changed and goes back to its own start was compiled again just now, or deleted. The code this comes
  // from isn't used any more.
  if (key.bits == block_key.bits && (!successor_block || successor_block->host_code != host_code))
    return;

  PreferExit(block, exit_index);
  const CodeBlock::Exit& exit = block->exits[exit_index];
  if (!successor_block || (successor_block->invalidated && !RevalidateBlock(successor_block, false)) ||
      !block->can_link || !successor_block->can_link)
  {
    // just turn it into a return to the dispatcher instead.
    CodeGenerator::BackpatchBranch(exit.host_pc, exit.host_return_pc);
  }
  else
  {
    // link blocks!
    LinkBlock(block, successor_block, &exit);
  }
}
