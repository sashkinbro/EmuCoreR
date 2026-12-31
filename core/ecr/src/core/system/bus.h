#pragma once
#include "common/memory/memory_arena.h"
#include "common/util/bitfield.h"
#include "core/types.h"
#include <array>

class StateWrapper;

namespace Bus {

inline constexpr uint32_t RAM_2MB_SIZE = 0x200000, RAM_2MB_MASK = RAM_2MB_SIZE - 1,
                     RAM_8MB_SIZE = 0x800000, RAM_8MB_MASK = RAM_8MB_SIZE - 1, RAM_MIRROR_END = 0x800000,
                     EXP1_BASE = 0x1F000000, EXP1_SIZE = 0x800000, EXP1_MASK = EXP1_SIZE - 1, MEMCTRL_BASE = 0x1F801000,
                     MEMCTRL_SIZE = 0x40, MEMCTRL_MASK = MEMCTRL_SIZE - 1, PAD_BASE = 0x1F801040, PAD_SIZE = 0x10,
                     PAD_MASK = PAD_SIZE - 1, SIO_BASE = 0x1F801050, SIO_SIZE = 0x10, SIO_MASK = SIO_SIZE - 1,
                     MEMCTRL2_BASE = 0x1F801060, MEMCTRL2_SIZE = 0x10, MEMCTRL2_MASK = MEMCTRL2_SIZE - 1,
                     INTERRUPT_CONTROLLER_BASE = 0x1F801070, INTERRUPT_CONTROLLER_SIZE = 0x10,
                     INTERRUPT_CONTROLLER_MASK = INTERRUPT_CONTROLLER_SIZE - 1, DMA_BASE = 0x1F801080, DMA_SIZE = 0x80,
                     DMA_MASK = DMA_SIZE - 1, TIMERS_BASE = 0x1F801100, TIMERS_SIZE = 0x40,
                     TIMERS_MASK = TIMERS_SIZE - 1, CDROM_BASE = 0x1F801800, CDROM_SIZE = 0x10,
                     CDROM_MASK = CDROM_SIZE - 1, GPU_BASE = 0x1F801810, GPU_SIZE = 0x10, GPU_MASK = GPU_SIZE - 1,
                     MDEC_BASE = 0x1F801820, MDEC_SIZE = 0x10, MDEC_MASK = MDEC_SIZE - 1, SPU_BASE = 0x1F801C00,
                     SPU_SIZE = 0x400, SPU_MASK = 0x3FF, EXP2_BASE = 0x1F802000, EXP2_SIZE = 0x2000,
                     EXP2_MASK = EXP2_SIZE - 1, EXP3_BASE = 0x1FA00000, EXP3_SIZE = 0x1, EXP3_MASK = EXP3_SIZE - 1,
                     BIOS_BASE = 0x1FC00000, BIOS_SIZE = 0x80000, BIOS_MASK = 0x7FFFF;

inline constexpr uint32_t MEMCTRL_REG_COUNT = 9;

inline constexpr TickCount RAM_READ_TICKS = 6;

inline constexpr size_t
  // Our memory arena contains storage for RAM and the page of the scratchpad.
  MEMORY_ARENA_SIZE = RAM_8MB_SIZE + HOST_PAGE_SIZE,

  // Offsets within the memory arena.
  MEMORY_ARENA_RAM_OFFSET = 0, MEMORY_ARENA_SCRATCHPAD_OFFSET = RAM_8MB_SIZE

  // Fastmem region size is 4GB to cover the entire 32-bit address space.
  ,
  FASTMEM_REGION_SIZE = UINT64_C(0x100000000),

  // Regions back to back: the normal one, and the one used while the data cache is isolated. Then the same again for
  // code that is known to work with the scratchpad, which has nothing else in it.
  FASTMEM_ARENA_SIZE = FASTMEM_REGION_SIZE * 4,

  // Before the arena and after it. The offset of a load or store can lead out of the region at either end, and the
  // regions of the scratchpad begin a little later than the others, see GetScratchpadRegion().
  FASTMEM_GUARD_SIZE = 128 * 1024;

inline constexpr uint32_t RAM_8MB_CODE_PAGE_COUNT = (RAM_8MB_SIZE + (HOST_PAGE_SIZE + 1)) / HOST_PAGE_SIZE,

                     // The table always has 4 KiB pages, whatever the host page size is: the generated code indexes it so.
                     FASTMEM_LUT_PAGE_SIZE = 0x1000,
                     FASTMEM_LUT_NUM_PAGES = 0x100000, // 0x100000000 >> 12
  FASTMEM_LUT_NUM_SLOTS = FASTMEM_LUT_NUM_PAGES * 2; // read pointers, then write pointers

bool Initialize();
void Shutdown();
void Reset();
/// With keep_code_cache, blocks stay valid where the loaded memory equals the current one.
bool DoState(StateWrapper& sw, bool keep_code_cache);

/// Base for generated code. While the data cache is isolated RAM reads work and every store faults into the slow path.
uint8_t* GetFastmemBase(bool cache_isolated);
/// What to add an address to in order to get to the scratchpad. Null if it is not mapped.
uint8_t* GetScratchpadBase(bool cache_isolated);

/// Where the current read time of the BIOS region is kept, or null if the address isn't in the BIOS.
const TickCount* GetBIOSReadTicksPointer(uint32_t address, MemoryAccessSize size);

/// Sets the fastmem mode up. If the host cannot provide it, fastmem is turned off in the settings as well.
void UpdateFastmemViews(CPUFastmemMode mode);
bool CanUseFastmemForAddress(VirtualMemoryAddress address);

/// Maps the mirror of the RAM that has this address into the fastmem region. False if it isn't in one, or in one that is
/// mapped already. Called for faults.
bool MapFastmemMirror(VirtualMemoryAddress address);

void SetBIOS(const uint8_t *image, size_t image_size);

// Bytes, as generated code looks at them too.
extern std::array<bool, RAM_8MB_CODE_PAGE_COUNT> m_ram_code_pages;
extern uint8_t* g_ram;            // 2MB-8MB RAM
extern uint32_t g_ram_size;       // Active size of RAM.
extern uint32_t g_ram_mask;       // Active address bits for RAM.
extern uint8_t g_bios[BIOS_SIZE]; // 512K BIOS ROM

/// Returns true if the address specified is writable (RAM).
ALWAYS_INLINE static bool IsRAMAddress(PhysicalMemoryAddress address)
{
  return address < RAM_MIRROR_END;
}

/// Returns the code page index for a RAM address.
ALWAYS_INLINE static uint32_t GetRAMCodePageIndex(PhysicalMemoryAddress address)
{
  return (address & g_ram_mask) / HOST_PAGE_SIZE;
}

/// Returns true if the specified page contains code.
bool IsRAMCodePage(uint32_t index);

/// Flags a RAM region as code, so we know when to invalidate blocks.
void SetRAMCodePage(uint32_t index);

/// Unflags a RAM region as code, the code cache will no longer be notified when writes occur.
void ClearRAMCodePage(uint32_t index);

/// Clears all code bits for RAM regions.
void ClearRAMCodePageFlags();

/// Returns the number of cycles stolen by DMA RAM access.
ALWAYS_INLINE TickCount GetDMARAMTickCount(uint32_t word_count)
{
  // DMA is using DRAM Hyper Page mode, allowing it to access DRAM rows at 1 clock cycle per word (effectively around
  // 17 clks per 16 words, due to required row address loading, probably plus some further minimal overload due to
  // refresh cycles). This is making DMA much faster than CPU memory accesses (CPU DRAM access takes 1 opcode cycle
  // plus 6 waitstates, ie. 7 cycles in total).
  return static_cast<TickCount>(word_count + ((word_count + 15) / 16));
}

} // namespace Bus
