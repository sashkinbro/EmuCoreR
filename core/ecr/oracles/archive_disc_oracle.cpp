// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reads a disc out of an archive (app/src/main/cpp/archive_disc.cpp) and compares every byte with the disc itself:
//   archive_disc_oracle <game.zip|7z|rar> <game.bin> [random reads]
// The archive holds one cue sheet and that file. The first part reads from two places in turns, as a game does with its
// music and its data, further apart than what the cache holds. The time of the slowest read is how long a game stands.

#include "archive_disc.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace emucorer;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv)
{
  if (argc < 3)
  {
    std::puts("usage: archive_disc_oracle <archive> <disc image> [random reads]");
    return 2;
  }
  const int fd = open(argv[1], O_RDONLY);
  const std::string cue = fd >= 0 ? archive_disc::Mount(fd) : std::string();
  if (fd >= 0)
    close(fd);
  std::FILE* const reference = std::fopen(argv[2], "rb");
  if (cue.empty() || !reference)
  {
    std::puts("FAIL the archive or the disc image can't be opened");
    return 1;
  }

  const std::string image_name = std::string(argv[2]).substr(std::string(argv[2]).find_last_of('/') + 1);
  const std::string path = cue.substr(0, cue.rfind('/') + 1) + image_name;
  const ecr_vfs_interface* const vfs = archive_disc::Interface();
  ecr_vfs_file_handle* const file = vfs->open(path.c_str(), ECR_VFS_FILE_ACCESS_READ, 0);
  if (!file)
  {
    std::printf("FAIL there is no %s in the archive\n", image_name.c_str());
    return 1;
  }

  const int64_t size = vfs->size(file);
  std::vector<uint8_t> read(200000), wanted(200000);
  int failures = 0, wrong = 0;
  double worst = 0, total = 0;
  const auto check = [&](int64_t position, size_t count) {
    const auto start = Clock::now();
    vfs->seek(file, position, ECR_VFS_SEEK_POSITION_START);
    const int64_t got = vfs->read(file, read.data(), count);
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    total += ms;
    worst = ms > worst ? ms : worst;
    std::fseek(reference, static_cast<long>(position), SEEK_SET);
    const size_t expected = std::fread(wanted.data(), 1, count, reference);
    wrong += got != static_cast<int64_t>(expected) || std::memcmp(read.data(), wanted.data(), expected) != 0;
  };
  const auto report = [&](const char* name) {
    std::printf("%s %s: wrong reads %d, all %.0f ms, slowest %.0f ms\n", wrong ? "FAIL" : "PASS", name, wrong, total, worst);
    failures += wrong != 0;
    wrong = 0;
    worst = total = 0;
  };

  for (int i = 0; i < 18; i++)
  {
    check(size / 2 + i * (size / 45), 100000);
    check(i * (size / 50), 100000);
    if (i % 3 == 0)
      check(size - 1000, 5000);
  }
  report("two places in turns");

  std::mt19937 random(3);
  for (int i = 0; i < (argc > 3 ? std::atoi(argv[3]) : 40); i++)
    check(random() % size, 1 + random() % 150000);
  report("any places");

  vfs->close(file);
  std::fclose(reference);
  archive_disc::Unmount(cue);
  std::printf("Archive Oracle Summary: 2 targets, %d failures\n", failures);
  return failures != 0;
}
