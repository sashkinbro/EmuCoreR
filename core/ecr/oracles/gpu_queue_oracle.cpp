// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// GPU queue oracle: the queue between the emulation and the thread that draws (core/gpu/gpu_command_thread.cpp).
//
// Pushes numbered commands of all sizes, up to a whole VRAM, while the reader stalls at random for long enough to let the
// queue fill up. Every command has to arrive once, in order and with its data, and Sync() may only return after all of
// them. After WakeThread() they have to arrive without anything more being pushed. It doesn't need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++
//         -Icore/ecr/oracles/stubs -Icore/ecr/src core/ecr/oracles/gpu_queue_oracle.cpp
//         core/ecr/src/core/gpu/gpu_command_thread.cpp core/ecr/src/common/thread/event.cpp core/ecr/src/common/util/timer.cpp -o gpu_queue_oracle
#include "core/gpu/gpu_backend.cpp"

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unistd.h>

namespace {

uint16_t Pattern(uint32_t number, uint32_t index)
{
  return static_cast<uint16_t>((number * 40503u) ^ (index * 2654435761u >> 16));
}

class TestBackend final : public GPUBackend
{
public:
  TestBackend(uint32_t seed, uint32_t stall_one_in, uint32_t stall_us)
    : m_random(seed), m_stall_one_in(stall_one_in), m_stall_us(stall_us)
  {
  }

  using GPUCommandThread::WakeThread;

  std::atomic<uint32_t> arrived{0};
  std::atomic<uint32_t> errors{0};
  bool tail_too_small = false;
  uint32_t most_pending = 0;

  // After a push there has to be room for the command that sends the reader back to the start.
  void CheckAfterPush()
  {
    const uint32_t write_ptr = m_command_fifo_write_ptr.load();
    const uint32_t read_ptr = m_command_fifo_read_ptr.load();
    if (COMMAND_QUEUE_SIZE - write_ptr < sizeof(GPUBackendCommand)) tail_too_small = true;
    most_pending = std::max(most_pending, write_ptr >= read_ptr ? write_ptr - read_ptr : COMMAND_QUEUE_SIZE - read_ptr + write_ptr);
  }

protected:
  void FillVRAM(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t color, GPUBackendCommandParameters) override
  {
    Arrive(color);
  }
  void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data,
                  GPUBackendCommandParameters) override
  {
    const uint32_t number = x | (y << 16);
    const uint32_t count = width | (height << 16);
    const uint16_t* words = static_cast<const uint16_t*>(data);
    for (uint32_t i = 0; i < count; i += (count > 4096u ? 61u : 1u))
    {
      if (words[i] == Pattern(number, i)) continue;
      errors++;
      break;
    }
    Arrive(number);
  }
  void CopyVRAM(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, GPUBackendCommandParameters) override { errors++; }
  void DrawPolygon(const GPUBackendDrawPolygonCommand*) override { errors++; }
  void DrawRectangle(const GPUBackendDrawRectangleCommand*) override { errors++; }
  void DrawLine(const GPUBackendDrawLineCommand*) override { errors++; }
  void FlushRender() override {}

private:
  void Arrive(uint32_t number)
  {
    if (number != arrived.load()) errors++;
    arrived = number + 1u;
    if (m_random() % m_stall_one_in == 0) usleep(m_random() % m_stall_us);
  }

  std::minstd_rand m_random;
  uint32_t m_stall_one_in, m_stall_us;
};

bool Run(const char* name, uint32_t seed, uint32_t commands, uint32_t max_words, uint32_t sync_one_in, uint32_t stall_one_in,
         uint32_t stall_us)
{
  TestBackend backend(seed, stall_one_in, stall_us);
  backend.Initialize(true);
  std::minstd_rand random(seed * 7919u + 1u);
  uint32_t early_syncs = 0, left_behind = 0;
  const auto start = std::chrono::steady_clock::now();
  uint32_t number = 0;
  for (; number < commands; number++)
  {
    if (random() % 3u == 0)
    {
      GPUBackendFillVRAMCommand* cmd = backend.NewFillVRAMCommand();
      cmd->params.bits = 0;
      cmd->color = number;
      backend.PushCommand(cmd);
    }
    else
    {
      // mostly small, sometimes huge
      const uint32_t words = 1u + random() % ((random() % 16u == 0) ? max_words : 64u);
      GPUBackendUpdateVRAMCommand* cmd = backend.NewUpdateVRAMCommand(words);
      cmd->params.bits = 0;
      cmd->x = static_cast<uint16_t>(number);
      cmd->y = static_cast<uint16_t>(number >> 16);
      cmd->width = static_cast<uint16_t>(words);
      cmd->height = static_cast<uint16_t>(words >> 16);
      for (uint32_t i = 0; i < words; i++) cmd->data[i] = Pattern(number, i);
      backend.PushCommand(cmd);
    }
    backend.CheckAfterPush();
    if (random() % sync_one_in == 0)
    {
      backend.Sync(random() % 2u == 0);
      if (backend.arrived != number + 1u) early_syncs++;
    }
    else if (random() % sync_one_in == 0)
    {
      backend.WakeThread();
      for (uint32_t wait = 0; backend.arrived != number + 1u && wait < 20000u; wait++) usleep(100);
      if (backend.arrived == number + 1u) continue;
      left_behind++;
      backend.Sync(true);
    }
  }
  backend.Sync(true);
  const uint32_t arrived = backend.arrived;
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  backend.Shutdown();

  const bool ok = arrived == commands && backend.errors == 0 && early_syncs == 0 && left_behind == 0 && !backend.tail_too_small;
  std::printf("%s %-14s seed=%" PRIu32 " commands=%" PRIu32 " arrived=%" PRIu32 " errors=%" PRIu32 " early syncs=%" PRIu32
              " left behind=%" PRIu32 " tail=%s most waiting=%" PRIu32 " KB in %.0f ms\n",
              ok ? "PASS" : "FAIL", name, seed, commands, arrived, backend.errors.load(), early_syncs, left_behind,
              backend.tail_too_small ? "TOO SMALL" : "ok", backend.most_pending / 1024u, ms);
  return ok;
}

} // namespace

int main(int argc, char** argv)
{
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const uint32_t rounds = (argc > 1) ? static_cast<uint32_t>(std::atoi(argv[1])) : 6u;
  int failures = 0;
  for (uint32_t seed = 1; seed <= rounds; seed++)
  {
    failures += !Run("small", seed, 200000, 64, 1000, 20000, 2000);
    failures += !Run("full queue", seed, 20000, 8192, 5000, 400, 20000);
    failures += !Run("whole VRAM", seed, 1500, 1024 * 512, 300, 100, 20000);
  }
  std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
