#pragma once
#include "common/types.h"

namespace Common {
class MemoryArena
{
public:
  MemoryArena();
  ~MemoryArena();

  /// Reserves inaccessible address space. It stays reserved until ReleaseReservation(); views placed inside with a
  /// fixed address replace part of it, and ReserveAgain() puts the reservation back without ever leaving a hole
  /// another thread's allocation could land in.
  /// Views of the same memory go where the addresses agree in the bits below VIEW_ALIGNMENT. Some processors index the
  /// data cache by a few bits above those of a page, and otherwise move a line each time the other view is used.
  static constexpr size_t VIEW_ALIGNMENT = 64 * 1024;
  static void* Reserve(size_t size);
  static bool ReserveAgain(void* address, size_t size);
  static void ReleaseReservation(void* address, size_t size);

  ALWAYS_INLINE size_t GetSize() const { return m_size; }

  bool IsValid() const;
  bool Create(size_t size, bool writable, bool executable);
  void Destroy();

  void* CreateViewPtr(size_t offset, size_t size, bool writable, bool executable, void* fixed_address = nullptr);
  bool ReleaseViewPtr(void* address, size_t size);

  static bool SetPageProtection(void* address, size_t length, bool readable, bool writable, bool executable);

private:
  int m_shmem_fd = -1;

  size_t m_size = 0;
};
} // namespace Common
