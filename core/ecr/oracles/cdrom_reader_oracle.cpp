// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Disc reader oracle: the thread that reads the disc ahead of the game (core/cdrom/cdrom_async_reader.cpp).
//
// Asks for sectors in the ways the drive does: one after the other, with some skipped, again, far away, and a second
// request before the first is done, on a made-up disc that is slow at random and at times fails. What comes back has to be
// the sector that was asked for last. Position requests in between may not wait for everything that is read ahead, and a
// sector that failed once has to be read again. A place past the end is an error every time. It doesn't need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -ffunction-sections
//         -Wl,--gc-sections -Icore/ecr/src -Icore/ecr/dep/libecr-common/include core/ecr/oracles/cdrom_reader_oracle.cpp
//         core/ecr/src/core/cdrom/cdrom_async_reader.cpp core/ecr/src/common/cd_image/cd_image.cpp -o cdrom_reader_oracle
#include "common/io/file_system.h"
#include "common/util/log.h"
#include "core/cdrom/cdrom_async_reader.h"

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <random>

// What cd_image.cpp wants from the rest of the core, none of which is used here.
namespace FileSystem {
std::string GetDisplayNameFromPath(const std::string_view& path) { return std::string(path); }
std::string_view StripExtension(const std::string_view& path) { return path; }
} // namespace FileSystem
namespace Log {
void Writef(const char*, const char*, LogLevel, const char*, ...) {}
} // namespace Log

namespace {

constexpr uint32_t DISC_SECTORS = 20000;

// sleeping takes a millisecond or more on some devices, however short it should be
void Spend(uint32_t us)
{
  const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
  while (std::chrono::steady_clock::now() < end) {}
}

class TestDisc final : public CDImage
{
public:
  TestDisc() : CDImage(OpenFlags::None)
  {
    m_filename = "test";
    m_lba_count = DISC_SECTORS;
    Track track = {};
    track.track_number = 1;
    track.length = DISC_SECTORS;
    track.mode = TrackMode::Mode2Raw;
    m_tracks.push_back(track);
    Index index = {};
    index.file_sector_size = RAW_SECTOR_SIZE;
    index.track_number = 1;
    index.index_number = 1;
    index.length = DISC_SECTORS;
    index.mode = TrackMode::Mode2Raw;
    m_indices.push_back(index);
    AddLeadOutIndex();
    Seek(0u);
  }

  bool ReadSectorFromIndex(void* buffer, const Index&, LBA lba) override
  {
    reads++;
    const uint32_t us = delay_us.load();
    if (us > 0) Spend(us);
    if (lba == fails_once.load())
    {
      fails_once = UINT32_MAX;
      return false;
    }
    uint32_t words[RAW_SECTOR_SIZE / 4];
    for (uint32_t i = 0; i < RAW_SECTOR_SIZE / 4; i++) words[i] = lba * 2654435761u + i;
    std::memcpy(buffer, words, sizeof(words));
    return true;
  }

  std::atomic<uint32_t> reads{0};
  std::atomic<uint32_t> delay_us{0};
  std::atomic<uint32_t> fails_once{UINT32_MAX};
};

bool IsSector(const CDROMAsyncReader::SectorBuffer& data, const CDImage::SubChannelQ& subq, uint32_t lba)
{
  uint32_t first, last;
  std::memcpy(&first, data.data(), 4);
  std::memcpy(&last, data.data() + CDImage::RAW_SECTOR_SIZE - 4, 4);
  const auto [m, s, f] = CDImage::Position::FromLBA(lba).ToBCD();
  return first == lba * 2654435761u && last == first + CDImage::RAW_SECTOR_SIZE / 4 - 1 && subq.IsCRCValid() &&
         subq.absolute_minute_bcd == m && subq.absolute_second_bcd == s && subq.absolute_frame_bcd == f;
}

double MsSince(std::chrono::steady_clock::time_point start)
{
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

bool Requests(uint32_t readahead, uint32_t seed, uint32_t count)
{
  auto owned = std::make_unique<TestDisc>();
  TestDisc* disc = owned.get();
  CDROMAsyncReader reader;
  if (readahead > 0) reader.StartThread(readahead);
  reader.SetMedia(std::move(owned));

  std::minstd_rand random(seed);
  uint32_t lba = 0, wrong = 0, wrong_position = 0, twice = 0;
  const auto start = std::chrono::steady_clock::now();
  for (uint32_t i = 0; i < count; i++)
  {
    if (i % 64u == 0) disc->delay_us = (random() % 3u == 0) ? random() % 200u : 0u;
    const auto next = [&]() -> uint32_t {
      const uint32_t kind = random() % 32u;
      if (kind < 20u) return lba + 1u;
      if (kind < 25u) return lba + 2u + random() % 12u;
      if (kind < 27u) return lba;
      if (kind < 29u) return lba - std::min(lba, static_cast<uint32_t>(random() % 20u));
      return static_cast<uint32_t>(random() % DISC_SECTORS);
    };
    lba = next() % DISC_SECTORS;
    reader.QueueReadSector(lba);
    if (random() % 8u == 0)
    {
      // changed its mind, before or while the thread looks at the first
      if (random() % 2u) Spend(random() % 60u);
      lba = next() % DISC_SECTORS;
      reader.QueueReadSector(lba);
      twice++;
    }
    if (random() % 16u == 0)
    {
      const uint32_t other = random() % DISC_SECTORS;
      CDROMAsyncReader::SectorBuffer data;
      CDImage::SubChannelQ subq;
      if (!reader.ReadSectorUncached(other, &subq, &data) || !IsSector(data, subq, other)) wrong_position++;
    }
    if (random() % 4u == 0) Spend(random() % 100u);
    if (!reader.WaitForReadToComplete() || reader.GetLastReadSector() != lba ||
        !IsSector(reader.GetSectorBuffer(), reader.GetSectorSubQ(), lba))
      wrong++;
    if (random() % 4096u == 0) reader.SetMedia(reader.RemoveMedia()), reader.QueueReadSector(lba), reader.WaitForReadToComplete();
  }
  const double ms = MsSince(start);
  const bool ok = wrong == 0 && wrong_position == 0;
  std::printf("%s requests     ahead=%-2" PRIu32 " seed=%" PRIu32 " sectors=%" PRIu32 " asked twice=%" PRIu32 " wrong=%" PRIu32
              " wrong position=%" PRIu32 " read=%" PRIu32 " in %.0f ms\n",
              ok ? "PASS" : "FAIL", readahead, seed, count, twice, wrong, wrong_position, disc->reads.load(), ms);
  return ok;
}

bool FailedSector(uint32_t readahead)
{
  auto owned = std::make_unique<TestDisc>();
  TestDisc* disc = owned.get();
  CDROMAsyncReader reader;
  if (readahead > 0) reader.StartThread(readahead);
  reader.SetMedia(std::move(owned));
  bool ok = true;
  for (uint32_t bad = 100; bad < 140; bad++)
  {
    disc->fails_once = bad;
    bool read = false;
    // as a game does: up to the sector, and again when that fails
    for (uint32_t lba = bad - 5u; lba <= bad; lba++)
    {
      reader.QueueReadSector(lba);
      Spend(200);
      read = reader.WaitForReadToComplete();
    }
    for (uint32_t i = 0; i < 2u && !read; i++)
    {
      reader.QueueReadSector(bad);
      read = reader.WaitForReadToComplete();
    }
    ok &= read && reader.GetLastReadSector() == bad && IsSector(reader.GetSectorBuffer(), reader.GetSectorSubQ(), bad);
    disc->fails_once = UINT32_MAX;
    reader.QueueReadSector(5000);
    reader.WaitForReadToComplete();
  }
  std::printf("%s failed sector ahead=%-2" PRIu32 " read again after an error\n", ok ? "PASS" : "FAIL", readahead);
  return ok;
}

bool PositionWait(uint32_t readahead)
{
  constexpr uint32_t SECTOR_US = 3000;
  auto owned = std::make_unique<TestDisc>();
  owned->delay_us = SECTOR_US;
  CDROMAsyncReader reader;
  if (readahead > 0) reader.StartThread(readahead);
  reader.SetMedia(std::move(owned));
  double worst = 0;
  for (uint32_t i = 0; i < 12u; i++)
  {
    reader.QueueReadSector(1000u * (i + 1u));
    Spend(1000);
    const auto start = std::chrono::steady_clock::now();
    CDImage::SubChannelQ subq;
    reader.ReadSectorUncached(50u + i, &subq, nullptr);
    worst = std::max(worst, MsSince(start));
    reader.WaitForReadToComplete();
  }
  const bool ok = worst < SECTOR_US / 1000.0 * 3.0;
  std::printf("%s position     ahead=%-2" PRIu32 " longest wait %.1f ms, a sector takes %.1f ms\n", ok ? "PASS" : "FAIL", readahead, worst,
              SECTOR_US / 1000.0);
  return ok;
}

// A place that is not on the disc is an error however often it is asked about, and the next request works again.
bool PastTheEnd(uint32_t readahead)
{
  CDROMAsyncReader reader;
  if (readahead > 0) reader.StartThread(readahead);
  reader.SetMedia(std::make_unique<TestDisc>());
  auto done = std::async(std::launch::async, [&reader]() {
    bool ok = true;
    for (uint32_t i = 0; i < 40u; i++)
    {
      const uint32_t good = 100u + i * 50u;
      reader.QueueReadSector(good);
      if (i % 2u) ok &= reader.WaitForReadToComplete(); // otherwise the thread is in the middle of reading ahead
      reader.QueueReadSector(DISC_SECTORS + CDImage::LEAD_OUT_SECTOR_COUNT + 10u);
      for (uint32_t j = 0; j < 3u; j++, Spend(100)) ok &= !reader.WaitForReadToComplete();
      reader.QueueReadSector(good);
      ok &= reader.WaitForReadToComplete() && reader.GetLastReadSector() == good &&
            IsSector(reader.GetSectorBuffer(), reader.GetSectorSubQ(), good);
    }
    return ok;
  });
  const bool returned = done.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
  const bool ok = returned && done.get();
  std::printf("%s past the end  ahead=%-2" PRIu32 "%s\n", ok ? "PASS" : "FAIL", readahead, returned ? "" : " waits forever");
  if (!returned) std::_Exit(1); // the thread cannot be stopped
  return ok;
}

} // namespace

int main(int argc, char** argv)
{
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const uint32_t seeds = (argc > 1) ? static_cast<uint32_t>(std::atoi(argv[1])) : 3u;
  int failures = 0;
  for (const uint32_t readahead : {0u, 1u, 8u, 16u, 32u})
  {
    for (uint32_t seed = 1; seed <= seeds; seed++) failures += !Requests(readahead, seed, 20000);
    failures += !FailedSector(readahead);
    failures += !PositionWait(readahead);
    failures += !PastTheEnd(readahead);
  }
  std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
