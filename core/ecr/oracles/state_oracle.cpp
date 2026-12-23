// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR ECR Save-State Oracle:
//   round trip : save -> load -> save gives the same bytes, and the frames after a load are the frames
//                that followed the save the first time.
//   truncation : a state cut short at any point is refused.
//   corruption : a state with random bytes changed is either refused, leaving the running machine exactly
//                as it was, or loaded, and then the core neither crashes nor hangs.
//
// Usage: state_oracle <libecr_android.so> [--bios <path>] [--game <path>] [--frames <N>] [--cases <N>]
//                     [--seed <N>] [--shard <i>/<n>]
// Without --bios a small synthetic BIOS runs. Each target runs in a child process, so a crash is reported
// with its case number and the run carries on.
#include "mips_emitter.h"

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace ecr_oracle;

namespace {

struct Target {
  const char* name;
  const char* cpu_mode;
  const char* fastmem_mode;
  bool rewrite;
  bool pgxp;
  bool threaded_gpu;
};

constexpr Target kTargets[] = {
  {"CachedInterpreter", "CachedInterpreter", "Disabled", false, false, false},
  {"Recompiler_LUT_RW", "Recompiler", "LUT", true, false, false},
  {"Recompiler_MMap_RW", "Recompiler", "MMap", true, false, true},
  {"Recompiler_PGXP_C", "Recompiler", "MMap", false, true, false},
};

const Target* g_target = nullptr;
std::string g_sys_dir;
std::string g_bios_file;
uint64_t g_frame_hash = 0;
const char* g_runahead = "0";
bool g_synthetic = false;
bool g_options_changed = false;
const char* g_crop = nullptr;  // the core's own default
int16_t g_buttons = 0;

bool EnvironmentCallback(unsigned command, void* data) {
  switch (command) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *static_cast<const char**>(data) = g_sys_dir.c_str();
      return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
      auto* var = static_cast<retro_variable*>(data);
      const std::string key(var->key ? var->key : "");
      const char* val = nullptr;
      if (key == "ecr_GPU_Renderer") val = "Software";
      else if (key == "ecr_GPU_UseThread") val = g_target->threaded_gpu ? "true" : "false";
      else if (key == "ecr_CPU_ExecutionMode") val = g_target->cpu_mode;
      else if (key == "ecr_CPU_RecompilerBlockLinking") val = "true";
      else if (key == "ecr_CPU_RecompilerICache") val = "false";
      else if (key == "ecr_CPU_RecompilerMemoryExceptions") val = "false";
      else if (key == "ecr_CPU_FastmemMode") val = g_target->fastmem_mode;
      else if (key == "ecr_CPU_FastmemRewrite") val = g_target->rewrite ? "true" : "false";
      else if (key == "ecr_GPU_PGXPEnable") val = g_target->pgxp ? "true" : "false";
      else if (key == "ecr_GPU_PGXPKeepWithSoftware") val = "true";  // PGXP is off in the software renderer otherwise
      else if (key == "ecr_GPU_PGXPCPU") val = g_target->pgxp ? "true" : "false";
      else if (key == "ecr_Main_RunaheadFrameCount") val = g_runahead;
      else if (key == "ecr_Display_CropMode") val = g_crop;
      else if (key == "ecr_Console_Region") val = "NTSC-U";
      else if (key == "ecr_Console_Enable8MBRAM") val = "false";
      else if (key == "ecr_BIOS_PathNTSCU") val = g_bios_file.c_str();
      else if (key == "ecr_BIOS_PathNTSCJ") val = g_bios_file.c_str();
      else if (key == "ecr_BIOS_PathPAL") val = g_bios_file.c_str();
      else if (key == "ecr_BIOS_PatchFastBoot") val = "false";
      else if (key == "ecr_MemoryCards_Card1Type") val = "NonPersistent";
      else if (key == "ecr_MemoryCards_Card2Type") val = "None";
      else if (key == "ecr_Controller1_Type") val = "AnalogController";
      else if (key == "ecr_Main_ApplyGameSettings") val = "false";
      else if (key == "ecr_Main_SaveStateCompression") val = "Uncompressed";
      else if (key == "ecr_CDROM_ReadThread") val = "false";
      else if (key == "ecr_Audio_FastHook") val = "false";
      var->value = val;
      return val != nullptr;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *static_cast<bool*>(data) = g_options_changed;
      g_options_changed = false;
      return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
      *static_cast<bool*>(data) = true;
      return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      *static_cast<int*>(data) = 3;  // VIDEO | AUDIO
      return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
    case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
      return true;
    default:
      return false;
  }
}

void VideoCallback(const void* data, unsigned width, unsigned height, size_t pitch) {
  if (!data || width == 0 || height == 0) return;
  uint64_t hash = (static_cast<uint64_t>(width) << 32) | height;
  const auto* src = static_cast<const uint8_t*>(data);
  for (unsigned y = 0; y < height; y++) hash = hash * 0x100000001B3ULL ^ Fnv1a64(src + y * pitch, width * 2u);
  g_frame_hash = hash;
}

struct Rng {
  uint64_t s;
  uint32_t Next() {
    s += 0x9E3779B97F4A7C15ULL;
    uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<uint32_t>(z >> 32);
  }
  uint32_t Below(uint32_t n) { return n ? Next() % n : 0; }
};

uint32_t Read32(const std::vector<uint8_t>& d, size_t off) {
  uint32_t v = 0;
  if (off + 4 <= d.size()) std::memcpy(&v, d.data() + off, 4);
  return v;
}

// Byte offsets inside SAVE_STATE_HEADER.
constexpr size_t kHeaderCompressionType = 4 + 4 + 128 + 32 + 8 * 4;
constexpr size_t kHeaderUncompressedSize = kHeaderCompressionType + 8;
constexpr size_t kHeaderOffsetToData = kHeaderCompressionType + 12;
constexpr size_t kHeaderSize = kHeaderCompressionType + 16;

struct Section {
  const char* name;
  size_t start;
  size_t end;
};

std::vector<Section> FindSections(const std::vector<uint8_t>& state, size_t data_start, size_t data_end) {
  static const char* const names[] = {"System", "CPU", "Bus", "DMA", "InterruptController", "GPU", "GPU-VRAM",
                                      "CDROM", "Pad", "Controller", "MemoryCard", "Timers", "SPU", "MDEC", "SIO",
                                      "Events", "Overclock"};
  std::vector<Section> out;
  size_t pos = data_start;
  for (const char* name : names) {
    std::vector<uint8_t> key(4 + std::strlen(name));
    const uint32_t len = static_cast<uint32_t>(std::strlen(name));
    std::memcpy(key.data(), &len, 4);
    std::memcpy(key.data() + 4, name, len);
    const void* hit = memmem(state.data() + pos, data_end - pos, key.data(), key.size());
    if (!hit) continue;
    pos = static_cast<size_t>(static_cast<const uint8_t*>(hit) - state.data()) + key.size();
    if (!out.empty()) out.back().end = pos - key.size();
    out.push_back({name, pos, data_end});
  }
  return out;
}

struct Shared {
  volatile uint32_t next_case;
  volatile uint32_t rejected;
  volatile uint32_t accepted;
  volatile uint32_t failures;
  volatile uint32_t setup_done;
  char what[160];
};

struct Core {
  EcrApi& api;
  size_t (*serialize_size)();
  bool (*serialize)(void*, size_t);
  bool (*unserialize)(const void*, size_t);

  std::vector<uint8_t> Save() const {
    std::vector<uint8_t> state(serialize_size());
    if (!serialize(state.data(), state.size())) return {};
    const size_t end = static_cast<size_t>(Read32(state, kHeaderOffsetToData)) + Read32(state, kHeaderUncompressedSize);
    if (end < state.size()) state.resize(end);
    return state;
  }
  bool Load(const std::vector<uint8_t>& state) const { return unserialize(state.data(), state.size()); }
  uint64_t RamHash() const { return Fnv1a64(api.retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM), 2u * 1024u * 1024u); }
};

std::string DescribeDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                         const std::vector<Section>& sections) {
  if (a.size() != b.size()) return "size " + std::to_string(a.size()) + " vs " + std::to_string(b.size());
  size_t count = 0, first = 0;
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] == b[i]) continue;
    if (count++ == 0) first = i;
  }
  if (count == 0) return "";
  std::string where = "header";
  for (const Section& s : sections)
    if (first >= s.start && first < s.end) where = std::string(s.name) + "+" + std::to_string(first - s.start);
  return std::to_string(count) + " bytes differ, first in " + where;
}

// Every section that differs, with the first few offsets.
std::string DescribeSections(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                             const std::vector<Section>& sections) {
  const std::vector<Section> b_sections = FindSections(b, sections.front().start - 10, b.size());
  if (b_sections.size() != sections.size()) return "sections differ";
  std::string out;
  for (size_t n = 0; n < sections.size(); n++) {
    const Section& s = sections[n];
    const Section& t = b_sections[n];
    size_t count = 0;
    std::string where;
    for (size_t i = 0; i < std::min(s.end - s.start, t.end - t.start); i++) {
      if (a[s.start + i] != b[t.start + i] && count++ < 6) where += " +" + std::to_string(i);
    }
    if (s.end - s.start != t.end - t.start) {
      where += " size " + std::to_string(s.end - s.start) + "/" + std::to_string(t.end - t.start);
      count++;
    }
    if (count != 0) out += std::string(out.empty() ? "" : "; ") + s.name + where + " (" + std::to_string(count) + " bytes)";
  }
  return out;
}

int RunChild(EcrApi& api, const std::string& game, uint32_t boot_frames, uint32_t cases, uint32_t seed, Shared* sh) {
  Core core{api, reinterpret_cast<size_t (*)()>(dlsym(api.handle, "retro_serialize_size")),
            reinterpret_cast<bool (*)(void*, size_t)>(dlsym(api.handle, "retro_serialize")),
            reinterpret_cast<bool (*)(const void*, size_t)>(dlsym(api.handle, "retro_unserialize"))};
  const auto reset = reinterpret_cast<void (*)()>(dlsym(api.handle, "retro_reset"));
  if (!core.serialize_size || !core.serialize || !core.unserialize || !reset) return 3;

  api.retro_set_environment(EnvironmentCallback);
  api.retro_set_video_refresh(VideoCallback);
  api.retro_set_audio_sample([](int16_t, int16_t) {});
  api.retro_set_audio_sample_batch([](const int16_t*, size_t n) { return n; });
  api.retro_set_input_poll([]() {});
  api.retro_set_input_state([](unsigned port, unsigned device, unsigned, unsigned id) {
    return static_cast<int16_t>((port == 0 && device == RETRO_DEVICE_JOYPAD && id < 16) ? ((g_buttons >> id) & 1) : 0);
  });
  api.retro_init();
  retro_game_info gi{};
  gi.path = game.empty() ? nullptr : game.c_str();
  if (!api.retro_load_game(game.empty() ? nullptr : &gi)) return 3;
  const std::vector<uint8_t> fresh = core.Save();
  for (uint32_t f = 0; f < boot_frames; f++) api.retro_run();

  const std::vector<uint8_t> good = core.Save();
  if (good.size() <= kHeaderSize || Read32(good, kHeaderCompressionType) != 0) return 3;
  const size_t data_start = Read32(good, kHeaderOffsetToData);
  const std::vector<Section> sections = FindSections(good, data_start, good.size());

  const auto fail = [&](const char* test, const std::string& text) {
    std::printf("FAIL %-22s mode=%-18s %s\n", test, g_target->name, text.c_str());
    sh->failures = sh->failures + 1;
  };

  if (!sh->setup_done) {
    constexpr int kFrames = 30;
    uint64_t ram[kFrames], frame[kFrames];
    for (int i = 0; i < kFrames; i++) { api.retro_run(); ram[i] = core.RamHash(); frame[i] = g_frame_hash; }

    if (!core.Load(good)) fail("state_round_trip", "a state just saved is refused");
    const std::string diff = DescribeDiff(good, core.Save(), sections);
    if (!diff.empty()) fail("state_round_trip", diff);
    else std::printf("PASS %-22s mode=%-18s %zu bytes, %zu sections\n", "state_round_trip", g_target->name, good.size(), sections.size());

    if (!core.Load(good)) fail("state_replay", "a state just saved is refused");
    int bad = -1;
    for (int i = 0; i < kFrames && bad < 0; i++) {
      api.retro_run();
      if (core.RamHash() != ram[i] || g_frame_hash != frame[i]) bad = i;
    }
    if (bad >= 0) fail("state_replay", "frame " + std::to_string(bad) + " after the load differs");
    else std::printf("PASS %-22s mode=%-18s %d frames\n", "state_replay", g_target->name, kFrames);

    // Every frame's state must be one the loader accepts.
    int refused = -1;
    for (int i = 0; i < 60 && refused < 0; i++) {
      api.retro_run();
      if (!core.Load(core.Save())) refused = i;
    }
    if (refused >= 0) fail("state_every_frame", "the state of frame " + std::to_string(refused) + " is refused");
    else std::printf("PASS %-22s mode=%-18s 60 frames\n", "state_every_frame", g_target->name);

    // Showing the last frame of a paused game again gives the same picture and leaves the machine as it is, also when
    // the core reads its options again for it.
    if (const auto show = reinterpret_cast<void (*)()>(dlsym(api.handle, "ecr_show_frame"))) {
      std::string wrong;
      int shown = 0;
      for (int i = 0; i < 60 && wrong.empty(); i++) {
        g_frame_hash = 0;
        api.retro_run();
        const uint64_t picture = g_frame_hash;
        const std::vector<uint8_t> before = core.Save();
        g_frame_hash = 0;
        g_options_changed = (i & 1) != 0;
        show();
        if (g_options_changed) wrong = "the options were not read";
        else if (g_frame_hash != picture) wrong = "another picture after frame " + std::to_string(i);
        else wrong = DescribeDiff(before, core.Save(), sections);
        shown += picture != 0;
      }
      g_options_changed = false;
      if (wrong.empty() && shown == 0) wrong = "no picture at all";
      // A changed option is seen in the picture at once, and the old picture is back with the old option.
      const auto show_with = [&](const char* crop) {
        g_crop = crop;
        g_options_changed = true;
        g_frame_hash = 0;
        show();
        return g_frame_hash;
      };
      if (wrong.empty()) {
        const uint64_t bare = show_with("None"), cropped = show_with("Borders"), again = show_with("None");
        if (bare == 0 || cropped == 0 || bare == cropped) wrong = "a changed option is not in the picture";
        else if (bare != again) wrong = "another picture after an option was changed back";
        show_with(nullptr);
      }
      if (!wrong.empty()) fail("state_show_frame", wrong);
      else std::printf("PASS %-22s mode=%-18s %d of 60 frames had a picture\n", "state_show_frame", g_target->name, shown);
    }

    // The machine starts the same whatever ran before it, after a reset and with a game loaded in the same process.
    // A reset is compared with another one, as the disc is already in the drive by then.
    for (const char* how : {"reset", "reload"}) {
      std::vector<uint8_t> first = fresh, second;
      if (std::strcmp(how, "reset") == 0) {
        reset();
        first = core.Save();
        for (int i = 0; i < 45; i++) api.retro_run();
        reset();
        second = core.Save();
        if (!core.Load(good)) return 3;
        for (int i = 0; i < 7; i++) api.retro_run();
        reset();
        const std::vector<uint8_t> third = core.Save();
        if (DescribeSections(first, second, FindSections(first, data_start, first.size())).empty()) second = third;
      } else {
        for (int i = 0; i < 30; i++) api.retro_run();
        api.retro_unload_game();
        if (!api.retro_load_game(game.empty() ? nullptr : &gi)) return 3;
        second = core.Save();
      }
      const std::string left = DescribeSections(first, second, FindSections(first, data_start, first.size()));
      if (!left.empty()) fail("state_clean_start", std::string(how) + ": " + left);
      else std::printf("PASS %-22s mode=%-18s %s\n", "state_clean_start", g_target->name, how);
    }

    // Every input change loads an earlier state and runs the frames again; the recompiler keeps its code over that.
    {
      const Target* const target = g_target;
      constexpr uint32_t kRunaheadFrames = 400;
      std::vector<uint64_t> hashes[2], plain;
      // The core reads its options when it is initialised.
      const auto start = [&](const Target* cpu, const char* runahead) {
        api.retro_unload_game();
        api.retro_deinit();
        g_target = cpu;
        g_runahead = runahead;
        g_buttons = 0;
        api.retro_init();
        return api.retro_load_game(game.empty() ? nullptr : &gi);
      };
      const auto run = [&](const Target* cpu, const char* runahead, std::vector<uint64_t>& out) {
        if (!start(cpu, runahead)) return false;
        Rng rng{seed};
        for (uint32_t f = 0; f < std::max(boot_frames, kRunaheadFrames); f++) {
          if (rng.Below(4) == 0) g_buttons = static_cast<int16_t>(rng.Next() & 0xFFFF);
          api.retro_run();
          out.push_back(core.RamHash());
        }
        return true;
      };
      if (!run(&kTargets[0], "0", plain) || !run(&kTargets[0], "2", hashes[0]) || !run(target, "2", hashes[1])) return 3;
      if (plain == hashes[0]) fail("state_runahead", "runahead does nothing here");
      // The cached interpreter keeps blocks too, so it can be as stale as the recompiler. The synthetic program never
      // looks at the buttons: with run-ahead it is simply two frames further than without.
      if (g_synthetic) hashes[0].assign(plain.begin() + 2, plain.end());
      const auto diff = std::mismatch(hashes[0].begin(), hashes[0].end(), hashes[1].begin());
      if (diff.first != hashes[0].end())
        fail("state_runahead", "frame " + std::to_string(diff.first - hashes[0].begin()) + (g_synthetic ? " differs from the run without run-ahead" : " differs from the interpreter"));
      else std::printf("PASS %-22s mode=%-18s %zu frames\n", "state_runahead", target->name, hashes[0].size());
      if (!start(target, "0")) return 3;
    }
    sh->setup_done = 1;
  }

  if (!core.Load(good)) return 3;
  const std::vector<uint8_t> before = core.Save();

  for (uint32_t c = sh->next_case; c < cases; c++) {
    sh->next_case = c;
    Rng rng{(static_cast<uint64_t>(seed) << 32) ^ c};
    std::vector<uint8_t> bad = good;
    bool must_refuse = false;
    if (c % 8 == 0) {
      // Cut the data short, most often right after a section starts.
      const Section& s = sections[rng.Below(static_cast<uint32_t>(sections.size()))];
      const size_t cut = std::min(s.end - 1, s.start + rng.Below(rng.Below(2) ? 64 : 65536));
      bad.resize(cut);
      const uint32_t left = static_cast<uint32_t>(cut - data_start);
      if (c % 16 == 0) std::memcpy(bad.data() + kHeaderUncompressedSize, &left, 4);
      must_refuse = true;
      std::snprintf(sh->what, sizeof(sh->what), "cut in %s+%zu", s.name, cut - s.start);
    } else if (c % 8 == 1) {
      const size_t off = 8 + rng.Below(static_cast<uint32_t>(kHeaderSize - 8));
      bad[off] = static_cast<uint8_t>(rng.Next());
      std::snprintf(sh->what, sizeof(sh->what), "header byte %zu = %02X", off, bad[off]);
    } else {
      // The big memory blocks take any value; aim at the first and last bytes of a section instead.
      const Section& s = sections[rng.Below(static_cast<uint32_t>(sections.size()))];
      const uint32_t len = static_cast<uint32_t>(s.end - s.start);
      const uint32_t count = 1 + rng.Below(4);
      int n = std::snprintf(sh->what, sizeof(sh->what), "%s", s.name);
      for (uint32_t i = 0; i < count; i++) {
        const uint32_t span = std::min<uint32_t>(len, 4096);
        const uint32_t rel = rng.Below(2) ? rng.Below(span) : len - 1 - rng.Below(span);
        static const uint8_t special[] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
        const uint8_t v = rng.Below(2) ? special[rng.Below(5)] : static_cast<uint8_t>(rng.Next());
        bad[s.start + rel] = v;
        if (n > 0 && static_cast<size_t>(n) < sizeof(sh->what))
          n += std::snprintf(sh->what + n, sizeof(sh->what) - static_cast<size_t>(n), " +%u=%02X", rel, v);
      }
    }

    alarm(20);
    if (core.Load(bad)) {
      sh->accepted = sh->accepted + 1;
      if (must_refuse) fail("state_truncated", "case " + std::to_string(c) + " (" + sh->what + ") is accepted");
      for (int i = 0; i < 3; i++) api.retro_run();
      core.Save();
      if (!core.Load(good)) {
        fail("state_corrupted", "case " + std::to_string(c) + " (" + sh->what + "): the good state is refused after it");
        alarm(0);
        sh->next_case = c + 1;
        return 4;
      }
    } else {
      sh->rejected = sh->rejected + 1;
      const std::vector<uint8_t> after = core.Save();
      const std::string diff = DescribeDiff(before, after, sections);
      if (!diff.empty()) {
        fail("state_refused_restore", "case " + std::to_string(c) + " (" + sh->what + "): " + diff);
        core.Load(good);
      }
    }
    alarm(0);
    std::fflush(stdout);
  }
  sh->next_case = cases;
  api.retro_unload_game();
  api.retro_deinit();
  return 0;
}

// Fills memory with values that depend on all before them. Eight functions, each in a page of its own, take part; every
// few frames one is rewritten just after it was called, so that going back in time needs the code it had then. (A block
// rewritten 20 times in 100 frames is left to the interpreter and would hide a stale one.) The display is on, and the
// values are also drawn, so that every frame has a picture of its own.
void BuildSyntheticBios(BiosBuilder& b) {
  constexpr uint32_t kFunctions = 0x80030000u;
  const uint32_t add_v0 = BiosBuilder::I(0x09u, V0, V0, 0);
  b.Seek(0x180u);
  b.HaltLoop();
  b.Seek(0x0u);
  b.J(0xBFC00400u);
  b.Nop();
  b.Seek(0x400u);
  b.Li32(T0, 0x00400000u);
  b.Mtc0(T0, 12u);
  for (const uint32_t word : {0x00000000u, 0x03000000u, 0x05000000u, 0x06C60260u, 0x07040010u, 0x08000001u}) {
    b.Li32(T5, 0x1F801814u);  // GP1: reset, display on, its start and ranges, 320x240
    b.Li32(T6, word);
    b.Sw(T6, 0, T5);
  }
  b.Li32(S0, 0x80010000u);
  b.Li32(T1, 0x13579BDFu);
  b.Li32(S1, 0);
  for (uint32_t i = 0; i < 8; i++) {
    b.Li32(T5, kFunctions + i * 0x8000u);
    b.Li32(T6, add_v0 + i + 1);
    b.Sw(T6, 0, T5);
    b.Li32(T6, BiosBuilder::R(RA, 0, 0, 0, 0x08u));  // jr ra
    b.Sw(T6, 4, T5);
    b.Sw(ZERO, 8, T5);
  }
  BiosBuilder::Label loop, no_patch, no_draw;
  b.Bind(loop);
  b.Andi(T5, S1, 7);
  b.Emit(BiosBuilder::R(0, T5, T5, 15, 0x00u));  // sll t5, t5, 15
  b.Li32(T6, kFunctions);
  b.Addu(T5, T5, T6);
  b.Addu(V0, T1, ZERO);
  b.Emit(BiosBuilder::R(T5, 0, RA, 0, 0x09u));  // jalr t5
  b.Nop();
  b.Addu(T1, V0, ZERO);
  b.Andi(T6, S1, 0x7FFF);
  b.Addiu(S1, S1, 1);
  b.Bne(T6, ZERO, no_patch);
  b.Nop();
  b.Emit(BiosBuilder::R(0, S1, T6, 15, 0x02u));  // srl t6, s1, 15
  b.Andi(T5, T6, 7);
  b.Emit(BiosBuilder::R(0, T5, T5, 15, 0x00u));
  b.Li32(T7, kFunctions);
  b.Addu(T5, T5, T7);
  b.Andi(T6, T6, 0xFFF);
  b.Li32(T7, add_v0 + 16);
  b.Addu(T6, T6, T7);
  b.Sw(T6, 0, T5);
  b.Bind(no_patch);
  b.Andi(T6, S1, 0x3FF);
  b.Bne(T6, ZERO, no_draw);
  b.Nop();
  b.Li32(T5, 0x1F801810u);
  b.Li32(T7, 0x00FFFFFFu);
  b.Emit(BiosBuilder::R(T1, T7, T6, 0, 0x24u));  // and t6, t1, t7
  b.Li32(T7, 0x02000000u);
  b.Addu(T6, T6, T7);
  b.Sw(T6, 0, T5);  // GP0: fill with the value as its colour, at a place that comes from it too
  b.Li32(T7, 0x007F00F0u);
  b.Emit(BiosBuilder::R(T1, T7, T6, 0, 0x24u));
  b.Sw(T6, 0, T5);
  b.Li32(T6, 0x00200040u);
  b.Sw(T6, 0, T5);
  b.Bind(no_draw);
  b.Andi(T2, T1, 0x3FFCu);
  b.Addu(T3, S0, T2);
  b.Lw(T4, 0, T3);
  b.Nop();
  b.Addu(T1, T1, T4);
  b.Addiu(T1, T1, 0x3D);
  b.Sw(T1, 0, T3);
  b.Bne(T1, ZERO, loop);
  b.Nop();
  b.HaltLoop();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <libecr_android.so> [--bios <path>] [--game <path>] [--frames <N>] [--cases <N>] [--seed <N>] [--shard <i>/<n>]\n", argv[0]);
    return 2;
  }
  std::string bios, game;
  uint32_t frames = 0, cases = 400, seed = 1;
  unsigned shard_index = 0, shard_count = 1;
  for (int i = 2; i + 1 < argc; i += 2) {
    const std::string key(argv[i]);
    if (key == "--bios") bios = argv[i + 1];
    else if (key == "--game") game = argv[i + 1];
    else if (key == "--frames") frames = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
    else if (key == "--cases") cases = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
    else if (key == "--seed") seed = static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
    else if (key != "--shard" || std::sscanf(argv[i + 1], "%u/%u", &shard_index, &shard_count) != 2 ||
             shard_count == 0 || shard_index >= shard_count) {
      std::fprintf(stderr, "Bad argument: %s\n", argv[i]);
      return 2;
    }
  }
  if (frames == 0) frames = bios.empty() ? 10 : 200;

  char tmp_template[] = "/data/local/tmp/ecr-state-oracle-XXXXXX";
  if (!mkdtemp(tmp_template)) { std::perror("mkdtemp"); return 2; }
  g_sys_dir = tmp_template;
  g_bios_file = "bios.bin";
  const std::string bios_full = g_sys_dir + "/" + g_bios_file;
  g_synthetic = bios.empty() && game.empty();
  if (bios.empty()) {
    BiosBuilder b;
    BuildSyntheticBios(b);
    b.WriteFile(bios_full);
  } else if (symlink(bios.c_str(), bios_full.c_str()) != 0) {
    std::perror("symlink");
    return 2;
  }

  auto* sh = static_cast<Shared*>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  if (sh == MAP_FAILED) return 2;

  int failures = 0, checks = 0;
  for (size_t t = 0; t < std::size(kTargets); t++) {
    if (t % shard_count != shard_index) continue;
    g_target = &kTargets[t];
    std::memset(sh, 0, sizeof(*sh));
    int crashes = 0;
    while (sh->next_case < cases || !sh->setup_done) {
      std::fflush(stdout);
      const pid_t pid = fork();
      if (pid == 0) {
        EcrApi api;
        const int rc = api.Load(argv[1]) ? RunChild(api, game, frames, cases, seed, sh) : 3;
        std::fflush(stdout);
        _exit(rc);
      }
      int status = 0;
      waitpid(pid, &status, 0);
      if (WIFSIGNALED(status)) {
        const int sig = WTERMSIG(status);
        std::printf("FAIL %-22s mode=%-18s case %u (%s): %s\n", "state_corrupted", g_target->name, sh->next_case,
                    sh->setup_done ? sh->what : "setup", sig == SIGALRM ? "hang" : strsignal(sig));
        sh->failures = sh->failures + 1;
        if (!sh->setup_done || ++crashes >= 12) break;
        sh->next_case = sh->next_case + 1;
      } else if (WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 4) {
        std::printf("FAIL %-22s mode=%-18s cannot run (exit %d)\n", "state_setup", g_target->name, WEXITSTATUS(status));
        sh->failures = sh->failures + 1;
        break;
      }
    }
    checks++;
    failures += static_cast<int>(sh->failures);
    std::printf("%s %-22s mode=%-18s cases=%u refused=%u loaded=%u\n", sh->failures ? "FAIL" : "PASS", "state_fuzz",
                g_target->name, sh->next_case, sh->rejected, sh->accepted);
  }

  std::error_code ignored;
  std::filesystem::remove_all(g_sys_dir, ignored); // the core makes folders of its own in it
  std::printf("State Oracle Summary: %d targets, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
