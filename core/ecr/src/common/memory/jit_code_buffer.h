#pragma once
#include "common/types.h"

class JitCodeBuffer
{
public:
  JitCodeBuffer();
  ~JitCodeBuffer();

  bool IsValid() const { return (m_code_ptr != nullptr); }

  bool Initialize(void* buffer, uint32_t size, uint32_t far_code_size = 0, uint32_t guard_size = 0);
  void Destroy();
  void Reset();

  ALWAYS_INLINE uint8_t* GetCodePointer() const { return m_code_ptr; }
  ALWAYS_INLINE uint32_t GetTotalSize() const { return m_total_size; }

  ALWAYS_INLINE uint8_t* GetFreeCodePointer() const { return m_free_code_ptr; }
  ALWAYS_INLINE uint32_t GetFreeCodeSpace() const { return static_cast<uint32_t>(m_code_size - m_code_used); }
  void CommitCode(uint32_t length);

  /// Leaves a few bytes out, so that what is offset bytes into the next code is aligned to a power of two.
  void AlignCode(uint32_t alignment, uint32_t offset);

  ALWAYS_INLINE uint8_t* GetFreeFarCodePointer() const { return m_free_far_code_ptr; }
  ALWAYS_INLINE uint32_t GetFreeFarCodeSpace() const { return static_cast<uint32_t>(m_far_code_size - m_far_code_used); }
  void CommitFarCode(uint32_t length);

  /// Flushes the instruction cache on the host for the specified range.
  static void FlushInstructionCache(void* address, uint32_t size);

private:
  uint8_t* m_code_ptr = nullptr;
  uint8_t* m_free_code_ptr = nullptr;
  uint32_t m_code_size = 0;
  uint32_t m_code_used = 0;

  uint8_t* m_far_code_ptr = nullptr;
  uint8_t* m_free_far_code_ptr = nullptr;
  uint32_t m_far_code_size = 0;
  uint32_t m_far_code_used = 0;

  uint32_t m_total_size = 0;
  uint32_t m_guard_size = 0;
  uint32_t m_old_protection = 0;
};
