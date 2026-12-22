#include "common/memory/jit_code_buffer.h"
#include <cstring>
#include <errno.h>
#include <sys/mman.h>

JitCodeBuffer::JitCodeBuffer() = default;

JitCodeBuffer::~JitCodeBuffer()
{
  Destroy();
}

bool JitCodeBuffer::Allocate(uint32_t size /* = 64 * 1024 * 1024 */, uint32_t far_code_size /* = 0 */)
{
  Destroy();

  m_total_size = size + far_code_size;

  int flags = MAP_PRIVATE | MAP_ANONYMOUS;

  m_code_ptr = static_cast<uint8_t*>(mmap(nullptr, m_total_size, PROT_READ | PROT_WRITE | PROT_EXEC, flags, -1, 0));
  if (!m_code_ptr)
    return false;

  m_free_code_ptr = m_code_ptr;
  m_code_size = size;
  m_code_used = 0;

  m_far_code_ptr = static_cast<uint8_t*>(m_code_ptr) + size;
  m_free_far_code_ptr = m_far_code_ptr;
  m_far_code_size = far_code_size;
  m_far_code_used = 0;

  m_old_protection = 0;
  m_owns_buffer = true;
  return true;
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
  m_owns_buffer = false;
  return true;
}

void JitCodeBuffer::Destroy()
{
  if (m_owns_buffer)
  {
    munmap(m_code_ptr, m_total_size);
  }
  else if (m_code_ptr)
  {
    mprotect(m_code_ptr, m_total_size, m_old_protection);
  }

  m_code_ptr = nullptr;
  m_free_code_ptr = nullptr;
  m_code_size = 0;
  m_code_reserve_size = 0;
  m_code_used = 0;
  m_far_code_ptr = nullptr;
  m_free_far_code_ptr = nullptr;
  m_far_code_size = 0;
  m_far_code_used = 0;
  m_total_size = 0;
  m_guard_size = 0;
  m_old_protection = 0;
  m_owns_buffer = false;
}

void JitCodeBuffer::ReserveCode(uint32_t size)
{
  m_code_reserve_size += size;
  m_free_code_ptr += size;
  m_code_size -= size;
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

  // Only what was written since the last reset; touching all of the buffer would make every page of it resident.
  m_free_code_ptr = m_code_ptr + m_guard_size + m_code_reserve_size;
  if (m_code_used > 0)
  {
    std::memset(m_free_code_ptr, 0, m_code_used);
    FlushInstructionCache(m_free_code_ptr, m_code_used);
    m_code_used = 0;
  }

  if (m_far_code_used > 0)
  {
    m_free_far_code_ptr = m_far_code_ptr;
    std::memset(m_free_far_code_ptr, 0, m_far_code_used);
    FlushInstructionCache(m_free_far_code_ptr, m_far_code_used);
    m_far_code_used = 0;
  }
}

void JitCodeBuffer::FlushInstructionCache(void* address, uint32_t size)
{
  __builtin___clear_cache(reinterpret_cast<char*>(address), reinterpret_cast<char*>(address) + size);
}
