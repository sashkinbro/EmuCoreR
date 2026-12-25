#include "core/spu/spu_thread.h"

#include <pthread.h>
#include <unistd.h>

// How often the thread looks for new work before it sleeps, which is for the moment between two pieces of work. Looking
// for longer cost more than what the game's thread was spared.
static constexpr uint32_t LOOKS_BEFORE_SLEEP = 64;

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

static ALWAYS_INLINE void Yield()
{
  asm volatile("yield" ::: "memory");
}

SPUThread::~SPUThread() = default;

void SPUThread::StartThread()
{
  m_stop.store(false);
  m_priority.Reset();
  m_use_thread = true;
  m_thread = std::thread(&SPUThread::Run, this);
}

void SPUThread::StopThread()
{
  if (!m_use_thread)
    return;

  FinishWork();
  {
    std::unique_lock<std::mutex> lock(m_wake_mutex);
    m_stop.store(true);
  }
  m_wake_cv.notify_one();
  m_thread.join();
  m_use_thread = false;
}

void SPUThread::GiveWork(const Work& work)
{
  if (m_pending && (m_given - m_done.load(std::memory_order_acquire)) >= QUEUE_SIZE)
    FinishPendingWork();

  m_queue[m_given % QUEUE_SIZE] = work;
  m_given++;
  m_pending = true;
  m_published.store(m_given, std::memory_order_seq_cst);

  // A thread that is at work sees it. One that was just about to stop looks once more, and then it is the owner again.
  Owner owner = Owner::Nobody;
  if (m_owner.compare_exchange_strong(owner, Owner::Waiting, std::memory_order_seq_cst) &&
      m_sleeping.load(std::memory_order_seq_cst))
  {
    Wake();
  }
}

void SPUThread::Wake()
{
  // The lock makes sure that the thread is either waiting already or sees the work.
  { std::unique_lock<std::mutex> lock(m_wake_mutex); }
  m_priority.Follow();
  m_wake_cv.notify_one();
}

void SPUThread::FinishPendingWork()
{
  uint64_t start = 0;
  for (;;)
  {
    Owner owner = m_owner.load(std::memory_order_seq_cst);
    if (owner == Owner::Nobody && m_done.load(std::memory_order_acquire) == m_given)
      break;

    if (owner != Owner::Thread)
    {
      if (m_owner.compare_exchange_strong(owner, Owner::Giver, std::memory_order_seq_cst))
      {
        m_waited = true;
        DoAllWork();
        m_owner.store(Owner::Nobody, std::memory_order_seq_cst);
        break;
      }
      continue;
    }

    // It is nearly done, unless the system has put it aside.
    if (start == 0)
      start = ReadCounter();
    m_waited = true;
    if ((ReadCounter() - start) < GetCounterFrequency() / 4000)
      Yield();
    else
      usleep(50);
  }
  m_pending = false;
}

void SPUThread::DoAllWork()
{
  uint32_t done = m_done.load(std::memory_order_relaxed);
  while (done != m_published.load(std::memory_order_seq_cst))
  {
    const Work work = m_queue[done % QUEUE_SIZE];
    DoWork(work);
    m_done.store(++done, std::memory_order_release);
  }
}

void SPUThread::Run()
{
  pthread_setname_np(pthread_self(), "EmuCoreR-Sound");
  m_priority.SetHelper();

  while (!m_stop.load(std::memory_order_relaxed))
  {
    bool found = false;
    for (uint32_t i = 0; i < LOOKS_BEFORE_SLEEP; i++)
    {
      Owner owner = Owner::Waiting;
      if (m_owner.load(std::memory_order_relaxed) == Owner::Waiting &&
          m_owner.compare_exchange_strong(owner, Owner::Thread, std::memory_order_seq_cst))
      {
        found = true;
        break;
      }
      Yield();
    }

    if (!found)
    {
      std::unique_lock<std::mutex> lock(m_wake_mutex);
      m_sleeping.store(true, std::memory_order_seq_cst);
      m_wake_cv.wait(lock, [this]() {
        return m_stop.load(std::memory_order_relaxed) || m_owner.load(std::memory_order_seq_cst) == Owner::Waiting;
      });
      m_sleeping.store(false, std::memory_order_relaxed);
      continue;
    }

    for (;;)
    {
      DoAllWork();
      m_owner.store(Owner::Nobody, std::memory_order_seq_cst);

      // Work that came in between would see an owner and wait for the next one.
      Owner owner = Owner::Nobody;
      if (m_done.load(std::memory_order_relaxed) == m_published.load(std::memory_order_seq_cst) ||
          !m_owner.compare_exchange_strong(owner, Owner::Thread, std::memory_order_seq_cst))
      {
        break;
      }
    }
  }
}
