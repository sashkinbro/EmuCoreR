#include "core/system/memory_card.h"
#include "common/io/file_system.h"
#include "common/io/state_wrapper.h"
#include "common/util/log.h"
#include "common/util/string_util.h"
#include "core/system/host_interface.h"
#include "core/system/system.h"
#include <array>
#include <chrono>

#include <file/file_path.h>
#include <streams/file_stream.h>
Log_SetChannel(MemoryCard);

MemoryCard::MemoryCard()
{
  m_FLAG.no_write_yet = true;

  m_save_event = TimingEvents::CreateTimingEvent(
    "Memory Card Host Flush", GetSaveDelayInTicks(), GetSaveDelayInTicks(),
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<MemoryCard*>(param)->StartSave(); },
    this, false);
}

MemoryCard::~MemoryCard()
{
  SaveIfChanged(false);
}

std::string MemoryCard::SanitizeGameTitleForFileName(const std::string_view& name)
{
  std::string ret(name);

  const uint32_t len = static_cast<uint32_t>(ret.length());
  for (uint32_t i = 0; i < len; i++)
  {
    if (ret[i] == '\\' || ret[i] == '/' || ret[i] == '?' || ret[i] == '*')
      ret[i] = '_';
  }

  return ret;
}

TickCount MemoryCard::GetSaveDelayInTicks()
{
  return System::g_ticks_per_second * SAVE_DELAY_IN_SECONDS;
}

void MemoryCard::Reset()
{
  ResetTransferState();
  SaveIfChanged(true);
  m_FLAG.no_write_yet = true;
  m_replugging = false;
}

void MemoryCard::CopyTransferState(const MemoryCard& card)
{
  m_state = card.m_state;
  m_FLAG.bits = card.m_FLAG.bits;
  m_address = card.m_address;
  m_sector_offset = card.m_sector_offset;
  m_checksum = card.m_checksum;
  m_last_byte = card.m_last_byte;
  m_replugging = false;
}

void MemoryCard::Replug()
{
  ResetTransferState();
  m_FLAG.no_write_yet = true;
  m_replugging = true;
  m_replug_start_frame = System::GetFrameNumber();
}

bool MemoryCard::IsUnplugged() const
{
  return m_replugging && (System::GetFrameNumber() - m_replug_start_frame) < REPLUG_FRAMES;
}

bool MemoryCard::DoState(StateWrapper& sw, bool is_memory_state)
{
  sw.Do(&m_state);
  sw.Do(&m_FLAG.bits);
  sw.Do(&m_address);
  sw.Do(&m_sector_offset);
  sw.Do(&m_checksum);
  sw.Do(&m_last_byte);
  sw.Do(&m_data);
  sw.Do(&m_changed);

  if (sw.IsReading() && (m_address > 0x3FF || m_sector_offset >= MemoryCardImage::FRAME_SIZE))
    return false;

  if (sw.IsReading() && is_memory_state)
  {
    // The time left until the file is written comes with the other events.
    m_save_event->Deactivate();
    m_changed |= m_save_failed;
    if (m_changed)
      QueueFileSave();
  }

  return !sw.HasError();
}

void MemoryCard::ResetTransferState()
{
  m_state = State::Idle;
  m_address = 0;
  m_sector_offset = 0;
  m_checksum = 0;
  m_last_byte = 0;
}

bool MemoryCard::Transfer(const uint8_t data_in, uint8_t* data_out)
{
  bool ack = false;
  if (IsUnplugged())
  {
    *data_out = 0xFF;
    return false;
  }

  switch (m_state)
  {

#define FIXED_REPLY_STATE(state, reply, ack_value, next_state)                                                         \
  case state:                                                                                                          \
  {                                                                                                                    \
    *data_out = reply;                                                                                                 \
    ack = ack_value;                                                                                                   \
    m_state = next_state;                                                                                              \
  }                                                                                                                    \
  break;

#define ADDRESS_STATE_MSB(state, next_state)                                                                           \
  case state:                                                                                                          \
  {                                                                                                                    \
    *data_out = 0x00;                                                                                                  \
    ack = true;                                                                                                        \
    m_address = ((m_address & uint16_t(0x00FF)) | (static_cast<uint16_t>(data_in) << 8)) & 0x3FF;                                    \
    m_state = next_state;                                                                                              \
  }                                                                                                                    \
  break;

#define ADDRESS_STATE_LSB(state, next_state)                                                                           \
  case state:                                                                                                          \
  {                                                                                                                    \
    *data_out = m_last_byte;                                                                                           \
    ack = true;                                                                                                        \
    m_address = ((m_address & uint16_t(0xFF00)) | static_cast<uint16_t>(data_in)) & 0x3FF;                                           \
    m_sector_offset = 0;                                                                                               \
    m_state = next_state;                                                                                              \
  }                                                                                                                    \
  break;

    // read state

    FIXED_REPLY_STATE(State::ReadCardID1, 0x5A, true, State::ReadCardID2);
    FIXED_REPLY_STATE(State::ReadCardID2, 0x5D, true, State::ReadAddressMSB);
    ADDRESS_STATE_MSB(State::ReadAddressMSB, State::ReadAddressLSB);
    ADDRESS_STATE_LSB(State::ReadAddressLSB, State::ReadACK1);
    FIXED_REPLY_STATE(State::ReadACK1, 0x5C, true, State::ReadACK2);
    FIXED_REPLY_STATE(State::ReadACK2, 0x5D, true, State::ReadConfirmAddressMSB);
    FIXED_REPLY_STATE(State::ReadConfirmAddressMSB, static_cast<uint8_t>(m_address >> 8), true, State::ReadConfirmAddressLSB);
    FIXED_REPLY_STATE(State::ReadConfirmAddressLSB, static_cast<uint8_t>(m_address), true, State::ReadData);

    case State::ReadData:
    {
      const uint8_t bits = m_data[static_cast<uint32_t>(m_address) * MemoryCardImage::FRAME_SIZE + m_sector_offset];
      if (m_sector_offset == 0)
        m_checksum = static_cast<uint8_t>(m_address >> 8) ^ static_cast<uint8_t>(m_address) ^ bits;
      else
        m_checksum ^= bits;

      *data_out = bits;
      ack = true;

      m_sector_offset++;
      if (m_sector_offset == MemoryCardImage::FRAME_SIZE)
      {
        m_state = State::ReadChecksum;
        m_sector_offset = 0;
      }
    }
    break;

      FIXED_REPLY_STATE(State::ReadChecksum, m_checksum, true, State::ReadEnd);
      FIXED_REPLY_STATE(State::ReadEnd, 0x47, false, State::Idle);

      // write state

      FIXED_REPLY_STATE(State::WriteCardID1, 0x5A, true, State::WriteCardID2);
      FIXED_REPLY_STATE(State::WriteCardID2, 0x5D, true, State::WriteAddressMSB);
      ADDRESS_STATE_MSB(State::WriteAddressMSB, State::WriteAddressLSB);
      ADDRESS_STATE_LSB(State::WriteAddressLSB, State::WriteData);

    case State::WriteData:
    {
      if (m_sector_offset == 0)
      {
        Log_InfoPrintf("Writing memory card sector %u", static_cast<uint32_t>(m_address));
        m_checksum = static_cast<uint8_t>(m_address >> 8) ^ static_cast<uint8_t>(m_address) ^ data_in;
        m_FLAG.no_write_yet = false;
      }
      else
      {
        m_checksum ^= data_in;
      }

      const uint32_t offset = static_cast<uint32_t>(m_address) * MemoryCardImage::FRAME_SIZE + m_sector_offset;
      m_changed |= (m_data[offset] != data_in);
      m_data[offset] = data_in;
      m_last_write_frame = System::GetFrameNumber();

      *data_out = m_last_byte;
      ack = true;

      m_sector_offset++;
      if (m_sector_offset == MemoryCardImage::FRAME_SIZE)
      {
        m_state = State::WriteChecksum;
        m_sector_offset = 0;
        if (m_changed)
          QueueFileSave();
      }
    }
    break;

    case State::WriteChecksum:
    {
      m_checksum ^= data_in; // nothing is left when it is right
      *data_out = m_last_byte;
      ack = true;
      m_state = State::WriteACK1;
    }
    break;

      FIXED_REPLY_STATE(State::WriteACK1, 0x5C, true, State::WriteACK2);
      FIXED_REPLY_STATE(State::WriteACK2, 0x5D, true, State::WriteEnd);
      // Good, or a bad checksum, after which the game writes the sector again.
      FIXED_REPLY_STATE(State::WriteEnd, (m_checksum == 0) ? 0x47 : 0x4E, false, State::Idle);

    case State::ReadID:
    {
      // Two for the card, two to acknowledge, then the number of sectors and their size.
      static constexpr std::array<uint8_t, 8> reply = {{0x5A, 0x5D, 0x5C, 0x5D, 0x04, 0x00, 0x00, 0x80}};
      *data_out = reply[m_sector_offset % reply.size()];
      m_sector_offset++;
      ack = m_sector_offset < reply.size();
      if (!ack)
      {
        m_sector_offset = 0;
        m_state = State::Idle;
      }
    }
    break;

      // new command
    case State::Idle:
    {
      // select device
      if (data_in == 0x81)
      {
        *data_out = 0xFF;
        ack = true;
        m_state = State::Command;
      }
    }
    break;

    case State::Command:
    {
      switch (data_in)
      {
        case 0x52: // read data
        {
          *data_out = m_FLAG.bits;
          ack = true;
          m_state = State::ReadCardID1;
        }
        break;

        case 0x57: // write data
        {
          *data_out = m_FLAG.bits;
          ack = true;
          m_state = State::WriteCardID1;
        }
        break;

        case 0x53: // get id
        {
          *data_out = m_FLAG.bits;
          ack = true;
          m_sector_offset = 0;
          m_state = State::ReadID;
        }
        break;

        default:
        {
          Log_ErrorPrintf("Invalid command 0x%02X", static_cast<uint32_t>(data_in));
          *data_out = m_FLAG.bits;
          ack = false;
          m_state = State::Idle;
        }
      }
    }
    break;

    default:
      break;
  }

  m_last_byte = data_in;
  return ack;
}

std::unique_ptr<MemoryCard> MemoryCard::Create()
{
  std::unique_ptr<MemoryCard> mc = std::make_unique<MemoryCard>();
  mc->Format();
  return mc;
}

std::unique_ptr<MemoryCard> MemoryCard::Open(std::string_view filename)
{
  std::unique_ptr<MemoryCard> mc = std::make_unique<MemoryCard>();
  mc->m_filename = filename;
  if (!mc->LoadFromFile())
  {
    // Nothing is lost by formatting when there is no file, or an empty one from an interrupted write.
    if (path_is_valid(mc->m_filename.c_str()) && path_get_size(mc->m_filename.c_str()) != 0)
    {
      const std::string backup = mc->m_filename + ".bak";
      if (!path_is_valid(backup.c_str()) && filestream_rename(mc->m_filename.c_str(), backup.c_str()) == 0)
      {
        Log_ErrorPrintf("The memory card '%s' can't be read, it is a .bak file now", mc->m_filename.c_str());
        g_host_interface->OnMemoryCardEvent(mc->m_filename, HostInterface::MemoryCardEvent::Replaced);
      }
      else
      {
        Log_ErrorPrintf("The memory card '%s' can't be read, nothing will be saved to it", mc->m_filename.c_str());
        g_host_interface->OnMemoryCardEvent(mc->m_filename, HostInterface::MemoryCardEvent::Unreadable);
        mc->m_filename.clear();
      }
    }

    Log_InfoPrintf("Memory card at '%s' could not be read, formatting.", mc->m_filename.c_str());
    mc->Format();
  }

  return mc;
}

void MemoryCard::Format()
{
  MemoryCardImage::Format(&m_data);
  m_changed = true;
}

bool MemoryCard::LoadFromFile()
{
  return MemoryCardImage::LoadFromFile(&m_data, m_filename.c_str());
}

bool MemoryCard::HasUnsavedContents()
{
  // Runahead comes back to the time before a save, whose contents are in the file already.
  if (m_changed && (m_filename.empty() || (m_saved_data && *m_saved_data == m_data)))
    m_changed = false;

  return m_changed;
}

bool MemoryCard::SaveIfChanged(bool display_osd_message)
{
  FinishSave(true);
  m_save_event->Deactivate();

  if (!HasUnsavedContents())
    return true;

  m_changed = false;
  m_saved_data = std::make_shared<const MemoryCardImage::DataArray>(m_data);
  return OnSaved(MemoryCardImage::SaveToFile(m_data, m_filename.c_str()), display_osd_message);
}

void MemoryCard::StartSave()
{
  m_save_event->Deactivate();
  FinishSave(false);

  // A storage that is this slow gets the next contents when it is done with the last ones.
  if (m_save_result.valid())
  {
    QueueFileSave();
    return;
  }

  if (!HasUnsavedContents())
    return;

  // The storage takes from a few milliseconds to a few frames until it has the contents, and the game goes on.
  m_changed = false;
  m_saved_data = std::make_shared<const MemoryCardImage::DataArray>(m_data);
  m_save_result = std::async(std::launch::async, [data = m_saved_data, filename = m_filename]() {
    return MemoryCardImage::SaveToFile(*data, filename.c_str());
  });
}

void MemoryCard::FinishSave(bool wait)
{
  if (!m_save_result.valid() ||
      (!wait && m_save_result.wait_for(std::chrono::seconds(0)) != std::future_status::ready))
  {
    return;
  }

  OnSaved(m_save_result.get(), true);
}

bool MemoryCard::OnSaved(bool saved, bool display_osd_message)
{
  if (!saved)
  {
    if (!m_save_failed)
    {
      Log_ErrorPrintf("The memory card '%s' could not be saved", m_filename.c_str());
      g_host_interface->OnMemoryCardEvent(m_filename, HostInterface::MemoryCardEvent::NotSaved);
    }

    // tried again until it works, the storage could be full for now
    m_saved_data.reset();
    m_changed = true;
    m_save_failed = true;
    QueueFileSave();
    return false;
  }

  m_save_failed = false;

  if (display_osd_message)
    g_host_interface->OnMemoryCardEvent(m_filename, HostInterface::MemoryCardEvent::Saved);

  return true;
}

void MemoryCard::SaveWhilePaused()
{
  FinishSave(false);
  if (m_changed && !m_save_failed && !m_save_result.valid() &&
      (System::GetFrameNumber() - m_last_write_frame) >= QUIET_FRAMES)
  {
    StartSave();
  }
}

void MemoryCard::QueueFileSave()
{
  // skip if the event is already pending, or we don't have a backing file
  if (m_save_event->IsActive() || m_filename.empty())
    return;

  m_save_event->Schedule(GetSaveDelayInTicks());
}
