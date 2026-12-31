#pragma once
#include "common/memory/jit_code_buffer.h"
#include "common/util/bitfield.h"
#include "core/cpu/cpu_types.h"
#include "core/system/bus.h"
#include <array>
#include <memory>
#include <vector>

#include "core/cpu/recompiler/cpu_recompiler_types.h"

namespace CPU {

union CodeBlockKey
{
  uint32_t bits;

  BitField<uint32_t, bool, 0, 1> user_mode;
  BitField<uint32_t, uint32_t, 2, 30> aligned_pc;

  ALWAYS_INLINE uint32_t GetPC() const { return aligned_pc << 2; }
  ALWAYS_INLINE void SetPC(uint32_t pc) { aligned_pc = pc >> 2; }

  ALWAYS_INLINE uint32_t GetPCPhysicalAddress() const { return (aligned_pc << 2) & PHYSICAL_MEMORY_ADDRESS_MASK; }

  ALWAYS_INLINE CodeBlockKey() = default;
  ALWAYS_INLINE CodeBlockKey(const CodeBlockKey&) = default;

  ALWAYS_INLINE CodeBlockKey& operator=(const CodeBlockKey& rhs)
  {
    bits = rhs.bits;
    return *this;
  }
};

struct CodeBlockInstruction
{
  Instruction instruction;
  uint32_t pc;

  bool is_branch_instruction : 1;
  bool is_direct_branch_instruction : 1;
  bool is_branch_delay_slot : 1;
  bool is_load_instruction : 1;
  bool is_store_instruction : 1;
  bool has_load_delay : 1;
};

/// The other half of a wait that counts down in memory, as in VSync() of the PsyQ libraries: a block that decrements a
/// word and ends the wait if it reaches a limit, followed by one that checks something and jumps back to the first.
struct CountdownLoop
{
  static constexpr uint32_t INSTRUCTION_COUNT = 8;

  uint32_t pc; // of the block that counts
  std::array<uint32_t, INSTRUCTION_COUNT> code;
  std::vector<uint32_t> read_addresses; // what the second block loads from
  TickCount ticks;                      // of one pass through both
  Reg value, limit, base;
  uint32_t offset;
};

struct CodeBlock
{
  using HostCodePointer = void (*)();

  /// For a jump with a load in its delay slot. The value is stored for the next block to pick up behind its first
  /// instruction, unless that one has nothing to do with the register: then it is written right away.
  struct ExitLoad
  {
    Reg reg = Reg::count;
    void* host_pc = nullptr;       // goes to host_store_pc, or writes the register. A jump to the block is behind it.
    void* host_store_pc = nullptr;
    uint32_t write_instruction = 0;
  };

  struct LinkInfo
  {
    CodeBlock* block;
    void* host_pc;
    void* host_branch_pc;
    void* host_resolve_pc;
    bool leaves_load_delay;
    ExitLoad load;
  };

  /// A jump to another block. It goes to the resolver first, which links it or turns it into a return to the dispatcher.
  struct Exit
  {
    uint32_t pc;
    void* host_pc;
    void* host_branch_pc; // the conditional branch that goes to host_pc, if there is nothing else between them
    void* host_resolve_pc;
    void* host_return_pc; // stores the PC before it returns
    bool leaves_load_delay;
    ExitLoad load;
  };

  CodeBlock(const CodeBlockKey key_) : key(key_) {}

  CodeBlockKey key;
  uint32_t host_code_size = 0;
  HostCodePointer host_code = nullptr;
  uint32_t host_code_link_offset = 0; // where to enter if there is no load delay in progress

  std::vector<CodeBlockInstruction> instructions;
  std::vector<Exit> exits;
  std::vector<LinkInfo> link_predecessors;
  std::vector<LinkInfo> link_successors;
  std::unique_ptr<CountdownLoop> countdown_loop;

  TickCount uncached_fetch_ticks = 0;
  uint32_t icache_line_count = 0;

  std::vector<Recompiler::LoadStoreBackpatchInfo> loadstore_backpatch_info;

  bool contains_loadstore_instructions = false;
  bool invalidated = false;
  bool can_link = true;

  uint32_t recompile_frame_number = 0;
  uint32_t recompile_count = 0;
  uint32_t invalidate_frame_number = 0;

  uint32_t GetPC() const { return key.GetPC(); }
  void* GetLinkEntry(bool load_delay) const
  {
    return reinterpret_cast<uint8_t*>(host_code) + (load_delay ? 0 : host_code_link_offset);
  }
  bool IsInRAM() const { return Bus::IsRAMAddress(key.GetPCPhysicalAddress()); }
  uint32_t GetFirstRAMWord() const { return (key.GetPCPhysicalAddress() & Bus::g_ram_mask) / sizeof(uint32_t); }
};

namespace CodeCache {

inline constexpr uint32_t FAST_MAP_TABLE_COUNT = 0x10000,
                     FAST_MAP_TABLE_SIZE = 0x10000 / 4, // 16384
  FAST_MAP_TABLE_SHIFT = 16;

using FastMapTable = CodeBlock::HostCodePointer*;

void Initialize();
void Shutdown();
void Execute();

using DispatcherFunction = void (*)();

/// Called by the dispatcher when there is no compiled block at the PC. Returns the host code to run, or null after
/// interpreting the block.
const void* CompileOrInterpretBlock();
const void* InterpretInvalidBlock();

/// Called at the start of a block that is entered with a load delay in progress. Returns where to go on, or null after
/// interpreting the block.
const void* FinishLoadDelay(const CodeBlock* block);

FastMapTable* GetFastMapPointer();
void ExecuteRecompiler();

/// Flushes the code cache, forcing all blocks to be recompiled.
void Flush();

/// Changes whether the recompiler is enabled.
void Reinitialize();

/// Returns true if a valid block was compiled from one of these words of RAM.
bool IsCode(uint32_t ram_address, uint32_t word_count = 1);

/// One bit for each word of the RAM, set for the words of the blocks.
const void* GetRAMCodeWords();

/// Invalidates the blocks compiled from these words of RAM, which may wrap around at its end. Blocks written to often
/// stop being linked, unless the write is not the game's own (a loaded state).
void InvalidateCode(uint32_t ram_address, uint32_t word_count, bool allow_frame_invalidation = true);

/// Invalidates all blocks in the cache.
void InvalidateAll();

template<PGXPMode pgxp_mode>
void InterpretCachedBlock(const CodeBlock& block);

template<PGXPMode pgxp_mode>
void InterpretUncachedBlock();

}; // namespace CodeCache

} // namespace CPU
