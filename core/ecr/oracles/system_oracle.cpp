// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR ECR System Oracle: what a player could lose or never see working.
//   memory cards : writes reach the file, also after a state is loaded, when the storage was full, with run-ahead,
//                  and a file that can't be read is kept.
//   controllers  : the mode that a game has set comes back with a state, and the ports of a multitap.
//   disc images  : the same disc as BIN, ISO, CUE, PBP, ECM, M3U and PPF, and damaged ones.
//   the rest     : cheats with conditions, PSF files, a stopped transfer to SPU RAM.
//
// Usage: system_oracle <libecr_android.so> [--test <name>] [--list]
// The guest is a small program that sends to a controller port what the test writes to its memory. Each test runs in a
// child process with a folder of its own.
#include "mips_emitter.h"

#include <algorithm>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace ecr_oracle;

namespace {

using Bytes = std::vector<uint8_t>;

EcrApi g_api;
std::string g_dir;
std::map<std::string, std::string> g_options;
bool g_options_changed = false;  // the core looks at them again in the next frame
std::map<unsigned, uint16_t> g_buttons;
std::map<unsigned, unsigned> g_controllers;  // the port and its device; the core has digital ones by default
uint32_t g_card_events[4] = {};  // by emucorer_memory_card_event_type
uint32_t& g_card_saves = g_card_events[EMUCORER_MEMORY_CARD_SAVED];
ecr_disk_control_ext_callback g_disk = {};
int g_failures = 0;

void Check(bool ok, const char* format, ...) {
  if (ok) return;
  char text[400];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  std::printf("  %s\n", text);
  g_failures++;
}

bool EnvironmentCallback(unsigned command, void* data) {
  switch (command) {
    case ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case ECR_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *static_cast<const char**>(data) = g_dir.c_str();
      return true;
    case ECR_ENVIRONMENT_GET_VARIABLE: {
      auto* var = static_cast<ecr_variable*>(data);
      const auto option = g_options.find(var->key ? var->key : "");
      var->value = option != g_options.end() ? option->second.c_str() : nullptr;
      return var->value != nullptr;
    }
    case ECR_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *static_cast<bool*>(data) = std::exchange(g_options_changed, false);
      return true;
    case ECR_ENVIRONMENT_GET_CAN_DUPE:
      *static_cast<bool*>(data) = true;
      return true;
    case ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      *static_cast<int*>(data) = 3;
      return true;
    case ECR_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
      *static_cast<unsigned*>(data) = 1;
      return true;
    case ECR_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
      g_disk = *static_cast<const ecr_disk_control_ext_callback*>(data);
      return true;
    case EMUCORER_ENVIRONMENT_MEMORY_CARD_EVENT:
      g_card_events[static_cast<uint32_t>(static_cast<const emucorer_memory_card_event*>(data)->type) % 4u]++;
      return true;
    case ECR_ENVIRONMENT_SET_PIXEL_FORMAT:
    case ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case ECR_ENVIRONMENT_SET_GEOMETRY:
    case ECR_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case ECR_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case ECR_ENVIRONMENT_SET_CONTROLLER_INFO:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
    case ECR_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
      return true;
    default:
      return false;
  }
}

void Put32(Bytes& d, size_t at, uint32_t v) { if (d.size() < at + 4) d.resize(at + 4); std::memcpy(&d[at], &v, 4); }
void Append(Bytes& d, const void* p, size_t n) { d.insert(d.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); }
void Append(Bytes& d, const Bytes& more) { d.insert(d.end(), more.begin(), more.end()); }

bool WriteFile(const std::string& path, const void* data, size_t size) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(data, 1, size, f) == size;
  return std::fclose(f) == 0 && ok;
}
bool WriteFile(const std::string& path, const Bytes& d) { return WriteFile(path, d.data(), d.size()); }
bool WriteFile(const std::string& path, const std::string& d) { return WriteFile(path, d.data(), d.size()); }

Bytes ReadFile(const std::string& path) {
  Bytes d;
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    uint8_t part[4096];
    for (size_t n; (n = std::fread(part, 1, sizeof(part), f)) > 0;) Append(d, part, n);
    std::fclose(f);
  }
  return d;
}

// ---- The guest: fills SPU RAM a little, then exchanges bytes with a port whenever it is asked to.
constexpr uint32_t kMail = 0x10000, kSend = 0x10100, kReceived = 0x10800;
constexpr uint32_t kException = 0x10020;  // CAUSE and EPC
constexpr uint32_t kCode = 0x20000, kCodeSize = 0x800, kCodePlaces = 64;  // what a test wants to run
constexpr uint32_t kSpuPattern = 0x5AC30000u;

void BuildGuest(BiosBuilder& b) {
  b.Seek(0x180u);  // an exception in the code of a test ends it
  b.Li32(T9, 0x80000000u + kException);
  b.Mfc0(K0, 13u);
  b.Mfc0(K1, 14u);
  b.Sw(K0, 0, T9);
  b.Sw(K1, 4, T9);
  b.Jr(S7);
  b.Rfe();
  b.Seek(0x0u);
  b.J(0xBFC00400u);
  b.Nop();
  b.Seek(0x400u);
  b.Li32(T0, 0x00400000u);
  b.Mtc0(T0, 12u);

  // Eight halfwords are in the queue of the SPU when the transfer is stopped.
  b.Li32(S0, 0xBF801C00u);
  const auto spu = [&](int32_t reg, uint32_t value) { b.Li32(T1, value); b.Sh(T1, reg, S0); };
  spu(0x1AA, 0x8000u);
  spu(0x1AC, 0x0004u);
  spu(0x1A6, 0x4000u / 8u);
  spu(0x1AA, 0x8020u);
  for (uint32_t i = 0; i < 8; i++) spu(0x1A8, (kSpuPattern >> 16) + i * 0x1111u);
  spu(0x1AA, 0x8000u);

  b.Li32(S0, 0xBF801040u);
  b.Li32(S1, 0x80000000u + kMail);
  b.Li32(S2, 0x80000000u + kSend);
  b.Li32(S3, 0x80000000u + kReceived);
  b.Li32(T0, 0x0Du);
  b.Sh(T0, 8, S0);
  b.Li32(T0, 0x88u);
  b.Sh(T0, 14, S0);
  b.Sw(ZERO, 0, S1);

  BiosBuilder::Label idle, exchange, next, wait_byte, wait_ack, acked, done, delay;
  b.Bind(idle);
  b.Lw(S4, 0, S1);  // number of bytes, the port in bit 16
  b.Nop();
  b.Beq(S4, ZERO, idle);
  b.Nop();
  b.Bgez(S4, exchange);
  b.Nop();
  b.Li32(S7, b.CurrentAddr() + 4 * 4);
  b.Jalr(RA, S4);
  b.Nop();
  b.Beq(ZERO, ZERO, idle);
  b.Sw(ZERO, 0, S1);
  b.Bind(exchange);
  b.Srl(T1, S4, 16);
  b.Sll(T1, T1, 13);
  b.Ori(S5, T1, 0x1003u);
  b.Andi(S4, S4, 0xFFFFu);
  b.Sh(S5, 10, S0);
  b.Li32(T2, 200u);
  b.Bind(delay);
  b.Addiu(T2, T2, -1);
  b.Bne(T2, ZERO, delay);
  b.Nop();
  b.Addu(S6, ZERO, ZERO);
  b.Bind(next);
  b.Addu(T1, S2, S6);
  b.Lbu(T1, 0, T1);
  b.Nop();
  b.Sb(T1, 0, S0);
  b.Bind(wait_byte);
  b.Lw(T2, 4, S0);
  b.Nop();
  b.Andi(T2, T2, 2u);
  b.Beq(T2, ZERO, wait_byte);
  b.Nop();
  b.Lbu(T2, 0, S0);
  b.Addu(T1, S3, S6);
  b.Sb(T2, 0, T1);
  b.Addiu(S6, S6, 1);
  b.Beq(S6, S4, done);
  b.Nop();
  b.Li32(T3, 200u);
  b.Bind(wait_ack);
  b.Lw(T2, 4, S0);
  b.Addiu(T3, T3, -1);
  b.Andi(T2, T2, 0x200u);
  b.Bne(T2, ZERO, acked);
  b.Nop();
  b.Bne(T3, ZERO, wait_ack);
  b.Nop();
  b.Beq(ZERO, ZERO, done);
  b.Nop();
  b.Bind(acked);
  b.Ori(T1, S5, 0x10u);
  b.Sh(T1, 10, S0);
  b.Beq(ZERO, ZERO, next);
  b.Nop();
  b.Bind(done);
  b.Sh(ZERO, 10, S0);
  b.Sw(S6, 4, S1);
  b.Sw(ZERO, 0, S1);
  b.Beq(ZERO, ZERO, idle);
  b.Nop();
}

template <typename T>
T Symbol(const char* name) {
  return reinterpret_cast<T>(dlsym(g_api.handle, name));
}

uint8_t* Ram() { return static_cast<uint8_t*>(g_api.ecr_get_memory_data(ECR_MEMORY_SYSTEM_RAM)); }
uint32_t Read32(uint32_t address) { uint32_t v; std::memcpy(&v, Ram() + address, 4); return v; }
void Write32(uint32_t address, uint32_t v) { std::memcpy(Ram() + address, &v, 4); }
void Run(uint32_t frames) { for (uint32_t i = 0; i < frames; i++) g_api.ecr_run(); }

Bytes Save() {
  Bytes state(Symbol<size_t (*)()>("ecr_serialize_size")());
  if (!Symbol<bool (*)(void*, size_t)>("ecr_serialize")(state.data(), state.size())) state.clear();
  return state;
}
bool Load(const Bytes& state) { return Symbol<bool (*)(const void*, size_t)>("ecr_unserialize")(state.data(), state.size()); }

std::string GameCode() {
  const Bytes state = Save();
  return state.empty() ? "no state" : std::string(reinterpret_cast<const char*>(&state[4 + 4 + 128]));
}

bool Start(const std::string& game = {}) {
  g_api.ecr_set_environment(EnvironmentCallback);
  g_api.ecr_set_video_refresh([](const void*, unsigned, unsigned, size_t) {});
  g_api.ecr_set_audio_sample([](int16_t, int16_t) {});
  g_api.ecr_set_audio_sample_batch([](const int16_t*, size_t n) { return n; });
  g_api.ecr_set_input_poll([]() {});
  g_api.ecr_set_input_state([](unsigned port, unsigned device, unsigned, unsigned id) {
    return static_cast<int16_t>(((device & ECR_DEVICE_MASK) == ECR_DEVICE_JOYPAD && id < 16) ? ((g_buttons[port] >> id) & 1) : 0);
  });
  g_api.ecr_init();
  for (const auto& [port, device] : g_controllers) Symbol<void (*)(unsigned, unsigned)>("ecr_set_controller_port_device")(port, device);
  ecr_game_info info{};
  info.path = game.c_str();
  return g_api.ecr_load_game(game.empty() ? nullptr : &info);
}

void MustStart(const std::string& game = {}) {
  if (Start(game)) return;
  std::printf("  the core doesn't start\n");
  std::fflush(stdout);
  _exit(1);
}

void Stop() {
  g_api.ecr_unload_game();
  g_api.ecr_deinit();
}

// Sends the bytes and gives the answers, which end where the device stopped.
Bytes Exchange(uint32_t port, const Bytes& bytes) {
  std::memcpy(Ram() + kSend, bytes.data(), bytes.size());
  Write32(kMail, static_cast<uint32_t>(bytes.size()) | (port << 16));
  uint32_t frames = 0;
  while (Read32(kMail) != 0 && frames++ < 20) Run(1);
  if (Read32(kMail) != 0) return {};
  return Bytes(Ram() + kReceived, Ram() + kReceived + Read32(kMail + 4));
}

// Runs the code, which gives its results in the words from kReceived.
void RunCode(const std::function<void(BiosBuilder&)>& emit, uint32_t frames = 20,
             const std::function<void(uint32_t)>& before_frame = {}) {
  BiosBuilder b;
  b.Li32(A0, 0x80000000u + kReceived);
  emit(b);
  b.Jr(RA);
  b.Nop();
  std::memset(Ram() + kReceived, 0xEE, 64);
  Write32(kException, 0);
  // The core doesn't see these writes and would run what it compiled from the last code, so each one has its own place.
  static uint32_t next = 0;
  const uint32_t code = kCode + (next++ % kCodePlaces) * kCodeSize;
  Check(b.CurrentWord() * 4 <= kCodeSize, "the code is too long");
  std::memcpy(Ram() + code, b.words.data(), b.CurrentWord() * 4);
  Write32(kMail, 0xA0000000u + code);  // not cached
  for (uint32_t i = 0; i < frames && Read32(kMail) != 0; i++) {
    if (before_frame) before_frame(i);
    Run(1);
  }
  Check(Read32(kMail) == 0, "the code doesn't end");
}
uint32_t Result(uint32_t index) { return Read32(kReceived + index * 4); }

bool WriteSector(uint16_t sector, uint8_t value) {
  Bytes send = {0x81, 0x57, 0, 0, static_cast<uint8_t>(sector >> 8), static_cast<uint8_t>(sector)};
  send.insert(send.end(), 128, value);
  send.push_back(static_cast<uint8_t>((sector >> 8) ^ sector));  // the same byte an even number of times
  send.insert(send.end(), 3, 0);
  const Bytes got = Exchange(0, send);
  return got.size() == send.size() && got.back() == 0x47;
}

// -1 when there is no card, -2 when the sector is not filled with one value.
int ReadSector(uint16_t sector) {
  Bytes send = {0x81, 0x52, 0, 0, static_cast<uint8_t>(sector >> 8), static_cast<uint8_t>(sector)};
  send.insert(send.end(), 134, 0);
  const Bytes got = Exchange(0, send);
  if (got.size() != send.size() || got.back() != 0x47) return -1;
  for (size_t i = 11; i < 10 + 128; i++) if (got[i] != got[10]) return -2;
  return got[10];
}

std::string CardPath() { return g_dir + "/duckstation_shared_card_1.mcd"; }
int FileSector(uint16_t sector) {
  const Bytes card = ReadFile(CardPath());
  return card.size() == 128 * 1024 ? card[sector * 128u] : -1;
}
// The card is written five seconds after the last change, on a thread of its own.
void RunUntilSaved() {
  Run(320);
  usleep(200000);
  Run(10);
}

// ---- Memory cards
void CardWrite() {
  MustStart();
  Run(5);
  g_card_saves = 0;
  Check(ReadSector(70) == 0xFF, "the new card isn't empty");
  Check(WriteSector(70, 0xA1), "write");
  Check(ReadSector(70) == 0xA1, "read back");
  RunUntilSaved();
  Check(FileSector(70) == 0xA1, "the file has %d", FileSector(70));
  Check(g_card_saves == 1, "%u saves", g_card_saves);
  Stop();
}

// What a card answers when it is asked about itself, and to a sector that came with a wrong checksum.
void CardAnswers() {
  MustStart();
  Run(5);
  WriteSector(70, 0xA1);  // the flag of a card nothing was written to yet is gone
  const Bytes id = Exchange(0, {0x81, 0x53, 0, 0, 0, 0, 0, 0, 0, 0});
  const Bytes wanted = {0x5A, 0x5D, 0x5C, 0x5D, 0x04, 0x00, 0x00, 0x80};
  Check(id.size() == 10 && std::equal(wanted.begin(), wanted.end(), id.begin() + 2), "the ID has %zu bytes", id.size());
  Bytes send = {0x81, 0x57, 0, 0, 0, 71};
  send.insert(send.end(), 128, 0xB2);
  send.push_back(71 ^ 0x01);
  send.insert(send.end(), 3, 0);
  const Bytes got = Exchange(0, send);
  Check(got.size() == send.size() && got.back() == 0x4E, "a wrong checksum is answered with %02X", got.empty() ? 0u : got.back());
  Check(WriteSector(71, 0xC3) && ReadSector(71) == 0xC3, "the sector can't be written again");
  Stop();
}

void CardKeepsNewerSaves() {
  MustStart();
  Run(5);
  WriteSector(70, 0xA1);
  RunUntilSaved();
  const Bytes state = Save();
  WriteSector(70, 0xB2);
  RunUntilSaved();
  Check(FileSector(70) == 0xB2, "the file has %d", FileSector(70));
  Check(Load(state), "the state is refused");
  Run(2);
  Check(ReadSector(70) == -1, "the game isn't told that the card is another one");
  Run(90);
  Check(ReadSector(70) == 0xB2, "the card went back to %d", ReadSector(70));
  Check(WriteSector(71, 0xC3), "write");
  RunUntilSaved();
  Check(FileSector(70) == 0xB2 && FileSector(71) == 0xC3, "the file has %d and %d", FileSector(70), FileSector(71));

  // Nothing changed since this one, so the card stays in.
  const Bytes same = Save();
  Run(10);
  Check(Load(same), "the state is refused");
  Run(2);
  Check(ReadSector(71) == 0xC3, "a card with the same contents was taken out");
  Stop();
}

void CardPendingWriteAndState() {
  MustStart();
  Run(5);
  const Bytes state = Save();
  WriteSector(70, 0xD4);
  Run(3);
  Check(Load(state), "the state is refused");
  RunUntilSaved();
  Check(FileSector(70) == 0xD4, "the file has %d", FileSector(70));
  Stop();
}

void CardSurvivesOtherSettings() {
  g_options["ecr_MemoryCards_Card1Type"] = "None";
  MustStart();
  Run(5);
  const Bytes state = Save();
  Stop();
  g_options["ecr_MemoryCards_Card1Type"] = "Shared";
  MustStart();
  Run(5);
  WriteSector(70, 0xE5);
  Check(Load(state), "the state is refused");
  Run(90);
  Check(ReadSector(70) == 0xE5, "the state without a card took this one out");
  Stop();
}

void CardUnreadableIsKept() {
  const Bytes damaged(100000, 0x77);
  WriteFile(CardPath(), damaged);
  MustStart();
  Run(5);
  WriteSector(70, 0xA1);
  RunUntilSaved();
  Stop();
  bool kept = false;
  for (const auto& file : std::filesystem::directory_iterator(g_dir))
    if (file.is_regular_file() && ReadFile(file.path()) == damaged) kept = true;
  Check(kept, "the file was replaced");
  Check(g_card_events[EMUCORER_MEMORY_CARD_REPLACED] == 1, "the player isn't told once that the card is another one");
}

void CardStorageComesBack() {
  // Root writes to a read-only folder too, so the test goes on as the shell user.
  if (geteuid() == 0) Check(chown(g_dir.c_str(), 2000, 2000) == 0 && seteuid(2000) == 0, "still root");
  MustStart();
  Run(5);
  WriteSector(70, 0xA1);
  g_card_saves = 0;
  chmod(g_dir.c_str(), 0555);
  RunUntilSaved();
  const bool refused = FileSector(70) != 0xA1;
  chmod(g_dir.c_str(), 0755);
  Check(refused, "this user writes to a read-only folder, so nothing is tested");
  Check(g_card_events[EMUCORER_MEMORY_CARD_NOT_SAVED] == 1 && g_card_saves == 0, "told %u times that it isn't saved, %u that it is",
        g_card_events[EMUCORER_MEMORY_CARD_NOT_SAVED], g_card_saves);
  RunUntilSaved();
  Check(FileSector(70) == 0xA1, "the file has %d", FileSector(70));
  Check(g_card_saves == 1, "not told that it is saved now");
  Stop();
}

// A file that can't grow past 64 KB is what a full storage looks like: a part of the card goes in, the rest doesn't.
void CardStorageFull() {
  MustStart();
  Run(5);
  WriteSector(70, 0xB2);
  WriteSector(900, 0xB3);
  RunUntilSaved();
  Check(FileSector(70) == 0xB2 && FileSector(900) == 0xB3, "the card isn't saved, so nothing is tested");
  const auto files = [] {
    size_t count = 0;
    for (const auto& file : std::filesystem::directory_iterator(g_dir)) count += file.is_regular_file();
    return count;
  };
  const size_t files_before = files();
  g_card_saves = 0;
  signal(SIGXFSZ, SIG_IGN);
  rlimit limit;
  Check(getrlimit(RLIMIT_FSIZE, &limit) == 0, "no limit to read");
  const rlimit small = {64 * 1024, limit.rlim_max};
  Check(setrlimit(RLIMIT_FSIZE, &small) == 0, "no limit to set");
  WriteSector(70, 0xA1);
  RunUntilSaved();
  const int first = FileSector(70), last = FileSector(900);
  const size_t files_after = files();
  Check(setrlimit(RLIMIT_FSIZE, &limit) == 0, "the limit stays");
  Check(first == 0xB2 && last == 0xB3, "the old card is gone, it has %d and %d", first, last);
  Check(files_after == files_before, "%zu files, %zu before", files_after, files_before);
  Check(g_card_events[EMUCORER_MEMORY_CARD_NOT_SAVED] == 1 && g_card_saves == 0, "told %u times that it isn't saved, %u that it is",
        g_card_events[EMUCORER_MEMORY_CARD_NOT_SAVED], g_card_saves);
  RunUntilSaved();
  Check(FileSector(70) == 0xA1 && FileSector(900) == 0xB3, "the file has %d and %d", FileSector(70), FileSector(900));
  Stop();
}

void CardWithRunahead() {
  g_options["ecr_Main_RunaheadFrameCount"] = "2";
  MustStart();
  Run(5);
  g_card_saves = 0;
  WriteSector(70, 0xA1);
  Run(4);  // past what a change of the buttons takes back: the state from then doesn't have what this test has asked for
  for (uint32_t i = 0; i < 160; i++) {
    g_buttons[0] ^= 1u << (i % 4u);
    Run(3);
  }
  usleep(200000);
  Run(2);
  Check(FileSector(70) == 0xA1, "the file has %d", FileSector(70));
  Check(g_card_saves == 1, "%u saves of one change", g_card_saves);
  Check(ReadSector(70) == 0xA1, "the card has %d", ReadSector(70));
  Stop();
}

// A player saves, goes to the menu at once, and the system closes the app.
void CardSavedWhilePaused() {
  const auto paused = [] {
    for (uint32_t i = 0; i < 60; i++) { Symbol<void (*)()>("EmuCoreRSaveCardsWhilePaused")(); usleep(5000); }
  };
  if (Symbol<void (*)()>("EmuCoreRSaveCardsWhilePaused") == nullptr) { Check(false, "a paused game isn't saved"); return; }
  MustStart();
  Run(5);
  g_card_saves = 0;
  WriteSector(70, 0xA1);
  paused();
  Check(FileSector(70) != 0xA1, "a card in the middle of a save is written");
  Run(40);
  paused();
  Check(FileSector(70) == 0xA1, "the file has %d", FileSector(70));
  Check(g_card_saves == 1, "%u saves", g_card_saves);
  RunUntilSaved();
  Check(g_card_saves == 1, "%u saves of one change", g_card_saves);
  Stop();
}

// The file the card is written to is a pipe that nobody reads yet: a storage that takes its time. It is a link to a pipe
// of this program, because the shell of some phones may not make a named one.
void CardOnSlowStorage() {
  MustStart();
  Run(5);
  WriteSector(70, 0xA1);
  int ends[2] = {-1, -1};
  Check(pipe2(ends, O_CLOEXEC) == 0, "no pipe");
  Check(symlink(("/proc/self/fd/" + std::to_string(ends[1])).c_str(), (CardPath() + ".tmp").c_str()) == 0, "no link to the pipe");
  signal(SIGALRM, [](int) { constexpr char text[] = "  the game waits for the storage\nFAIL card_on_slow_storage\n"; (void)!write(1, text, sizeof(text) - 1); _exit(1); });
  alarm(20);
  Run(700);
  Check(WriteSector(71, 0xC3) && ReadSector(71) == 0xC3, "the card can't be used meanwhile");
  alarm(0);
  fcntl(ends[0], F_SETFL, O_NONBLOCK);
  size_t size = 0;
  for (uint32_t i = 0; i < 400 && size < 128 * 1024; i++) {
    char data[4096];
    const ssize_t got = read(ends[0], data, sizeof(data));
    if (got > 0) { size += static_cast<size_t>(got); i = 0; } else usleep(5000);
  }
  Check(size == 128 * 1024, "%zu bytes came", size);
  usleep(100000);
  RunUntilSaved();
  Check(FileSector(71) == 0xC3 && FileSector(70) == 0xA1, "the file has %d and %d", FileSector(70), FileSector(71));
  Stop();
  close(ends[0]);
  close(ends[1]);
}

// ---- Controllers
Bytes ReadPad(uint32_t port) { return Exchange(port, {0x01, 0x42, 0, 0, 0}); }

void PadModeInState() {
  g_controllers[0] = ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 0);
  MustStart();
  Run(5);
  Bytes pad = ReadPad(0);
  Check(pad.size() == 5 && pad[1] == 0x41, "it starts as %02X", pad.size() > 1 ? pad[1] : 0);
  Exchange(0, {0x01, 0x43, 0, 1, 0});
  Exchange(0, {0x01, 0x44, 0, 1, 3, 0, 0, 0, 0});
  Exchange(0, {0x01, 0x43, 0, 0, 0, 0, 0, 0, 0});
  pad = ReadPad(0);
  Check(pad.size() == 5 && pad[1] == 0x73, "after the switch it is %02X", pad.size() > 1 ? pad[1] : 0);
  const Bytes state = Save();
  Symbol<void (*)()>("ecr_reset")();
  Run(5);
  pad = ReadPad(0);
  Check(pad.size() == 5 && pad[1] == 0x41, "after a reset it is %02X", pad.size() > 1 ? pad[1] : 0);
  Check(Load(state), "the state is refused");
  pad = ReadPad(0);
  Check(pad.size() == 5 && pad[1] == 0x73, "after the state it is %02X", pad.size() > 1 ? pad[1] : 0);
  Stop();
}

void MultitapSecondPort() {
  for (unsigned i = 0; i < 5; i++) g_controllers[i] = ECR_DEVICE_JOYPAD;
  g_options["ecr_ControllerPorts_MultitapMode"] = "Port1Only";
  MustStart();
  Run(5);
  const auto pressed = [](unsigned player) {
    g_buttons.clear();
    g_buttons[player] = 1u << ECR_DEVICE_ID_JOYPAD_START;
    Run(2);
    const Bytes pad = ReadPad(1);
    return pad.size() == 5 && (pad[3] != 0xFF || pad[4] != 0xFF);
  };
  Check(!pressed(1), "the second port has the second player");
  Check(pressed(4), "the second port doesn't have the fifth player");
  Stop();
}

// ---- Disc images
constexpr uint32_t kDiscSectors = 48;
constexpr size_t kRaw = 2352;

Bytes MakeDiscData(const char* code) {  // 2048 bytes per sector
  Bytes d(kDiscSectors * 2048u);
  const auto both = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) { d[at + i] = static_cast<uint8_t>(v >> (i * 8)); d[at + 4 + i] = static_cast<uint8_t>(v >> (24 - i * 8)); }
  };
  const auto entry = [&](size_t at, const std::string& name, uint32_t sector, uint32_t size, bool directory) {
    const size_t length = (33 + name.size() + 1) & ~size_t(1);
    d[at] = static_cast<uint8_t>(length);
    both(at + 2, sector);
    both(at + 10, size);
    d[at + 25] = directory ? 2 : 0;
    d[at + 32] = static_cast<uint8_t>(name.size());
    std::memcpy(&d[at + 33], name.data(), name.size());
    return at + length;
  };
  uint8_t* pvd = &d[16 * 2048];
  pvd[0] = 1;
  std::memcpy(pvd + 1, "CD001", 5);
  pvd[6] = 1;
  entry(16 * 2048 + 156, std::string(1, '\0'), 18, 2048, true);
  d[17 * 2048] = 255;
  std::memcpy(&d[17 * 2048 + 1], "CD001", 5);
  size_t at = 18 * 2048;
  at = entry(at, std::string(1, '\0'), 18, 2048, true);
  at = entry(at, std::string(1, '\1'), 18, 2048, true);
  const std::string config = std::string("BOOT = cdrom:\\") + code + ";1\r\n";
  at = entry(at, "SYSTEM.CNF;1", 19, static_cast<uint32_t>(config.size()), false);
  at = entry(at, std::string(code) + ";1", 20, 2048 * 2, false);
  std::memcpy(&d[19 * 2048], config.data(), config.size());
  std::memcpy(&d[20 * 2048], "PS-X EXE", 8);
  return d;
}

Bytes MakeRaw(const Bytes& data) {
  Bytes d(kDiscSectors * kRaw);
  for (uint32_t i = 0; i < kDiscSectors; i++) {
    uint8_t* s = &d[i * kRaw];
    std::memset(s + 1, 0xFF, 10);
    const uint32_t lba = i + 150;
    const auto bcd = [](uint32_t v) { return static_cast<uint8_t>((v / 10 << 4) | (v % 10)); };
    s[12] = bcd(lba / 75 / 60); s[13] = bcd(lba / 75 % 60); s[14] = bcd(lba % 75); s[15] = 2;
    s[18] = s[22] = 8;
    std::memcpy(s + 24, &data[i * 2048u], 2048);
  }
  return d;
}

Bytes MakePbp(const std::vector<Bytes>& discs) {
  Bytes d(0x28);
  std::memcpy(&d[0], "\0PBP", 4);
  const uint32_t sfo = 0x28, psar = 0x1000;
  Put32(d, 8, sfo);
  for (int i = 1; i < 8; i++) Put32(d, 8 + i * 4, psar);
  Bytes table(0x14), keys, values;
  std::memcpy(&table[0], "\0PSF", 4);
  Put32(table, 4, 0x101);
  uint32_t count = 0;
  const auto add = [&](const char* key, uint16_t type, const Bytes& value) {
    const uint32_t key_and_type = static_cast<uint32_t>(keys.size()) | (static_cast<uint32_t>(type) << 16);
    const uint32_t entry[4] = {key_and_type, static_cast<uint32_t>(value.size()), static_cast<uint32_t>(value.size()), static_cast<uint32_t>(values.size())};
    Append(table, entry, sizeof(entry));
    Append(keys, key, std::strlen(key) + 1);
    Append(values, value);
    count++;
  };
  add("BOOTABLE", 0x0404, {1, 0, 0, 0});
  add("CATEGORY", 0x0204, {'M', 'E', 0, 0});
  add("TITLE", 0x0204, {'T', 'e', 's', 't', 0, 0, 0, 0});
  while (keys.size() % 4) keys.push_back(0);
  Put32(table, 8, static_cast<uint32_t>(table.size()));
  Put32(table, 12, static_cast<uint32_t>(table.size() + keys.size()));
  Put32(table, 16, count);
  Append(d, table); Append(d, keys); Append(d, values);
  d.resize(psar);

  const size_t first = discs.size() > 1 ? psar + 0x8000 : psar;
  if (discs.size() > 1) { d.resize(first); std::memcpy(&d[psar], "PSTITLEIMG000000", 16); }
  for (size_t n = 0; n < discs.size(); n++) {
    const size_t start = d.size();
    if (discs.size() > 1) Put32(d, psar + 0x200 + n * 4, static_cast<uint32_t>(start - psar));
    d.resize(start + 0x100000);
    std::memcpy(&d[start], "PSISOIMG0000", 12);
    const auto bcd = [](uint32_t v) { return static_cast<uint8_t>((v / 10 << 4) | (v % 10)); };
    const auto toc = [&](size_t i, uint8_t type, uint8_t point, uint32_t pregap, uint8_t m, uint8_t s, uint8_t f) {
      const uint8_t e[10] = {type, 0, point, 0, bcd(pregap / 75), bcd(pregap % 75), 0, m, s, f};
      std::memcpy(&d[start + 0x800 + i * 10], e, 10);
    };
    toc(0, 0x41, 0xA0, 0, 0x01, 0x20, 0);
    toc(1, 0x41, 0xA1, 0, 0x01, 0, 0);
    toc(2, 0x41, 0xA2, 0, 0, bcd(kDiscSectors / 75), bcd(kDiscSectors % 75));
    toc(3, 0x41, 0x01, 0, 0, 2, 0);
    Put32(d, start + 0xBFC, 0x100000);
    const uint32_t block = 37632;
    for (uint32_t i = 0; i * block < discs[n].size(); i++) {
      Put32(d, start + 0x4000 + i * 32, i * block);
      Put32(d, start + 0x4000 + i * 32 + 4, block);
    }
    Append(d, discs[n]);
    while (d.size() % 16) d.push_back(0);
  }
  return d;
}

void EcmCount(Bytes& d, uint32_t type, uint32_t count) {  // count - 1
  d.push_back(static_cast<uint8_t>(type | ((count & 31) << 2) | (count > 31 ? 0x80 : 0)));
  for (count >>= 5; count != 0; count >>= 7) d.push_back(static_cast<uint8_t>((count & 127) | (count > 127 ? 0x80 : 0)));
}

Bytes MakeEcm(const Bytes& raw, bool finish = true) {
  Bytes d = {'E', 'C', 'M', 0};
  for (uint32_t i = 0; i < kDiscSectors; i++) {
    const uint8_t* s = &raw[i * kRaw];
    EcmCount(d, 0, 15);
    Append(d, s, 16);
    EcmCount(d, 2, 0);
    Append(d, s + 20, 0x804);
  }
  if (finish) { EcmCount(d, 0, 0xFFFFFFFFu); Put32(d, d.size(), 0); }
  return d;
}

// ---- CHD, version 5
constexpr uint32_t kChdFrames = 8, kChdHunk = kChdFrames * 2448u;
enum ChdKind : uint8_t { kChdZlib, kChdLzma, kChdZstd, kChdStored = 4, kChdSame = 5, kChdNoCodecs = 255 };

void Big(Bytes& d, size_t at, uint64_t v, int size) {
  if (d.size() < at + static_cast<size_t>(size)) d.resize(at + static_cast<size_t>(size));
  for (int i = 0; i < size; i++) d[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> ((size - 1 - i) * 8));
}

uint16_t Crc16(const Bytes& d) {
  uint16_t crc = 0xFFFF;
  for (const uint8_t b : d) {
    crc = static_cast<uint16_t>(crc ^ (b << 8));
    for (int i = 0; i < 8; i++) crc = static_cast<uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
  }
  return crc;
}

Bytes Deflated(const Bytes& d) {  // one stored block
  const uint16_t size = static_cast<uint16_t>(d.size());
  Bytes out = {1, static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(~size), static_cast<uint8_t>(~size >> 8)};
  Append(out, d);
  return out;
}

// What a sector says beside its data: nothing here. A hunk that doesn't get smaller is not kept compressed.
const Bytes kNoCodesDeflated = {0x63, 0x60, 0x18, 0x05, 0xA3, 0x60, 0xE4, 0x02, 0x00};
const Bytes kNoCodesZstd = {0x28, 0xB5, 0x2F, 0xFD, 0x60, 0x00, 0x02, 0x03, 0x18, 0x00, 0x00};  // 768 times 0

Bytes ZstdStored(const Bytes& d) {  // one raw block
  const uint32_t size = static_cast<uint32_t>(d.size()), head = size - 256u, block = (size << 3) | 1u;
  Bytes out = {0x28, 0xB5, 0x2F, 0xFD, 0x60, static_cast<uint8_t>(head), static_cast<uint8_t>(head >> 8),
               static_cast<uint8_t>(block), static_cast<uint8_t>(block >> 8), static_cast<uint8_t>(block >> 16)};
  Append(out, d);
  return out;
}

// Literals only, lc = 3, lp = 0, pb = 2.
Bytes LzmaLiterals(const Bytes& d) {
  Bytes out;
  uint64_t low = 0;
  uint32_t range = 0xFFFFFFFFu, pending = 1;
  uint8_t cache = 0;
  const auto shift = [&] {
    if (low < 0xFF000000u || low > 0xFFFFFFFFu) {
      do { out.push_back(static_cast<uint8_t>(cache + (low >> 32))); cache = 0xFF; } while (--pending != 0);
      cache = static_cast<uint8_t>(low >> 24);
    }
    pending++;
    low = (low & 0x00FFFFFFu) << 8;
  };
  const auto bit = [&](uint16_t& p, uint32_t b) {
    const uint32_t bound = (range >> 11) * p;
    if (b == 0) { range = bound; p = static_cast<uint16_t>(p + ((2048 - p) >> 5)); }
    else { low += bound; range -= bound; p = static_cast<uint16_t>(p - (p >> 5)); }
    while (range < (1u << 24)) { range <<= 8; shift(); }
  };
  std::vector<uint16_t> is_match(4, 1024), literal(8 * 0x300, 1024);
  uint8_t last = 0;
  for (size_t i = 0; i < d.size(); i++) {
    bit(is_match[i & 3], 0);
    uint16_t* tree = &literal[static_cast<size_t>(last >> 5) * 0x300];
    for (uint32_t m = 1, n = 8; n-- > 0;) { const uint32_t b = (d[i] >> n) & 1u; bit(tree[m], b); m = (m << 1) | b; }
    last = d[i];
  }
  for (int i = 0; i < 5; i++) shift();
  return out;
}

struct ChdLayout { size_t meta = 0, map = 0; };  // where they are in the file

// [same] is the hunk that says it has what another one has.
Bytes MakeChd(const Bytes& raw, ChdKind kind, ChdLayout* layout = nullptr, int same = -1, uint32_t same_as = 0) {
  const uint32_t hunks = kDiscSectors / kChdFrames;
  Bytes d(124);
  std::memcpy(&d[0], "MComprHD", 8);
  Big(d, 8, 124, 4);
  Big(d, 12, 5, 4);
  if (kind != kChdNoCodecs) std::memcpy(&d[16], "cdzlcdlzcdzs", 12);
  Big(d, 32, uint64_t(kDiscSectors) * 2448u, 8);
  Big(d, 48, 124, 8);
  Big(d, 56, kChdHunk, 4);
  Big(d, 60, 2448, 4);
  char track[128];
  const int length = std::snprintf(track, sizeof(track), "TRACK:1 TYPE:MODE2_RAW SUBTYPE:NONE FRAMES:%u PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0", kDiscSectors) + 1;
  Append(d, "CHT2", 4);
  Big(d, 128, (1u << 24) | static_cast<uint32_t>(length), 4);
  Big(d, 132, 0, 8);
  Append(d, track, static_cast<size_t>(length));
  if (layout) layout->meta = 124;

  const auto hunk = [&raw](uint32_t n) {
    Bytes h(kChdHunk);
    for (uint32_t i = 0; i < kChdFrames; i++) std::memcpy(&h[i * 2448u], &raw[(n * kChdFrames + i) * kRaw], kRaw);
    return h;
  };
  if (kind == kChdNoCodecs) {
    Big(d, 40, d.size(), 8);
    if (layout) layout->map = d.size();
    for (uint32_t n = 0; n < hunks; n++) Big(d, d.size(), n + 1u, 4);
    d.resize(kChdHunk);
    for (uint32_t n = 0; n < hunks; n++) Append(d, hunk(n));
    return d;
  }

  const size_t first = d.size();
  Bytes map;
  std::string bits;
  const auto put = [&bits](uint32_t v, int count) { while (count-- > 0) bits.push_back(static_cast<char>('0' + ((v >> count) & 1u))); };
  for (int i = 0; i < 16; i++) put(i < 8 ? 3 : 0, 4);  // eight types of three bits each
  for (uint32_t n = 0; n < hunks; n++) put(static_cast<int>(n) == same ? uint32_t(kChdSame) : uint32_t(kind), 3);
  for (uint32_t n = 0; n < hunks; n++) {
    const size_t at = map.size(), offset = d.size();
    if (static_cast<int>(n) == same) {
      Big(map, at, kChdSame, 1); Big(map, at + 1, 0, 3); Big(map, at + 4, same_as, 6); Big(map, at + 10, 0, 2);
      put(same_as, 8);
      continue;
    }
    const Bytes h = hunk(n);
    Bytes packed = h;
    if (kind != kChdStored) {
      Bytes sectors;
      for (uint32_t i = 0; i < kChdFrames; i++) Append(sectors, &h[i * 2448u], kRaw);
      const Bytes base = kind == kChdZlib ? Deflated(sectors) : kind == kChdLzma ? LzmaLiterals(sectors) : ZstdStored(sectors);
      packed = Bytes(1);
      Big(packed, 1, base.size(), 2);
      Append(packed, base);
      Append(packed, kind == kChdZstd ? kNoCodesZstd : kNoCodesDeflated);
    }
    const uint16_t crc = Crc16(h);
    const uint32_t size = static_cast<uint32_t>(packed.size());
    Big(map, at, kind, 1); Big(map, at + 1, size, 3); Big(map, at + 4, offset, 6); Big(map, at + 10, crc, 2);
    if (kind != kChdStored) put(size, 20);
    put(crc, 16);
    Append(d, packed);
  }
  while (bits.size() % 8) bits.push_back('0');
  Big(d, 40, d.size(), 8);
  if (layout) layout->map = d.size();
  const size_t at = d.size();
  Big(d, at, bits.size() / 8, 4);
  Big(d, at + 4, first, 6);
  Big(d, at + 10, Crc16(map), 2);
  Big(d, at + 12, 20, 1); Big(d, at + 13, 8, 1); Big(d, at + 14, 0, 2);
  for (size_t i = 0; i < bits.size(); i += 8) d.push_back(static_cast<uint8_t>(std::stoul(bits.substr(i, 8), nullptr, 2)));
  return d;
}

// The core finds the code of the game in the files of the disc.
std::string CodeOf(const std::string& path) {
  if (!Start(path)) { g_api.ecr_deinit(); return "refused"; }
  const std::string code = GameCode();
  Run(3);
  Stop();
  return code;
}

void DiscFormats() {
  const Bytes data = MakeDiscData("SLUS_123.45"), raw = MakeRaw(data);
  Bytes with_subheader;
  for (uint32_t i = 0; i < kDiscSectors; i++) Append(with_subheader, &raw[i * kRaw + 16], 2336);
  WriteFile(g_dir + "/raw.bin", raw);
  WriteFile(g_dir + "/data.iso", data);
  WriteFile(g_dir + "/data2336.bin", with_subheader);
  WriteFile(g_dir + "/raw.cue", std::string("FILE \"raw.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"));
  WriteFile(g_dir + "/data.cue", std::string("FILE \"data.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n"));
  WriteFile(g_dir + "/data2336.cue", std::string("FILE \"data2336.bin\" BINARY\n  TRACK 01 MODE2/2336\n    INDEX 01 00:00:00\n"));
  WriteFile(g_dir + "/one.pbp", MakePbp({raw}));
  WriteFile(g_dir + "/raw.ecm", MakeEcm(raw));
  WriteFile(g_dir + "/none.chd", MakeChd(raw, kChdNoCodecs));
  WriteFile(g_dir + "/zlib.chd", MakeChd(raw, kChdZlib));
  WriteFile(g_dir + "/lzma.chd", MakeChd(raw, kChdLzma));
  WriteFile(g_dir + "/zstd.chd", MakeChd(raw, kChdZstd));
  WriteFile(g_dir + "/stored.chd", MakeChd(raw, kChdStored));
  WriteFile(g_dir + "/mark.cue", std::string("\xEF\xBB\xBF" "FILE \"raw.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n"));
  WriteFile(g_dir + "/more.cue", std::string("DATE 1999\nFILE \"raw.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"));
  WriteFile(g_dir + "/text.cue", std::string("This isn't a sheet\nat all\n"));
  Check(CodeOf(g_dir + "/text.cue") != "SLUS-12345", "any text is taken for a sheet");
  WriteFile(g_dir + "/list.m3u", std::string("\xEF\xBB\xBF# a list\r\nraw.bin\r\n"));
  for (const char* name : {"raw.bin", "raw.cue", "mark.cue", "more.cue", "data.iso", "data.cue", "data2336.cue", "one.pbp", "raw.ecm", "list.m3u", "none.chd",
                           "zlib.chd", "lzma.chd", "zstd.chd", "stored.chd"}) {
    const std::string code = CodeOf(g_dir + "/" + name);
    Check(code == "SLUS-12345", "%s: %s", name, code.c_str());
  }
}

// A patch next to the image, which also has what was there before.
void DiscPatch() {
  g_options["ecr_CDROM_LoadImagePatches"] = "true";
  const Bytes data = MakeDiscData("SLUS_123.45"), raw = MakeRaw(data);
  for (const bool undo : {false, true}) {
    Bytes ppf(60);
    std::memcpy(&ppf[0], "PPF30\x02", 6);
    ppf[58] = undo;
    uint32_t places = 0;
    for (size_t i = 0; i + 11 <= raw.size(); i++) {
      if (std::memcmp(&raw[i], "SLUS_123.45", 11) != 0) continue;
      const uint64_t offset = i + 5;
      Append(ppf, &offset, 8);
      ppf.push_back(3);
      Append(ppf, "987", 3);
      if (undo) Append(ppf, "123", 3);
      places++;
    }
    Check(places >= 2, "the code is on the disc %u times", places);
    WriteFile(g_dir + "/patched.bin", raw);
    WriteFile(g_dir + "/patched.ppf", ppf);
    const std::string code = CodeOf(g_dir + "/patched.bin");
    Check(code == "SLUS-98745", "%s: the game is %s", undo ? "with the old bytes" : "plain", code.c_str());
    WriteFile(g_dir + "/patched.cue", std::string("FILE \"patched.bin\" BINARY\n  TRACK 01 MODE2/2352\n    PREGAP 00:00:00\n    INDEX 01 00:00:00\n"));
    const std::string without_pregap = CodeOf(g_dir + "/patched.cue");
    Check(without_pregap == "SLUS-98745", "without a pregap: the game is %s", without_pregap.c_str());
  }
}

// The code of the game stays that of the first disc, and with it the memory card of its own.
void DiscOfSeveral() {
  Bytes pbp = MakePbp({MakeRaw(MakeDiscData("SLUS_111.11")), MakeRaw(MakeDiscData("SLUS_222.22"))});
  const std::string path = g_dir + "/two.pbp";
  WriteFile(path, pbp);
  const auto change = [](unsigned index) {
    g_disk.set_eject_state(true);
    return g_disk.set_image_index(index) && g_disk.set_eject_state(false);
  };
  MustStart(path);
  Check(GameCode() == "SLUS-11111", "the game is %s", GameCode().c_str());
  Check(g_disk.get_num_images() == 2, "%u discs", g_disk.get_num_images());
  Check(change(1), "the second disc is refused");
  Run(3);
  const Bytes state = Save();
  Check(change(0), "the first disc is refused");
  Run(3);
  Check(Load(state), "the state with the second disc is refused");
  Run(3);
  Stop();

  // The table of tracks of the second disc is damaged.
  uint32_t second;
  std::memcpy(&second, &pbp[0x1000 + 0x204], 4);
  pbp[0x1000 + second + 0x800 + 2] = 0;
  WriteFile(path, pbp);
  MustStart(path);
  Check(!change(1), "a damaged second disc is accepted");
  Check(!Load(state), "a state with a damaged disc is accepted");
  Run(3);
  Check(!g_disk.get_eject_state(), "there is no disc after a refused state");
  Stop();
}

// A few bytes of what describes a CHD are changed; the numbers of a run that stops the process are printed before it.
void ChdDamagedAtRandom() {
  const Bytes raw = MakeRaw(MakeDiscData("SLUS_123.45"));
  uint32_t seed = 1;
  const auto random = [&seed](size_t below) {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<size_t>((seed >> 8) % below);
  };
  uint32_t played = 0;
  for (const ChdKind kind : {kChdNoCodecs, kChdZlib, kChdLzma, kChdZstd, kChdStored}) {
    ChdLayout at;
    const Bytes whole = MakeChd(raw, kind, &at);
    for (uint32_t n = 0; n < 80; n++) {
      Bytes d = whole;
      std::string what;
      for (size_t i = 1 + random(4); i > 0; i--) {
        const size_t where = random(4);
        const size_t offset = where == 0 ? 12 + random(52) : where == 1 ? at.meta + random(110) : where == 2 ? at.map + random(60) : random(d.size());
        if (offset >= d.size()) continue;
        d[offset] = random(3) == 0 ? 0xFF : static_cast<uint8_t>(random(256));
        what += " " + std::to_string(offset) + "=" + std::to_string(d[offset]);
      }
      std::printf("  - kind %u%s\n", kind, what.c_str());
      std::fflush(stdout);
      WriteFile(g_dir + "/random.chd", d);
      alarm(10);
      if (CodeOf(g_dir + "/random.chd") == "SLUS-12345") played++;
      alarm(0);
    }
  }
  Check(played > 20 && played < 380, "%u of 400 play", played);
}

uint64_t Xxh64(const Bytes& data, uint64_t seed) {
  constexpr uint64_t k1 = 0x9E3779B185EBCA87ull, k2 = 0xC2B2AE3D27D4EB4Full, k3 = 0x165667B19E3779F9ull, k4 = 0x85EBCA77C2B2AE63ull,
                     k5 = 0x27D4EB2F165667C5ull;
  const auto turn = [](uint64_t v, int n) { return (v << n) | (v >> (64 - n)); };
  const auto get = [&](size_t at, size_t size) { uint64_t v = 0; std::memcpy(&v, &data[at], size); return v; };
  const auto round = [&](uint64_t a, uint64_t v) { return turn(a + v * k2, 31) * k1; };
  uint64_t lanes[4] = {seed + k1 + k2, seed + k2, seed, seed - k1}, h = seed + k5;
  size_t at = 0;
  if (data.size() >= 32) {
    for (; at + 32 <= data.size(); at += 32)
      for (size_t i = 0; i < 4; i++) lanes[i] = round(lanes[i], get(at + i * 8, 8));
    h = turn(lanes[0], 1) + turn(lanes[1], 7) + turn(lanes[2], 12) + turn(lanes[3], 18);
    for (const uint64_t lane : lanes) h = (h ^ round(0, lane)) * k1 + k4;
  }
  h += data.size();
  for (; at + 8 <= data.size(); at += 8) h = turn(h ^ round(0, get(at, 8)), 27) * k1 + k4;
  if (at + 4 <= data.size()) { h = turn(h ^ (get(at, 4) * k1), 23) * k2 + k3; at += 4; }
  for (; at < data.size(); at++) h = turn(h ^ (data[at] * k5), 11) * k1;
  h = (h ^ (h >> 33)) * k2;
  h = (h ^ (h >> 29)) * k3;
  return h ^ (h >> 32);
}

// The names of the files with patches have it: of the program's name, the program, the disc's descriptor and the length of the first track.
void DiscHash() {
  const auto hash_of = Symbol<const char* (*)(const char*)>("EmuCoreRGetDiscGameHash");
  Check(hash_of != nullptr, "the core has no EmuCoreRGetDiscGameHash");
  if (!hash_of) return;
  // The value that XXH64 is documented with.
  Check(Xxh64(Bytes{}, 0) == 0xEF46DB3751D8E999ull, "the check's own XXH64 is wrong");
  std::string last;
  for (const bool other_program : {false, true}) {
    Bytes data = MakeDiscData("SLUS_123.45");
    if (other_program) data[20 * 2048 + 3000] ^= 1;
    WriteFile(g_dir + "/hash.bin", MakeRaw(data));
    WriteFile(g_dir + "/hash.cue", std::string("FILE \"hash.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"));
    Bytes all;
    Append(all, "SLUS_123.45", 11);
    Append(all, &data[20 * 2048], 2048 * 2);
    Append(all, &data[16 * 2048], 2048);
    const uint32_t length = 150 + kDiscSectors;  // with the two seconds before it
    Append(all, &length, 4);
    char expected[17];
    std::snprintf(expected, sizeof(expected), "%016llX", static_cast<unsigned long long>(Xxh64(all, 0x4242D00Cu)));
    const char* const hash = hash_of((g_dir + "/hash.cue").c_str());
    Check(hash && std::string(hash) == expected, "it is %s instead of %s", hash ? hash : "nothing", expected);
    Check(last != expected, "another program has the same");
    last = expected;
  }
  Check(!hash_of((g_dir + "/none.cue").c_str()), "a missing disc has one");
}

// Each of these is refused or plays without what is damaged, and does not stop the process or take long.
void DiscDamaged() {
  const Bytes raw = MakeRaw(MakeDiscData("SLUS_123.45")), pbp = MakePbp({raw});
  const auto check = [](const char* what, const std::string& name, const Bytes& file) {
    WriteFile(g_dir + "/" + name, file);
    std::printf("  - %s\n", what);
    std::fflush(stdout);
    alarm(10);
    CodeOf(g_dir + "/" + name);
    alarm(0);
  };
  Bytes d = pbp;
  Put32(d, 0x28 + 16, 0x7FFFFFFFu);
  check("pbp: number of fields", "a.pbp", d);
  d = pbp;
  Put32(d, 0x28 + 0x14 + 16 + 4, 0xFFFFFFF0u);
  check("pbp: size of a field", "b.pbp", d);
  d = pbp;
  std::memcpy(&d[0x1000 + 0x400], "\0PGD", 4);
  check("pbp: encrypted", "c.pbp", d);
  d = pbp;
  d[0x1000 + 0x800 + 10 + 7] = 0xFF;
  check("pbp: number of tracks", "d.pbp", d);
  d = pbp;
  for (int i = 0; i < 3; i++) d[0x1000 + 0x800 + 20 + 7 + i] = 0x99;
  d[0x1000 + 0x800 + 30 + 4] = 0x40;
  d[0x1000 + 0x800 + 30 + 7] = 0x98;
  check("pbp: track past the end of the table", "e.pbp", d);
  for (const size_t size : {size_t(6), size_t(0x30), size_t(0x90), size_t(0x1008), size_t(0x1900), size_t(0x20000)})
    check("pbp: cut", "f" + std::to_string(size) + ".pbp", Bytes(pbp.begin(), pbp.begin() + static_cast<ptrdiff_t>(size)));

  d = MakeEcm(raw, false);
  EcmCount(d, 2, 0x7FFFFFF0u);
  Append(d, Bytes(64, 1));
  check("ecm: sectors past the end", "a.ecm", d);
  d = MakeEcm(raw, false);
  EcmCount(d, 0, 0x7FFFFFF0u);
  check("ecm: bytes past the end", "b.ecm", d);
  d = {'E', 'C', 'M', 0};
  d.insert(d.end(), 100000, 0xFF);
  check("ecm: endless number", "c.ecm", d);

  ChdLayout at_chd;
  d = MakeChd(raw, kChdZlib, &at_chd);
  Big(d, at_chd.meta + 8, at_chd.meta, 8);
  Big(d, at_chd.meta, 0x41414141u, 4);
  check("chd: metadata in a circle", "a.chd", d);
  check("chd: a block that is itself", "b.chd", MakeChd(raw, kChdZlib, nullptr, 2, 2));
  check("chd: a block past the end", "c.chd", MakeChd(raw, kChdZlib, nullptr, 2, 200));
  d = MakeChd(raw, kChdNoCodecs);
  Big(d, 56, 0, 4);
  check("chd: blocks of nothing", "d.chd", d);

  WriteFile(g_dir + "/sheet.bin", raw);
  const std::string empty_track = "FILE \"sheet.bin\" BINARY\n  TRACK 01 MODE2/2352\n    PREGAP 00:00:00\n    INDEX 01 00:00:00\n"
                                  "  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n";
  check("cue: a first track of nothing", "a.cue", Bytes(empty_track.begin(), empty_track.end()));
  const std::string own_list = "self.m3u\n";
  check("m3u: a list of itself", "self.m3u", Bytes(own_list.begin(), own_list.end()));
  const std::string mds_signature = "MEDIA DESCRIPTOR";
  d = Bytes(0x80);
  std::memcpy(&d[0], mds_signature.data(), 16);
  Put32(d, 0x50, 0xFFFFFFF0u);
  WriteFile(g_dir + "/a.mdf", raw);
  check("mds: session past the end", "a.mds", d);

  Bytes files = MakeDiscData("SLUS_123.45");
  for (size_t at = 18 * 2048; at < 19 * 2048 && files[at] != 0; at += files[at])
    if (files[at + 33] == 'S') { files[at + 10] = files[at + 11] = files[at + 12] = files[at + 13] = 0xFF; }
  check("iso: size of a file", "a.bin", MakeRaw(files));
  files = MakeDiscData("SLUS_123.45");
  Bytes last(2048, 0);
  size_t at = 0;
  while (at + 80 < 2048) { last[at] = 80; last[at + 32] = 40; at += 80; }
  last[at] = static_cast<uint8_t>(2048 - at);
  last[at + 32] = static_cast<uint8_t>(2048 - at);
  std::memset(&last[at + 33], 'S', 2048 - at - 33);
  std::memcpy(&files[18 * 2048], last.data(), 2048);
  check("iso: name past the end of the sector", "b.bin", MakeRaw(files));
}

void StateOfAnotherDisc() {
  WriteFile(g_dir + "/a.bin", MakeRaw(MakeDiscData("SLUS_111.11")));
  WriteFile(g_dir + "/b.bin", MakeRaw(MakeDiscData("SLUS_222.22")));
  MustStart(g_dir + "/a.bin");
  Run(5);
  const Bytes state = Save();
  Stop();
  MustStart(g_dir + "/b.bin");
  Run(5);
  Check(!Load(state), "a state of another game was loaded");
  Check(GameCode() == "SLUS-22222", "the game is now %s", GameCode().c_str());
  Run(5);
  Stop();
  // The same game after its file was renamed.
  std::filesystem::rename(g_dir + "/a.bin", g_dir + "/c.bin");
  MustStart(g_dir + "/c.bin");
  Run(5);
  Check(Load(state), "the state is refused after the file was renamed");
  Run(5);
  Stop();
}

// ---- Cheats
void Cheats() {
  MustStart();
  Run(5);
  const auto set = Symbol<void (*)(unsigned, bool, const char*)>("ecr_cheat_set");
  const auto clear = Symbol<void (*)()>("ecr_cheat_reset");
  constexpr uint32_t a = 0x12000, b = 0x12004, c1 = 0x12008, c2 = 0x1200C;
  const auto play = [&](const char* what, const std::string& code, uint32_t v1, uint32_t v2, uint32_t want_a, uint32_t want_b) {
    clear();
    Write32(a, 0); Write32(b, 0); Write32(c1, v1); Write32(c2, v2);
    set(0, true, code.c_str());
    Run(2);
    Check(Read32(a) == want_a && Read32(b) == want_b, "%s: %X %X, not %X %X", what, Read32(a), Read32(b), want_a, want_b);
  };
  play("plain", "80012000 0011 80012004 0022", 0, 0, 0x11, 0x22);
  play("minus between", "80012000-0011", 0, 0, 0x11, 0);

  const std::string on = "F6000000 1F000001 D0012008 0001 ";
  const std::string end = "00000000 FFFF ", rest = "80012004 0033";
  const std::string otherwise = "F6000000 E15E0000 80012000 0022 " + end;
  const std::string otherwise_if = "F6000000 E15E1F01 D001200C 0001 80012000 0044 " + end;
  play("if, true", on + "80012000 0011 " + end + rest, 1, 0, 0x11, 0x33);
  play("if, false", on + "80012000 0011 " + end + rest, 0, 0, 0, 0x33);
  play("if else, true", on + "80012000 0011 " + end + otherwise + rest, 1, 0, 0x11, 0x33);
  play("if else, false", on + "80012000 0011 " + end + otherwise + rest, 0, 0, 0x22, 0x33);
  play("else if, first", on + "80012000 0011 " + end + otherwise_if + otherwise + rest, 1, 1, 0x11, 0x33);
  play("else if, second", on + "80012000 0011 " + end + otherwise_if + otherwise + rest, 0, 1, 0x44, 0x33);
  play("else if, neither", on + "80012000 0011 " + end + otherwise_if + otherwise + rest, 0, 0, 0x22, 0x33);
  play("word at an odd address", "90012001 12345678", 0, 0, 0x34567800, 0x12);
  play("incomplete", "F6000000 1F0000FF D0012008 0000", 0, 0, 0, 0);
  play("incomplete range", "A5012000 00050001", 0, 0, 0, 0);
  // A condition that isn't met leaves out all the lines of the code after it.
  play("slide after a condition, true", "D0012008 0001 50000204 0001 80012000 0011 80012008 0055", 1, 0, 0x11, 0x12);
  play("slide after a condition, false", "D0012008 0001 50000204 0001 80012000 0011", 0, 0, 0, 0);

  // Those of the patch database. The lines after the first are data, whatever code they look like.
  play("byte if equal", "A8012008 1122", 0x11, 0, 0, 0);
  Check(Read32(c1) == 0x22, "byte if equal: %X", Read32(c1));
  play("byte if not equal", "A8012008 1122", 0x33, 0, 0, 0);
  Check(Read32(c1) == 0x33, "byte if not equal: %X", Read32(c1));
  play("block", "A9012000 00000003 80012008 90012004 30012000 80012004 80012004 0077", 0, 0, 0x80012008u, 0x90010077u);
  Check(Read32(c1) == 0x30012000u && Read32(c2) == 0, "block: %X %X", Read32(c1), Read32(c2));
  for (const char* kind : {"AA", "AB"}) {
    const std::string code = std::string(kind) + "012000 00000002 00000000 80012008 00000000 0000FFFF 80012008 0055";
    play("block if equal", code, 0, 0, 0x80012008u, 0xFFFFu);
    Check(Read32(c1) == 0x55, "the code after a block: %X", Read32(c1));
    const std::string other = std::string(kind) + "012000 00000003 00000000 80012008 00000000 11111111 00000001 22222222 8001200C 0066";
    play("block if not equal", other, 0, 0, 0, 0);
    Check(Read32(c1) == 0 && Read32(c2) == 0x66, "block if not equal: %X %X", Read32(c1), Read32(c2));
  }
  // The end of what a condition leaves out isn't in the data of a block.
  play("block after a condition", "A4012008 00000001 AA012000 00000002 00000000 11111111 00000000 0000FFFF 90012000 00000044 " + end + rest, 0, 0, 0, 0x33);
  play("block after one line of a condition", "D0012008 0001 AA012000 00000001 80012000 00000099 80012004 0033", 0, 0, 0, 0x33);
  for (const char* bad : {"A9012000 00000003 11111111 22222222", "AA012000 00000002 00000000 11111111", "AA012000 FFFFFFFF 00000000 11111111",
                          "A9012000 FFFFFFFF 11111111 22222222", "D0012008 0001 AA012000 FFFFFFFF 00000000 11111111"})
    play(bad, bad, 0, 0, 0, 0);

  // Switched off, some of them put back what was there.
  const std::string three = "A7012000 00001234 A8012004 0056 AA012008 00000002 00000000 00000078 00000000 0000009A";
  play("before the restore", three, 0, 0, 0x1234, 0x56);
  Check(Read32(c1) == 0x78 && Read32(c2) == 0x9A, "before the restore: %X %X", Read32(c1), Read32(c2));
  clear();
  set(0, true, three.c_str());
  Run(2);
  Check(Read32(a) == 0x1234 && Read32(b) == 0x56, "the same code again: %X %X", Read32(a), Read32(b));
  clear();
  Run(1);
  Check(Read32(a) == 0 && Read32(b) == 0 && Read32(c1) == 0 && Read32(c2) == 0, "after the restore: %X %X %X %X", Read32(a), Read32(b),
        Read32(c1), Read32(c2));
  play("changed twice", "A7012000 00001111 A7012000 11112222", 0, 0, 0x2222, 0);
  clear();
  Run(1);
  Check(Read32(a) == 0, "changed twice: %X", Read32(a));
  play("changed by the game", "A7012000 00001111 AA012008 00000002 00000000 00000078 00000000 0000009A", 0, 0, 0x1111, 0);
  Write32(a, 0x5555);
  Write32(c2, 0x6666);
  clear();
  Run(1);
  Check(Read32(a) == 0x5555 && Read32(c1) == 0x78 && Read32(c2) == 0x6666, "changed by the game: %X %X %X", Read32(a), Read32(c1), Read32(c2));
  Stop();
}

// ---- PSF: a program in one stored block of zlib
void PsfIsWhole() {
  Bytes exe(0x800 + 0x3000);
  std::memcpy(&exe[0], "PS-X EXE", 8);
  Put32(exe, 0x10, 0x80020000u);
  Put32(exe, 0x18, 0x80020000u);
  Put32(exe, 0x1C, 0x3000u);
  Put32(exe, 0x30, 0x801FFF00u);
  for (uint32_t i = 0; i < 0x3000 / 4; i++) Put32(exe, 0x800 + i * 4, 0x24000000u | (i * 7u + 1u));
  Bytes z = {0x78, 0x01, 0x01};
  const uint16_t size = static_cast<uint16_t>(exe.size()), not_size = static_cast<uint16_t>(~size);
  Append(z, &size, 2);
  Append(z, &not_size, 2);
  Append(z, exe);
  uint32_t s1 = 1, s2 = 0;
  for (const uint8_t v : exe) { s1 = (s1 + v) % 65521; s2 = (s2 + s1) % 65521; }
  for (const uint32_t v : {s2 >> 8, s2, s1 >> 8, s1}) z.push_back(static_cast<uint8_t>(v));
  Bytes psf = {'P', 'S', 'F', 1};
  Put32(psf, 4, 0);
  Put32(psf, 8, static_cast<uint32_t>(z.size()));
  Put32(psf, 12, Crc32(z.data(), z.size()));
  Append(psf, z);
  WriteFile(g_dir + "/a.psf", psf);
  MustStart(g_dir + "/a.psf");
  uint32_t wrong = 0;
  for (uint32_t i = 0; i < 0x3000; i++) wrong += Ram()[0x20000 + i] != exe[0x800 + i];
  Check(wrong == 0, "%u bytes of the program are missing", wrong);
  Stop();
}

void SpuTransferStopped() {
  MustStart();
  Run(5);
  const Bytes state = Save();
  uint16_t pattern[8];
  for (uint32_t i = 0; i < 8; i++) pattern[i] = static_cast<uint16_t>((kSpuPattern >> 16) + i * 0x1111u);
  Check(memmem(state.data(), state.size(), pattern, sizeof(pattern)) != nullptr, "the rest of the queue never reached SPU RAM");
  Stop();
}

// ---- What the hardware does, seen by code
void JumpToNothing() {
  MustStart();
  Run(5);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0x9F900000u);
    b.Jr(T0);
    b.Nop();
  });
  Check(((Read32(kException) >> 2) & 31) == 6, "the cause is %08X", Read32(kException));
  Check(Read32(kException + 4) == 0x9F900000u, "it happened at %08X", Read32(kException + 4));
  Stop();
}

// The way instructions are run changes in every frame, also by a state from another one. Most frames end next to a branch.
void ExecutionModes() {
  MustStart();
  Run(5);
  uint32_t switches = 0;
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0);
    b.Li32(T1, 0);
    b.Li32(T2, 6000000);
    b.Li32(T3, 0);
    BiosBuilder::Label loop, past;
    b.Bind(loop);
    b.Beq(ZERO, ZERO, past);
    b.Addiu(T0, T0, 1);
    b.Addiu(T3, T3, 1);  // skipped
    b.Bind(past);
    b.Bne(T0, T2, loop);
    b.Addiu(T1, T1, 1);
    b.Sw(T0, 0, A0);
    b.Sw(T1, 4, A0);
    b.Sw(T3, 8, A0);
  }, 1000, [&switches](uint32_t frame) {
    static constexpr const char* modes[] = {"Interpreter", "Recompiler", "Interpreter", "CachedInterpreter"};
    g_options["ecr_CPU_ExecutionMode"] = modes[frame % 4];
    g_options_changed = true;
    switches++;
  });
  Check(switches >= 40, "only %u frames", switches);
  Check(Result(0) == 6000000 && Result(1) == 6000000, "the delay slots ran %u and %u times", Result(0), Result(1));
  Check(Result(2) == 0, "a branch was not taken %u times", Result(2));
  Stop();
}

// A state from a console with 8 MB and without precise vertices is loaded with 2 MB and with them.
void StateWithMoreMemory() {
  g_options["ecr_GPU_PGXPEnable"] = "false";
  g_options["ecr_Console_Enable8MBRAM"] = "true";
  MustStart();
  Run(5);
  const Bytes state = Save();
  Stop();
  g_options["ecr_GPU_PGXPEnable"] = "true";
  g_options["ecr_GPU_PGXPCPU"] = "true";
  g_options["ecr_GPU_PGXPKeepWithSoftware"] = "true";
  g_options["ecr_Console_Enable8MBRAM"] = "false";
  MustStart();
  Run(5);
  Check(Load(state), "the state is refused");
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0x80000000u);
    b.Li32(T1, 0x80800000u);
    b.Li32(T3, 0);
    BiosBuilder::Label loop;
    b.Bind(loop);
    b.Lw(T2, 0x7F0, T0);
    b.Addiu(T0, T0, 0x1000);
    b.Bne(T0, T1, loop);
    b.Sw(T2, 0x7F0 - 0x1000, T0);
    b.Sw(T3, 0, A0);
  }, 60);
  Stop();
}

// The main volume goes to the end of its sweep, with the negative phase on the other side of zero.
void SpuSweeps() {
  MustStart();
  Run(2);
  struct Sweep { uint16_t start, sweep; int16_t end; const char* name; };
  static constexpr Sweep sweeps[] = {
    {0x1000, 0x8020, 0x7FFF, "up"},
    {0x1000, 0xA020, 0, "down"},
    {0x0000, 0x9020, -0x8000, "up, negative phase"},
    {0x1000, 0x9020, -0x8000, "up from the other side, negative phase"},
    {0x7000, 0xB020, 0, "down, negative phase"},
    {0x7000, 0x8020, 0x7FFF, "up from below zero"},
    {0x1000, 0xE020, 0, "down exponentially"},
    {0x1000, 0xF020, 0, "down exponentially, negative phase"},
  };
  for (const Sweep& sweep : sweeps) {
    RunCode([&sweep](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      b.Li32(T1, sweep.start);
      b.Sh(T1, 0x180, T0);
      b.Li32(T1, sweep.sweep);
      b.Sh(T1, 0x180, T0);
      b.Sw(T1, 0, A0);
    });
    Run(60);
    RunCode([](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      b.Lh(T1, 0x1B8, T0);
      b.Nop();
      b.Sw(T1, 0, A0);
    });
    const int32_t level = static_cast<int32_t>(Result(0));
    Check(level == sweep.end, "%s ends at %d", sweep.name, level);
  }
  Stop();
}

// How a level of the SPU changes, as the documentation of the console describes it, one call for each frame of sound.
struct Envelope {
  int32_t level = 0;
  uint32_t counter = 0;

  void Tick(uint32_t rate, bool decreasing, bool exponential, bool inverted) {
    const int32_t shift = static_cast<int32_t>(rate >> 2);
    int32_t step = 7 - static_cast<int32_t>(rate & 3);
    if (decreasing != inverted) step = ~step;
    step *= 1 << std::max(0, 11 - shift);
    uint32_t add = 0x8000u >> std::max(0, shift - 11);
    if (exponential && !decreasing && level >= 0x6000) {
      if (shift < 10) step >>= 2;
      else if (shift >= 11) add >>= 2;
      else { step >>= 1; add >>= 1; }
    } else if (exponential && decreasing) {
      step = (step * level) >> 15;
    }
    if (rate != 0x7F) add = std::max(add, 1u);
    counter += add;
    if (counter < 0x8000) return;
    counter = 0;
    level += step;
    if (!decreasing) level = std::clamp(level, -0x8000, 0x7FFF);
    else if (inverted) level = std::clamp(level, -0x8000, 0);
    else level = std::max(level, 0);
  }
};

// Reads a level about every `lines` lines of the picture and compares it with the model at that time, 2.8034 frames of
// sound for each line.
void CheckLevels(const char* name, int32_t reg, uint32_t lines, const std::function<void(BiosBuilder&)>& start,
                 const std::function<int32_t(bool)>& model) {
  constexpr uint32_t kCount = 48;
  RunCode([&](BiosBuilder& b) {
    b.Li32(T0, 0xBF801C00u);
    b.Li32(T3, 0xBF801000u);
    start(b);
    b.Li32(T1, 0x0100u);
    b.Sw(T1, 0x114, T3);
    b.Li32(T4, lines);
    BiosBuilder::Label next, wait;
    b.Bind(next);
    b.Bind(wait);
    b.Lw(T2, 0x110, T3);
    b.Lhu(T1, reg, T0);
    b.Sltu(V0, T2, T4);
    b.Bne(V0, ZERO, wait);
    b.Nop();
    b.Sll(T2, T2, 16);
    b.Or(T1, T1, T2);
    b.Sw(T1, 0, A0);
    b.Addiu(T4, T4, static_cast<int32_t>(lines));
    b.Li32(V1, lines * kCount + 1);
    b.Sltu(V0, T4, V1);
    b.Bne(V0, ZERO, next);
    b.Addiu(A0, A0, 4);
  }, 20 + lines * kCount / 263);

  // A line more or less, and some frames until the SPU has seen the start.
  std::vector<int32_t> levels;
  model(true);
  for (uint32_t i = 0; i < 16 + lines * (kCount + 2) * 3; i++) levels.push_back(model(false));
  uint32_t wrong = 0, first = kCount;
  for (uint32_t i = 0; i < kCount; i++) {
    const int32_t frame = static_cast<int32_t>((Result(i) >> 16) * 2.8034);
    const int32_t level = static_cast<int16_t>(Result(i));
    bool found = false;
    for (int32_t f = std::max(frame - 8, 0); f <= frame + 8 && !found; f++) found = levels[static_cast<size_t>(f)] == level;
    if (!found && wrong++ == 0) first = i;
  }
  if (wrong != 0) {
    const uint32_t frame = static_cast<uint32_t>((Result(first) >> 16) * 2.8034);
    Check(false, "%s: %u of %u levels are wrong, the first one after %u frames, %d instead of %d", name, wrong, kCount, frame,
          static_cast<int16_t>(Result(first)), levels[frame]);
  }
}

void SpuEnvelopes() {
  MustStart();
  Run(3);
  const auto spu = [](BiosBuilder& b, uint32_t reg, uint32_t value) {
    b.Li32(T1, value);
    b.Sh(T1, static_cast<int32_t>(reg), T0);
  };
  const auto pause = [](BiosBuilder& b, uint32_t loops) {
    BiosBuilder::Label wait;
    b.Li32(T2, loops);
    b.Bind(wait);
    b.Addiu(T2, T2, -1);
    b.Bgtz(T2, wait);
    b.Nop();
  };

  // The rates are the seven bits of shift and step.
  struct Voice { const char* name; uint32_t attack; bool attack_exponential; uint32_t decay_shift, sustain_level, sustain; bool sustain_decrease, sustain_exponential; uint32_t lines; };
  constexpr Voice kVoices[] = {
    {"attack", 0x31, false, 0, 15, 0x7F, false, false, 150},
    {"exponential attack, shift 9", 0x26, true, 0, 15, 0x7F, false, false, 20},
    {"exponential attack, shift 10", 0x29, true, 0, 15, 0x7F, false, false, 40},
    {"exponential attack, shift 11", 0x2C, true, 0, 15, 0x7F, false, false, 80},
    {"exponential attack, shift 13", 0x36, true, 0, 15, 0x7F, false, false, 400},
    {"decay", 0x00, false, 10, 3, 0x7F, false, false, 40},
    {"exponential fall", 0x00, false, 0, 15, 0x36, true, true, 200},
    {"fall", 0x00, false, 0, 15, 0x33, true, false, 150},
    {"exponential rise, shift 12", 0x00, false, 0, 9, 0x31, false, true, 200},
    {"rise, shift 24", 0x00, false, 0, 7, 0x60, false, false, 500},
    {"rise, shift 26", 0x00, false, 0, 7, 0x68, false, false, 500},
    {"rise, shift 27", 0x00, false, 0, 7, 0x6E, false, false, 500},
    {"rise, shift 29", 0x00, false, 0, 7, 0x76, false, false, 500},
    {"rise, shift 31", 0x00, false, 0, 7, 0x7E, false, false, 500},
    {"exponential rise, shift 25", 0x00, false, 0, 13, 0x64, false, true, 500},
    {"attack that never moves", 0x7F, false, 0, 15, 0x7F, false, false, 500},
  };
  for (const Voice& v : kVoices) {
    Envelope envelope;
    int phase = 0;
    CheckLevels(v.name, 0x0C, v.lines, [&](BiosBuilder& b) {
      spu(b, 0x1AA, 0xC000u);
      spu(b, 0x04, 0);
      spu(b, 0x06, 0x1000);
      spu(b, 0x08, (v.attack_exponential ? 0x8000u : 0u) | (v.attack << 8) | (v.decay_shift << 4) | v.sustain_level);
      spu(b, 0x0A, (v.sustain_exponential ? 0x8000u : 0u) | (v.sustain_decrease ? 0x4000u : 0u) | (v.sustain << 6));
      spu(b, 0x188, 1);
    }, [&](bool start) {
      if (start) { envelope = {}; phase = 0; return 0; }
      if (phase == 0) {
        envelope.Tick(v.attack, false, v.attack_exponential, false);
        if (envelope.level == 0x7FFF) phase = 1;
      } else if (phase == 1) {
        envelope.Tick(v.decay_shift << 2, true, true, false);
        if (envelope.level <= static_cast<int32_t>((v.sustain_level + 1) * 0x800)) phase = 2;
      } else {
        envelope.Tick(v.sustain, v.sustain_decrease, v.sustain_exponential, false);
      }
      return envelope.level;
    });
  }

  struct Release { const char* name; uint32_t shift; bool exponential; uint32_t lines; };
  constexpr Release kReleases[] = {{"release", 13, false, 200}, {"exponential release", 12, true, 200},
                                   {"slow release", 30, false, 400}, {"release that never moves", 31, false, 400}};
  for (const Release& release : kReleases) {
    Envelope envelope;
    CheckLevels(release.name, 0x0C, release.lines, [&](BiosBuilder& b) {
      spu(b, 0x08, 0x000Fu);
      spu(b, 0x0A, (0x7Fu << 6) | (release.exponential ? 0x20u : 0u) | release.shift);
      spu(b, 0x188, 1);
      pause(b, 20000);
      spu(b, 0x18C, 1);
    }, [&](bool start) {
      if (start) { envelope = {}; envelope.level = 0x3FFF; return 0; }  // where the decay has left it
      // All bits of the rate are set when all bits of the shift are.
      envelope.Tick(release.shift == 31 ? 0x7Fu : release.shift << 2, true, release.exponential, false);
      return envelope.level;
    });
  }

  struct Sweep { const char* name; uint32_t start; uint32_t rate; bool exponential, decreasing, negative; uint32_t lines; };
  constexpr Sweep kSweeps[] = {
    {"sweep up", 0x0800, 0x33, false, false, false, 150},
    {"sweep up exponentially", 0x0800, 0x32, true, false, false, 300},
    {"sweep down", 0x3FFF, 0x33, false, true, false, 150},
    {"sweep down exponentially", 0x3FFF, 0x33, true, true, false, 150},
    {"sweep up, negative phase", 0x7800, 0x33, false, false, true, 150},
    {"sweep up from the other side, negative phase", 0x0800, 0x33, false, false, true, 150},
    {"sweep down, negative phase", 0x4000, 0x33, false, true, true, 150},
    {"sweep that never moves", 0x1234, 0x7F, false, false, true, 150},
  };
  for (const Sweep& sweep : kSweeps) {
    Envelope envelope;
    CheckLevels(sweep.name, 0x1B8, sweep.lines, [&](BiosBuilder& b) {
      spu(b, 0x180, sweep.start);
      pause(b, 2000);
      spu(b, 0x180, 0x8000u | (sweep.exponential ? 0x4000u : 0u) | (sweep.decreasing ? 0x2000u : 0u) | (sweep.negative ? 0x1000u : 0u) | sweep.rate);
    }, [&](bool start) {
      if (start) { envelope = {}; envelope.level = static_cast<int16_t>(sweep.start * 2); return 0; }
      envelope.Tick(sweep.rate, sweep.decreasing, sweep.exponential, sweep.negative);
      return envelope.level;
    });
  }
  Stop();
}

std::vector<int16_t> g_sound;

// The noise has a new level after (20000h >> shift) / (4 + step) frames.
void SpuNoise() {
  MustStart();
  g_api.ecr_set_audio_sample_batch([](const int16_t* data, size_t n) {
    g_sound.insert(g_sound.end(), data, data + n * 2);
    return n;
  });
  Run(3);
  const auto play = [](uint32_t attributes, uint32_t noise) {
    RunCode([&](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      const auto spu = [&b](uint32_t reg, uint32_t value) { b.Li32(T1, value); b.Sh(T1, static_cast<int32_t>(reg), T0); };
      // One block that ends the voice.
      spu(0x1AA, 0x8000u);
      spu(0x1AC, 0x0004u);
      spu(0x1A6, 0x1000);
      spu(0x1AA, 0x8010u);
      for (uint32_t i = 0; i < 8; i++) spu(0x1A8, i == 0 ? 0x0100u : 0u);
      BiosBuilder::Label wait;
      b.Li32(T2, 4000);
      b.Bind(wait);
      b.Addiu(T2, T2, -1);
      b.Bgtz(T2, wait);
      b.Nop();
      spu(0x1AA, 0xC000u | attributes);
      spu(0x180, 0x3FFF);
      spu(0x182, 0x3FFF);
      spu(0x00, 0x3FFF);
      spu(0x02, 0x3FFF);
      spu(0x04, 0x1000);
      spu(0x06, 0x1000);
      spu(0x08, 0x000F);
      spu(0x0A, 0x7F << 6);
      spu(0x194, noise);
      spu(0x188, 1);
    });
    Run(3);
  };
  play(0, 0);
  g_sound.clear();
  Run(5);
  Check(std::all_of(g_sound.begin(), g_sound.end(), [](int16_t s) { return s == 0; }), "a voice goes on after a block that ends it");

  // It starts from zero, and the first levels are too low to be heard.
  play(12 << 10, 1);
  Run(10);
  for (uint32_t shift = 5; shift <= 9; shift += 2) {
    for (uint32_t step = 0; step < 4; step++) {
      play((shift << 10) | (step << 8), 1);
      g_sound.clear();
      Run(60);
      uint32_t changes = 0;
      const size_t count = g_sound.size() / 2;
      for (size_t i = 1; i < count; i++) changes += g_sound[i * 2] != g_sound[i * 2 - 2];
      const double expected = static_cast<double>(count) * (4 + step) / (0x20000 >> shift);
      Check(count > 40000 && changes > expected * 0.98 - 2 && changes < expected * 1.02 + 2, "noise with shift %u and step %u: %u levels in %zu frames, should be %.0f",
            shift, step, changes, count, expected);
    }
  }
  Stop();
}

// A voice is mixed for many frames at once when nothing gets in between. That has to give the very sound and state of
// the way that goes from frame to frame through all voices.
struct SpuStep {
  uint64_t sound, state;
  bool silent;
};

uint64_t Hash(const void* data, size_t size) {
  uint64_t h = 0xCBF29CE484222325ull ^ size;
  const uint8_t* const bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; i += 8) {
    uint64_t word = 0;
    std::memcpy(&word, bytes + i, std::min<size_t>(8, size - i));
    h = (h ^ word) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 32;
  }
  return h;
}

// The SPU and all after it in a state: the code of the tests has another place in the RAM each time.
uint64_t HashSpuState() {
  // Far less than there may be with the textures of a filter: the hash of all that would take most of the time.
  static Bytes state(11 * 1024 * 1024);
  std::fill(state.begin(), state.end(), uint8_t(0));
  Check(Symbol<bool (*)(void*, size_t)>("ecr_serialize")(state.data(), state.size()), "no state");
  static constexpr char kSection[] = "\3\0\0\0SPU";
  const auto section = std::search(state.begin(), state.end(), kSection, kSection + 7);
  Check(section != state.end(), "no SPU in the state");
  return Hash(state.data() + (section - state.begin()), static_cast<size_t>(state.end() - section));
}

struct SpuRandom {
  uint32_t state;
  explicit SpuRandom(uint32_t seed) : state(seed * 0x9E3779B9u + 1) {}
  uint32_t operator()(uint32_t n) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<uint32_t>((static_cast<uint64_t>(state) * n) >> 32);
  }
};

// Starts the console with blocks all over the memory of the SPU, and with the sound going to g_sound.
void StartWithRandomSpuRam(SpuRandom& random) {
  MustStart();
  g_api.ecr_set_audio_sample_batch([](const int16_t* data, size_t n) {
    g_sound.insert(g_sound.end(), data, data + n * 2);
    return n;
  });
  Run(3);

  // Blocks that mostly go on, with some ends, loops and starts of loops.
  static constexpr uint32_t kSource = 0x80000u, kSpuRamSize = 0x80000u;
  for (uint32_t block = 0; block < kSpuRamSize; block += 16) {
    uint8_t* const data = Ram() + kSource + block;
    for (uint32_t i = 0; i < 16; i++) data[i] = static_cast<uint8_t>(random(256));
    data[0] = static_cast<uint8_t>((random(6) << 4) | (random(10) == 0 ? random(16) : random(7)));
    const uint32_t kind = random(40);
    data[1] = kind == 0 ? 1 : kind < 5 ? 3 : kind < 9 ? 4 : kind == 9 ? static_cast<uint8_t>(random(8)) : 0;
  }
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801C00u);
    const auto spu = [&b](int32_t reg, uint32_t value) { b.Li32(T1, value); b.Sh(T1, reg, T0); };
    const auto io = [&b](uint32_t address, uint32_t value) { b.Li32(T2, address); b.Li32(T1, value); b.Sw(T1, 0, T2); };
    spu(0x1AA, 0x8000u);
    spu(0x1AC, 0x0004u);
    spu(0x1A6, 0);
    spu(0x1AA, 0x8020u);
    io(0xBF8010F0u, 0x000B0000u);
    io(0xBF8010C0u, kSource);
    io(0xBF8010C4u, ((kSpuRamSize / 64) << 16) | 16u);
    io(0xBF8010C8u, 0x01000201u);
  });
  Run(30);
}

std::vector<SpuStep> PlayRandomVoices(uint32_t seed, bool every_frame) {
  SpuRandom random(seed);
  g_options["ecr_SPU_MixEveryFrame"] = every_frame ? "true" : "false";
  StartWithRandomSpuRam(random);

  std::vector<SpuStep> steps;
  for (uint32_t step = 0; step < 40; step++) {
    g_sound.clear();
    RunCode([&](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      const auto spu = [&b](uint32_t reg, uint32_t value) {
        b.Li32(T1, value);
        b.Sh(T1, static_cast<int32_t>(reg), T0);
      };
      const auto bits = [&](uint32_t reg, uint32_t of_100) {
        for (uint32_t half = 0; half < 2; half++) {
          uint32_t value = 0;
          for (uint32_t i = 0; i < (half ? 8u : 16u); i++) value |= (random(100) < of_100 ? 1u : 0u) << i;
          spu(reg + half * 2, value);
        }
      };
      if (step == 0) {
        // With one seed in three the reverb goes past its work area, which starts again from another place then. With
        // the next one it stays inside, as in games. With the last one it is inside a short area, where everything is
        // so close that a write often meets a read, or another write, of the steps around it.
        const uint32_t kind = seed % 3;
        const uint32_t reverb_size = kind == 0 ? 0x10000 : kind == 1 ? 0x2000 : 8;
        for (uint32_t reg = 0x1C0; reg < 0x200; reg += 2)
          spu(reg, random((reg >= 0x1D4 && reg < 0x1FC) ? reverb_size : 0x10000));
        if (kind != 0) {
          const uint32_t back = reverb_size / 4;
          for (const uint32_t reg : {0x1C0u, 0x1C2u}) spu(reg, random(back));                       // back from the mix
          for (uint32_t reg = 0x1F4; reg < 0x1FC; reg += 2) spu(reg, back + random(reverb_size - back));
          for (const uint32_t reg : {0x1D4u, 0x1D6u, 0x1E4u, 0x1E6u}) spu(reg, 1 + random(reverb_size - 1));
        }
        if (random(4) == 0) spu(0x1C4, 0x8000);  // the factor of the filter that is a case of its own
        spu(0x180, 0x3FFF);
        spu(0x182, 0x3FFF);
        spu(0x1A2, kind == 2 ? 0xFFE0 : 0xE000);  // the reverb has the last 64K, or 256 bytes
        spu(0x184, 0x4000);
        spu(0x186, 0x4000);
      }
      const uint32_t reverb = random(3) != 0 ? 0x80u : 0;
      if (step % 4 == 0) spu(0x1AA, 0xC000u | (random(64) << 8) | reverb);
      if (step % 8 == 3) bits(0x190, random(3) == 0 ? 20 : 0);  // pitch modulation
      if (step % 8 == 5) bits(0x194, random(3) == 0 ? 15 : 0);  // noise
      if (step % 8 == 6) bits(0x198, 50);                       // reverb
      if (random(8) == 0) spu(0x180 + random(2) * 2, random(2) ? 0x3FFFu : random(0x10000));
      for (uint32_t i = 0; i < 5; i++) {
        const uint32_t voice = random(24) * 16;
        for (uint32_t side = 0; side < 4; side += 2)
          spu(voice + side, random(6) == 0 ? (0x8000u | random(0x8000)) : random(0x8000));
        const uint32_t pitch = random(10);
        spu(voice + 4, pitch == 0 ? 0 : pitch == 1 ? random(0x10000) : 0x200 + random(0x1800));
        // Some are in the work area of the reverb, and some go round in the capture buffers.
        const uint32_t place = random(12), start = place == 0 ? 0xE000 + random(0x2000) : place < 4 ? random(0x200) : 0x200 + random(0xDE00);
        spu(voice + 6, start);
        spu(voice + 8, random(3) == 0 ? random(0x10000) : 0x00FFu);
        spu(voice + 10, random(3) == 0 ? random(0x10000) : 0x1FC0u | random(0x20));
        if (start < 0x200 || random(6) == 0) spu(voice + 14, start < 0x200 ? random(0x200) : random(0x10000));
      }
      // Something in between, so that the frames come in runs of any length.
      BiosBuilder::Label wait;
      b.Li32(T3, random(6000));
      b.Bind(wait);
      b.Addiu(T3, T3, -1);
      b.Bgtz(T3, wait);
      b.Nop();
      bits(0x18C, random(4) == 0 ? 15 : 0);
      bits(0x188, step == 0 ? 90 : 15);
      b.Lhu(T1, 0x1B8, T0);
      b.Nop();
    });
    Run(2);
    bool silent = true;
    for (const int16_t sample : g_sound) silent &= sample == 0;
    const uint64_t state = HashSpuState();  // first: the last sound may still be on its way
    steps.push_back({Hash(g_sound.data(), g_sound.size() * sizeof(int16_t)), state, silent});
  }
  Stop();
  return steps;
}

void SpuMixing(uint32_t first_seed) {
  uint32_t silent = 0, count = 0;
  for (uint32_t seed = first_seed; seed < first_seed + 3; seed++) {
    const std::vector<SpuStep> frames = PlayRandomVoices(seed, true), runs = PlayRandomVoices(seed, false);
    for (size_t i = 0; i < frames.size(); i++) {
      const bool sound = frames[i].sound == runs[i].sound, state = frames[i].state == runs[i].state;
      Check(sound && state, "seed %u, step %zu:%s%s", seed, i, sound ? "" : " another sound", state ? "" : " another state");
      silent += runs[i].silent;
      count++;
      if (!sound || !state) break;
    }
  }
  Check(silent * 10 < count, "%u of %u steps are silent", silent, count);
}

// Another thread mixes the sound of each frame while the game goes on. Here the game does all it can with the SPU in
// that time, and it has to hear, read and leave behind what it would without the thread.
struct SpuThreadStep {
  uint64_t state, read;
  size_t sound_end;
};
struct SpuThreadRun {
  std::vector<SpuThreadStep> steps;
  std::vector<int16_t> sound;
};

// How often the thread with this name has slept, -1 without one.
int64_t CountSleeps(const char* name) {
  int64_t count = -1;
  DIR* const dir = opendir("/proc/self/task");
  while (const dirent* const entry = dir ? readdir(dir) : nullptr) {
    const std::string path = std::string("/proc/self/task/") + entry->d_name + "/status";
    FILE* const file = std::fopen(path.c_str(), "r");
    if (!file) continue;
    char line[256];
    bool found = false;
    while (std::fgets(line, sizeof(line), file)) {
      if (std::strncmp(line, "Name:", 5) == 0) found = std::strstr(line, name) != nullptr;
      long long value;
      if (found && std::sscanf(line, "voluntary_ctxt_switches: %lld", &value) == 1) count = value;
    }
    std::fclose(file);
  }
  if (dir) closedir(dir);
  return count;
}

SpuThreadRun PlayAgainstThread(uint32_t seed, bool thread) {
  static constexpr uint32_t kSource = 0x80000u, kBack = 0x140000u, kRead = 0x150000u;
  SpuRandom random(seed);
  g_options["ecr_SPU_Thread"] = thread ? "true" : "false";
  g_options["ecr_Audio_FastHook"] = "true";  // without it nothing is left to the thread
  g_sound.clear();
  StartWithRandomSpuRam(random);
  SpuThreadRun run;
  for (uint32_t step = 0; step < 120; step++) {
    std::memset(Ram() + kRead, 0, 0x100);
    RunCode([&](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      b.Li32(T4, 0xA0000000u + kRead);
      int32_t reads = 0;
      const auto write = [&](uint32_t reg, uint32_t value) {
        b.Li32(T1, value);
        b.Sh(T1, static_cast<int32_t>(reg), T0);
      };
      const auto read = [&](uint32_t reg) {
        b.Lhu(T1, static_cast<int32_t>(reg), T0);
        b.Nop();
        b.Sh(T1, reads, T4);
        reads += 2;
      };
      const auto io = [&](uint32_t address, uint32_t value) {
        b.Li32(T2, address);
        b.Li32(T1, value);
        b.Sw(T1, 0, T2);
      };
      const auto transfer = [&](bool to_spu, uint32_t control) {
        write(0x1A6, random(0x10000));
        write(0x1AA, control | (to_spu ? 0x20u : 0x30u));
        io(0xBF8010C0u, to_spu ? kSource + random(0x7000) * 16 : kBack);
        io(0xBF8010C4u, ((1 + random(8)) << 16) | 16u);
        io(0xBF8010C8u, to_spu ? 0x01000201u : 0x01000200u);
        BiosBuilder::Label wait;
        b.Li32(T2, 0xBF8010C8u);
        b.Li32(T3, 0x01000000u);
        b.Bind(wait);
        b.Lw(T1, 0, T2);
        b.Nop();
        b.And(T1, T1, T3);
        b.Bne(T1, 0, wait);
        b.Nop();
      };
      if (step == 0) {
        for (uint32_t reg = 0x1C0; reg < 0x200; reg += 2) write(reg, random(0x2000));
        write(0x1A2, 0xE000);
        write(0x184, 0x4000);
        write(0x186, 0x4000);
        write(0x180, 0x3FFF);
        write(0x182, 0x3FFF);
        write(0x188, 0xFFFF);
        write(0x18A, 0x00FF);
      }
      // One step in five has the interrupt on, which leaves nothing to the thread.
      const uint32_t control = 0xC001u | (random(64) << 8) | (random(3) != 0 ? 0x80u : 0) | (random(5) == 0 ? 0x40u : 0);
      if (random(3) == 0) write(0x1A4, random(2) ? random(0x200) : random(0x10000));
      if (random(3) == 0) write(0x1AA, control);
      while (b.CurrentWord() < 380) {
        const uint32_t voice = random(24), kind = random(28);
        if (kind < 3) write(voice * 16 + random(2) * 2, random(5) == 0 ? (0x8000u | random(0x8000)) : random(0x4000));
        else if (kind < 5) write(voice * 16 + 4, random(0x4000));
        else if (kind < 7) write(voice * 16 + 6, random(8) == 0 ? random(0x200) : random(0x10000));
        else if (kind < 9) write(voice * 16 + 8 + random(2) * 2, random(0x10000));
        else if (kind == 9) write(voice * 16 + 12 + random(2) * 2, random(0x8000));
        else if (kind == 10) write(0x18C + random(2) * 2, random(0x10000) & random(0x10000));
        else if (kind < 13) write(0x188 + random(2) * 2, random(0x10000) & random(0x10000));
        else if (kind == 13) write(0x190 + random(6) * 2, random(0x10000) & random(0x10000) & random(0x10000));
        else if (kind == 14) write(random(2) ? 0x180 + random(4) * 2 : 0x1B0 + random(2) * 2, random(0x4000));
        else if (kind == 15) write(random(6) == 0 ? 0x1A2 : 0x1C0 + random(32) * 2, 0xC000 + random(0x2000));
        else if (kind == 16) read(voice * 16 + random(8) * 2);
        else if (kind == 17) read(voice * 16 + 12);
        else if (kind == 18) {
          // Voices that have just started and come to an end in the frames right before the read.
          BiosBuilder::Label wait;
          write(0x188, 0xFFFF);
          b.Li32(T3, 18000 + random(20000));
          b.Bind(wait);
          b.Addiu(T3, T3, -1);
          b.Bgtz(T3, wait);
          b.Nop();
          read(0x19C);
        }
        else if (kind == 19) read(0x1AE);
        else if (kind == 20) read(random(2) ? 0x1B8 + random(2) * 2 : 0x200 + random(48) * 2);
        else if (kind == 21) read(0x180 + random(24) * 2);
        else if (kind == 22 && random(3) == 0) transfer(random(3) != 0, control);
        else if (random(2) == 0) {
          BiosBuilder::Label wait;
          // 256 of these are one frame of sound. Fewer than 64 of those are never left to the thread.
          static constexpr uint32_t kLongest[] = {600, 12000, 12000, 40000};
          b.Li32(T3, 1 + random(kLongest[random(4)]));
          b.Bind(wait);
          b.Addiu(T3, T3, -1);
          b.Bgtz(T3, wait);
          b.Nop();
        }
      }
    });
    if (random(4) == 0) Run(1 + random(2));
    const uint64_t state = HashSpuState();
    run.steps.push_back({state, Hash(Ram() + kRead, 0x100) ^ Hash(Ram() + kBack, 0x200), g_sound.size()});
  }
  const int64_t sleeps = CountSleeps("EmuCoreR-Sound");
  Check(thread ? sleeps >= 60 : sleeps < 0, "seed %u: the thread slept %lld times", seed, static_cast<long long>(sleeps));
  run.sound = g_sound;
  Stop();
  return run;
}

void SpuWithThread(uint32_t first_seed) {
  for (uint32_t seed = first_seed; seed < first_seed + 4; seed++) {
    const SpuThreadRun alone = PlayAgainstThread(seed, false), both = PlayAgainstThread(seed, true);
    for (size_t i = 0; i < alone.steps.size(); i++) {
      const bool state = alone.steps[i].state == both.steps[i].state, read = alone.steps[i].read == both.steps[i].read;
      Check(state && read, "seed %u, step %zu:%s%s", seed, i, state ? "" : " another state", read ? "" : " something else was read");
      if (!state || !read) break;
    }

    // What the thread still mixes at the end of a frame comes with the next one, so the sound is compared as a whole.
    const size_t size = std::min(alone.sound.size(), both.sound.size());
    const size_t same = static_cast<size_t>(std::mismatch(alone.sound.begin(), alone.sound.begin() + size, both.sound.begin()).first -
                                            alone.sound.begin());
    const auto step = std::find_if(alone.steps.begin(), alone.steps.end(), [same](const SpuThreadStep& s) { return s.sound_end > same; });
    Check(same == size, "seed %u: another sound at sample %zu of %zu, step %zu", seed, same, size,
          static_cast<size_t>(step - alone.steps.begin()));
    Check(size >= 44100 && alone.sound.size() >= both.sound.size() && alone.sound.size() - both.sound.size() <= 2 * 900,
          "seed %u: %zu samples, %zu with the thread", seed, alone.sound.size(), both.sound.size());
  }
}

// SPUSTAT says which half of the capture buffers is written now: 256 frames of sound each.
void SpuCaptureHalves() {
  static constexpr uint32_t kRead = 0x150000u, kReads = 96;
  for (const bool thread : {false, true}) {
    SpuRandom random(5);
    g_options["ecr_SPU_Thread"] = thread ? "true" : "false";
    g_options["ecr_Audio_FastHook"] = "true";
    StartWithRandomSpuRam(random);
    RunCode([](BiosBuilder& b) {
      b.Li32(T0, 0xBF801C00u);
      b.Li32(T4, 0xA0000000u + kRead);
      b.Li32(T1, 0xC080u);
      b.Sh(T1, 0x1AA, T0);
      b.Li32(T2, kReads);
      BiosBuilder::Label again, wait;
      b.Bind(again);
      b.Li32(T3, 8192);  // 32 frames of sound: three cycles each time
      b.Bind(wait);
      b.Addiu(T3, T3, -1);
      b.Bgtz(T3, wait);
      b.Nop();
      b.Lhu(T1, 0x1AE, T0);
      b.Addiu(T2, T2, -1);
      b.Sh(T1, 0, T4);
      b.Bgtz(T2, again);
      b.Addiu(T4, T4, 2);
    });
    Run(10);
    const uint8_t* const read = Ram() + kRead;
    uint32_t changes = 0, last_change = 0, wrong = 0;
    for (uint32_t i = 1; i < kReads; i++) {
      if (((read[i * 2 + 1] ^ read[i * 2 - 1]) & 0x08) == 0) continue;
      if (changes++ > 0) wrong += (i - last_change) < 6 || (i - last_change) > 10;
      last_change = i;
    }
    Check(changes >= 9 && changes <= 16 && wrong == 0, "thread %d: %u changes of the half, %u after a wrong time", thread, changes, wrong);
    Stop();
  }
}

// The sound up to the start of a transfer has the RAM as it was before, whether or not something has just asked for the
// state of the voices, which has all frames done first.
void SpuTransferAfterSound() {
  std::vector<int16_t> sound[4];
  for (uint32_t kind = 0; kind < 4; kind++) {
    SpuRandom random(3);
    g_options["ecr_SPU_Thread"] = (kind & 2) ? "true" : "false";
    g_options["ecr_Audio_FastHook"] = "true";
    g_sound.clear();
    StartWithRandomSpuRam(random);
    for (uint32_t step = 0; step < 24; step++) {
      RunCode([&](BiosBuilder& b) {
        const auto write = [&](uint32_t reg, uint32_t value) {
          b.Li32(T1, value);
          b.Sh(T1, static_cast<int32_t>(reg), T0);
        };
        const auto io = [&](uint32_t address, uint32_t value) {
          b.Li32(T2, address);
          b.Li32(T1, value);
          b.Sw(T1, 0, T2);
        };
        b.Li32(T0, 0xBF801C00u);
        for (uint32_t voice = 0; voice < 24; voice++) {
          write(voice * 16, 0x1000);
          write(voice * 16 + 2, 0x1000);
          write(voice * 16 + 4, 0x3000 + voice * 0x80);
          write(voice * 16 + 6, 0x1000 + voice * 0x20);
          write(voice * 16 + 8, 0x000F);
          write(voice * 16 + 10, 0x0000);
        }
        write(0x180, 0x3FFF);
        write(0x182, 0x3FFF);
        write(0x1A6, 0x1000);
        write(0x1AA, 0xC0A0u);  // ready for the DMA, which comes later
        write(0x188, 0xFFFF);
        write(0x18A, 0x00FF);
        BiosBuilder::Label wait;
        b.Li32(T3, 1500 + random(4000));
        b.Bind(wait);
        b.Addiu(T3, T3, -1);
        b.Bgtz(T3, wait);
        b.Nop();
        b.Lhu(T1, (kind & 1) ? 0x19C : 0x1A8, T0);
        io(0xBF8010C0u, 0x80000u + random(0x7000) * 16);
        io(0xBF8010C4u, (32u << 16) | 16u);
        io(0xBF8010C8u, 0x01000201u);
      });
      Run(2);
    }
    sound[kind] = g_sound;
    Stop();
  }
  for (uint32_t kind = 1; kind < 4; kind++) {
    const size_t size = std::min(sound[0].size(), sound[kind].size());
    const size_t same = static_cast<size_t>(std::mismatch(sound[0].begin(), sound[0].begin() + size, sound[kind].begin()).first -
                                            sound[0].begin());
    Check(size >= 44100 && same == size, "%s, thread %u: another sound at sample %zu of %zu",
          (kind & 1) ? "asked before" : "not asked", kind >> 1, same, size);
  }
}

void SpuByteWrites() {
  MustStart();
  Run(5);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801C00u);
    b.Li32(T1, 0x12343678u);
    b.Sb(T1, 0, T0);
    b.Lhu(T2, 0, T0);
    b.Nop();
    b.Sw(T2, 0, A0);
    b.Li32(T1, 0x1111u);
    b.Sb(T1, 1, T0);
    b.Lhu(T2, 0, T0);
    b.Nop();
    b.Sw(T2, 4, A0);
  });
  Check(Result(0) == 0x3678, "a byte at an even address: %X", Result(0));
  Check(Result(1) == 0x3678, "a byte at an odd address: %X", Result(1));
  Stop();
}

// The counter starts above the target, so it gets to the end first.
void TimerPastItsTarget() {
  MustStart();
  Run(5);
  for (const uint32_t mode : {0x0010u, 0x0018u, 0x0050u, 0x0058u}) {  // interrupt at the target; and back to zero there; repeated
    RunCode([mode](BiosBuilder& b) {
      b.Li32(T0, 0xBF801120u);
      b.Li32(T3, 0xBF801070u);
      b.Li32(T1, mode);
      b.Sw(T1, 4, T0);
      b.Li32(T1, 0x9000u);
      b.Sw(T1, 8, T0);
      b.Li32(T1, 0xFF00u);
      b.Sw(T1, 0, T0);
      b.Lw(T1, 4, T0);
      b.Sw(ZERO, 0, T3);
      BiosBuilder::Label wait;
      b.Li32(T2, 400u);
      b.Bind(wait);
      b.Addiu(T2, T2, -1);
      b.Bne(T2, ZERO, wait);
      b.Nop();
      b.Lw(T1, 0, T0);
      b.Lw(T2, 4, T0);
      b.Lw(T4, 0, T3);
      b.Sw(T1, 0, A0);
      b.Sw(T2, 4, A0);
      b.Sw(T4, 8, A0);
    });
    Check(Result(0) < 0x7000, "mode %X: the counter is %X", mode, Result(0));
    Check((Result(1) & 0x1800) == 0x1000, "mode %X: it says %X", mode, Result(1));
    Check((Result(2) & 0x40) == 0, "mode %X: an interrupt", mode);
  }
  Stop();
}

// The lines counted by timer 1 and shown in GPUSTAT, seen by a program that does nothing but wait for them. Every line has
// 3413 video ticks, which is 2152.9 system ticks, 269.1 ticks of timer 2 at an eighth, and 426.6 dots 320 pixels wide.
void LinesAndClocks() {
  MustStart();
  Run(5);
  struct Case { const char* name; int32_t source; uint32_t shift, ruler; uint32_t ruler_mode; double line; uint32_t slack; };
  constexpr Case kCases[] = {
    {"timer 1 by the system clock", 0x110, 0, 0x120, 0x0000u, 2152.9, 150},
    {"timer 1 by an eighth of it", 0x110, 0, 0x120, 0x0200u, 269.1, 20},
    {"timer 1 by the dots", 0x110, 0, 0x100, 0x0100u, 426.6, 30},
    {"GPUSTAT by the system clock", 0x814, 31, 0x120, 0x0000u, 2152.9, 150},
    {"GPUSTAT by an eighth of it", 0x814, 31, 0x120, 0x0200u, 269.1, 20},
  };
  // The program starts at the end of a frame. A frame has an odd number of lines, so GPUSTAT shows two of them as one
  // where the next frame begins; that is left out.
  constexpr uint32_t kSkipped = 16, kLines = 64;
  for (const Case& c : kCases) {
    RunCode([&c](BiosBuilder& b) {
      b.Li32(T0, 0xBF801000u);
      b.Li32(T1, 0x08000001u);  // 320 pixels, one field
      b.Sw(T1, 0x814, T0);
      b.Li32(T1, 0x0100u);
      b.Sw(T1, 0x104, T0);
      b.Sw(T1, 0x114, T0);
      b.Li32(T1, c.ruler_mode);
      b.Sw(T1, c.ruler + 4, T0);
      // The video clock is brought up to date by each read of timer 0 in the first half, and only when a line ends in the
      // second one.
      for (int half = 0; half < 2; half++) {
        BiosBuilder::Label wait;
        if (half == 0) {
          b.Lw(V0, c.source, T0);
          b.Nop();
          b.Srl(V0, V0, c.shift);
        }
        b.Li32(T2, kLines / 2);
        b.Bind(wait);
        if (half == 0) b.Lw(T3, 0x100, T0);
        b.Lw(V1, c.source, T0);
        b.Lw(T4, c.ruler, T0);
        b.Srl(V1, V1, c.shift);
        b.Beq(V1, V0, wait);
        b.Nop();
        b.Addu(V0, V1, ZERO);
        b.Sw(T4, 0, A0);
        b.Addiu(T2, T2, -1);
        b.Bne(T2, ZERO, wait);
        b.Addiu(A0, A0, 4);
      }
    });
    uint32_t total = 0, wrong = 0;
    for (uint32_t i = kSkipped; i < kLines; i++) {
      const uint32_t line = (Result(i) - Result(i - 1)) & 0xFFFFu;
      total += line;
      wrong += (line + c.slack < c.line || line > c.line + c.slack);
    }
    const double average = total / static_cast<double>(kLines - kSkipped);
    Check(wrong == 0, "%s: %u lines are too short or too long", c.name, wrong);
    Check(average > c.line - c.slack / 40.0 && average < c.line + c.slack / 40.0, "%s: a line takes %.1f", c.name, average);
  }
  Stop();
}

// Interrupts of timers 0 and 1 by the video clock, asked for somewhere in a frame, and how these timers wait for the
// blanks. A line is 2152.9 system ticks. With the CPU overclocked the video clock and the timers stay as they are.
void TimersAndBlanks() {
  for (const char* overclock : {"100", "200"}) {
    g_options["ecr_CPU_Overclock"] = overclock;
    MustStart();
    Run(5);
    const auto begin = [](BiosBuilder& b) {
      b.Li32(T0, 0xBF801000u);
      b.Li32(T1, 0x08000001u);  // 320 pixels, one field
      b.Sw(T1, 0x814, T0);
      b.Li32(T1, 0x06C60260u);  // the usual 2560 ticks of a line
      b.Sw(T1, 0x814, T0);
    };
    const auto write = [](BiosBuilder& b, int32_t reg, uint32_t value) {
      b.Li32(T1, value);
      b.Sw(T1, reg, T0);
    };
    // Waits for one of the interrupts, but not for ever, and leaves the time from timer 2 in V0.
    const auto wait = [](BiosBuilder& b, uint32_t interrupt) {
      BiosBuilder::Label again, done;
      b.Li32(T2, 200000u);
      b.Bind(again);
      b.Lw(T1, 0x70, T0);
      b.Addiu(T2, T2, -1);
      b.Andi(T1, T1, interrupt);
      b.Bne(T1, ZERO, done);
      b.Nop();
      b.Bne(T2, ZERO, again);
      b.Nop();
      b.Bind(done);
      b.Lw(V0, 0x120, T0);
      b.Nop();
    };

    // After 10 lines and after 2000 dots: the target last, the mode last, and the counter last.
    for (uint32_t timer = 0; timer < 2; timer++) {
      for (uint32_t order = 0; order < 3; order++) {
        RunCode([&](BiosBuilder& b) {
          begin(b);
          const int32_t reg = timer ? 0x110 : 0x100;
          const uint32_t count = timer ? 10 : 2000;
          for (uint32_t i = 0; i < 4; i++) {
            if (i != 0) {  // to another place in the frame
              write(b, 0x114, 0x0100u);
              BiosBuilder::Label later;
              b.Bind(later);
              b.Lw(T1, 0x110, T0);
              b.Nop();
              b.Sltiu(T1, T1, 23 * static_cast<int32_t>(i));
              b.Bne(T1, ZERO, later);
              b.Nop();
            }
            write(b, reg + 4, 0u);
            if (order == 1) write(b, reg + 8, count);
            write(b, reg + 4, 0x0150u);  // repeated, as the target can be the counter for a moment
            if (order == 0) write(b, reg + 8, count);
            if (order == 2) {
              write(b, reg + 8, 0x8000u + count);
              write(b, reg, 0x8000u);
            }
            write(b, 0x124, 0x0200u);
            write(b, 0x70, ~(0x10u << timer));
            wait(b, 0x10u << timer);
            b.Sw(V0, static_cast<int32_t>(i * 4), A0);
          }
        });
        for (uint32_t i = 0; i < 4; i++) {
          const uint32_t time = Result(i);
          const uint32_t from = timer ? 9 * 269 - 20 : 1261 - 20, to = timer ? 10 * 269 + 30 : 1261 + 30;
          Check(time >= from && time <= to, "clock %s, timer %u, order %u, place %u: the interrupt comes after %u, should be %u to %u",
                overclock, timer, order, i, time, from, to);
        }
      }
    }

    // Timer 1 waits for the vertical blank and doesn't count what was before it.
    RunCode([&](BiosBuilder& b) {
      begin(b);
      write(b, 0x70, ~1u);
      wait(b, 1);
      write(b, 0x114, 0x0007u);
      write(b, 0x70, ~1u);
      wait(b, 1);
      b.Lw(T1, 0x110, T0);
      b.Sw(T1, 0, A0);
      // Bit 31 of GPUSTAT stays 0 in the blank.
      write(b, 0x124, 0x0200u);
      BiosBuilder::Label more;
      b.Li32(T3, 0u);
      b.Bind(more);
      b.Lw(T1, 0x814, T0);
      b.Lw(T2, 0x120, T0);
      b.Or(T3, T3, T1);
      b.Sltiu(T2, T2, 10 * 269);
      b.Bne(T2, ZERO, more);
      b.Nop();
      b.Sw(T3, 4, A0);
    });
    Check(Result(0) < 400, "clock %s: timer 1 is at %u when the blank begins", overclock, Result(0));
    Check((Result(1) & 0x80000000u) == 0, "clock %s: GPUSTAT shows an odd line in the blank", overclock);

    // Timer 0 and the horizontal blank, which is a quarter of a line: the highest count, and the sum over 40 lines.
    for (uint32_t mode = 0; mode < 4; mode++) {
      RunCode([&](BiosBuilder& b) {
        begin(b);
        write(b, 0x70, ~1u);
        wait(b, 1);
        write(b, 0x104, 1u | (mode << 1));
        write(b, 0x124, 0x0200u);
        BiosBuilder::Label more, below;
        b.Li32(T3, 0u);
        b.Bind(more);
        b.Lw(T1, 0x100, T0);
        b.Lw(T2, 0x120, T0);
        b.Sltu(T4, T3, T1);
        b.Beq(T4, ZERO, below);
        b.Nop();
        b.Addu(T3, T1, ZERO);
        b.Bind(below);
        b.Sltiu(T4, T2, 20 * 269);
        b.Bne(T4, ZERO, more);
        b.Nop();
        b.Sw(T3, 0, A0);
      });
      constexpr uint32_t kFrom[] = {30600, 2000, 440, 40800}, kTo[] = {34000, 2200, 600, 43300};
      Check(Result(0) >= kFrom[mode] && Result(0) <= kTo[mode], "clock %s: timer 0 with sync mode %u gets to %u, should be %u to %u",
            overclock, mode, Result(0), kFrom[mode], kTo[mode]);
    }
    Stop();
  }
  g_options["ecr_CPU_Overclock"] = "100";
}

void DmaRegisters() {
  MustStart();
  Run(5);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801080u);
    b.Li32(T3, 0xBF801070u);
    b.Li32(T1, 0x0FEDCBA8u | 0x08888888u);
    b.Sw(T1, 0x70, T0);
    b.Li32(T1, 0x7F000000u);
    b.Sw(T1, 0x74, T0);

    // Four words to the GPU at once.
    b.Li32(T1, 0x04000002u);
    b.Sw(T1, 0x794, T0);
    b.Li32(T4, 0xA0013000u);
    for (int i = 0; i < 4; i++) b.Sw(ZERO, i * 4, T4);
    b.Li32(T1, 0x00013000u);
    b.Sw(T1, 0x20, T0);
    b.Li32(T1, 4u);
    b.Sw(T1, 0x24, T0);
    b.Li32(T1, 0x11000001u);
    b.Sw(T1, 0x28, T0);
    BiosBuilder::Label busy;
    b.Bind(busy);
    b.Lw(T1, 0x28, T0);
    b.Li32(T2, 0x01000000u);
    b.And(T1, T1, T2);
    b.Bne(T1, ZERO, busy);
    b.Nop();
    b.Lw(T1, 0x20, T0);
    b.Nop();
    b.Sw(T1, 0, A0);

    // Clears a list of four entries; the channel is allowed to interrupt.
    const auto clear = [&](int32_t result) {
      b.Li32(T1, 0x0001300Cu);
      b.Sw(T1, 0x60, T0);
      b.Li32(T1, 4u);
      b.Sw(T1, 0x64, T0);
      b.Li32(T1, 0x11000002u);
      b.Sw(T1, 0x68, T0);
      for (int i = 0; i < 40; i++) b.Nop();
      b.Lw(T1, 0, T3);
      b.Lw(T2, 0x74, T0);
      b.Sw(T1, result, A0);
      b.Sw(T2, result + 4, A0);
      b.Sw(ZERO, 0, T3);
    };
    b.Sw(ZERO, 0, T3);
    b.Li32(T1, 0x00C00000u);
    b.Sw(T1, 0x74, T0);
    clear(4);
    clear(12);  // the first one isn't acknowledged
    b.Li32(T1, 0x7F008000u);
    b.Sw(T1, 0x74, T0);
    b.Lw(T1, 0x74, T0);
    b.Lw(T2, 0, T3);
    b.Sw(T1, 20, A0);
    b.Sw(T2, 24, A0);
    b.Li32(T1, 0x7F000000u);
    b.Sw(T1, 0x74, T0);
    b.Sw(ZERO, 0, T3);
    b.Li32(T1, 0x00008000u);
    b.Sw(T1, 0x74, T0);
    b.Lw(T1, 0x74, T0);
    b.Lw(T2, 0, T3);
    b.Sw(T1, 28, A0);
    b.Sw(T2, 32, A0);
    b.Sw(ZERO, 0x74, T0);
    b.Sw(ZERO, 0, T3);

    // Allowed for the channel, but not at all: nothing is left behind for later.
    b.Li32(T1, 0x00400000u);
    b.Sw(T1, 0x74, T0);
    clear(36);
    b.Li32(T1, 0x00C00000u);
    b.Sw(T1, 0x74, T0);
    b.Lw(T1, 0x74, T0);
    b.Lw(T2, 0, T3);
    b.Sw(T1, 44, A0);
    b.Sw(T2, 48, A0);
    clear(52);
    // The flag counts until it is acknowledged, also when the channel isn't allowed to interrupt any more.
    b.Li32(T1, 0x00800000u);
    b.Sw(T1, 0x74, T0);
    b.Lw(T1, 0x74, T0);
    b.Li32(T2, 0x40000000u);
    b.Sw(T1, 60, A0);
    b.Sw(T2, 0x74, T0);
    b.Sw(ZERO, 0, T3);
  });
  Check(Result(0) == 0x13000, "the address after a transfer at once is %X", Result(0));
  Check((Result(1) & 8) != 0 && Result(2) == 0xC0C00000u, "first list: %X, DICR %08X", Result(1), Result(2));
  Check((Result(3) & 8) == 0 && Result(4) == 0xC0C00000u, "second list: %X, DICR %08X", Result(3), Result(4));
  Check(Result(5) == 0x80008000u, "DICR with the forced bit and no flags is %08X", Result(5));
  Check((Result(6) & 8) == 0, "an interrupt though the bit was set before");
  Check(Result(10) == 0x00400000u, "a list with the interrupts switched off: DICR %08X", Result(10));
  Check(Result(11) == 0x00C00000u && (Result(12) & 8) == 0, "switched on after it: DICR %08X, %X", Result(11), Result(12));
  Check((Result(13) & 8) != 0 && Result(14) == 0xC0C00000u, "a list after that: %X, DICR %08X", Result(13), Result(14));
  Check(Result(15) == 0xC0800000u, "the channel switched off with its flag set: DICR %08X", Result(15));
  Check(Result(7) == 0x80008000u && (Result(8) & 8) != 0, "the forced interrupt: DICR %08X, %X", Result(7), Result(8));
  Stop();
}

// One macroblock of a movie with 15 bits a pixel, as a number made of all its pixels.
uint32_t DecodeMacroblock() {
  static constexpr int16_t scale[8] = {0x5A82, 0x7D8A, 0x7641, 0x6A6D, 0x5A82, 0x471C, 0x30FB, 0x18F8};  // cos(n * pi / 16)
  std::vector<uint32_t> words = {0x40000001u};
  words.insert(words.end(), 32, 0x02020202u);  // both quantization tables
  words.push_back(0x60000000u);
  int16_t table[64];
  for (int u = 0; u < 8; u++)
    for (int x = 0; x < 8; x++) {
      const int angle = (2 * x + 1) * u % 32, folded = angle > 16 ? 32 - angle : angle;
      const int16_t value = folded == 8 ? 0 : folded < 8 ? scale[folded] : static_cast<int16_t>(-scale[16 - folded]);
      table[u * 8 + x] = u == 0 ? 0x5A82 : value;
    }
  for (int i = 0; i < 64; i += 2)
    words.push_back(static_cast<uint16_t>(table[i]) | (static_cast<uint32_t>(static_cast<uint16_t>(table[i + 1])) << 16));
  words.push_back((1u << 29) | (3u << 27) | 12u);
  for (uint32_t block = 0; block < 6; block++) {
    const uint32_t dc = 0x0800u | ((block * 90u + 13u) & 0x1FFu), ac = 0x0400u | (37u + block * 11u);  // six blocks: a level, two waves
    words.push_back(dc | (ac << 16));
    words.push_back(0x0800u | (0x3FFu - 21u * block) | (0xFE00u << 16));
  }
  RunCode([&words](BiosBuilder& b) {
    b.Li32(T0, 0xBF801820u);
    b.Li32(T1, 0x80000000u);
    b.Sw(T1, 4, T0);
    for (const uint32_t word : words) { b.Li32(T1, word); b.Sw(T1, 0, T0); }
    b.Li32(T2, 128u);
    b.Li32(T3, 0u);
    BiosBuilder::Label more;
    b.Bind(more);
    b.Lw(T1, 0, T0);
    b.Sll(T4, T3, 5);
    b.Addu(T3, T3, T4);
    b.Addu(T3, T3, T1);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, more);
    b.Nop();
    b.Sw(T3, 0, A0);
    b.Lw(T1, 4, T0);
    b.Nop();
    b.Sw(T1, 4, A0);
  });
  Check((Result(1) & 0xA0000000u) == 0x80000000u, "the decoder's status after a macroblock is %08X", Result(1));
  return Result(0);
}

// The pictures of a texture pack are found only with the routines that it was made with.
void MovieRoutines() {
  const auto decode = [](const char* routines, bool pack) {
    if (routines) g_options["ecr_Hacks_OldMDECRoutines"] = routines;
    else g_options.erase("ecr_Hacks_OldMDECRoutines");
    g_options["ecr_TextureReplacements_EnableVRAMWriteReplacements"] = pack ? "true" : "false";
    MustStart();
    Run(5);
    const uint32_t result = DecodeMacroblock();
    Stop();
    return result;
  };
  const uint32_t old_ones = decode("true", false), new_ones = decode("false", false);
  Check(old_ones != new_ones, "the old and the new routines give the same: %08X", old_ones);
  Check(decode("true", true) == old_ones && decode("false", true) == new_ones, "a pack changes what was chosen");
  for (const char* automatic : {static_cast<const char*>(nullptr), "auto"}) {
    Check(decode(automatic, false) == new_ones, "%s without a pack: not the new routines", automatic ? automatic : "nothing chosen");
    Check(decode(automatic, true) == old_ones, "%s with a pack: not the old routines", automatic ? automatic : "nothing chosen");
  }
}

// The status after a reset, and after commands that do nothing.
void MdecStatus() {
  MustStart();
  Run(3);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801820u);
    const auto write = [&b](int32_t reg, uint32_t value) { b.Li32(T1, value); b.Sw(T1, reg, T0); };
    const auto status = [&b]() { b.Lw(T1, 4, T0); b.Nop(); b.Sw(T1, 0, A0); b.Addiu(A0, A0, 4); };
    write(4, 0x80000000u);
    status();
    write(0, 0x1E001234u);
    status();
    write(0, 0xE8000000u);
    status();
    // It has taken no parameters, so this is a command again.
    write(0, 0x00000005u);
    write(0, 0x30000003u);
    status();
    write(4, 0x80000000u);
    status();
  });
  static constexpr struct { uint32_t status; const char* when; } kExpected[] = {
    {0x80040000u, "a reset"}, {0x87841234u, "a command that does nothing"}, {0x82040000u, "a command that isn't there"},
    {0xA4040002u, "the start of a picture"}, {0x80040000u, "a reset in a picture"}};
  for (uint32_t i = 0; i < std::size(kExpected); i++)
    Check(Result(i) == kExpected[i].status, "after %s: %08X instead of %08X", kExpected[i].when, Result(i), kExpected[i].status);
  Stop();
}

// Bytes that no device answers don't stop the ones after them.
void PadPortsWithoutAnswer() {
  MustStart();
  Run(3);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801040u);
    const auto write = [&b](int32_t reg, uint32_t value) { b.Li32(T1, value); b.Sh(T1, reg, T0); };
    write(0xA, 0x0040u);
    write(0xE, 0x0088u);
    write(0x8, 0x000Du);
    write(0xA, 0x0013u);
    b.Lhu(T1, 0xA, T0);
    b.Nop();
    b.Sw(T1, 0, A0);
    b.Li32(T1, 0u);
    b.Sb(T1, 0, T0);
    b.Sb(T1, 0, T0);
    b.Li32(T2, 4000);
    BiosBuilder::Label wait;
    b.Bind(wait);
    b.Addiu(T2, T2, -1);
    b.Bgtz(T2, wait);
    b.Nop();
    b.Lw(T1, 4, T0);
    b.Nop();
    b.Sw(T1, 4, A0);
    write(0xA, 0u);
  });
  Check((Result(0) & 0x10u) == 0, "the control register keeps the acknowledge: %04X", Result(0));
  Check((Result(1) & 7u) == 7u, "two bytes were sent and the status is %08X", Result(1));
  Stop();
}

// Code for the disc drive, with its registers at T0.
void DriveBank(BiosBuilder& b, uint32_t bank) { b.Li32(T1, bank); b.Sb(T1, 0, T0); }
void DriveWait(BiosBuilder& b) {
  DriveBank(b, 1);
  BiosBuilder::Label wait;
  b.Bind(wait);
  b.Lbu(V0, 3, T0);
  b.Nop();
  b.Andi(V0, V0, 7);
  b.Beq(V0, ZERO, wait);
  b.Nop();
}
void DriveAcknowledge(BiosBuilder& b) { DriveBank(b, 1); b.Li32(T1, 0x1Fu); b.Sb(T1, 3, T0); }
void DriveCommand(BiosBuilder& b, uint32_t command, const std::vector<uint32_t>& parameters) {
  DriveBank(b, 0);
  for (const uint32_t p : parameters) { b.Li32(T1, p); b.Sb(T1, 2, T0); }
  b.Li32(T1, command);
  b.Sb(T1, 1, T0);
  DriveWait(b);
  DriveAcknowledge(b);
}
void DriveBytes(BiosBuilder& b, int32_t reg, uint32_t count) {  // big endian words at A0
  for (uint32_t i = 0; i < count; i++) {
    b.Lbu(T1, reg, T0);
    b.Sll(T2, T2, 8);
    b.Or(T2, T2, T1);
    if ((i & 3) == 3) { b.Sw(T2, 0, A0); b.Addiu(A0, A0, 4); }
  }
}

// Which sectors the CPU gets with sound between the data, and the level of a track.
void DriveDelivery() {
  constexpr uint32_t kFirst = 24, kCount = 6, kSoundSectors = 200;
  Bytes raw = MakeRaw(MakeDiscData("SLUS_123.45"));
  for (uint32_t i = kFirst; i < kDiscSectors; i++) {
    uint8_t* const sub = &raw[i * kRaw + 16];
    const uint8_t header[4] = {1, static_cast<uint8_t>((i >> 1) & 1), static_cast<uint8_t>((i & 1) ? 0x64 : 0x08), 0};
    std::memcpy(sub, header, 4);
    std::memcpy(sub + 4, header, 4);
  }
  Bytes sound(kSoundSectors * kRaw);
  for (size_t i = 0; i < sound.size(); i += 4) {
    const int16_t frame[2] = {static_cast<int16_t>((i % 32) ? 0x100 : -0x4000), static_cast<int16_t>((i % 32) ? -0x100 : 0x2000)};
    std::memcpy(&sound[i], frame, 4);
  }
  WriteFile(g_dir + "/drive.bin", raw);
  WriteFile(g_dir + "/drive2.bin", sound);
  WriteFile(g_dir + "/drive.cue", std::string("FILE \"drive.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
                                              "FILE \"drive2.bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n"));
  MustStart(g_dir + "/drive.cue");
  Run(3);

  for (uint32_t mode = 0; mode < 4; mode++) {
    RunCode([&](BiosBuilder& b) {
      b.Li32(T0, 0xBF801800u);
      DriveAcknowledge(b);
      DriveCommand(b, 0x0E, {0x20u | ((mode & 1) ? 0x40u : 0u) | ((mode & 2) ? 0x08u : 0u)});
      DriveCommand(b, 0x0D, {1, 1});
      DriveCommand(b, 0x02, {0x00, 0x02, kFirst / 10 * 16 + kFirst % 10});
      DriveCommand(b, 0x06, {});
      for (uint32_t i = 0; i < kCount; i++) {
        DriveWait(b);
        DriveBank(b, 0);
        b.Li32(T1, 0x80u);
        b.Sb(T1, 3, T0);
        b.Li32(T2, 0u);
        DriveBytes(b, 2, 4);
        b.Sb(ZERO, 3, T0);
        DriveAcknowledge(b);
      }
      DriveCommand(b, 0x09, {});
      DriveWait(b);
      DriveAcknowledge(b);
    }, 120);
    for (uint32_t i = 0; i < kCount; i++) {
      const uint32_t frame = kFirst + (mode == 0 ? i : i * 2), expected = 0x00020002u | ((frame / 10 * 16 + frame % 10) << 8);
      Check(Result(i) == expected, "decoder %s, filter %s: sector %u is %08X instead of %08X", (mode & 1) ? "on" : "off",
            (mode & 2) ? "on" : "off", i, Result(i), expected);
    }
  }

  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801800u);
    DriveAcknowledge(b);
    DriveCommand(b, 0x0E, {0x04});
    DriveCommand(b, 0x03, {0x02});
    for (uint32_t i = 0; i < 8; i++) {
      DriveWait(b);
      b.Li32(T2, 0u);
      DriveBytes(b, 1, 8);
      DriveAcknowledge(b);
    }
    DriveCommand(b, 0x09, {});
    DriveWait(b);
    DriveAcknowledge(b);
  }, 200);
  bool seen[2] = {};
  for (uint32_t i = 0; i < 8; i++) {
    const uint32_t level = ((Result(i * 2 + 1) & 0xFFu) << 8) | ((Result(i * 2 + 1) >> 8) & 0xFFu), channel = level >> 15;
    seen[channel] = true;
    Check((Result(i * 2) & 0x00FF0000u) == 0x00020000u && (level & 0x7FFFu) == (channel ? 0x2000u : 0x4000u), "report %u of the track: %08X %08X", i,
          Result(i * 2), Result(i * 2 + 1));
  }
  Check(seen[0] || seen[1], "no reports");
  Stop();
}

// What the drive says about itself around a pause, and how fast it goes on after another speed is set.
void DriveStatus() {
  WriteFile(g_dir + "/drive.bin", MakeRaw(MakeDiscData("SLUS_123.45")));
  MustStart(g_dir + "/drive.bin");
  Run(3);
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801800u);
    DriveAcknowledge(b);
    DriveCommand(b, 0x0E, {0x00});
    DriveCommand(b, 0x02, {0x00, 0x02, 0x30});
    DriveCommand(b, 0x15, {});
    DriveCommand(b, 0x09, {});  // in the middle of the seek
    DriveWait(b);
    DriveAcknowledge(b);
    DriveCommand(b, 0x01, {});
    b.Li32(T2, 0u);
    DriveBytes(b, 1, 4);

    // Sectors at the single speed, then at the double one. The timer counts lines.
    DriveCommand(b, 0x02, {0x00, 0x02, 0x00});
    DriveCommand(b, 0x06, {});
    b.Li32(T4, 0xBF801110u);
    b.Li32(T1, 0x100u);
    b.Sw(T1, 4, T4);
    for (uint32_t i = 0; i < 9; i++) {
      if (i == 4) DriveCommand(b, 0x0E, {0x80});
      DriveWait(b);
      b.Lw(T1, 0, T4);
      b.Nop();
      b.Sw(T1, 0, A0);
      b.Addiu(A0, A0, 4);
      DriveAcknowledge(b);
    }
    DriveCommand(b, 0x09, {});
    DriveWait(b);
    DriveAcknowledge(b);
  }, 200);
  Check(((Result(0) >> 24) & 0xEFu) == 0x02, "after a pause in a seek the status is %02X", Result(0) >> 24);
  const uint32_t slow = (Result(4) - Result(3)) & 0xFFFFu, fast = (Result(9) - Result(8)) & 0xFFFFu;
  Check(slow > 190 && slow < 225, "%u lines from one sector to the next at the single speed", slow);
  Check(fast > 90 && fast < 115, "%u lines from one sector to the next at the double speed", fast);

  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801800u);
    DriveAcknowledge(b);
    DriveCommand(b, 0x02, {0x00, 0x02, 0x00});
    DriveCommand(b, 0x06, {});
    DriveWait(b);
    DriveBank(b, 0);
    b.Li32(T1, 0x80u);
    b.Sb(T1, 3, T0);
    b.Lbu(T1, 0, T0);
    b.Nop();
    b.Sw(T1, 0, A0);
    b.Li32(T4, 0xBF8010F0u);
    b.Li32(T1, 0x00008000u);
    b.Sw(T1, 0, T4);
    b.Li32(T4, 0xBF8010B0u);
    b.Li32(T1, 0x00030000u);
    b.Sw(T1, 0, T4);
    b.Li32(T1, 0x00010200u);
    b.Sw(T1, 4, T4);
    b.Li32(T1, 0x11000000u);
    b.Sw(T1, 8, T4);
    b.Nop();
    b.Lbu(T1, 0, T0);
    b.Nop();
    b.Sw(T1, 4, A0);
    b.Lw(T1, 8, T4);
    b.Nop();
    b.Sw(T1, 8, A0);
    b.Addiu(A0, A0, 12);
    DriveAcknowledge(b);
    DriveCommand(b, 0x09, {});
    DriveWait(b);
    DriveAcknowledge(b);
    DriveCommand(b, 0x14, {0});
    b.Li32(T2, 0u);
    DriveBytes(b, 1, 4);
  }, 60);
  Check(((Result(3) >> 8) & 0xFFFFu) == 0x0002u, "the disc ends at %04X", (Result(3) >> 8) & 0xFFFFu);
  Check((Result(0) & 0x40u) != 0, "a sector was asked for and the status is %02X", Result(0));
  Check((Result(1) & 0x40u) == 0, "the DMA took all of the sector and the status is %02X", Result(1));
  Check((Result(2) & 0x01000000u) == 0, "the DMA isn't done: %08X", Result(2));
  Stop();
}

// One block of the image can't be read. The sectors of it don't come as if they were good, and the ones before are right.
void DriveUnreadableSector() {
  const Bytes raw = MakeRaw(MakeDiscData("SLUS_123.45"));
  ChdLayout at;
  Bytes d = MakeChd(raw, kChdStored, &at);
  constexpr uint32_t kBadHunk = 4;
  const size_t bad = at.map - (kDiscSectors / kChdFrames - kBadHunk) * kChdHunk;
  for (size_t i = 0; i < 2000; i++) d[bad + i] ^= 0x5A;
  WriteFile(g_dir + "/bad.chd", d);
  MustStart(g_dir + "/bad.chd");
  Run(3);
  constexpr uint32_t kGood = 2, kFrom = kBadHunk * kChdFrames - kGood;
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801800u);
    DriveAcknowledge(b);
    DriveCommand(b, 0x0E, {0xA0});
    DriveCommand(b, 0x02, {0x00, 0x02, kFrom / 10 * 16 + kFrom % 10});
    DriveCommand(b, 0x06, {});
    for (uint32_t i = 0; i < kGood + 1; i++) {
      DriveWait(b);
      b.Sw(V0, 0, A0);  // which interrupt
      b.Addiu(A0, A0, 4);
      if (i == kGood) {
        b.Li32(T2, 0u);
        DriveBytes(b, 1, 4);
      }
      DriveAcknowledge(b);
    }
    DriveCommand(b, 0x01, {});
    b.Li32(T2, 0u);
    DriveBytes(b, 1, 4);
  }, 120);
  for (uint32_t i = 0; i < kGood; i++) Check(Result(i) == 1, "sector %u gives interrupt %u", i, Result(i));
  Check(Result(kGood) == 5, "the unreadable sector gives interrupt %u", Result(kGood));
  Check(((Result(kGood + 2) >> 24) & 0xEFu) == 0x02, "then the drive says %02X", Result(kGood + 2) >> 24);
  Stop();
}

// A position that the game sets while the drive still seeks another one is for the next command.
void DrivePositionDuringSeek() {
  const Bytes sound(300 * kRaw, 0x11);
  WriteFile(g_dir + "/drive.bin", MakeRaw(MakeDiscData("SLUS_123.45")));
  WriteFile(g_dir + "/drive2.bin", sound);
  WriteFile(g_dir + "/drive.cue", std::string("FILE \"drive.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
                                              "FILE \"drive2.bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n"));
  MustStart(g_dir + "/drive.cue");
  Run(3);
  for (const uint32_t seek : {0x15u, 0x06u}) {  // a seek alone, and one that reads when it is there
    RunCode([seek](BiosBuilder& b) {
      b.Li32(T0, 0xBF801800u);
      DriveAcknowledge(b);
      DriveCommand(b, 0x0E, {0x00});
      DriveCommand(b, 0x02, {0x00, 0x02, 0x05});
      DriveCommand(b, seek, {});
      DriveCommand(b, 0x02, {0x00, 0x02, 0x40});
      DriveWait(b);
      DriveAcknowledge(b);
      DriveCommand(b, 0x06, {});
      DriveWait(b);
      DriveAcknowledge(b);
      DriveCommand(b, 0x10, {});
      b.Li32(T2, 0u);
      DriveBytes(b, 1, 4);
      DriveCommand(b, 0x09, {});
      DriveWait(b);
      DriveAcknowledge(b);
    }, 200);
    Check((Result(0) >> 8) == 0x000240u, "after command %02X it reads at %06X", seek, Result(0) >> 8);
  }

  // Track 2 starts at 00:02:48. It plays from there on, and only the next command goes to the other place.
  RunCode([](BiosBuilder& b) {
    b.Li32(T0, 0xBF801800u);
    DriveAcknowledge(b);
    DriveCommand(b, 0x0E, {0x01});
    DriveCommand(b, 0x02, {0x00, 0x02, 0x60});
    DriveCommand(b, 0x03, {});
    DriveCommand(b, 0x02, {0x00, 0x05, 0x00});
    for (uint32_t i = 0; i < 2; i++) {
      BiosBuilder::Label wait;
      b.Li32(T4, 5000000u);  // 0.44 s, the longer way takes 0.2
      b.Bind(wait);
      b.Addiu(T4, T4, -1);
      b.Bne(T4, ZERO, wait);
      b.Nop();
      DriveCommand(b, 0x11, {});
      b.Li32(T2, 0u);
      DriveBytes(b, 1, 8);
      DriveCommand(b, 0x01, {});
      b.Li32(T2, 0u);
      DriveBytes(b, 1, 4);
      if (i == 0) DriveCommand(b, 0x03, {});
    }
    DriveCommand(b, 0x09, {});
    DriveWait(b);
    DriveAcknowledge(b);
  }, 400);
  Check(((Result(2) >> 24) & 0xE0u) == 0x80, "it doesn't play: %02X", Result(2) >> 24);
  Check(((Result(1) >> 8) & 0xFFu) < 5, "it plays at second %02X", (Result(1) >> 8) & 0xFFu);
  Check(((Result(5) >> 24) & 0xE0u) == 0x80, "then it doesn't play: %02X", Result(5) >> 24);
  Check(((Result(4) >> 8) & 0xFFu) >= 5, "then it plays at second %02X", (Result(4) >> 8) & 0xFFu);
  Stop();
}

// Addresses where the core has nothing, or that are not aligned: nothing next to its own memory may be read or written.
void OddAddresses() {
  for (const char* mode : {"Recompiler", "CachedInterpreter"}) {
    g_options["ecr_CPU_ExecutionMode"] = mode;
    MustStart();
    Run(5);
    RunCode([](BiosBuilder& b) {
      b.Li32(T0, 0xBF801000u);
      b.Li32(T1, 5u);
      for (int32_t reg = 0x24; reg < 0x40; reg += 4) b.Sw(T1, reg, T0);
      b.Lw(T2, 0x28, T0);
      b.Nop();
      b.Sw(T2, 0, A0);
      b.Lw(T2, 0x3C, T0);
      b.Nop();
      b.Sw(T2, 4, A0);
      b.Li32(T1, 0x1234u);
      b.Sw(T1, 8, A0);
    });
    Check(Result(0) == 0xFFFFFFFFu && Result(1) == 0xFFFFFFFFu, "%s: %08X and %08X where no register is", mode, Result(0), Result(1));
    Check(Result(2) == 0x1234u, "%s: the code didn't get to its end", mode);
    // An interpreter ends each of these with an exception, as the console does.
    for (const uint32_t address : {0xBF801D81u, 0xBF801D99u, 0xBF801D9Bu, 0xA01FFFFDu, 0x801FFFFFu, 0xBFC7FFFDu, 0xBFC7FFFFu, 0x9F8003FDu}) {
      for (const bool word : {false, true}) {
        RunCode([&](BiosBuilder& b) {
          b.Li32(T0, address);
          b.Li32(T1, 0u);
          if (word) b.Lw(T2, 0, T0); else b.Lhu(T2, 0, T0);
          b.Nop();
          if (word) b.Sw(T1, 0, T0); else b.Sh(T1, 0, T0);
        });
      }
    }
    Run(10);
    Stop();
  }
}

// The option that keeps a pad analog, also after the console was reset.
void AnalogForcedAfterReset() {
  g_controllers[0] = ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 0);
  g_options["ecr_Controller1_ForceAnalog"] = "true";
  MustStart();
  for (const char* when : {"at the start", "after a reset"}) {
    Run(5);
    const Bytes pad = ReadPad(0);
    Check(pad.size() >= 2 && pad[1] == 0x73, "%s it is %02X", when, pad.size() > 1 ? pad[1] : 0);
    Symbol<void (*)()>("ecr_reset")();
  }
  Stop();
}

// The analog button while the core runs ahead: the states it goes back to have the other mode.
void AnalogWithRunahead() {
  g_controllers[0] = ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 0);
  g_options["ecr_Main_RunaheadFrameCount"] = "2";
  g_options["ecr_Controller_AnalogCombo"] = "3";
  const uint16_t combo = (1u << ECR_DEVICE_ID_JOYPAD_L) | (1u << ECR_DEVICE_ID_JOYPAD_R) | (1u << ECR_DEVICE_ID_JOYPAD_SELECT);
  MustStart();
  Run(5);
  Check(ReadPad(0).size() == 5 && ReadPad(0)[1] == 0x41, "it doesn't start digital");
  g_buttons[0] = combo;
  Run(2);
  g_buttons[0] = 0;
  for (uint32_t i = 0; i < 12; i++) {
    g_buttons[0] ^= 1u << ECR_DEVICE_ID_JOYPAD_UP;
    Run(2);
  }
  g_buttons[0] = 0;
  Run(4);
  const Bytes pad = ReadPad(0);
  Check(pad.size() >= 2 && pad[1] == 0x73, "after the button it is %02X", pad.size() > 1 ? pad[1] : 0);
  Stop();
}

struct Test {
  const char* name;
  void (*run)();
};
constexpr Test kTests[] = {
  {"card_write", CardWrite},
  {"card_answers", CardAnswers},
  {"card_keeps_newer_saves", CardKeepsNewerSaves},
  {"card_pending_write_and_state", CardPendingWriteAndState},
  {"card_survives_other_settings", CardSurvivesOtherSettings},
  {"card_unreadable_is_kept", CardUnreadableIsKept},
  {"card_storage_comes_back", CardStorageComesBack},
  {"card_storage_full", CardStorageFull},
  {"card_with_runahead", CardWithRunahead},
  {"card_saved_while_paused", CardSavedWhilePaused},
  {"card_on_slow_storage", CardOnSlowStorage},
  {"pad_mode_in_state", PadModeInState},
  {"multitap_second_port", MultitapSecondPort},
  {"movie_routines", MovieRoutines},
  {"disc_formats", DiscFormats},
  {"disc_of_several", DiscOfSeveral},
  {"disc_damaged", DiscDamaged},
  {"disc_hash", DiscHash},
  {"chd_damaged_at_random", ChdDamagedAtRandom},
  {"state_of_another_disc", StateOfAnotherDisc},
  {"cheats", Cheats},
  {"disc_patch", DiscPatch},
  {"drive_status", DriveStatus},
  {"drive_unreadable_sector", DriveUnreadableSector},
  {"analog_with_runahead", AnalogWithRunahead},
  {"psf_is_whole", PsfIsWhole},
  {"spu_transfer_stopped", SpuTransferStopped},
  {"jump_to_nothing", JumpToNothing},
  {"execution_modes", ExecutionModes},
  {"state_with_more_memory", StateWithMoreMemory},
  {"spu_byte_writes", SpuByteWrites},
  {"spu_sweeps", SpuSweeps},
  {"spu_envelopes", SpuEnvelopes},
  {"spu_noise", SpuNoise},
  {"spu_mixing_1", [] { SpuMixing(1); }},
  {"spu_mixing_2", [] { SpuMixing(4); }},
  {"spu_mixing_3", [] { SpuMixing(7); }},
  {"spu_thread_1", [] { SpuWithThread(1); }},
  {"spu_thread_2", [] { SpuWithThread(5); }},
  {"spu_thread_3", [] { SpuWithThread(9); }},
  {"spu_capture_halves", SpuCaptureHalves},
  {"spu_transfer_after_sound", SpuTransferAfterSound},
  {"timer_past_its_target", TimerPastItsTarget},
  {"lines_and_clocks", LinesAndClocks},
  {"timers_and_blanks", TimersAndBlanks},
  {"dma_registers", DmaRegisters},
  {"mdec_status", MdecStatus},
  {"pad_ports_without_answer", PadPortsWithoutAnswer},
  {"drive_delivery", DriveDelivery},
  {"drive_position_during_seek", DrivePositionDuringSeek},
  {"odd_addresses", OddAddresses},
  {"analog_forced_after_reset", AnalogForcedAfterReset},
};

}  // namespace

int main(int argc, char** argv) {
  const char* only = nullptr;
  for (int i = 2; i < argc; i++) {
    if (std::strcmp(argv[i], "--test") == 0 && i + 1 < argc) only = argv[++i];
    else if (std::strcmp(argv[i], "--list") == 0) { for (const Test& t : kTests) std::printf("%s\n", t.name); return 0; }
    else argc = 0;
  }
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <libecr_android.so> [--test <name>] [--list]\n", argv[0]);
    return 2;
  }

  int failed = 0, count = 0;
  for (const Test& test : kTests) {
    if (only && std::strcmp(only, test.name) != 0) continue;
    count++;
    char folder[] = "/data/local/tmp/ecr-system-oracle-XXXXXX";
    if (!mkdtemp(folder)) { std::perror("mkdtemp"); return 2; }
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
      g_dir = folder;
      BiosBuilder bios;
      BuildGuest(bios);
      bios.WriteFile(g_dir + "/bios.bin");
      g_options = {
        {"ecr_GPU_Renderer", "Software"}, {"ecr_GPU_UseThread", "false"}, {"ecr_CPU_ExecutionMode", "Recompiler"},
        {"ecr_Main_RunaheadFrameCount", "0"}, {"ecr_Console_Region", "NTSC-U"}, {"ecr_BIOS_PathNTSCU", "bios.bin"},
        {"ecr_BIOS_PathNTSCJ", "bios.bin"}, {"ecr_BIOS_PathPAL", "bios.bin"}, {"ecr_BIOS_PatchFastBoot", "false"},
        {"ecr_MemoryCards_Card1Type", "Shared"}, {"ecr_MemoryCards_Card2Type", "None"},
        {"ecr_Main_ApplyGameSettings", "false"},
        {"ecr_Main_SaveStateCompression", "Uncompressed"}, {"ecr_Audio_FastHook", "false"},
      };
      if (!g_api.Load(argv[1])) _exit(3);
      test.run();
      std::fflush(stdout);
      _exit(g_failures == 0 ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    std::string why;
    if (WIFSIGNALED(status)) why = WTERMSIG(status) == SIGALRM ? " takes too long" : std::string(" ") + strsignal(WTERMSIG(status));
    std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", test.name, why.c_str());
    failed += !ok;
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
  }
  std::printf("System Oracle Summary: %d tests, %d failures\n", count, failed);
  return (failed == 0 && count != 0) ? 0 : 1;
}
