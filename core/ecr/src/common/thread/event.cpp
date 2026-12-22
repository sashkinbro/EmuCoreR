#include "common/thread/event.h"

#include <cassert>

#include <errno.h>
#include <time.h>

namespace Common {

Event::Event(bool auto_reset /* = false */) : m_auto_reset(auto_reset)
{
  int res = pthread_mutex_init(&m_mutex, nullptr);
  assert(res == 0);
  res = pthread_cond_init(&m_cv, nullptr);
  assert(res == 0);
  (void)res;
}

Event::~Event()
{
  int res = pthread_cond_destroy(&m_cv);
  assert(res == 0);
  res = pthread_mutex_destroy(&m_mutex);
  assert(res == 0);
  (void)res;
}

void Event::Signal()
{
  int res = pthread_mutex_lock(&m_mutex);
  assert(res == 0);
  m_signaled.store(true);
  res = pthread_cond_broadcast(&m_cv);
  assert(res == 0);
  res = pthread_mutex_unlock(&m_mutex);
  assert(res == 0);
  (void)res;
}

void Event::Wait()
{
  m_waiters.fetch_add(1);

  int res = pthread_mutex_lock(&m_mutex);
  assert(res == 0);
  while (!m_signaled.load())
  {
    res = pthread_cond_wait(&m_cv, &m_mutex);
    assert(res == 0);
  }

  if (m_waiters.fetch_sub(1) == 1 && m_auto_reset)
    m_signaled.store(false);

  res = pthread_mutex_unlock(&m_mutex);
  assert(res == 0);
  (void)res;
}

void Event::Reset()
{
  int res = pthread_mutex_lock(&m_mutex);
  assert(res == 0);
  m_signaled.store(false);
  res = pthread_mutex_unlock(&m_mutex);
  assert(res == 0);
  (void)res;
}

} // namespace Common
