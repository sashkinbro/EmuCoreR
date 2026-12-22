#pragma once
#include "common/types.h"

#include <atomic>
#include <pthread.h>

namespace Common {

class Event
{
public:
  Event(bool auto_reset = false);
  ~Event();

  void Reset();
  void Signal();
  void Wait();

private:
  pthread_mutex_t m_mutex;
  pthread_cond_t m_cv;
  std::atomic_uint32_t m_waiters{0};
  std::atomic_bool m_signaled{false};
  bool m_auto_reset = false;
};

} // namespace Common
