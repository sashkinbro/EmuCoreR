#pragma once
#include "common/util/bitfield.h"
#include "core/input/controller.h"
#include "core/system/memory_card_image.h"
#include <future>
#include <memory>
#include <string>
#include <string_view>

class TimingEvent;

class MemoryCard final
{
public:
  MemoryCard();
  ~MemoryCard();

  static std::string SanitizeGameTitleForFileName(const std::string_view& name);

  static std::unique_ptr<MemoryCard> Create();
  static std::unique_ptr<MemoryCard> Open(std::string_view filename);

  const MemoryCardImage::DataArray& GetData() const { return m_data; }
  MemoryCardImage::DataArray& GetData() { return m_data; }
  const std::string& GetFilename() const { return m_filename; }
  void SetFilename(std::string filename) { m_filename = std::move(filename); }

  void Reset();
  /// The states of runahead go back in the same timeline, so the contents are theirs. A state of the user is read into
  /// a card without a file, whose contents are only compared.
  bool DoState(StateWrapper& sw, bool is_memory_state);

  void ResetTransferState();

  /// Continues a transfer that was going on with a card of the same contents.
  void CopyTransferState(const MemoryCard& card);

  /// The card is gone for a second and then a new one, so that the game forgets what it knows of the contents.
  void Replug();
  bool Transfer(const uint8_t data_in, uint8_t* data_out);

  void Format();

  /// Called between frames, tells how the write that was going on ended.
  void CheckSave()
  {
    if (m_save_result.valid())
      FinishSave(false);
  }

  /// Writes a changed card without the usual delay when the game is done with it. A paused game can be closed by the
  /// system at any time.
  void SaveWhilePaused();

private:
  // long enough for everything to finish writing
  static constexpr uint32_t SAVE_DELAY_IN_SECONDS = 5;

  static constexpr uint32_t REPLUG_FRAMES = 60;
  static constexpr uint32_t QUIET_FRAMES = 30; // without a write, then the game is done with the card

  union FLAG
  {
    uint8_t bits;

    BitField<uint8_t, bool, 3, 1> no_write_yet;
    BitField<uint8_t, bool, 2, 1> write_error;
  };

  enum class State : uint8_t
  {
    Idle,
    Command,

    ReadCardID1,
    ReadCardID2,
    ReadAddressMSB,
    ReadAddressLSB,
    ReadACK1,
    ReadACK2,
    ReadConfirmAddressMSB,
    ReadConfirmAddressLSB,
    ReadData,
    ReadChecksum,
    ReadEnd,

    WriteCardID1,
    WriteCardID2,
    WriteAddressMSB,
    WriteAddressLSB,
    WriteData,
    WriteChecksum,
    WriteACK1,
    WriteACK2,
    WriteEnd,

    ReadID,
  };

  static TickCount GetSaveDelayInTicks();

  bool LoadFromFile();
  bool IsUnplugged() const;
  bool HasUnsavedContents();
  bool SaveIfChanged(bool display_osd_message);
  void StartSave();
  void FinishSave(bool wait);
  bool OnSaved(bool saved, bool display_osd_message);
  void QueueFileSave();

  std::unique_ptr<TimingEvent> m_save_event;

  State m_state = State::Idle;
  FLAG m_FLAG = {};
  uint16_t m_address = 0;
  uint8_t m_sector_offset = 0;
  uint8_t m_checksum = 0;
  uint8_t m_last_byte = 0;
  bool m_changed = false;
  bool m_save_failed = false;
  bool m_replugging = false;
  uint32_t m_replug_start_frame = 0;
  uint32_t m_last_write_frame = 0;

  // What the file has, or gets from the thread behind the result.
  std::shared_ptr<const MemoryCardImage::DataArray> m_saved_data;
  std::future<bool> m_save_result;

  MemoryCardImage::DataArray m_data{};

  std::string m_filename;
};
