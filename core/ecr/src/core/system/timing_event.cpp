#include "core/system/timing_event.h"
#include "common/io/state_wrapper.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/spu/spu.h"
#include "core/system/system.h"
#include <limits>

namespace TimingEvents {

Queue g_queue;
static TimingEvent* s_active_events_tail;
static TimingEvent* s_current_event = nullptr;
static uint32_t s_active_event_count = 0;
static uint32_t s_global_tick_counter = 0;

static void SortEvents();

uint32_t GetGlobalTickCounter()
{
  return s_global_tick_counter;
}

void Initialize()
{
  Reset();
}

void Reset()
{
  s_global_tick_counter = 0;

  // Events that are always active start a new period. The rest are set up again by the device they belong to.
  for (TimingEvent* event = g_queue.head; event; event = event->next)
  {
    event->m_run_time = g_queue.time + event->m_interval;
    event->m_last_run_time = g_queue.time;
  }
  SortEvents();
}

std::unique_ptr<TimingEvent> CreateTimingEvent(std::string name, TickCount period, TickCount interval,
                                               TimingEventCallback callback, void* callback_param, bool activate)
{
  std::unique_ptr<TimingEvent> event =
    std::make_unique<TimingEvent>(std::move(name), period, interval, callback, callback_param);
  if (activate)
    event->Activate();

  return event;
}

void UpdateCPUDowncount()
{
  if (!CPU::g_state.frame_done && (!CPU::HasPendingInterrupt() || CPU::g_using_interpreter))
  {
    CPU::g_state.downcount = g_queue.head->GetDowncount();
  }
}

/// Whether an active event comes after another one.
ALWAYS_INLINE static bool IsLater(const TimingEvent* event, uint32_t run_time)
{
  return static_cast<int32_t>(event->m_run_time - run_time) > 0;
}

static void SortEvent(TimingEvent* event)
{
  const uint32_t run_time = event->m_run_time;

  if (event->prev && IsLater(event->prev, run_time))
  {
    // move backwards
    TimingEvent* current = event->prev;
    while (current && IsLater(current, run_time))
      current = current->prev;

    // unlink
    if (event->prev)
      event->prev->next = event->next;
    else
      g_queue.head = event->next;
    if (event->next)
      event->next->prev = event->prev;
    else
      s_active_events_tail = event->prev;

    // insert after current
    if (current)
    {
      event->next = current->next;
      if (current->next)
        current->next->prev = event;
      else
        s_active_events_tail = event;

      event->prev = current;
      current->next = event;
    }
    else
    {
      // insert at front
      g_queue.head->prev = event;
      event->prev = nullptr;
      event->next = g_queue.head;
      g_queue.head = event;
    }
  }
  else if (event->next && IsLater(event, event->next->m_run_time))
  {
    // move forwards
    TimingEvent* current = event->next;
    while (current && IsLater(event, current->m_run_time))
      current = current->next;

    // unlink
    if (event->prev)
      event->prev->next = event->next;
    else
      g_queue.head = event->next;
    if (event->next)
      event->next->prev = event->prev;
    else
      s_active_events_tail = event->prev;

    // insert before current
    if (current)
    {
      event->next = current;
      event->prev = current->prev;

      if (current->prev)
        current->prev->next = event;
      else
        g_queue.head = event;

      current->prev = event;
    }
    else
    {
      // insert at back
      s_active_events_tail->next = event;
      event->next = nullptr;
      event->prev = s_active_events_tail;
      s_active_events_tail = event;
    }
  }

  // Also when it was the first one before and has only come nearer, otherwise the CPU would run past it.
  if (g_queue.head == event)
    UpdateCPUDowncount();
}

static void AddActiveEvent(TimingEvent* event)
{
  s_active_event_count++;

  TimingEvent* current = nullptr;
  TimingEvent* next = g_queue.head;
  while (next && IsLater(event, next->m_run_time))
  {
    current = next;
    next = next->next;
  }

  if (!next)
  {
    // new tail
    event->prev = s_active_events_tail;
    if (s_active_events_tail)
    {
      s_active_events_tail->next = event;
      s_active_events_tail = event;
    }
    else
    {
      // first event
      s_active_events_tail = event;
      g_queue.head = event;
      UpdateCPUDowncount();
    }
  }
  else if (!current)
  {
    // new head
    event->next = g_queue.head;
    g_queue.head->prev = event;
    g_queue.head = event;
    UpdateCPUDowncount();
  }
  else
  {
    // inbetween current < event > next
    event->prev = current;
    event->next = next;
    current->next = event;
    next->prev = event;
  }
}

static void RemoveActiveEvent(TimingEvent* event)
{
  if (event->next)
    event->next->prev = event->prev;
  else
    s_active_events_tail = event->prev;

  if (event->prev)
  {
    event->prev->next = event->next;
  }
  else
  {
    g_queue.head = event->next;
    if (g_queue.head)
      UpdateCPUDowncount();
  }

  event->prev = nullptr;
  event->next = nullptr;

  s_active_event_count--;
}

static void SortEvents()
{
  std::vector<TimingEvent*> events;
  events.reserve(s_active_event_count);

  TimingEvent* next = g_queue.head;
  while (next)
  {
    TimingEvent* current = next;
    events.push_back(current);
    next = current->next;
    current->prev = nullptr;
    current->next = nullptr;
  }

  g_queue.head = nullptr;
  s_active_events_tail = nullptr;
  s_active_event_count = 0;

  for (TimingEvent* event : events)
    AddActiveEvent(event);
}

static TimingEvent* FindActiveEvent(const char* name)
{
  for (TimingEvent* event = g_queue.head; event; event = event->next)
  {
    if (event->GetName().compare(name) == 0)
      return event;
  }

  return nullptr;
}

void RunEvents()
{
  TickCount pending_ticks = CPU::GetPendingTicks();
  CPU::ResetPendingTicks();
  while (pending_ticks > 0)
  {
    const TickCount time = std::min(pending_ticks, g_queue.head->GetDowncount());
    s_global_tick_counter += static_cast<uint32_t>(time);
    g_queue.time += static_cast<uint32_t>(time);
    pending_ticks -= time;

    // Now we can actually run the callbacks.
    while (g_queue.head->GetDowncount() <= 0)
    {
      // move it to the end, since that'll likely be its new position
      TimingEvent* event = g_queue.head;
      s_current_event = event;

      // Factor late time into the time for the next invocation.
      const TickCount ticks_late = -event->GetDowncount();
      const TickCount ticks_to_execute = event->GetTimeSinceLastRun();
      event->m_run_time += event->m_interval;
      event->m_last_run_time = g_queue.time;

      // The cycles_late is only an indicator, it doesn't modify the cycles to execute.
      event->m_callback(event->m_callback_param, ticks_to_execute, ticks_late);
      if (event->m_active)
        SortEvent(event);
    }
  }

  s_current_event = nullptr;
  g_spu.MixAhead();
  UpdateCPUDowncount();
}

bool DoState(StateWrapper& sw)
{
  sw.Do(&s_global_tick_counter);

  if (sw.IsReading())
  {
    // Load timestamps for the clock events.
    // Any oneshot events should be recreated by the load state method, so we can fix up their times here.
    uint32_t event_count = 0;
    sw.Do(&event_count);

    for (uint32_t i = 0; i < event_count; i++)
    {
      char event_name[64];
      TickCount downcount, time_since_last_run, period, interval;
      sw.DoCString(event_name, sizeof(event_name));
      sw.Do(&downcount);
      sw.Do(&time_since_last_run);
      sw.Do(&period);
      sw.Do(&interval);
      /* States are saved with every due event run, so each is pending; one already due never runs, as the CPU
       * would not advance. Real states are late by a CPU slice at most; a crafted one could stall for minutes. */
      static constexpr TickCount MAX_LATENESS = System::MASTER_CLOCK / 60;
      static constexpr TickCount MAX_TICKS = std::numeric_limits<TickCount>::max() / 2;
      if (sw.HasError() || period <= 0 || interval <= 0 || downcount <= 0 || downcount > MAX_TICKS ||
          time_since_last_run < -MAX_LATENESS || time_since_last_run > MAX_TICKS ||
          static_cast<int64_t>(downcount) + static_cast<int64_t>(time_since_last_run) < 0)
      {
        return false;
      }

      TimingEvent* event = FindActiveEvent(event_name);
      if (!event)
        continue;

      /* The CRTC event is recalculated from the restored GPU state and must run regularly to finish a frame. */
      /* A second bounds it at every overclock, including a state saved under a different one. */
      if (event->GetName() == "GPU CRTC Tick" &&
          (downcount > System::MASTER_CLOCK || time_since_last_run > System::MASTER_CLOCK || period != 1 ||
           interval != 1))
      {
        return false;
      }

      // Using reschedule is safe here since we call sort afterwards.
      event->m_run_time = g_queue.time + downcount;
      event->m_last_run_time = g_queue.time - time_since_last_run;
      event->m_period = period;
      event->m_interval = interval;
    }

    if (sw.GetVersion() < 43)
    {
      uint32_t last_event_run_time = 0;
      sw.Do(&last_event_run_time);
    }

    SortEvents();
  }
  else
  {

    sw.Do(&s_active_event_count);

    for (TimingEvent* event = g_queue.head; event; event = event->next)
    {
      sw.Do(&event->m_name);
      TickCount downcount = event->GetDowncount(), time_since_last_run = event->GetTimeSinceLastRun();
      sw.Do(&downcount);
      sw.Do(&time_since_last_run);
      sw.Do(&event->m_period);
      sw.Do(&event->m_interval);
    }
  }

  return !sw.HasError();
}

} // namespace TimingEvents

TimingEvent::TimingEvent(std::string name, TickCount period, TickCount interval, TimingEventCallback callback,
                         void* callback_param)
  : m_callback(callback), m_callback_param(callback_param), m_run_time(interval), m_last_run_time(0),
    m_period(period), m_interval(interval), m_name(std::move(name))
{
}

TimingEvent::~TimingEvent()
{
  if (m_active)
    TimingEvents::RemoveActiveEvent(this);
}

TickCount TimingEvent::GetTicksSinceLastExecution() const
{
  return CPU::GetPendingTicks() + GetTimeSinceLastRun();
}

TickCount TimingEvent::GetTicksUntilNextExecution() const
{
  return std::max(GetDowncount() - CPU::GetPendingTicks(), static_cast<TickCount>(0));
}

void TimingEvent::Delay(TickCount ticks)
{
  if (!m_active)
    return;

  m_run_time += ticks;
  TimingEvents::SortEvent(this);
}

void TimingEvent::Schedule(TickCount ticks)
{
  const TickCount pending_ticks = CPU::GetPendingTicks();
  m_run_time = TimingEvents::g_queue.time + pending_ticks + ticks;

  if (!m_active)
  {
    // Event is going active, so we want it to only execute ticks from the current timestamp.
    m_last_run_time = TimingEvents::g_queue.time + pending_ticks;
    m_active = true;
    TimingEvents::AddActiveEvent(this);
  }
  else
  {
    // Event is already active, so we leave the time since last run alone, and just modify the downcount.
    // If this is a call from an IO handler for example, re-sort the event queue.
    if (TimingEvents::s_current_event != this)
      TimingEvents::SortEvent(this);
  }
}

void TimingEvent::SetIntervalAndSchedule(TickCount ticks)
{
  SetInterval(ticks);
  Schedule(ticks);
}

void TimingEvent::SetPeriodAndSchedule(TickCount ticks)
{
  SetPeriod(ticks);
  SetInterval(ticks);
  Schedule(ticks);
}

void TimingEvent::InvokeEarly(bool force /* = false */)
{
  if (!m_active)
    return;

  const TickCount pending_ticks = CPU::GetPendingTicks();
  const TickCount ticks_to_execute = GetTimeSinceLastRun() + pending_ticks;
  if ((!force && ticks_to_execute < m_period) || ticks_to_execute <= 0)
    return;

  m_run_time = TimingEvents::g_queue.time + pending_ticks + m_interval;
  m_last_run_time += ticks_to_execute;
  m_callback(m_callback_param, ticks_to_execute, 0);

  // Since we've changed the downcount, we need to re-sort the events.
  TimingEvents::SortEvent(this);
}

void TimingEvent::RunPart(TickCount ticks_to_leave)
{
  const TickCount ticks_to_execute = GetTicksSinceLastExecution() - ticks_to_leave;
  if (!m_active || ticks_to_execute <= 0)
    return;

  m_last_run_time += ticks_to_execute;
  m_callback(m_callback_param, ticks_to_execute, 0);
}

void TimingEvent::Activate()
{
  if (m_active)
    return;

  // leave the downcount intact
  const uint32_t time = TimingEvents::g_queue.time + CPU::GetPendingTicks();
  m_run_time += time;
  m_last_run_time += time;

  m_active = true;
  TimingEvents::AddActiveEvent(this);
}

void TimingEvent::Deactivate()
{
  if (!m_active)
    return;

  const uint32_t time = TimingEvents::g_queue.time + CPU::GetPendingTicks();
  m_run_time -= time;
  m_last_run_time -= time;

  m_active = false;
  TimingEvents::RemoveActiveEvent(this);
}
