#include "core/input/pad.h"
#include "common/io/state_wrapper.h"
#include "core/input/controller.h"
#include "core/input/multitap.h"
#include "core/system/host_interface.h"
#include "core/system/interrupt_controller.h"
#include "core/system/memory_card.h"
#include "core/system/system.h"

Pad g_pad;

Pad::Pad() = default;

Pad::~Pad() = default;

void Pad::Initialize()
{
  m_transfer_event = TimingEvents::CreateTimingEvent(
    "Pad Serial Transfer", 1, 1,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<Pad*>(param)->TransferEvent(ticks_late); },
    this, false);
  Reset();
}

void Pad::Shutdown()
{
  m_transfer_event.reset();

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    m_controllers[i].reset();
    m_memory_cards[i].reset();
  }
}

void Pad::Reset()
{
  SoftReset();
  m_JOY_BAUD = 0;
  m_transmit_value = 0;

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (m_controllers[i])
      m_controllers[i]->Reset();

    if (m_memory_cards[i])
      m_memory_cards[i]->Reset();
  }

  for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    m_multitaps[i].Reset();
}

bool Pad::DoStateController(StateWrapper& sw, uint32_t i)
{
  ControllerType controller_type = m_controllers[i] ? m_controllers[i]->GetType() : ControllerType::None;
  ControllerType state_controller_type = controller_type;

  sw.Do(&state_controller_type);

  if (controller_type != state_controller_type)
  {
    // mismatched controller states prevents us from loading the state into the user's preferred controller.
    // just doing a reset here is a little dodgy. If there's an active xfer on the state-saved controller
    // then who knows what might happen as the rest of the packet streams in. (possibly the SIO xfer will
    // timeout and the controller will just correct itself on the next frame's read attempt -- after all on
    // physical HW removing a controller is allowed and could happen in the middle of SIO comms)

    if (m_controllers[i])
      m_controllers[i]->Reset();
  }

  // we still need to read/write the save state controller state even if the controller does not exist.
  // the marker is only expected for valid controller types.
  if (state_controller_type == ControllerType::None)
    return true;

  if (!sw.DoMarker("Controller"))
    return false;

  if (auto& controller = m_controllers[i]; controller && controller->GetType() == state_controller_type)
    return controller->DoState(sw, false);
  else if (auto dummy = Controller::Create(state_controller_type, i); dummy)
    return dummy->DoState(sw, false);

  return true;
}

bool Pad::DoStateMemcard(StateWrapper& sw, uint32_t i, bool is_memory_state)
{
  MemoryCard* const card = m_memory_cards[i].get();
  bool card_present_in_state = (card != nullptr);
  sw.Do(&card_present_in_state);

  if (sw.IsWriting())
    return !card || (sw.DoMarker("MemoryCard") && card->DoState(sw, is_memory_state));

  if (is_memory_state && card && card_present_in_state)
    return sw.DoMarker("MemoryCard") && card->DoState(sw, true);

  // Which card is in the slot is up to the settings, and its contents outlive a state: the next write would replace
  // everything saved since then in the file otherwise.
  bool same_contents = false;
  if (card_present_in_state)
  {
    const std::unique_ptr<MemoryCard> card_from_state = MemoryCard::Create();
    if (!sw.DoMarker("MemoryCard") || !card_from_state->DoState(sw, false))
      return false;

    if (card && card->GetData() == card_from_state->GetData())
    {
      card->CopyTransferState(*card_from_state);
      same_contents = true;
    }
  }

  // The game may have the directory of the card from the state in memory.
  if (card && !same_contents)
    card->Replug();

  return true;
}

bool Pad::DoState(StateWrapper& sw, bool is_memory_state)
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if ((sw.GetVersion() < 50) && (i >= 2))
    {
      if (m_controllers[i])
      {
        m_controllers[i]->Reset();
      }

      if (m_memory_cards[i])
        m_memory_cards[i]->Replug();

      // ... and make sure to skip trying to read controller_type / card_present flags which don't exist in old states.
      continue;
    }

    if (!DoStateController(sw, i))
      return false;

    if (!DoStateMemcard(sw, i, is_memory_state))
      return false;
  }

  if (sw.GetVersion() >= 50)
  {
    for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    {
      if (!m_multitaps[i].DoState(sw))
        return false;
    }
  }

  sw.Do(&m_state);
  sw.Do(&m_JOY_CTRL.bits);
  sw.Do(&m_JOY_STAT.bits);
  sw.Do(&m_JOY_MODE.bits);
  sw.Do(&m_JOY_BAUD);
  sw.Do(&m_receive_buffer);
  sw.Do(&m_transmit_buffer);
  sw.Do(&m_receive_buffer_full);
  sw.Do(&m_transmit_buffer_full);
  sw.DoEx(&m_active_device, 60, ActiveDevice::None);
  sw.DoEx(&m_transmit_value, 60, static_cast<uint8_t>(0));

  if (sw.IsReading() && m_active_device > ActiveDevice::Multitap)
    return false;

  if (sw.IsReading() && IsTransmitting())
    m_transfer_event->Activate();

  return !sw.HasError();
}

void Pad::SetController(uint32_t slot, std::unique_ptr<Controller> dev)
{
  m_controllers[slot] = std::move(dev);
}

void Pad::SetMemoryCard(uint32_t slot, std::unique_ptr<MemoryCard> dev)
{
  m_memory_cards[slot] = std::move(dev);
}

uint32_t Pad::ReadRegister(uint32_t offset)
{
  switch (offset)
  {
    case 0x00: // JOY_DATA
    {
      if (IsTransmitting())
        m_transfer_event->InvokeEarly();

      const uint8_t value = m_receive_buffer_full ? m_receive_buffer : 0xFF;
      m_receive_buffer_full = false;
      UpdateJoyStat();

      return (static_cast<uint32_t>(value) | (static_cast<uint32_t>(value) << 8) | (static_cast<uint32_t>(value) << 16) |
              (static_cast<uint32_t>(value) << 24));
    }

    case 0x04: // JOY_STAT
    {
      if (IsTransmitting())
        m_transfer_event->InvokeEarly();

      const uint32_t bits = m_JOY_STAT.bits;
      m_JOY_STAT.ACKINPUT = false;
      return bits;
    }

    case 0x08: // JOY_MODE
      return static_cast<uint32_t>(m_JOY_MODE.bits);

    case 0x0A: // JOY_CTRL
      return static_cast<uint32_t>(m_JOY_CTRL.bits);

    case 0x0E: // JOY_BAUD
      return static_cast<uint32_t>(m_JOY_BAUD);

    default:
      break;
  }
  return UINT32_C(0xFFFFFFFF);
}

void Pad::WriteRegister(uint32_t offset, uint32_t value)
{
  switch (offset)
  {
    case 0x00: // JOY_DATA
    {
      m_transmit_buffer = static_cast<uint8_t>(value);
      m_transmit_buffer_full = true;

      if (!IsTransmitting() && CanTransfer())
        BeginTransfer();

      return;
    }

    case 0x0A: // JOY_CTRL
    {
      m_JOY_CTRL.bits = static_cast<uint16_t>(value);
      if (m_JOY_CTRL.RESET)
        SoftReset();

      if (m_JOY_CTRL.ACK)
      {
        // reset stat bits; the bit itself isn't kept
        m_JOY_STAT.INTR = false;
        m_JOY_CTRL.ACK = false;
      }

      if (!m_JOY_CTRL.SELECT)
        ResetDeviceTransferState();

      if (!m_JOY_CTRL.SELECT || !m_JOY_CTRL.TXEN)
      {
        if (IsTransmitting())
          EndTransfer();
      }
      else
      {
        if (!IsTransmitting() && CanTransfer())
          BeginTransfer();
      }

      UpdateJoyStat();
      return;
    }

    case 0x08: // JOY_MODE
    {
      m_JOY_MODE.bits = static_cast<uint16_t>(value);
      return;
    }

    case 0x0E:
    {
      m_JOY_BAUD = static_cast<uint16_t>(value);
      return;
    }

    default:
      break;
  }
}

void Pad::SoftReset()
{
  if (IsTransmitting())
    EndTransfer();

  m_JOY_CTRL.bits = 0;
  m_JOY_STAT.bits = 0;
  m_JOY_MODE.bits = 0;
  m_receive_buffer = 0;
  m_receive_buffer_full = false;
  m_transmit_buffer = 0;
  m_transmit_buffer_full = false;
  ResetDeviceTransferState();
  UpdateJoyStat();
}

void Pad::UpdateJoyStat()
{
  m_JOY_STAT.RXFIFONEMPTY = m_receive_buffer_full;
  m_JOY_STAT.TXDONE = !m_transmit_buffer_full && m_state != State::Transmitting;
  m_JOY_STAT.TXRDY = !m_transmit_buffer_full;
}

void Pad::TransferEvent(TickCount ticks_late)
{
  if (m_state == State::Transmitting)
    DoTransfer(ticks_late);
  else
    DoACK();
}

void Pad::BeginTransfer()
{
  m_JOY_CTRL.RXEN = true;
  m_transmit_value = m_transmit_buffer;
  m_transmit_buffer_full = false;

  // The transfer or the interrupt must be delayed, otherwise the BIOS thinks there's no device detected.
  // It seems to do something resembling the following:
  //  1) Sets the control register up for transmitting, interrupt on ACK.
  //  2) Writes 0x01 to the TX FIFO.
  //  3) Delays for a bit.
  //  4) Writes ACK to the control register, clearing the interrupt flag.
  //  5) Clears IRQ7 in the interrupt controller.
  //  6) Waits until the RX FIFO is not empty, reads the first byte to $zero.
  //  7) Checks if the interrupt status register had IRQ7 set. If not, no device connected.
  //
  // Performing the transfer immediately will result in both the INTR bit and the bit in the interrupt
  // controller being discarded in (4)/(5), but this bit was set by the *new* transfer. Therefore, the
  // test in (7) will fail, and it won't send any more data. So, the transfer/interrupt must be delayed
  // until after (4) and (5) have been completed.

  m_state = State::Transmitting;
  m_transfer_event->SetPeriodAndSchedule(GetTransferTicks());
}

void Pad::DoTransfer(TickCount ticks_late)
{
  // A multitap in the first port has the first four devices, and the second port the one after them. The device isn't used
  // when there is a multitap in the port itself.
  const uint8_t device_index = (m_JOY_CTRL.SLOT != 0 && m_multitaps[0].IsEnabled()) ? 4u : m_JOY_CTRL.SLOT;
  Controller* const controller = m_controllers[device_index].get();
  MemoryCard* const memory_card = m_memory_cards[device_index].get();

  // set rx?
  m_JOY_CTRL.RXEN = true;

  const uint8_t data_out = m_transmit_value;

  uint8_t data_in = 0xFF;
  bool ack = false;

  switch (m_active_device)
  {
    case ActiveDevice::None:
    {
      if (m_multitaps[m_JOY_CTRL.SLOT].IsEnabled())
      {
        if ((ack = m_multitaps[m_JOY_CTRL.SLOT].Transfer(data_out, &data_in)) == true)
          m_active_device = ActiveDevice::Multitap;
      }
      else
      {
        if (!controller || (ack = controller->Transfer(data_out, &data_in)) == false)
        {
          if (!memory_card || (ack = memory_card->Transfer(data_out, &data_in)) == false)
          {
            // nothing connected to this port
          }
          else
          {
            // memory card responded, make it the active device until non-ack
            m_active_device = ActiveDevice::MemoryCard;
          }
        }
        else
        {
          // controller responded, make it the active device until non-ack
          m_active_device = ActiveDevice::Controller;
        }
      }
    }
    break;

    case ActiveDevice::Controller:
    {
      if (controller)
        ack = controller->Transfer(data_out, &data_in);
    }
    break;

    case ActiveDevice::MemoryCard:
    {
      if (memory_card)
        ack = memory_card->Transfer(data_out, &data_in);
    }
    break;

    case ActiveDevice::Multitap:
    {
      if (m_multitaps[m_JOY_CTRL.SLOT].IsEnabled())
        ack = m_multitaps[m_JOY_CTRL.SLOT].Transfer(data_out, &data_in);
    }
    break;
  }

  m_receive_buffer = data_in;
  m_receive_buffer_full = true;

  // device no longer active?
  if (!ack)
  {
    m_active_device = ActiveDevice::None;
    EndTransfer();

    // The next byte goes out even when nobody has answered this one.
    if (CanTransfer())
      BeginTransfer();
  }
  else
  {
    const bool memcard_transfer =
      m_active_device == ActiveDevice::MemoryCard ||
      (m_active_device == ActiveDevice::Multitap && m_multitaps[m_JOY_CTRL.SLOT].IsReadingMemoryCard());

    const TickCount ack_timer = GetACKTicks(memcard_transfer);
    m_state = State::WaitingForACK;
    m_transfer_event->SetPeriodAndSchedule(ack_timer);
  }

  UpdateJoyStat();
}

void Pad::DoACK()
{
  m_JOY_STAT.ACKINPUT = true;

  if (m_JOY_CTRL.ACKINTEN)
  {
    m_JOY_STAT.INTR = true;
    g_interrupt_controller.InterruptRequest(InterruptController::IRQ::IRQ7);
  }

  EndTransfer();
  UpdateJoyStat();

  if (CanTransfer())
    BeginTransfer();
}

void Pad::EndTransfer()
{
  m_state = State::Idle;
  m_transfer_event->Deactivate();
}

void Pad::ResetDeviceTransferState()
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (m_controllers[i])
      m_controllers[i]->ResetTransferState();
    if (m_memory_cards[i])
      m_memory_cards[i]->ResetTransferState();
  }

  for (uint32_t i = 0; i < NUM_MULTITAPS; i++)
    m_multitaps[i].ResetTransferState();

  m_active_device = ActiveDevice::None;
}
