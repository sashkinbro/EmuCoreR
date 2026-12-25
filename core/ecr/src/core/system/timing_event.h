#pragma once
#include <memory>
#include <string>

#include "core/types.h"

class StateWrapper;

// Event callback type. Second parameter is the number of cycles the event was executed "late".
using TimingEventCallback = void (*)(void* param, TickCount ticks, TickCount ticks_late);

class TimingEvent
{
public:
  TimingEvent(std::string name, TickCount period, TickCount interval, TimingEventCallback callback,
              void* callback_param);
  ~TimingEvent();

  ALWAYS_INLINE const std::string& GetName() const { return m_name; }
  ALWAYS_INLINE bool IsActive() const { return m_active; }

  // Returns the number of ticks between each event.
  ALWAYS_INLINE TickCount GetInterval() const { return m_interval; }

  // Without pending time.
  TickCount GetDowncount() const;
  TickCount GetTimeSinceLastRun() const;

  // Includes pending time.
  TickCount GetTicksSinceLastExecution() const;
  TickCount GetTicksUntilNextExecution() const;

  // Adds ticks to current execution.
  void Delay(TickCount ticks);

  void Schedule(TickCount ticks);
  void SetIntervalAndSchedule(TickCount ticks);
  void SetPeriodAndSchedule(TickCount ticks);

  // Services the event with the current accmulated time. If force is set, when not enough time is pending to
  // simulate a single cycle, the callback will still be invoked, otherwise it won't be.
  void InvokeEarly(bool force = false);

  // Does a part of the work now, all but the last ticks, without a change to when the event runs.
  void RunPart(TickCount ticks_to_leave);

  // Deactivates the event, preventing it from firing again.
  // Do not call within a callback, return Deactivate instead.
  void Activate();
  void Deactivate();

  ALWAYS_INLINE void SetState(bool active)
  {
    if (active)
      Activate();
    else
      Deactivate();
  }

  // Directly alters the interval of the event.
  void SetInterval(TickCount interval) { m_interval = interval; }
  void SetPeriod(TickCount period) { m_period = period; }

  TimingEvent* prev = nullptr;
  TimingEvent* next = nullptr;

  TimingEventCallback m_callback;
  void* m_callback_param;

  // Times of TimingEvents::Queue for active events, and relative to the current one for the others. They wrap around.
  uint32_t m_run_time;
  uint32_t m_last_run_time;
  TickCount m_period;
  TickCount m_interval;
  bool m_active = false;

  std::string m_name;
};

namespace TimingEvents {

uint32_t GetGlobalTickCounter();

void Initialize();
void Reset();

/// Creates a new event.
std::unique_ptr<TimingEvent> CreateTimingEvent(std::string name, TickCount period, TickCount interval,
                                               TimingEventCallback callback, void* callback_param, bool activate);

/// Serialization.
bool DoState(StateWrapper& sw);

void RunEvents();

void UpdateCPUDowncount();

/// The active events, sorted by their time. The recompiler reads this too.
struct Queue
{
  TimingEvent* head = nullptr;
  uint32_t time = 0; // never starts again, not even with a reset
};

extern Queue g_queue;

} // namespace TimingEvents

ALWAYS_INLINE TickCount TimingEvent::GetDowncount() const
{
  return static_cast<TickCount>(m_run_time - (m_active ? TimingEvents::g_queue.time : 0));
}

ALWAYS_INLINE TickCount TimingEvent::GetTimeSinceLastRun() const
{
  return static_cast<TickCount>((m_active ? TimingEvents::g_queue.time : 0) - m_last_run_time);
}
