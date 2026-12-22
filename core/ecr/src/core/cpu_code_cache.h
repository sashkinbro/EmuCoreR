#pragma once
#include "bus.h"
#include "common/bitfield.h"
#include "common/jit_code_buffer.h"
#include "common/page_fault_handler.h"
#include "cpu_types.h"
#include <array>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#ifdef WITH_RECOMPILER
#include "cpu_recompiler_types.h"
#endif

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
  bool is_unconditional_branch_instruction : 1;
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

  struct LinkInfo
  {
    CodeBlock* block;
    void* host_pc;
    void* host_resolve_pc;
    uint32_t host_pc_size;
  };

  CodeBlock(const CodeBlockKey key_) : key(key_) {}

  CodeBlockKey key;
  uint32_t host_code_size = 0;
  HostCodePointer host_code = nullptr;

  std::vector<CodeBlockInstruction> instructions;
  std::vector<LinkInfo> link_predecessors;
  std::vector<LinkInfo> link_successors;
  std::unique_ptr<CountdownLoop> countdown_loop;

  TickCount uncached_fetch_ticks = 0;
  uint32_t icache_line_count = 0;

#ifdef WITH_RECOMPILER
  std::vector<Recompiler::LoadStoreBackpatchInfo> loadstore_backpatch_info;
#endif

  bool contains_loadstore_instructions = false;
  bool contains_double_branches = false;
  bool invalidated = false;
  bool can_link = true;

  uint32_t recompile_frame_number = 0;
  uint32_t recompile_count = 0;
  uint32_t invalidate_frame_number = 0;

  uint32_t GetPC() const { return key.GetPC(); }
  uint32_t GetSizeInBytes() const { return static_cast<uint32_t>(instructions.size()) * sizeof(Instruction); }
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

#ifdef WITH_RECOMPILER
using DispatcherFunction = void (*)();
using SingleBlockDispatcherFunction = void(*)(const CodeBlock::HostCodePointer);

/// Called by the dispatcher when there is no compiled block at the PC. Returns the host code to run, or null after
/// interpreting the block.
const void* CompileOrInterpretBlock();
const void* InterpretInvalidBlock();

FastMapTable* GetFastMapPointer();
void ExecuteRecompiler();
#endif

/// Flushes the code cache, forcing all blocks to be recompiled.
void Flush();

/// Changes whether the recompiler is enabled.
void Reinitialize();

/// Returns true if a valid block was compiled from one of these words of RAM.
bool IsCode(uint32_t ram_address, uint32_t word_count = 1);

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
