#pragma once
#include "types.h"

namespace Common {
class MemoryArena
{
public:
  MemoryArena();
  ~MemoryArena();

  /// Reserves inaccessible address space. It stays reserved until ReleaseReservation(); views placed inside with a
  /// fixed address replace part of it, and ReserveAgain() puts the reservation back without ever leaving a hole
  /// another thread's allocation could land in.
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
#if defined(_WIN32)
  void* m_file_handle = nullptr;
#elif defined(__linux__) || defined(ANDROID) || defined(__APPLE__) || defined(__FreeBSD__)
  int m_shmem_fd = -1;
#endif

  size_t m_size = 0;
  bool m_writable = false;
  bool m_executable = false;
};
} // namespace Common
