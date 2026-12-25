#pragma once
#include "common/thread/thread_priority.h"
#include "core/types.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

/// Work for the sound that another thread can do, in the order it is given. Only one of the two threads works at any
/// time, and what they work on belongs to that one: to the thread that gives the work whenever nothing is left of it.
/// It never waits for the other one to wake up, but takes back what hasn't been started yet.
class SPUThread
{
public:
  struct Work
  {
    enum class Type : uint16_t
    {
      Frames,   // value: how many, offset: how many of them have sound from the disc
      Register, // a write of value to offset
      Upload    // value: whether the frontend wants the sound
    };

    Type type;
    uint16_t offset;
    uint32_t value;
  };

  virtual ~SPUThread();

protected:
  static constexpr uint32_t QUEUE_SIZE = 4096; // a power of two

  virtual void DoWork(const Work& work) = 0;

  void StartThread();

  /// Does what is left first. Has to be called before the destructor of the class with DoWork().
  void StopThread();

  ALWAYS_INLINE bool IsUsingThread() const { return m_use_thread; }

  ALWAYS_INLINE bool IsThreadAwake() const { return !m_sleeping.load(std::memory_order_relaxed); }

  /// Whether there is work that isn't finished.
  ALWAYS_INLINE bool IsBusy()
  {
    if (m_pending && m_owner.load(std::memory_order_seq_cst) == Owner::Nobody &&
        m_done.load(std::memory_order_acquire) == m_given)
    {
      m_pending = false;
    }
    return m_pending;
  }

  /// Gives work to the other thread, after which IsBusy().
  void GiveWork(const Work& work);

  /// Returns once all of the work is done.
  ALWAYS_INLINE void FinishWork()
  {
    if (m_pending)
      FinishPendingWork();
  }

  /// Whether something had to wait for the work since this was asked the last time.
  ALWAYS_INLINE bool TakeWaited() { return std::exchange(m_waited, false); }

private:
  enum class Owner : uint32_t
  {
    Nobody,
    Waiting, // given to the thread, which hasn't started
    Thread,
    Giver
  };

  void FinishPendingWork();
  void DoAllWork();
  void Run();
  void Wake();

  std::array<Work, QUEUE_SIZE> m_queue;

  // The thread that gives the work.
  alignas(64) uint32_t m_given = 0;
  bool m_pending = false;
  bool m_use_thread = false;
  bool m_waited = false;

  alignas(64) std::atomic<uint32_t> m_published{0};
  alignas(64) std::atomic<uint32_t> m_done{0};
  alignas(64) std::atomic<Owner> m_owner{Owner::Nobody};
  std::atomic_bool m_sleeping{false};
  std::atomic_bool m_stop{false};

  std::thread m_thread;
  ThreadPriority::Follower m_priority;
  std::mutex m_wake_mutex;
  std::condition_variable m_wake_cv;
};
