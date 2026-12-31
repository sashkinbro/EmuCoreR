#include "common/memory/memory_arena.h"
#include "common/util/log.h"
#include "common/util/string_util.h"
Log_SetChannel(Common::MemoryArena);

#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/ashmem.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace Common {

// Borrowed from Dolphin
#define ASHMEM_DEVICE "/dev/ashmem"

static int AshmemCreateFileMapping(const char* name, size_t size)
{
  // ASharedMemory path - works on API >= 26 and falls through on API < 26:

  // We can't call ASharedMemory_create the normal way without increasing the
  // minimum version requirement to API 26, so we use dlopen/dlsym instead
  static void* libandroid = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
  static auto shared_memory_create =
    reinterpret_cast<int (*)(const char*, size_t)>(dlsym(libandroid, "ASharedMemory_create"));
  if (shared_memory_create)
    return shared_memory_create(name, size);

  // /dev/ashmem path - works on API < 29:

  int fd, ret;
  fd = open(ASHMEM_DEVICE, O_RDWR);
  if (fd < 0)
    return fd;

  // We don't really care if we can't set the name, it is optional
  ioctl(fd, ASHMEM_SET_NAME, name);

  ret = ioctl(fd, ASHMEM_SET_SIZE, size);
  if (ret < 0)
  {
    close(fd);
    Log_ErrorPrintf("Ashmem returned error: 0x%08x", ret);
    return ret;
  }
  return fd;
}

MemoryArena::MemoryArena() = default;

MemoryArena::~MemoryArena()
{
  Destroy();
}

void* MemoryArena::Reserve(size_t size)
{
  void* const mapping =
    mmap(nullptr, size + VIEW_ALIGNMENT, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (mapping == MAP_FAILED)
  {
    Log_ErrorPrintf("Failed to reserve %zu bytes of address space: %d", size, errno);
    return nullptr;
  }

  // Gives back what is left before the aligned part and after it.
  uint8_t* const start = static_cast<uint8_t*>(mapping);
  const size_t before = (VIEW_ALIGNMENT - reinterpret_cast<uintptr_t>(start) % VIEW_ALIGNMENT) % VIEW_ALIGNMENT;
  if (before != 0)
    ReleaseReservation(start, before);
  ReleaseReservation(start + before + size, VIEW_ALIGNMENT - before);
  return start + before;
}

bool MemoryArena::ReserveAgain(void* address, size_t size)
{
  return mmap(address, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == address;
}

void MemoryArena::ReleaseReservation(void* address, size_t size)
{
  if (munmap(address, size) != 0)
    Log_ErrorPrintf("Failed to release the reservation at %p: %d", address, errno);
}

bool MemoryArena::IsValid() const
{
  return m_shmem_fd >= 0;
}

static std::string GetFileMappingName()
{
  const unsigned pid = static_cast<unsigned>(getpid());

  const std::string ret(StringUtil::StdStringFromFormat("ecr_%u_%p", pid, ((void*)&GetFileMappingName)));

  Log_InfoPrintf("File mapping name: %s", ret.c_str());
  return ret;
}

bool MemoryArena::Create(size_t size, bool writable, bool executable)
{
  if (IsValid())
    Destroy();

  const std::string file_mapping_name(GetFileMappingName());

  m_shmem_fd = AshmemCreateFileMapping(file_mapping_name.c_str(), size);
  if (m_shmem_fd < 0)
  {
    Log_ErrorPrintf("AshmemCreateFileMapping failed: %d %d", m_shmem_fd, errno);
    return false;
  }

  m_size = size;
  return true;
}

void MemoryArena::Destroy()
{
  if (m_shmem_fd > 0)
  {
    close(m_shmem_fd);
    m_shmem_fd = -1;
  }
}

void* MemoryArena::CreateViewPtr(size_t offset, size_t size, bool writable, bool executable,
                                 void* fixed_address /*= nullptr*/)
{
  void* base_pointer;
  const int flags = (fixed_address != nullptr) ? (MAP_SHARED | MAP_FIXED) : MAP_SHARED;
  const int prot = PROT_READ | (writable ? PROT_WRITE : 0) | (executable ? PROT_EXEC : 0);
  base_pointer = mmap(fixed_address, size, prot, flags, m_shmem_fd, static_cast<off_t>(offset));
  if (base_pointer == reinterpret_cast<void*>(-1))
    return nullptr;

  return base_pointer;
}

bool MemoryArena::ReleaseViewPtr(void* address, size_t size)
{
  bool result;
  result = (munmap(address, size) >= 0);

  if (!result)
  {
    Log_ErrorPrintf("Failed to unmap previously-created view at %p", address);
    return false;
  }

  return true;
}

bool MemoryArena::SetPageProtection(void* address, size_t length, bool readable, bool writable, bool executable)
{
  const int prot = (readable ? PROT_READ : 0) | (writable ? PROT_WRITE : 0) | (executable ? PROT_EXEC : 0);
  return (mprotect(address, length, prot) >= 0);
}

} // namespace Common
