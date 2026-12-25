#pragma once
#include "common/thread/event.h"
#include "common/thread/thread_priority.h"
#include "common/util/heap_array.h"
#include "core/gpu/gpu_types.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

/// A queue of commands and the thread that works them off. Without the thread each command is done as it is pushed.
/// One thread pushes: the one that starts and stops the other.
class GPUCommandThread
{
public:
  /// Kernel id of the running thread that draws the frames, 0 without one. Any thread may ask.
  static int GetThreadId() { return s_thread_id.load(std::memory_order_relaxed); }

  void PushCommand(GPUBackendCommand* cmd);

  /// Returns once everything pushed before is done.
  void Sync(bool allow_sleep);

protected:
  static constexpr uint32_t COMMAND_QUEUE_SIZE = 4 * 1024 * 1024;

  /// From here on the queue goes back to its start as soon as the other thread has nearly caught up: memory that was used
  /// a moment ago is still in the caches of both. The rest is for when it is behind, and for large transfers.
  static constexpr uint32_t SIZE_TO_START_AGAIN = 512 * 1024;

  /// A sleeping thread is woken for this many bytes of commands, and looks for new ones for this long before it sleeps.
  GPUCommandThread(uint32_t bytes_to_wake, uint32_t microseconds_to_spin);
  virtual ~GPUCommandThread();

  virtual void HandleCommand(const GPUBackendCommand* cmd) = 0;

  ALWAYS_INLINE bool IsUsingThread() const { return m_use_thread; }

  /// draws_frames is false for a thread that only helps the one that does.
  void StartThread(bool draws_frames);

  /// Does what is still in the queue first. Has to be called before the destructor of the class with the handlers.
  void StopThread();

  /// Has to be called when no more commands may follow for a while: up to that point the last ones can wait unseen.
  void WakeThread();

  void* AllocateCommand(GPUBackendCommandType command, uint32_t size);

  HeapArray<uint8_t, COMMAND_QUEUE_SIZE> m_command_fifo_data;
  alignas(64) std::atomic<uint32_t> m_command_fifo_read_ptr{0};
  alignas(64) std::atomic<uint32_t> m_command_fifo_write_ptr{0};

  /// Behind the last command. The other thread gets to know of them in groups, as each time costs both of them a
  /// trip of m_command_fifo_write_ptr from one core to the other.
  alignas(64) uint32_t m_queued_ptr = 0;

private:
  static inline std::atomic<int> s_thread_id{0};

  void Run(bool draws_frames);

  uint32_t GetPendingCommandSize() const;

  /// Returns once the thread has read past read_ptr.
  void WaitForCommandSpace(uint32_t read_ptr);

  const uint32_t m_bytes_to_wake;
  const uint32_t m_bytes_to_publish;
  const uint32_t m_microseconds_to_spin;

  Common::Event m_sync_event;
  alignas(64) std::atomic_bool m_sleeping{false}; // the other thread asks with each command
  std::atomic_bool m_loop_done{false};
  std::thread m_thread;
  ThreadPriority::Follower m_priority;
  bool m_use_thread = false;

  std::mutex m_wake_mutex;
  std::condition_variable m_wake_cv;
};
