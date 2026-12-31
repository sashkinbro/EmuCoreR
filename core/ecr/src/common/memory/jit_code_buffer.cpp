#include "common/memory/jit_code_buffer.h"
#include <cstring>
#include <errno.h>
#include <sys/mman.h>

JitCodeBuffer::JitCodeBuffer() = default;

JitCodeBuffer::~JitCodeBuffer()
{
  Destroy();
}

bool JitCodeBuffer::Initialize(void* buffer, uint32_t size, uint32_t far_code_size /* = 0 */, uint32_t guard_size /* = 0 */)
{
  Destroy();

  if ((far_code_size > 0 && guard_size >= far_code_size) || (far_code_size + (guard_size * 2)) > size)
    return false;

  if (mprotect(buffer, size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    return false;

  if (guard_size > 0)
  {
    uint8_t* guard_at_end = (static_cast<uint8_t*>(buffer) + size) - guard_size;
    if (mprotect(buffer, guard_size, PROT_NONE) != 0 || mprotect(guard_at_end, guard_size, PROT_NONE) != 0)
      return false;
  }

  // reasonable default?
  m_code_ptr = static_cast<uint8_t*>(buffer);
  m_old_protection = PROT_READ | PROT_WRITE;

  if (!m_code_ptr)
    return false;

  m_total_size = size;
  m_free_code_ptr = m_code_ptr + guard_size;
  m_code_size = size - far_code_size - (guard_size * 2);
  m_code_used = 0;

  // Right after the near code, which starts past the first guard; the last guard follows.
  m_far_code_ptr = m_free_code_ptr + m_code_size;
  m_free_far_code_ptr = m_far_code_ptr;
  m_far_code_size = far_code_size;
  m_far_code_used = 0;

  m_guard_size = guard_size;
  return true;
}

void JitCodeBuffer::Destroy()
{
  if (m_code_ptr)
    mprotect(m_code_ptr, m_total_size, m_old_protection);

  m_code_ptr = nullptr;
  m_free_code_ptr = nullptr;
  m_code_size = 0;
  m_code_used = 0;
  m_far_code_ptr = nullptr;
  m_free_far_code_ptr = nullptr;
  m_far_code_size = 0;
  m_far_code_used = 0;
  m_total_size = 0;
  m_guard_size = 0;
  m_old_protection = 0;
}

void JitCodeBuffer::AlignCode(uint32_t alignment, uint32_t offset)
{
  const uint32_t padding = static_cast<uint32_t>(-(reinterpret_cast<uintptr_t>(m_free_code_ptr) + offset)) & (alignment - 1);
  if (padding > GetFreeCodeSpace())
    return;

  m_free_code_ptr += padding;
  m_code_used += padding;
}

void JitCodeBuffer::CommitCode(uint32_t length)
{
  if (length == 0)
    return;

  // ARM instruction and data caches are not coherent, we need to flush after every block.
  FlushInstructionCache(m_free_code_ptr, length);

  m_free_code_ptr += length;
  m_code_used += length;
}

void JitCodeBuffer::CommitFarCode(uint32_t length)
{
  if (length == 0)
    return;

  // ARM instruction and data caches are not coherent, we need to flush after every block.
  FlushInstructionCache(m_free_far_code_ptr, length);

  m_free_far_code_ptr += length;
  m_far_code_used += length;
}

void JitCodeBuffer::Reset()
{
  /* Nothing allocated when running the interpreter. */
  if (!m_code_ptr)
    return;

  // The old code stays until it is written over: nothing leads to it any more, and new code is flushed as it is committed.
  m_free_code_ptr = m_code_ptr + m_guard_size;
  m_code_used = 0;
  m_free_far_code_ptr = m_far_code_ptr;
  m_far_code_used = 0;
}

void JitCodeBuffer::FlushInstructionCache(void* address, uint32_t size)
{
  __builtin___clear_cache(reinterpret_cast<char*>(address), reinterpret_cast<char*>(address) + size);
}
