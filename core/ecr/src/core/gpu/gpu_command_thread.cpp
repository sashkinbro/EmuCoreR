#include "core/gpu/gpu_command_thread.h"
#include "common/util/align.h"

#include <pthread.h>
#include <unistd.h>

// The counter behind the system clock, without the work of turning it into nanoseconds.
static ALWAYS_INLINE uint64_t ReadCounter()
{
  uint64_t value;
  asm volatile("mrs %0, cntvct_el0" : "=r"(value));
  return value;
}

static ALWAYS_INLINE uint64_t GetCounterFrequency()
{
  uint64_t value;
  asm("mrs %0, cntfrq_el0" : "=r"(value));
  return value;
}

GPUCommandThread::GPUCommandThread(uint32_t bytes_to_wake, uint32_t microseconds_to_spin)
  : m_bytes_to_wake(bytes_to_wake), m_bytes_to_publish(bytes_to_wake / 4), m_microseconds_to_spin(microseconds_to_spin)
{
}

GPUCommandThread::~GPUCommandThread() = default;

void* GPUCommandThread::AllocateCommand(GPUBackendCommandType command, uint32_t size)
{
  // Commands hold pointers, and one with nothing but a header has to fit where the queue ends.
  size = Common::AlignUpPow2(size, 8);

  for (;;)
  {
    const uint32_t read_ptr = m_command_fifo_read_ptr.load(std::memory_order_acquire);
    const uint32_t write_ptr = m_queued_ptr;
    if (read_ptr > write_ptr)
    {
      if ((read_ptr - write_ptr) < (size + sizeof(GPUBackendCommand)))
      {
        WaitForCommandSpace(read_ptr);
        continue;
      }
    }
    else
    {
      const uint32_t available_size = COMMAND_QUEUE_SIZE - write_ptr;
      const bool start_again = write_ptr >= SIZE_TO_START_AGAIN && (write_ptr - read_ptr) <= SIZE_TO_START_AGAIN / 8;
      if (start_again || (size + sizeof(GPUBackendCommand)) > available_size)
      {
        // With both at the start, a full queue would look like an empty one.
        if (read_ptr == 0)
        {
          WaitForCommandSpace(read_ptr);
          continue;
        }

        // allocate a dummy command to wrap the buffer around
        GPUBackendCommand* dummy_cmd = reinterpret_cast<GPUBackendCommand*>(&m_command_fifo_data[write_ptr]);
        dummy_cmd->type = GPUBackendCommandType::Wraparound;
        dummy_cmd->size = available_size;
        dummy_cmd->params.bits = 0;
        m_queued_ptr = 0;
        m_command_fifo_write_ptr.store(0, std::memory_order_seq_cst);
        continue;
      }
    }

    GPUBackendCommand* cmd = reinterpret_cast<GPUBackendCommand*>(&m_command_fifo_data[write_ptr]);
    cmd->type = command;
    cmd->size = size;
    return cmd;
  }
}

void GPUCommandThread::WaitForCommandSpace(uint32_t read_ptr)
{
  WakeThread();
  for (uint32_t i = 0; m_command_fifo_read_ptr.load(std::memory_order_acquire) == read_ptr; i++)
  {
    // The queue is full, so the other thread has work for a while.
    if (i < 256)
      asm volatile("yield" ::: "memory");
    else
      usleep(50);
  }
}

uint32_t GPUCommandThread::GetPendingCommandSize() const
{
  const uint32_t read_ptr = m_command_fifo_read_ptr.load(std::memory_order_seq_cst);
  const uint32_t write_ptr = m_command_fifo_write_ptr.load(std::memory_order_seq_cst);
  return (write_ptr >= read_ptr) ? (write_ptr - read_ptr) : (COMMAND_QUEUE_SIZE - read_ptr + write_ptr);
}

void GPUCommandThread::PushCommand(GPUBackendCommand* cmd)
{
  if (!m_use_thread)
  {
    // single-thread mode
    if (cmd->type != GPUBackendCommandType::Sync)
      HandleCommand(cmd);
  }
  else
  {
    m_queued_ptr += cmd->size;
    if ((m_queued_ptr - m_command_fifo_write_ptr.load(std::memory_order_relaxed)) < m_bytes_to_publish)
      return;

    m_command_fifo_write_ptr.store(m_queued_ptr, std::memory_order_seq_cst);
    if (m_sleeping.load(std::memory_order_seq_cst) && GetPendingCommandSize() >= m_bytes_to_wake)
      WakeThread();
  }
}

void GPUCommandThread::WakeThread()
{
  m_command_fifo_write_ptr.store(m_queued_ptr, std::memory_order_seq_cst);
  if (!m_sleeping.load(std::memory_order_seq_cst))
    return;

  std::unique_lock<std::mutex> lock(m_wake_mutex);
  if (!m_sleeping.load(std::memory_order_relaxed))
    return;

  m_priority.Follow();
  m_wake_cv.notify_one();
}

void GPUCommandThread::StartThread(bool draws_frames)
{
  m_loop_done.store(false);
  m_priority.Reset();
  m_use_thread = true;
  m_thread = std::thread(&GPUCommandThread::Run, this, draws_frames);
}

void GPUCommandThread::StopThread()
{
  if (!m_use_thread)
    return;

  Sync(true);
  m_loop_done.store(true);
  WakeThread();
  m_thread.join();
  m_use_thread = false;

  // Without a reader the space behind the last command would never come back.
  m_command_fifo_read_ptr.store(0, std::memory_order_relaxed);
  m_command_fifo_write_ptr.store(0, std::memory_order_relaxed);
  m_queued_ptr = 0;
}

void GPUCommandThread::Sync(bool allow_sleep)
{
  if (!m_use_thread)
    return;

  GPUBackendSyncCommand* cmd =
    static_cast<GPUBackendSyncCommand*>(AllocateCommand(GPUBackendCommandType::Sync, sizeof(GPUBackendSyncCommand)));
  cmd->allow_sleep = allow_sleep;
  PushCommand(cmd);
  WakeThread();

  m_sync_event.Wait();
  m_sync_event.Reset();
}

void GPUCommandThread::Run(bool draws_frames)
{
  pthread_setname_np(pthread_self(), "EmuCoreR-GPU");
  m_priority.SetHelper();
  int thread_id = gettid();
  if (draws_frames)
    s_thread_id.store(thread_id, std::memory_order_relaxed);

  // How long to look for new commands before going to sleep.
  const uint64_t spin_time = GetCounterFrequency() * m_microseconds_to_spin / 1000000;
  uint64_t last_command_time = 0;
  uint32_t spin_iters = 0;

  for (;;)
  {
    uint32_t write_ptr = m_command_fifo_write_ptr.load(std::memory_order_acquire);
    uint32_t read_ptr = m_command_fifo_read_ptr.load(std::memory_order_relaxed);
    if (read_ptr == write_ptr)
    {
      if ((spin_iters++ & 63u) != 0u)
      {
        asm volatile("yield" ::: "memory");
        continue;
      }

      if ((ReadCounter() - last_command_time) < spin_time)
        continue;

      std::unique_lock<std::mutex> lock(m_wake_mutex);
      m_sleeping.store(true, std::memory_order_seq_cst);
      m_wake_cv.wait(lock, [this]() { return m_loop_done.load() || GetPendingCommandSize() > 0; });
      m_sleeping.store(false, std::memory_order_relaxed);
      spin_iters = 0;

      if (!m_loop_done.load())
        continue;
      break;
    }

    if (write_ptr < read_ptr)
      write_ptr = COMMAND_QUEUE_SIZE;

    bool allow_sleep = false;
    uint32_t published_read_ptr = read_ptr;
    while (read_ptr < write_ptr)
    {
      // what is done makes room for the other thread before the end of the batch
      if ((read_ptr - published_read_ptr) >= COMMAND_QUEUE_SIZE / 16)
      {
        m_command_fifo_read_ptr.store(read_ptr, std::memory_order_release);
        published_read_ptr = read_ptr;
      }

      const GPUBackendCommand* cmd = reinterpret_cast<const GPUBackendCommand*>(&m_command_fifo_data[read_ptr]);
      read_ptr += cmd->size;

      switch (cmd->type)
      {
        case GPUBackendCommandType::Wraparound:
        {
          write_ptr = m_command_fifo_write_ptr.load(std::memory_order_acquire);
          read_ptr = 0;
          published_read_ptr = 0;
        }
        break;

        case GPUBackendCommandType::Sync:
        {
          m_sync_event.Signal();
          allow_sleep = static_cast<const GPUBackendSyncCommand*>(cmd)->allow_sleep;
        }
        break;

        default:
          HandleCommand(cmd);
          break;
      }
    }

    spin_iters = 0;
    last_command_time = allow_sleep ? 0 : ReadCounter();
    m_command_fifo_read_ptr.store(read_ptr, std::memory_order_release);
  }

  // Unless a newer thread runs already.
  s_thread_id.compare_exchange_strong(thread_id, 0, std::memory_order_relaxed);
}
