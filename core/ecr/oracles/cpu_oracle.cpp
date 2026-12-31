// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR ECR CPU Accuracy Oracle:
//   Golden reference : Interpreter (and CachedInterpreter_ICache for ICache=true)
//   Targets checked  :
//     - CachedInterpreter
//     - Recompiler_Safe     (Fastmem=Disabled, MemoryExceptions=true)
//     - Recompiler_LUT      (Fastmem=LUT,      MemoryExceptions=false)
//     - Recompiler_MMap     (Fastmem=MMap,     MemoryExceptions=false)
//     - Recompiler_ICache   (Fastmem=MMap,     MemoryExceptions=false, ICache=true)
//     - Recompiler_PGXP_Mem (Fastmem=MMap,     PGXPEnable=true, PGXPCPU=false)
//     - Recompiler_PGXP_CPU (Fastmem=MMap,     PGXPEnable=true, PGXPCPU=true)
//     - Recompiler_*_RW     (same, with FastmemRewrite=true)
//
// Also supports:
//   PGXP modes also have their precise values compared, with the same PGXP mode in the cached interpreter.
//   --bios <path> [--frames N]
//   --game <path> [--game-frames N]
//   --fuzz <seed>:<count>    random programs to run, 1:8 by default
//   --fuzz-kinds <mask>      instruction groups in them: 1 ALU, 2 mult/div, 4 load, 8 store, 0x10 lwl/lwr/swl/swr,
//                            0x20 GTE command, 0x40 mfc2, 0x80 mtc2, 0x100 lwc2/swc2, 0x200 timer read
//   --fuzz-only               run only those
//   --bios-only               skip the synthetic suite, run only --bios / --game
//   --shard <index>/<count>  run only every count-th target (parallel runs)
#include "mips_emitter.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace ecr_oracle;

namespace {

constexpr uint32_t kResultRamOffset = 0x10000u;  // 0x80010000
constexpr uint32_t kMagicBase = 0xCAFE1000u;
constexpr uint32_t kResultWords = 512u;

struct CpuTargetConfig {
  const char* name;
  const char* cpu_mode;
  const char* fastmem_mode;
  bool memory_exceptions;
  bool block_linking;
  bool icache;
  bool pgxp_enable;
  bool pgxp_cpu;
  bool use_icache_golden;
  bool fastmem_rewrite = false;
  bool spu_irq_every_frame = false;
};

struct EnvConfig {
  std::string sys_dir;
  std::string bios_file = "oracle_bios.bin";
  CpuTargetConfig target{};
  std::vector<uint8_t> last_frame;
  unsigned last_w = 0;
  unsigned last_h = 0;
};

EnvConfig* g_env = nullptr;
uint32_t g_fuzz_seed = 1;
uint32_t g_fuzz_count = 8;
uint32_t g_fuzz_kinds = 0x3FFu;

bool EnvironmentCallback(unsigned command, void* data) {
  switch (command) {
    case ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case ECR_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *static_cast<const char**>(data) = g_env->sys_dir.c_str();
      return true;
    case ECR_ENVIRONMENT_GET_VARIABLE: {
      auto* var = static_cast<ecr_variable*>(data);
      const std::string key(var->key ? var->key : "");
      const char* val = nullptr;
      if (key == "ecr_GPU_Renderer") val = "Software";
      else if (key == "ecr_GPU_UseThread") val = "false";
      else if (key == "ecr_CPU_ExecutionMode") val = g_env->target.cpu_mode;
      else if (key == "ecr_CPU_RecompilerBlockLinking") val = g_env->target.block_linking ? "true" : "false";
      else if (key == "ecr_CPU_RecompilerICache") val = g_env->target.icache ? "true" : "false";
      else if (key == "ecr_CPU_RecompilerMemoryExceptions") val = g_env->target.memory_exceptions ? "true" : "false";
      else if (key == "ecr_CPU_FastmemMode") val = g_env->target.fastmem_mode;
      else if (key == "ecr_CPU_FastmemRewrite") val = g_env->target.fastmem_rewrite ? "true" : "false";
      else if (key == "ecr_SPU_IRQEveryFrame") val = g_env->target.spu_irq_every_frame ? "true" : "false";
      else if (key == "ecr_GPU_PGXPEnable") val = g_env->target.pgxp_enable ? "true" : "false";
      else if (key == "ecr_GPU_PGXPKeepWithSoftware") val = "true";  // PGXP is off in the software renderer otherwise
      else if (key == "ecr_GPU_PGXPCPU") val = g_env->target.pgxp_cpu ? "true" : "false";
      else if (key == "ecr_GPU_PGXPCulling") val = "true";
      else if (key == "ecr_GPU_PGXPTextureCorrection") val = "true";
      else if (key == "ecr_GPU_PGXPPreserveProjFP") val = "true";
      else if (key == "ecr_Console_Region") val = "NTSC-U";
      else if (key == "ecr_Console_Enable8MBRAM") val = "false";
      else if (key == "ecr_BIOS_PathNTSCU") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PathNTSCJ") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PathPAL") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PatchFastBoot") val = "false";
      else if (key == "ecr_MemoryCards_Card1Type" || key == "ecr_MemoryCards_Card2Type") val = "None";
      else if (key == "ecr_Main_ApplyGameSettings") val = "false";
      else if (key == "ecr_Main_SaveStateCompression") val = "Uncompressed";
      else if (key == "ecr_CDROM_ReadThread") val = "false";
      else if (key == "ecr_Audio_FastHook") val = "false";
      var->value = val;
      return val != nullptr;
    }
    case ECR_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *static_cast<bool*>(data) = false;
      return true;
    case ECR_ENVIRONMENT_GET_CAN_DUPE:
      *static_cast<bool*>(data) = true;
      return true;
    case ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      *static_cast<int*>(data) = 3;  // VIDEO | AUDIO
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
    case ECR_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
      return true;
    default:
      return false;
  }
}

void VideoCallback(const void* data, unsigned width, unsigned height, size_t pitch) {
  if (!data || data == ECR_HW_FRAME_BUFFER_VALID || width == 0 || height == 0 || !g_env) return;
  g_env->last_w = width;
  g_env->last_h = height;
  const size_t row_bytes = width * 2u;  // RGB565 default in LibecrHostDisplay
  g_env->last_frame.resize(height * row_bytes);
  const auto* src = static_cast<const uint8_t*>(data);
  for (unsigned y = 0; y < height; y++) {
    std::memcpy(g_env->last_frame.data() + y * row_bytes, src + y * pitch, row_bytes);
  }
}

struct CpuCapture {
  std::vector<uint32_t> results;
  uint64_t ram_hash = 0;
  uint64_t kernel_vectors_hash = 0;
  uint64_t frame_hash = 0;
  size_t ram_bytes = 0;
  std::vector<uint8_t> ram;            // 2 MiB at the end of the run
  std::vector<uint64_t> frame_hashes;  // RAM hash after each frame, real content only
  std::vector<uint8_t> pgxp;           // precise values: registers, then one per word of RAM and scratchpad
};

// One precise value of the core's PGXP, as its save states hold it.
struct PreciseValue {
  float x, y, z;
  uint8_t valid_x, valid_y, valid_z, tainted_z;
  uint32_t value;

  bool operator==(const PreciseValue& rhs) const {
    if (valid_x != rhs.valid_x || valid_y != rhs.valid_y || valid_z != rhs.valid_z || tainted_z != rhs.tainted_z) return false;
    if (!valid_x && !valid_y && !valid_z) return true;  // what is left in an invalid value doesn't matter
    return value == rhs.value && (!valid_x || std::memcmp(&x, &rhs.x, 4) == 0) &&
           (!valid_y || std::memcmp(&y, &rhs.y, 4) == 0) && (!valid_z || std::memcmp(&z, &rhs.z, 4) == 0);
  }
};
static_assert(sizeof(PreciseValue) == 20);
constexpr size_t kPreciseRegisters = 34 + 32 + 32 + 32;
constexpr size_t kPreciseValues = kPreciseRegisters + (2u * 1024u * 1024u + 1024u) / 4u;

// Takes the precise values out of a save state. They follow the bus, which starts with the size of the RAM, 15 access
// times and the RAM itself.
bool ReadPreciseValues(EcrApi& api, const std::vector<uint8_t>& ram, std::vector<uint8_t>* out) {
  const auto serialize_size = reinterpret_cast<size_t (*)()>(dlsym(api.handle, "ecr_serialize_size"));
  const auto serialize = reinterpret_cast<bool (*)(void*, size_t)>(dlsym(api.handle, "ecr_serialize"));
  if (!serialize_size || !serialize) return false;
  std::vector<uint8_t> state(serialize_size());
  if (!serialize(state.data(), state.size())) return false;
  static const char kMarker[] = "\x03\0\0\0Bus";
  const auto* bus = static_cast<const uint8_t*>(memmem(state.data(), state.size(), kMarker, 7));
  if (!bus) return false;
  size_t pos = static_cast<size_t>(bus - state.data()) + 7 + 4 + 15 * 4;
  if (pos + ram.size() > state.size() || std::memcmp(&state[pos], ram.data(), ram.size()) != 0) return false;
  pos += ram.size() + 512u * 1024u + 9 * 4 + 4;
  uint32_t text_length;
  if (pos + 4 > state.size()) return false;
  std::memcpy(&text_length, &state[pos], 4);
  pos += 4 + static_cast<size_t>(text_length);
  if (pos + 1 + kPreciseValues * sizeof(PreciseValue) > state.size() || state[pos] != 1) return false;
  out->assign(state.begin() + static_cast<ptrdiff_t>(pos + 1),
              state.begin() + static_cast<ptrdiff_t>(pos + 1 + kPreciseValues * sizeof(PreciseValue)));
  return true;
}

// Returns the number of precise values that differ; valid is how many the reference has.
size_t ComparePreciseValues(const CpuCapture& ref, const CpuCapture& cand, size_t* valid, std::string* text) {
  if (ref.pgxp.empty() || ref.pgxp.size() != cand.pgxp.size()) {
    *text = " no data";
    return 1;
  }
  size_t count = 0;
  *valid = 0;
  // Starts at 1: the core sets the value of r0 anew before each use, so what is in it here says nothing.
  for (size_t i = 1; i < kPreciseValues; i++) {
    PreciseValue a, b;
    std::memcpy(&a, &ref.pgxp[i * sizeof(a)], sizeof(a));
    std::memcpy(&b, &cand.pgxp[i * sizeof(b)], sizeof(b));
    if (a.valid_x || a.valid_y || a.valid_z) ++*valid;
    if (a == b || count++ >= 4) continue;
    char line[160];
    const bool reg = i < kPreciseRegisters;
    std::snprintf(line, sizeof(line), " %s%zX:%d%d%d%d,%g,%g,%g,%08X/%d%d%d%d,%g,%g,%g,%08X", reg ? "r" : "",
                  reg ? i : (i - kPreciseRegisters) * 4, a.valid_x, a.valid_y, a.valid_z, a.tainted_z, a.x, a.y, a.z, a.value,
                  b.valid_x, b.valid_y, b.valid_z, b.tainted_z, b.x, b.y, b.z, b.value);
    *text += line;
  }
  return count;
}

// Where a lockstep run left the reference: the first frame whose RAM differs, and the words that differ at the end.
void PrintDivergence(const CpuCapture& ref, const CpuCapture& cand) {
  size_t frame = 0;
  while (frame < ref.frame_hashes.size() && ref.frame_hashes[frame] == cand.frame_hashes[frame]) frame++;
  size_t count = 0;
  std::string words;
  for (size_t i = 0; i + 4 <= ref.ram.size() && i + 4 <= cand.ram.size(); i += 4) {
    if (std::memcmp(&ref.ram[i], &cand.ram[i], 4) == 0) continue;
    if (count++ < 6) {
      uint32_t a, b;
      std::memcpy(&a, &ref.ram[i], 4);
      std::memcpy(&b, &cand.ram[i], 4);
      char text[64];
      std::snprintf(text, sizeof(text), " %06zX:%08X/%08X", i, a, b);
      words += text;
    }
  }
  std::printf("     first different frame %zu, %zu words differ at the end:%s\n", frame, count, words.c_str());
}

// Emit an exception handler at 0xBFC00180 (SR.BEV=1 reset default) that records:
//   [S7] = CAUSE (masked to clear debug-only BT), [S7+4] = EPC, [S7+8] = BADVADDR, [S7+12] = SR,
// increments S7 by 16, and advances EPC past the faulting instruction (+8 if BD=1, +4 otherwise).
// Note: if ExCode == 11 (CpU, COP2 disabled), enables COP2 in SR so subsequent instructions run.
// Also if software interrupt (ExCode == 0), clears CAUSE.IP0/IP1 via MTC0 to avoid re-entry loop.
void EmitExceptionRecorderAt180(BiosBuilder& b) {
  b.Seek(0x180u);
  b.Mfc0(K0, 13u);  // CAUSE
  b.Mfc0(K1, 14u);  // EPC
  b.Li32(AT, 0xBFFFFFFFu);
  b.And(K0, K0, AT);
  b.Sw(K0, 0, S7);
  b.Sw(K1, 4, S7);
  b.Mfc0(AT, 8u);   // BADVADDR
  b.Mfc0(V1, 12u);  // SR
  b.Sw(AT, 8, S7);
  b.Sw(V1, 12, S7);
  b.Addiu(S7, S7, 16);

  // Extract ExCode = (CAUSE >> 2) & 0x1F
  b.Srl(AT, K0, 2);
  b.Andi(AT, AT, 0x1Fu);

  // If ExCode == 0 (Int), clear CAUSE software interrupts (IP0..IP1) and do NOT skip EPC!
  BiosBuilder::Label not_int;
  b.Bne(AT, ZERO, not_int);
  b.Nop();
  b.Mtc0(ZERO, 13u);
  b.Nop();
  b.Jr(K1);
  b.Rfe();

  b.Bind(not_int);
  // If ExCode == 11 (CpU), set SR bit 30 (CU2) before RFE so test can proceed cleanly
  BiosBuilder::Label not_cpu;
  b.Addiu(T9, ZERO, 11);
  b.Bne(AT, T9, not_cpu);
  b.Nop();
  b.Li32(T9, 0x40000000u);
  b.Or(V1, V1, T9);
  b.Mtc0(V1, 12u);
  b.Nop();

  b.Bind(not_cpu);
  // Skip +8 if CAUSE.BD (bit 31 < 0), else +4
  b.Bgez(K0, 2);
  b.Nop();
  b.Addiu(K1, K1, 4);
  b.Addiu(K1, K1, 4);
  b.Jr(K1);
  b.Rfe();
}

void EmitCommonPrologue(BiosBuilder& b, bool enable_cop2 = true) {
  EmitExceptionRecorderAt180(b);
  b.Seek(0x0u);
  b.J(0xBFC00400u);
  b.Nop();
  b.Seek(0x400u);
  b.Li32(S6, 0x80010000u);  // S6 = result base pointer
  b.Li32(S7, 0x80010200u);  // S7 = exception log base pointer
  b.Li32(SP, 0x801FFF00u);
  b.Li32(T0, enable_cop2 ? 0x40400000u : 0x00400000u);  // BEV=1 (+ CU2)
  b.Mtc0(T0, 12u);
  b.Nop();
}

void EmitDoneMagic(BiosBuilder& b, uint32_t magic) {
  b.Li32(T0, magic);
  b.Sw(T0, 0, S6);
  b.HaltLoop();
}

struct SyntheticTest {
  const char* name;
  uint32_t frames;
  uint32_t magic;
  bool requires_mem_exceptions;
  bool compare_codecache_only;
  std::function<void(BiosBuilder&)> build;
};

// Random straight-line code and short branches: ALU, multiply/divide, loads and stores of every size, and GTE, run from
// RAM in a loop that moves the pointers between RAM, its mirrors, the scratchpad, the BIOS and I/O registers, so every
// access meets every kind of memory. The system-clock timer is logged after each block, which makes a difference of a
// single cycle visible. The log is at kFuzzLog, one word per block: timer in the low half, block number in the high half.
constexpr uint32_t kFuzzLog = 0x80100000u;

// Interrupt handler for the fuzz programs, copied to 0x80000080. It waits for the GTE at once and logs the clock, and
// steps over a GTE command at EPC, which has already been run by then. Uses only registers the programs don't. The log
// is at kFuzzIrqLog, two words per interrupt: the clock, and 0 if there was a GTE command at EPC.
constexpr uint32_t kFuzzHandlerWords = 32;
constexpr uint32_t kFuzzIrqLog = 0x80140000u;

void EmitFuzzInterruptHandler(BiosBuilder& b) {
  b.Mfc2(FP, 24);
  b.Lhu(RA, 0, S0);
  b.Mfc0(GP, 14u);
  b.Sw(RA, 0, S7);
  b.Lw(RA, 0, GP);
  b.Nop();
  b.Srl(RA, RA, 25);
  b.Addiu(RA, RA, -0x25);
  BiosBuilder::Label not_gte;
  b.Bne(RA, ZERO, not_gte);
  b.Nop();
  b.Addiu(GP, GP, 4);
  b.Bind(not_gte);
  b.Sw(RA, 4, S7);
  b.Addiu(S7, S7, 8);
  b.Lui(RA, 0x1F80u);
  b.Addiu(FP, ZERO, -0x21);
  b.Sw(FP, 0x1070, RA);  // acknowledge timer 1
  b.Lw(FP, 0x1070, RA);
  b.Nop();
  b.Jr(GP);
  b.Rfe();
}

void BuildFuzzProgram(BiosBuilder& b, uint32_t seed, uint32_t magic, bool interrupts) {
  uint64_t state = seed * 0x9E3779B97F4A7C15ULL + 0x1234567ULL;
  const auto rnd = [&state](uint32_t n) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<uint32_t>((state >> 20) % n);
  };
  static const uint32_t kPool[] = {V0, V1, T0, T1, T2, T3, T4, T5, T6, T7, T8, T9};
  static const uint32_t kReadWrite[] = {S1, S2, S3, S4};
  static const uint32_t kReadOnly[] = {A0, A1, A2, A3};
  static const uint32_t kGte[] = {0x0180001u, 0x1400006u, 0x0C, 0x0780010u, 0x0980011u, 0x0480012u, 0x0E80413u,
                                  0x0F80416u, 0x108041Bu, 0x0A00428u, 0x158002Du, 0x168002Eu, 0x0280030u, 0x190003Du};
  const auto any = [&] { return rnd(16) == 0 ? static_cast<uint32_t>(ZERO) : kPool[rnd(12)]; };

  EmitCommonPrologue(b);

  // Copy the program to RAM; fetching from the BIOS is timed per block there and per instruction in the interpreter.
  constexpr uint32_t kCodeRom = 0xBFC02000u, kCodeRam = 0x80050000u, kCodeWords = 0x800u;
  b.Li32(T0, kCodeRom);
  b.Li32(T1, kCodeRam);
  b.Li32(T2, kCodeWords);
  BiosBuilder::Label copy;
  b.Bind(copy);
  b.Lw(T3, 0, T0);
  b.Addiu(T0, T0, 4);
  b.Sw(T3, 0, T1);
  b.Addiu(T2, T2, -1);
  b.Bne(T2, ZERO, copy);
  b.Addiu(T1, T1, 4);
  // Data for both sets of pointers.
  b.Li32(T0, 0x80030000u);
  b.Li32(T1, 0x1F800000u);
  b.Li32(T2, 0x2C1B3C6Du + seed);
  b.Li32(T3, 0x1000u);
  BiosBuilder::Label data;
  b.Bind(data);
  b.Sll(T4, T2, 7);
  b.Srl(T5, T2, 9);
  b.Xor(T2, T4, T5);
  b.Addu(T2, T2, T3);
  b.Sw(T2, 0, T0);
  b.Andi(T5, T0, 0x3FCu);
  b.Addu(T5, T5, T1);
  b.Sw(T2, 0, T5);
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, data);
  b.Addiu(T0, T0, 4);
  for (uint32_t r = 0; r < 32u; r++) {
    b.Li32(T0, r * 0x01230457u + seed * 0x101u);
    b.Mtc2(T0, r);
    b.Li32(T0, (r < 27u) ? (0x0FFF0000u >> (r % 5u)) ^ (r * 0x00110013u) : 0x120u);
    b.Ctc2(T0, r);
  }
  for (uint32_t r : kPool) b.Li32(r, rnd(0xFFFFFFFFu));
  static const uint32_t kReadWriteAddr[] = {0x80030000u, 0x1F800000u, 0xA0031000u, 0x00232000u};
  static const uint32_t kReadOnlyAddr[] = {0x80033000u, 0x1F800100u, 0xBFC01000u, 0x1F801C00u};
  for (int i = 0; i < 4; i++) {
    b.Li32(kReadWrite[i], kReadWriteAddr[i]);
    b.Li32(kReadOnly[i], kReadOnlyAddr[i]);
  }
  if (interrupts) {
    b.Li32(T0, 0xBFC01800u);
    b.Li32(T1, 0x80000080u);
    for (uint32_t i = 0; i < kFuzzHandlerWords; i++) {
      b.Lw(T3, static_cast<int32_t>(i * 4u), T0);
      b.Nop();
      b.Sw(T3, static_cast<int32_t>(i * 4u), T1);
    }
    b.Li32(S7, kFuzzIrqLog);
    b.Li32(T0, 0x1F801110u);  // timer 1: system clock, interrupt and restart at the target
    b.Li32(T1, 151u + (seed * 37u) % 500u);
    b.Sw(T1, 8, T0);
    b.Li32(T1, 0x58u);
    b.Sw(T1, 4, T0);
    b.Li32(T0, 0x1F801070u);
    b.Sw(ZERO, 0, T0);
    b.Li32(T1, 0x20u);
    b.Sw(T1, 4, T0);
  }
  b.Li32(S0, 0x1F801120u);  // timer 2, system clock
  b.Sw(ZERO, 4, S0);
  b.Li32(S5, 48u);
  b.Li32(K1, kFuzzLog);
  if (interrupts) {
    b.Li32(AT, 0x40000401u);  // CU2, IM2, IEc; BEV off
    b.Mtc0(AT, 12u);
  }
  b.Li32(AT, kCodeRam);
  b.Jr(AT);
  b.Nop();

  if (interrupts) {
    b.Seek(0x1800u);
    EmitFuzzInterruptHandler(b);
  }
  b.Seek(kCodeRom - 0xBFC00000u);
  constexpr uint32_t kBlocks = 40;
  for (uint32_t block = 0; block < kBlocks; block++) {
    const uint32_t length = 2 + rnd(14);
    for (uint32_t i = 0; i < length; i++) {
      uint32_t kind = rnd(100);
      static const uint32_t kKindEnd[] = {34, 40, 60, 71, 75, 84, 89, 92, 97, 100};
      uint32_t group = 0;
      while (kind >= kKindEnd[group]) group++;
      if (!(g_fuzz_kinds & (1u << group))) kind = 0;
      const uint32_t rd = any(), rs = any(), rt = any();
      if (kind < 34) {
        switch (rnd(16)) {
          case 0: b.Addu(rd, rs, rt); break;
          case 1: b.Subu(rd, rs, rt); break;
          case 2: b.And(rd, rs, rt); break;
          case 3: b.Or(rd, rs, rt); break;
          case 4: b.Xor(rd, rs, rt); break;
          case 5: b.Nor(rd, rs, rt); break;
          case 6: b.Slt(rd, rs, rt); break;
          case 7: b.Sltu(rd, rs, rt); break;
          case 8: b.Sll(rd, rt, rnd(32)); break;
          case 9: b.Srl(rd, rt, rnd(32)); break;
          case 10: b.Sra(rd, rt, rnd(32)); break;
          case 11: b.Sllv(rd, rt, rs); break;
          case 12: b.Srav(rd, rt, rs); break;
          case 13: b.Addiu(rd, rs, static_cast<int32_t>(rnd(0x10000)) - 0x8000); break;
          case 14: b.Andi(rd, rs, rnd(0x10000)); break;
          default:
            // Plain copies, and the operands that turn other instructions into one.
            switch (rnd(4)) {
              case 0: b.Lui(rd, rnd(0x10000)); break;
              case 1: b.Addu(rd, rs, ZERO); break;
              case 2: b.Addiu(rd, ZERO, 0); break;
              default: b.Addiu(rd, ZERO, -1); break;
            }
            break;
        }
      } else if (kind < 40) {
        switch (rnd(4)) {
          case 0: b.Mult(rs, rt); break;
          case 1: b.Multu(rs, rt); break;
          case 2: b.Div(rs, rt); break;
          default: b.Divu(rs, rt); break;
        }
        if (rnd(2)) b.Mflo(rd); else b.Mfhi(rd);
      } else if (kind < 60 && rnd(8) == 0) {
        // A constant address in the BIOS, whose timing changes from one pass to the next.
        b.Lui(rd, 0xBFC0u);
        if (rnd(2)) b.Lw(rd, 0x1000 + static_cast<int32_t>(rnd(256) * 4u), rd);
        else b.Lbu(rd, 0x1000 + static_cast<int32_t>(rnd(1024)), rd);
      } else if (kind < 60) {
        const uint32_t base = rnd(3) ? kReadWrite[rnd(4)] : kReadOnly[rnd(4)];
        const int32_t offset = static_cast<int32_t>(rnd(64) * 4u);
        switch (rnd(5)) {
          case 0: b.Lb(rd, offset + static_cast<int32_t>(rnd(4)), base); break;
          case 1: b.Lbu(rd, offset + static_cast<int32_t>(rnd(4)), base); break;
          case 2: b.Lh(rd, offset + static_cast<int32_t>(rnd(2) * 2u), base); break;
          case 3: b.Lhu(rd, offset + static_cast<int32_t>(rnd(2) * 2u), base); break;
          default: b.Lw(rd, offset, base); break;
        }
      } else if (kind < 71) {
        const uint32_t base = kReadWrite[rnd(4)];
        const int32_t offset = static_cast<int32_t>(rnd(64) * 4u);
        switch (rnd(4)) {
          case 0: b.Sb(rt, offset + static_cast<int32_t>(rnd(4)), base); break;
          case 1: b.Sh(rt, offset + static_cast<int32_t>(rnd(2) * 2u), base); break;
          default: b.Sw(rt, offset, base); break;
        }
      } else if (kind < 75) {
        const uint32_t base = kReadWrite[rnd(4)];
        const int32_t offset = static_cast<int32_t>(rnd(248));
        switch (rnd(4)) {
          case 0: b.Lwl(rd, offset, base); break;
          case 1: b.Lwr(rd, offset, base); break;
          case 2: b.Swl(rt, offset, base); break;
          default: b.Swr(rt, offset, base); break;
        }
      } else if (kind < 84) {
        b.GteCmd(kGte[rnd(14)]);
      } else if (kind < 89) {
        if (rnd(4)) b.Mfc2(rd, rnd(28)); else b.Cfc2(rd, rnd(32));
      } else if (kind < 92) {
        b.Mtc2(rt, rnd(12));
      } else if (kind < 97) {
        const uint32_t base = kReadWrite[rnd(4)];
        if (rnd(2)) b.Lwc2(rnd(12), static_cast<int32_t>(rnd(64) * 4u), base);
        else b.Swc2(rnd(28), static_cast<int32_t>(rnd(64) * 4u), base);
      } else {
        b.Lhu(rd, 0, S0);
      }
    }
    // End the block with a short forward branch or none, a random instruction in the delay slot.
    const uint32_t branch = rnd(6);
    BiosBuilder::Label over;
    if (branch < 5) {
      const uint32_t rs = any(), rt = any();
      switch (branch) {
        case 0: b.Beq(rs, rt, over); break;
        case 1: b.Bne(rs, rt, over); break;
        case 2: b.Bltz(rs, over); break;
        case 3: b.Bgtz(rs, over); break;
        default: b.Blez(rs, over); break;
      }
      if (rnd(2)) b.Addu(any(), any(), any());
      else b.Lw(any(), static_cast<int32_t>(rnd(64) * 4u), kReadWrite[rnd(4)]);
      const uint32_t skipped = 1 + rnd(3);
      for (uint32_t i = 0; i < skipped; i++) b.Xor(any(), any(), any());
      b.Bind(over);
      // Interrupts are taken where a block starts, so some of them have to start with a GTE command.
      if (rnd(2)) b.GteCmd(kGte[rnd(14)]);
    }
    b.Lhu(AT, 0, S0);
    b.Lui(K0, block);
    b.Or(AT, AT, K0);
    b.Sw(AT, 0, K1);
    b.Addiu(K1, K1, 4);
  }
  for (const uint32_t* set : {kReadWrite, kReadOnly}) {
    b.Addu(AT, set[0], ZERO);
    for (int i = 0; i < 3; i++) b.Addu(set[i], set[i + 1], ZERO);
    b.Addu(set[3], AT, ZERO);
  }
  b.Andi(AT, S5, 0x30u);  // read delay of the BIOS region, a new one every 16 passes
  b.Lui(K0, 0x0013u);
  b.Ori(K0, K0, 0x240Fu);
  b.Or(AT, AT, K0);
  b.Lui(K0, 0x1F80u);
  b.Sw(AT, 0x1010, K0);
  b.Addiu(S5, S5, -1);
  b.Beq(S5, ZERO, 3);
  b.Nop();
  b.J(kCodeRam);
  b.Nop();
  if (interrupts) {
    b.Li32(AT, 0x40400000u);
    b.Mtc0(AT, 12u);
    b.Nop();
  }
  for (int i = 0; i < 12; i++) b.Sw(kPool[i], 4 + i * 4, S6);
  EmitDoneMagic(b, magic);
}

// Eight voices play random blocks in loops, while the RAM interrupt moves around between them and the capture buffers.
// At random times the program changes what a prediction of the interrupt depends on. The reference looks for the
// interrupt after every frame of the SPU, and the log has the time of each.
void BuildSpuIrqProgram(BiosBuilder& b, uint32_t magic, uint32_t seed) {
  constexpr uint32_t kHandlerRom = 0xBFC01800u, kHandlerWords = 56u;
  // In units of 8 bytes, over two of the pages that the prediction keeps track of.
  constexpr uint32_t kFirstBlock = 0x2C0u, kBlocksSize = 0x80u;
  constexpr int32_t kKeyOn = 0x188, kKeyOff = 0x18C, kPitchModulation = 0x190, kReverbOn = 0x198, kEndx = 0x19C,
                    kReverbBase = 0x1A2, kIrqAddress = 0x1A4, kTransferAddress = 0x1A6, kFifo = 0x1A8, kControl = 0x1AA, kStatus = 0x1AE,
                    kReverbRegisters = 0x1C0;
  // Each makes the prediction look again so often that nothing wrong with the rest of it would show.
  const bool pitch_modulation = seed == 0 || seed == 3, reverb = seed == 0 || seed == 2;
  const bool voices_in_capture = seed == 0;
  EmitCommonPrologue(b);
  b.Li32(T0, kHandlerRom);
  b.Li32(T1, 0x80000080u);
  b.Li32(T2, kHandlerWords);
  BiosBuilder::Label copy;
  b.Bind(copy);
  b.Lw(T3, 0, T0);
  b.Addiu(T0, T0, 4);
  b.Sw(T3, 0, T1);
  b.Addiu(T2, T2, -1);
  b.Bne(T2, ZERO, copy);
  b.Addiu(T1, T1, 4);

  b.Li32(S7, kFuzzIrqLog);
  b.Li32(S5, kFuzzLog);
  b.Li32(S0, 0x1F801C00u);
  b.Li32(S1, 0x1F801120u);  // timer 2, system clock
  b.Sw(ZERO, 4, S1);
  b.Li32(S3, seed * 0x9E3779B1u + 1u);
  b.Li32(K1, seed * 0x85EBCA6Bu + 1u);  // random numbers of the handler
  b.Li32(S2, 0xC040u);                  // on, not muted, with the interrupt
  b.Li32(S4, 1103515245u);

  const auto random = [&b](uint32_t to, uint32_t mask) {
    b.Multu(S3, S4);
    b.Mflo(S3);
    b.Addiu(S3, S3, 12345);
    b.Srl(to, S3, 12);
    b.Andi(to, to, mask);
  };
  const auto write_blocks = [&](uint32_t halfwords, bool end = false) {  // to T5
    b.Sh(S2, kControl, S0);
    b.Sh(T5, kTransferAddress, S0);
    if (end) {
      b.Li32(T0, 0x0300u);
      b.Sh(T0, kFifo, S0);
      halfwords = 0;
    }
    for (uint32_t i = 0; i < halfwords; i++) {
      random(T0, 0xFFFFu);
      if ((i % 4u) == 0) {  // can be the flags, where loops should be few
        b.Srl(T1, S3, 3);
        b.And(T0, T0, T1);
        b.Srl(T1, S3, 7);
        b.And(T0, T0, T1);
      }
      b.Sh(T0, kFifo, S0);
    }
    b.Ori(T0, S2, 0x10u);
    b.Sh(T0, kControl, S0);
    BiosBuilder::Label busy;
    b.Bind(busy);
    b.Lhu(T0, kStatus, S0);
    b.Nop();
    b.Andi(T0, T0, 0x400u);
    b.Bne(T0, ZERO, busy);
    b.Nop();  // the transfer stays on, as this register would start the prediction again
  };

  b.Sh(ZERO, kControl, S0);
  b.Li32(T5, kFirstBlock);
  BiosBuilder::Label fill;
  b.Bind(fill);
  write_blocks(16);
  b.Addiu(T5, T5, 4);
  b.Slti(T0, T5, static_cast<int32_t>(kFirstBlock + kBlocksSize));
  b.Bne(T0, ZERO, fill);
  b.Nop();
  // Sends back the voices that get out of there.
  const auto write_end = [&] { b.Li32(T5, kFirstBlock + kBlocksSize + 4u); write_blocks(1, true); };
  write_end();

  b.Sh(ZERO, kControl, S0);  // one has come already
  b.Li32(T0, 0x1F801070u);
  b.Sw(ZERO, 0, T0);
  b.Sh(S2, kControl, S0);
  b.Li32(T1, 0x200u);
  b.Sw(T1, 4, T0);
  b.Li32(T0, 0x40000401u);  // CU2, IM2, IEc; BEV off
  b.Mtc0(T0, 12u);

  if (reverb) {  // all voices in it, with its reads and writes close to each other
    b.Li32(T0, 0xFFu);
    b.Sh(T0, kReverbOn, S0);
    for (int32_t i = 0; i < 32; i++) {
      random(T0, (i >= 10 && i < 30) ? 0xFu : 0x7FFFu);
      b.Sh(T0, kReverbRegisters + i * 2, S0);
    }
  }

  b.Li32(S6, 5000u);
  BiosBuilder::Label round;
  b.Bind(round);
  random(T7, 7u);  // a voice
  b.Sll(T6, T7, 4);
  b.Addu(T6, T6, S0);
  random(T4, 0xFFFFu);
  random(T8, 15u);  // what to do
  const auto action = [&b](uint32_t number, const std::function<void()>& body) {
    BiosBuilder::Label skip;
    b.Addiu(T9, T8, -static_cast<int32_t>(number));
    b.Bne(T9, ZERO, skip);
    b.Nop();
    body();
    b.Bind(skip);
  };
  for (const uint32_t number : {0u, 1u}) action(number, [&] { b.Andi(T4, T4, 0x1FFFu); b.Ori(T4, T4, 0x2000u); b.Sh(T4, 0x04, T6); });
  action(2u, [&] { b.Sh(T4, 0x04, T6); });
  action(3u, [&] { b.Sh(ZERO, 0x04, T6); });
  for (const uint32_t number : {4u, 5u}) action(number, [&] {
    b.Andi(T4, T4, kBlocksSize - 1u);
    b.Addiu(T4, T4, static_cast<int32_t>(kFirstBlock));
    b.Sh(T4, 0x0E, T6);
  });
  for (const uint32_t number : {6u, 7u, 8u}) action(number, [&] {
    if (number == 8u && voices_in_capture) {  // may start in the capture buffers
      b.Andi(T4, T4, 0x2FFu);
    } else {
      b.Andi(T4, T4, kBlocksSize - 1u);
      b.Addiu(T4, T4, static_cast<int32_t>(kFirstBlock));
    }
    b.Sh(T4, 0x06, T6);
    b.Addiu(T0, ZERO, 1);
    b.Sllv(T0, T0, T7);
    b.Sh(T0, kKeyOn, S0);
  });
  if (pitch_modulation) action(9u, [&] { b.Andi(T4, T4, 0xAAu); b.Sh(T4, kPitchModulation, S0); });
  action(12u, write_end);
  for (const uint32_t number : {10u, 11u}) action(number, [&] {
    b.Andi(T5, T4, kBlocksSize - 1u);
    b.Addiu(T5, T5, static_cast<int32_t>(kFirstBlock));
    write_blocks(12);
  });
  action(13u, [&] { b.Addiu(T0, ZERO, 1); b.Sllv(T0, T0, T7); b.Sh(T0, kKeyOff, S0); });
  const auto move_reverb = [&] {  // the work area of the reverb over the last blocks
    b.Li32(T0, kFirstBlock + 0x60u);
    b.Sh(T0, kReverbBase, S0);
    b.Andi(T4, T4, 0x80u);
    b.Li32(S2, 0xC040u);
    b.Or(S2, S2, T4);
    b.Sh(S2, kControl, S0);
  };
  if (reverb) action(14u, move_reverb);
  if (reverb && !pitch_modulation) action(9u, move_reverb);
  action(15u, [&] {
    b.Andi(T4, T4, kBlocksSize - 1u);
    b.Addiu(T4, T4, static_cast<int32_t>(kFirstBlock));
    b.Sh(T4, kIrqAddress, S0);
  });
  b.Lhu(T0, 0, S1);
  b.Lhu(T1, 0x0E, T6);
  b.Lhu(T2, kEndx, S0);
  b.Lhu(T3, kStatus, S0);
  b.Sh(T0, 0, S5);
  b.Sh(T1, 2, S5);
  b.Sh(T2, 4, S5);
  b.Sh(T3, 6, S5);
  b.Addiu(S5, S5, 8);
  random(T0, 0x0FFFu);
  // What changes the blocks gets the time to matter before the next write to a register.
  for (const uint32_t number : {8u, 10u, 11u, 14u}) action(number, [&] { b.Addiu(T0, T0, 0x2000); });
  BiosBuilder::Label delay;
  b.Bind(delay);
  b.Addiu(T0, T0, -1);
  b.Bgtz(T0, delay);
  b.Nop();
  b.Addiu(S6, S6, -1);
  b.Bne(S6, ZERO, round);
  b.Nop();

  b.Li32(T0, 0x40400000u);
  b.Mtc0(T0, 12u);
  b.Nop();
  b.Sh(ZERO, kControl, S0);
  b.Li32(S6, 0x80010000u);
  b.Sw(S5, 4, S6);
  b.Sw(S7, 8, S6);
  EmitDoneMagic(b, magic);

  b.Seek(kHandlerRom - 0xBFC00000u);
  b.Lhu(GP, 0, S1);
  b.Lhu(FP, kStatus, S0);
  b.Lhu(RA, kIrqAddress, S0);
  b.Sh(GP, 0, S7);
  b.Sh(FP, 2, S7);
  b.Sh(RA, 4, S7);
  b.Addiu(S7, S7, 8);
  b.Sll(GP, K1, 13);
  b.Xor(K1, K1, GP);
  b.Srl(GP, K1, 17);
  b.Xor(K1, K1, GP);
  b.Sll(GP, K1, 5);
  b.Xor(K1, K1, GP);
  b.Andi(FP, K1, 0x700u);  // in the blocks, or in the capture buffers once in eight times
  b.Sltiu(FP, FP, 1);
  b.Sll(FP, FP, 9);
  b.Andi(GP, K1, kBlocksSize - 1u);
  b.Subu(FP, GP, FP);
  b.Addiu(FP, FP, static_cast<int32_t>(kFirstBlock));
  b.Sh(FP, kIrqAddress, S0);
  b.Lhu(GP, kControl, S0);
  b.Nop();
  b.Andi(FP, GP, 0xFFBFu);
  b.Sh(FP, kControl, S0);  // acknowledge the interrupt
  b.Lui(RA, 0x1F80u);
  b.Addiu(FP, ZERO, -0x201);
  b.Sw(FP, 0x1070, RA);
  b.Sh(GP, kControl, S0);  // the next one may come at once, so only now
  b.Lw(FP, 0x1070, RA);
  b.Mfc0(GP, 14u);
  b.Nop();
  b.Jr(GP);
  b.Rfe();
}

// Loops that wait for an interrupt handler to change something, in the shapes compilers produce, and loops that only look
// like it. The recompiler skips the passes of the former, which must not move the clock by a single cycle: it is logged
// after every wait and in every interrupt, next to EPC and two registers of the loop.
void BuildIdleLoopProgram(BiosBuilder& b, uint32_t magic) {
  constexpr uint32_t kCodeRom = 0xBFC02000u, kCodeRam = 0x80050000u, kCodeWords = 0x300u;
  constexpr uint32_t kHandlerRom = 0xBFC01800u, kHandlerWords = 40u, kCounter = 0x400u;
  EmitCommonPrologue(b);
  const auto copy_code = [&b](uint32_t from, uint32_t to, uint32_t words) {
    b.Li32(T0, from);
    b.Li32(T1, to);
    b.Li32(T2, words);
    BiosBuilder::Label copy;
    b.Bind(copy);
    b.Lw(T3, 0, T0);
    b.Addiu(T0, T0, 4);
    b.Sw(T3, 0, T1);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, copy);
    b.Addiu(T1, T1, 4);
  };
  copy_code(kCodeRom, kCodeRam, kCodeWords);
  copy_code(kHandlerRom, 0x80000080u, kHandlerWords);
  b.Li32(S7, kFuzzIrqLog);
  b.Li32(S5, kFuzzLog);
  b.Li32(S0, 0x1F801120u);  // timer 2, system clock
  b.Sw(ZERO, 4, S0);
  b.Li32(S1, 0x80000000u + kCounter);
  b.Li32(S3, 0x1F800000u);
  b.Sw(ZERO, 0, S1);
  b.Sw(ZERO, 0, S3);
  b.Addu(K1, ZERO, ZERO);
  b.Li32(T0, 0x1F801110u);  // timer 1: system clock, interrupt and restart at the target
  b.Li32(T1, 1201u);
  b.Sw(T1, 8, T0);
  b.Li32(T1, 0x58u);
  b.Sw(T1, 4, T0);
  b.Li32(T0, 0x1F801070u);
  b.Sw(ZERO, 0, T0);
  b.Li32(T1, 0x20u);
  b.Sw(T1, 4, T0);
  b.Li32(S4, 30u);
  b.Li32(AT, 0x40000401u);  // CU2, IM2, IEc; BEV off
  b.Mtc0(AT, 12u);
  b.Li32(AT, kCodeRam);
  b.Jr(AT);
  b.Nop();

  b.Seek(kHandlerRom - 0xBFC00000u);
  b.Lhu(RA, 0, S0);
  b.Lui(GP, 0x8000u);
  b.Sw(RA, 0, S7);
  b.Lw(FP, kCounter, GP);
  b.Lui(RA, 0x1F80u);
  b.Addiu(FP, FP, 1);
  b.Sw(FP, kCounter, GP);
  b.Sw(FP, 0, RA);
  b.Andi(FP, FP, 0xFFu);
  b.Sll(FP, FP, 3);
  b.Addiu(FP, FP, 700);  // another target each time
  b.Sw(FP, 0x1118, RA);
  b.Mfc0(GP, 14u);
  b.Addiu(FP, ZERO, -0x21);
  b.Sw(GP, 4, S7);
  b.Sw(V0, 8, S7);
  b.Sw(V1, 12, S7);
  b.Addiu(S7, S7, 16);
  b.Sw(FP, 0x1070, RA);  // acknowledge timer 1
  b.Lw(FP, 0x1070, RA);
  BiosBuilder::Label resume;
  b.Beq(K1, ZERO, resume);
  b.Nop();
  b.Addu(GP, K1, ZERO);  // leaves the loop that never ends
  b.Addu(K1, ZERO, ZERO);
  b.Bind(resume);
  b.Jr(GP);
  b.Rfe();

  b.Seek(kCodeRom - 0xBFC00000u);
  const auto wait = [&b](const std::function<void(BiosBuilder::Label&)>& loop) {
    b.Lw(S2, 0, S1);
    b.Nop();
    BiosBuilder::Label top;
    b.J(kCodeRam + (b.CurrentAddr() - kCodeRom) + 8u);  // the loop is a block of its own, entered after a jump
    b.Lw(T7, 0, S1);
    b.Bind(top);
    loop(top);
    b.Lhu(AT, 0, S0);
    b.Nop();
    b.Sw(AT, 0, S5);
    b.Sw(V0, 4, S5);
    b.Sw(V1, 8, S5);
    b.Sw(T6, 12, S5);
    b.Addiu(S5, S5, 16);
  };
  using Label = BiosBuilder::Label;
  const uint32_t round = kCodeRam;
  wait([&b](Label& top) { b.Lw(V0, 0, S1); b.Nop(); b.Beq(V0, S2, top); b.Nop(); });
  wait([&b](Label& top) { b.Lui(V0, 0x8000u); b.Lw(V0, kCounter, V0); b.Nop(); b.Beq(V0, S2, top); b.Nop(); });
  wait([&b](Label& top) { b.Lui(V0, 0xA000u); b.Ori(V0, V0, kCounter); b.Lbu(V1, 0, V0); b.Andi(V0, S2, 0xFFu);
                          b.Beq(V0, V1, top); b.Nop(); });
  wait([&b](Label& top) { b.Lh(V0, 0, S1); b.Andi(T6, S2, 0x7FFFu); b.Subu(V1, V0, T6); b.Slti(AT, V1, 1);
                          b.Bne(AT, ZERO, top); b.Lw(V1, 0, S1); });
  // Offsets that don't fit into one instruction, from a base that isn't a constant.
  b.Li32(T6, 0x80000000u + kCounter + 27052u);
  wait([&b](Label& top) { b.Lw(V0, -27052, T6); b.Nop(); b.Beq(V0, S2, top); b.Nop(); });
  b.Li32(T6, 0x80000000u + kCounter - 0x7001u);
  wait([&b](Label& top) { b.Lbu(V0, 0x7001, T6); b.Andi(V1, S2, 0xFFu); b.Beq(V0, V1, top); b.Nop(); });
  // Reads the register whose load the jump to the loop has started.
  wait([&b](Label& top) { b.Addu(V1, T7, ZERO); b.Lw(V0, 0, S1); b.Nop(); b.Beq(V0, S2, top); b.Nop(); });
  // The scratchpad, a counter of the passes, a value from the pass before, and a timer.
  wait([&b](Label& top) { b.Lw(V0, 0, S3); b.Nop(); b.Beq(V0, S2, top); b.Nop(); });
  wait([&b](Label& top) { b.Lw(V0, 0, S1); b.Addiu(T6, T6, 1); b.Beq(V0, S2, top); b.Nop(); });
  wait([&b](Label& top) { b.Lw(V0, 0, S1); b.Addu(V1, V0, ZERO); b.Beq(V1, S2, top); b.Nop(); });
  wait([&b](Label& top) { b.Lhu(V0, 0, S0); b.Nop(); b.Andi(V0, V0, 0x400u); b.Beq(V0, ZERO, top); b.Nop(); });
  wait([&b](Label& top) { b.Lui(V1, 0x1F80u); b.Lhu(V0, 0x1120, V1); b.Nop(); b.Andi(V0, V0, 0x400u);
                          b.Bne(V0, ZERO, top); b.Nop(); });
  // The wait of the PsyQ libraries: a time-out counted down on the stack, next to the check of the frame counter.
  const auto countdown = [&b](uint32_t stack, uint32_t count, uint32_t limit, uint32_t counter_address, bool same_word = false) {
    b.Lw(S2, 0, S1);
    b.Addiu(T7, S2, 100);
    b.Li32(T4, stack);
    b.Li32(T5, count);
    b.Sw(T5, 16, T4);
    b.Li32(V1, limit);
    BiosBuilder::Label top, check, done;
    b.J(kCodeRam + (b.CurrentAddr() - kCodeRom) + 8u);
    b.Nop();
    b.Bind(top);
    b.Lw(V0, 16, T4);
    b.Nop();
    b.Addiu(V0, V0, -1);
    b.Sw(V0, 16, T4);
    b.Lw(V0, 16, T4);
    b.Nop();
    b.Bne(V0, V1, check);
    b.Nop();
    b.Beq(ZERO, ZERO, done);  // timed out
    b.Addiu(T6, T6, 0x100);
    b.Bind(check);
    b.Lui(V0, counter_address >> 16);
    b.Lw(V0, static_cast<int32_t>(counter_address & 0xFFFFu), V0);
    b.Nop();
    if (same_word) {
      b.Sltu(V0, T7, V0);  // ends the wait after a number of passes, not after an interrupt
      b.Nop();
    } else {
      b.Xor(V0, V0, S2);
      b.Sltiu(V0, V0, 1);
    }
    b.Bne(V0, ZERO, top);
    b.Nop();
    b.Bind(done);
    b.Lhu(AT, 0, S0);
    b.Lw(T5, 16, T4);
    b.Sw(AT, 0, S5);
    b.Sw(V0, 4, S5);
    b.Sw(T5, 8, S5);
    b.Sw(T6, 12, S5);
    b.Addiu(S5, S5, 16);
  };
  countdown(0x801FF000u, 0x10000u, 0xFFFFFFFFu, 0x80000000u + kCounter);
  countdown(0x001FF100u, 9u, 0xFFFFFFFFu, 0x80000000u + kCounter);
  countdown(0x801FF000u, 1000u, 977u, 0x80000000u + kCounter);
  countdown(0x801FF000u, 5u, 5u, 0xA0000000u + kCounter);
  countdown(0x1F800100u, 0x10000u, 0xFFFFFFFFu, 0x80000000u + kCounter);
  countdown(0x80000000u + kCounter - 16u, 0x800u, 0xFFFFFFFFu, 0x80000000u + kCounter, true);
  b.Sw(S2, 0, S1);
  // Endless; the handler continues at K1.
  const uint32_t after = kCodeRam + (b.CurrentAddr() - kCodeRom) + 4u * 4u;
  b.Lui(K1, after >> 16);
  b.Ori(K1, K1, after & 0xFFFFu);
  b.J(after - 8u);
  b.Nop();
  b.Lhu(AT, 0, S0);
  b.Nop();
  b.Sw(AT, 0, S5);
  b.Addiu(S5, S5, 16);
  b.Addiu(S4, S4, -1);
  b.Beq(S4, ZERO, 3);
  b.Nop();
  b.J(round);
  b.Nop();
  b.Li32(AT, 0x40400000u);
  b.Mtc0(AT, 12u);
  b.Nop();
  b.Sw(S5, 4, S6);
  b.Sw(S7, 8, S6);
  EmitDoneMagic(b, magic);
}

std::vector<SyntheticTest> BuildSuite() {
  std::vector<SyntheticTest> tests;

  // 1. alu_shifts_overflow
  tests.push_back({"alu_shifts_overflow", 4, kMagicBase + 1u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(T0, 0x7FFFFFF0u);
    b.Li32(T1, 0x00000020u);
    b.Li32(T2, 0x80000000u);
    b.Li32(T3, 0xFFFFFFFFu);

    int off = 4;
    auto SaveV0 = [&]() { b.Sw(V0, off, S6); off += 4; };

    b.Addu(V0, T0, T1);  SaveV0();
    b.Subu(V0, T2, T3);  SaveV0();
    b.And(V0, T0, T1);   SaveV0();
    b.And(V0, T0, ZERO); SaveV0();
    b.And(V0, T0, T3);   SaveV0();
    b.Or(V0, T0, T2);    SaveV0();
    b.Or(V0, T0, ZERO);  SaveV0();
    b.Xor(V0, T0, T3);   SaveV0();
    b.Xor(V0, T0, T0);   SaveV0();
    b.Nor(V0, T0, T1);   SaveV0();
    b.Nor(V0, T0, ZERO); SaveV0();
    b.Slt(V0, T2, T0);   SaveV0();
    b.Sltu(V0, T2, T0);  SaveV0();
    b.Slt(V0, T0, T2);   SaveV0();
    b.Slti(V0, T3, 0);   SaveV0();
    b.Sltiu(V0, T3, 1);  SaveV0();
    b.Sltiu(V0, T3, -1); SaveV0();

    // Regression check for SLTI/SLTIU speculative-constant destination tracking:
    // imm=-1 (0xFFFF) has bits [15:11]=31 (RA), which must not clobber RA's speculative address
    // or leave V0's previous speculative constant alive.
    b.Li32(RA, 0x800101E0u);
    b.Li32(V0, 0x800101E4u);
    b.Li32(T4, 0xCAFE7788u);
    b.Sw(T4, 0, RA);
    b.Sltiu(V0, T3, -1);
    SaveV0();
    b.Lw(V0, 0, RA);
    SaveV0();

    // Negative immediates (tests AArch64 negative immediate folding too)
    b.Li32(V0, 100);
    b.Addiu(V0, V0, -1);     SaveV0();
    b.Addiu(V0, V0, -4095);  SaveV0();
    b.Addiu(V0, V0, -4096);  SaveV0();
    b.Addiu(V0, V0, -32768); SaveV0();
    b.Andi(V0, T0, 0xFFFFu); SaveV0();
    b.Ori(V0, T0, 0u);       SaveV0();
    b.Xori(V0, T0, 0xA55Au); SaveV0();

    // Constant & variable shifts across counts 0,1,5,15,31,32,37
    b.Li32(T4, 0x81234567u);
    const uint32_t counts[] = {0u, 1u, 15u, 31u, 32u, 37u};
    b.Sll(V0, T4, 0);   SaveV0();
    b.Srl(V0, T4, 0);   SaveV0();
    b.Sra(V0, T4, 0);   SaveV0();
    b.Sll(V0, T4, 31);  SaveV0();
    b.Srl(V0, T4, 31);  SaveV0();
    b.Sra(V0, T4, 31);  SaveV0();
    for (uint32_t c : counts) {
      b.Li32(T5, c);
      b.Sllv(V0, T4, T5); SaveV0();
      b.Srlv(V0, T4, T5); SaveV0();
      b.Srav(V0, T4, T5); SaveV0();
    }

    // Non-overflow ADD/ADDI/SUB
    b.Li32(V0, 12345);
    b.Addi(V0, V0, -5432); SaveV0();
    b.Add(V0, V0, T1);     SaveV0();
    b.Sub(V0, V0, T1);     SaveV0();

    // Trapping ADD/ADDI/SUB overflow + boundary non-trapping cases
    b.Li32(V0, 0x11223344u);
    b.Li32(A0, 0x7FFFFFFFu);
    b.Li32(A1, 1u);
    b.Add(V0, A0, A1);     // traps Ov! V0 stays 0x11223344
    SaveV0();
    b.Addi(V0, A0, 10);    // traps Ov!
    SaveV0();
    b.Li32(A0, 0x80000000u);
    b.Addi(V0, A0, -1);    // traps Ov!
    SaveV0();
    b.Sub(V0, A0, A1);     // traps Ov!
    SaveV0();
    b.Add(V0, A0, A1);     // does NOT trap (0x80000001)
    SaveV0();

    EmitDoneMagic(b, kMagicBase + 1u);
  }});

  // 2. mul_div_edges
  tests.push_back({"mul_div_edges", 4, kMagicBase + 2u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    int off = 4;
    auto StoreHiLo = [&]() {
      b.Mfhi(V0);
      b.Mflo(V1);
      b.Sw(V0, off, S6);
      b.Sw(V1, off + 4, S6);
      off += 8;
    };

    b.Li32(T0, 0x80000001u);
    b.Li32(T1, 0xFFFFFFFDu);  // -3
    b.Mult(T0, T1);  StoreHiLo();
    b.Multu(T0, T1); StoreHiLo();

    // Dynamic vs constant across block boundaries
    b.Beq(ZERO, ZERO, 1); b.Nop();
    b.Li32(T2, 0xFFFFFF9Bu);  // -101
    b.Li32(T3, 7u);
    b.Div(T2, T3);   StoreHiLo();
    b.Divu(T2, T3);  StoreHiLo();

    // 0 / nonzero, + / 0, - / 0, 0 / 0
    b.Li32(T4, 12345u);
    b.Div(ZERO, T3);  StoreHiLo();
    b.Divu(ZERO, T3); StoreHiLo();
    b.Div(T4, ZERO);  StoreHiLo();
    b.Li32(T5, 0xFFFFFFF0u);
    b.Div(T5, ZERO);  StoreHiLo();
    b.Divu(T4, ZERO); StoreHiLo();
    b.Div(ZERO, ZERO);  StoreHiLo();
    b.Divu(ZERO, ZERO); StoreHiLo();

    // INT_MIN / -1 signed overflow (both constant and register across branch)
    b.Li32(T0, 0x80000000u);
    b.Li32(T1, 0xFFFFFFFFu);
    b.Div(T0, T1);    StoreHiLo();
    b.Beq(ZERO, ZERO, 1); b.Nop();
    b.Div(T0, T1);    StoreHiLo();

    // Back-to-back MTHI/MTLO
    b.Li32(T0, 0xAABBCCDDu);
    b.Li32(T1, 0x11223344u);
    b.Mthi(T0);
    b.Mtlo(T1);
    b.Mthi(T1);
    b.Mtlo(T0);
    StoreHiLo();

    EmitDoneMagic(b, kMagicBase + 2u);
  }});

  // 3. unaligned_mem_scratchpad
  tests.push_back({"unaligned_mem_scratchpad", 4, kMagicBase + 3u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x80010400u);  // KSEG0 RAM
    b.Li32(S2, 0x00010400u);  // KUSEG RAM mirror
    b.Li32(S3, 0xA0010400u);  // KSEG1 RAM mirror
    b.Li32(S4, 0x80210400u);  // 2 MiB mirror wrap
    b.Li32(S1, 0x1F800000u);  // Scratchpad
    b.Li32(S5, 0x9F800000u);  // Scratchpad KSEG0 mirror

    int off = 4;
    auto Out = [&](uint32_t r) { b.Sw(r, off, S6); off += 4; };

    b.Li32(T0, 0x91A2B3C4u);
    b.Li32(T1, 0x55667788u);
    b.Sw(T0, 0, S0);
    b.Sw(T1, 4, S0);

    // Verify RAM mirror aliasing
    b.Lw(V0, 0, S2); b.Nop(); Out(V0);
    b.Lw(V0, 4, S3); b.Nop(); Out(V0);
    b.Lw(V0, 0, S4); b.Nop(); Out(V0);

    // LB / LBU / LH / LHU across offsets (negative & positive sign bits)
    for (int i = 0; i < 4; i++) {
      b.Lb(V0, i, S0);
      b.Lbu(V1, i, S0);
      b.Nop();
      Out(V0);
      Out(V1);
    }
    b.Lh(V0, 0, S0); b.Lhu(V1, 0, S0); b.Nop(); Out(V0); Out(V1);
    b.Lh(V0, 2, S0); b.Lhu(V1, 2, S0); b.Nop(); Out(V0); Out(V1);

    // LWL / LWR at every byte alignment 0..3
    for (int align = 0; align < 4; align++) {
      b.Li32(V0, 0xAABBCCDDu);
      b.Lwl(V0, align, S0);
      b.Nop();
      Out(V0);

      b.Li32(V1, 0xEEFF0011u);
      b.Lwr(V1, align, S0);
      b.Nop();
      Out(V1);
    }

    // Back-to-back LWL + LWR pair (canonical unaligned 32-bit load)
    for (int align = 0; align < 4; align++) {
      b.Li32(V0, 0xDEAD1234u);
      b.Lwl(V0, align + 3, S0);
      b.Lwr(V0, align, S0);
      b.Nop();
      Out(V0);
    }

    // SWL / SWR
    for (int align = 0; align < 4; align++) {
      b.Li32(T2, 0x01020304u + static_cast<uint32_t>(align) * 0x11111111u);
      b.Sw(ZERO, 16 + align * 8, S0);
      b.Sw(ZERO, 20 + align * 8, S0);
      b.Swl(T2, 16 + align * 8 + align, S0);
      b.Swr(T2, 16 + align * 8 + align, S0);
      b.Lw(V0, 16 + align * 8, S0); b.Nop(); Out(V0);
      b.Lw(V1, 20 + align * 8, S0); b.Nop(); Out(V1);
    }

    // Scratchpad read/write + mirror + LB/LH/SB/SH
    b.Li32(T3, 0xCAFEBABEu);
    b.Sw(T3, 0x40, S1);
    b.Sh(T3, 0x44, S1);
    b.Sb(T3, 0x46, S1);
    b.Lw(V0, 0x40, S5); b.Nop(); Out(V0);
    b.Lh(V0, 0x40, S1); b.Lhu(V1, 0x42, S5); b.Nop(); Out(V0); Out(V1);
    b.Lw(V1, 0x44, S1); b.Nop(); Out(V1);

    EmitDoneMagic(b, kMagicBase + 3u);
  }});

  // The same loads and stores go to the scratchpad, to both sides of it and to RAM. One copy of the code is compiled with
  // the scratchpad in the pointer, the other one with RAM. Then the same once more with the cache isolated, when nothing
  // is written; that has to run uncached, as the stores spoil the code in the cache. Timer 2 shows the cycles of the rest.
  for (const bool isolated : {false, true}) tests.push_back({isolated ? "scratchpad_isolated" : "scratchpad_pointers", 6,
                                                            kMagicBase + 20u + isolated, false, !isolated, [isolated](BiosBuilder& b) {
    EmitCommonPrologue(b);
    // Every mode counts the same cycles for code in RAM.
    constexpr uint32_t kCodeRam = 0x80050000u, kCodeWords = 0x400u;
    b.Li32(T0, 0xBFC02000u);
    b.Li32(T1, kCodeRam);
    b.Li32(T2, kCodeWords);
    BiosBuilder::Label copy;
    b.Bind(copy);
    b.Lw(T3, 0, T0);
    b.Addiu(T0, T0, 4);
    b.Sw(T3, 0, T1);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, copy);
    b.Addiu(T1, T1, 4);
    b.Li32(T0, isolated ? 0xBFC02000u : kCodeRam);
    b.Jr(T0);
    b.Nop();
    b.Seek(0x2000u);
    b.Li32(T0, 0x1F800000u);
    b.Li32(T1, 0x80030000u);
    b.Li32(T2, 256u);
    b.Li32(T3, 0x8F1B2C3Du);
    BiosBuilder::Label fill;
    b.Bind(fill);
    b.Sw(T3, 0, T0);
    b.Nor(T4, T3, ZERO);
    b.Sw(T4, 0, T1);
    b.Sll(T5, T3, 1);
    b.Srl(T6, T3, 31);
    b.Or(T3, T5, T6);
    b.Addiu(T3, T3, 0x35);
    b.Addiu(T2, T2, -1);
    b.Addiu(T0, T0, 4);
    b.Bne(T2, ZERO, fill);
    b.Addiu(T1, T1, 4);

    static const uint32_t kPointers[2][8] = {
      {0x1F800000u, 0x80030000u, 0x9F800100u, 0x1F8003E0u, 0x1F800400u, 0xA0030040u, 0x1F7FFFE0u, 0x1F800200u},
      {0x80030100u, 0x1F800080u, 0x1F8003E0u, 0x9F8003E0u, 0x1F800400u, 0x00230100u, 0xBF800000u, 0x1F800300u}};
    b.Li32(S5, 0x1F801120u);
    b.Sw(ZERO, 4, S5);  // system clock
    b.Li32(S3, 0x80010004u);
    for (const auto& pointers : kPointers) {
      BiosBuilder::Label again, body, picked[8];
      b.Li32(S0, 0u);
      b.Bind(again);
      b.Andi(T2, S0, 7u);
      for (int i = 0; i < 8; i++) {
        b.Addiu(T0, T2, -i);
        b.Li32(S1, pointers[i]);
        b.Beq(T0, ZERO, picked[i]);
        b.Nop();
      }
      for (auto& label : picked) b.Bind(label);
      b.Li32(S2, 0x13579BDFu);
      b.Mfc0(T3, 12u);  // isolated the second time through the pointers
      b.Andi(T2, S0, 8u);
      b.Sll(T2, T2, 13);
      b.Or(T3, T3, T2);
      b.Mtc0(T3, 12u);
      b.Nop();
      b.Beq(ZERO, ZERO, body);
      b.Nop();
      b.Nop();
      b.Bind(body);
      const auto mix = [&b](uint32_t r) {
        b.Sll(T7, S2, 5);
        b.Addu(S2, S2, T7);
        b.Xor(S2, S2, r);
      };
      b.Lhu(S4, 0, S5);
      b.Lw(V0, 0, S1);
      b.Lb(V1, 5, S1);
      b.Lbu(T1, 6, S1);
      b.Lh(T2, 10, S1);
      b.Lhu(T3, 14, S1);
      b.Lwl(T4, 17, S1);
      b.Lwr(T4, 14, S1);
      b.Lhu(T5, 0, S5);
      b.Nop();
      for (uint32_t r : {V0, V1, T1, T2, T3, T4}) mix(r);
      b.Subu(T5, T5, S4);
      b.Andi(T5, T5, 0xFFFFu);
      if (!isolated) mix(T5);
      b.Lhu(S4, 0, S5);
      b.Sw(S2, 16, S1);
      b.Sh(S2, 22, S1);
      b.Sb(S2, 25, S1);
      b.Sb(V1, 31, S1);
      b.Swl(S2, 29, S1);
      b.Swr(S2, 26, S1);
      b.Sw(ZERO, 0, S1);
      b.Lw(V0, 16, S1);
      b.Lh(V1, 22, S1);
      b.Lb(T1, 25, S1);
      b.Lw(T2, 28, S1);
      b.Lhu(T5, 0, S5);
      b.Nop();
      for (uint32_t r : {V0, V1, T1, T2}) mix(r);
      b.Subu(T5, T5, S4);
      b.Andi(T5, T5, 0xFFFFu);
      if (!isolated) mix(T5);
      b.Mfc0(T3, 12u);
      b.Li32(T2, 0xFFFEFFFFu);
      b.And(T3, T3, T2);
      b.Mtc0(T3, 12u);
      b.Nop();
      b.Nop();
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
      b.Addiu(S0, S0, 1);
      b.Li32(T0, isolated ? 16u : 8u);
      b.Bne(S0, T0, again);
      b.Nop();
    }

    // What is left in both places.
    for (uint32_t start : {0x1F800000u, 0x80030000u}) {
      b.Li32(T0, start);
      b.Li32(T1, 256u);
      BiosBuilder::Label sum;
      b.Bind(sum);
      b.Lw(V0, 0, T0);
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Xor(S2, S2, V0);
      b.Addiu(T1, T1, -1);
      b.Bne(T1, ZERO, sum);
      b.Addiu(T0, T0, 4);
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
    }
    EmitDoneMagic(b, kMagicBase + 20u + isolated);
  }});

  // Words next to each other, which may be read and written by one instruction of the host. The same code runs with
  // pointers to RAM, the scratchpad, across the end of both, across two pages, beside code and to I/O registers, so that
  // one or both of the words need the slow way. Timer 2 shows the cycles.
  for (const bool isolated : {false, true}) tests.push_back({isolated ? "memory_pairs_isolated" : "memory_pairs", 6,
                                                            kMagicBase + 44u + isolated, false, !isolated, [isolated](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kCodeRam = 0x80050000u, kCodeWords = 0x800u;
    b.Li32(T0, 0xBFC02000u);
    b.Li32(T1, kCodeRam);
    b.Li32(T2, kCodeWords);
    BiosBuilder::Label copy;
    b.Bind(copy);
    b.Lw(T3, 0, T0);
    b.Addiu(T0, T0, 4);
    b.Sw(T3, 0, T1);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, copy);
    b.Addiu(T1, T1, 4);
    b.Li32(T0, isolated ? 0xBFC02000u : kCodeRam);
    b.Jr(T0);
    b.Nop();
    b.Seek(0x2000u);
    b.Li32(S3, 0x80010004u);
    b.Li32(S5, 0x1F801120u);
    b.Sw(ZERO, 4, S5);  // system clock
    b.Li32(S2, 0x2468ACE1u);
    for (uint32_t start : {0x1F800000u, 0x80030800u, 0x801FFC00u, 0x80000400u, 0x80051C00u}) {
      if (isolated && start == 0x80051C00u) continue;
      b.Li32(T0, start);
      b.Li32(T1, 256u);
      BiosBuilder::Label fill;
      b.Bind(fill);
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Addiu(S2, S2, 0x35);
      b.Sw(S2, 0, T0);
      b.Addiu(T1, T1, -1);
      b.Bne(T1, ZERO, fill);
      b.Addiu(T0, T0, 4);
    }

    const auto mix = [&b](std::initializer_list<uint32_t> regs) {
      for (uint32_t r : regs) {
        b.Sll(T7, S2, 5);
        b.Addu(S2, S2, T7);
        b.Xor(S2, S2, r);
      }
    };
    // What the body does with S1 is only at 0 and 4 with narrow, for registers of the hardware that just keep values.
    const auto run = [&](std::initializer_list<uint32_t> pointers, bool narrow) {
      BiosBuilder::Label again, body;
      std::vector<BiosBuilder::Label> picked(pointers.size());
      b.Li32(S0, 0u);
      b.Bind(again);
      size_t i = 0;
      for (uint32_t pointer : pointers) {
        b.Addiu(T0, S0, -static_cast<int32_t>(i));
        b.Li32(S1, pointer);
        b.Beq(T0, ZERO, picked[i]);
        b.Nop();
        i++;
      }
      for (auto& label : picked) b.Bind(label);
      b.Addu(T8, S1, ZERO);
      if (isolated) {
        b.Mfc0(T3, 12u);
        b.Lui(T2, 1u);
        b.Or(T3, T3, T2);
        b.Mtc0(T3, 12u);
        b.Nop();
      }
      b.Beq(ZERO, ZERO, body);
      b.Nop();
      b.Nop();
      b.Bind(body);
      b.Lhu(S4, 0, S5);
      b.Lw(V0, 0, S1); b.Lw(V1, 4, S1); b.Nop(); mix({V0, V1});
      b.Lw(K1, 4, S1); b.Lw(T4, 0, S1); b.Nop(); mix({K1, T4});
      b.Lw(A0, 0, S1); b.Lw(A0, 4, S1); b.Nop(); mix({A0});           // only the second one is seen
      b.Lw(A0, 4, S1); b.Lw(A1, 0, S1); b.Addu(A2, A0, A1); mix({A2}); // the second one is not there yet
      b.Sw(S2, 0, S1); b.Sw(V0, 4, S1);
      b.Lw(T5, 0, T8); b.Lw(T6, 4, T8); b.Nop(); mix({T5, T6});
      b.Sw(T6, 4, T8); b.Sw(S2, 0, T8);
      b.Lw(T5, 0, S1); b.Lw(T6, 4, S1); b.Nop(); mix({T5, T6});
      b.Sw(ZERO, 0, S1); b.Sw(S2, 4, S1);
      b.Lw(V0, 0, S1); b.Sw(V0, 4, S1); b.Sw(V0, 0, S1);              // the old value first, then the new one
      b.Lw(V0, 4, S1); b.Lw(V1, 0, S1); b.Nop(); mix({V0, V1});
      b.Li32(T9, 0x1234u);
      b.Sw(T9, 0, S1); b.Sw(T9, 4, S1);
      b.Lw(T9, 0, S1); b.Lw(FP, 4, S1); b.Nop(); mix({T9, FP});
      b.Addu(T9, S1, ZERO);
      b.Lw(V0, 4, T9); b.Lw(T9, 0, T9); b.Nop(); mix({V0, T9});       // the pointer itself
      b.Addu(T9, S1, ZERO);
      b.Lw(T9, 0, T9); b.Lw(V0, 4, T9); b.Nop(); mix({V0, T9});
      if (!narrow) {
        for (int offset : {-260, -256, -8, 8, 16, 244, 248, 252, 256, 1008}) {
          b.Lw(V0, offset, S1); b.Lw(T4, offset + 4, S1); b.Nop(); mix({V0, T4});
          b.Sw(S2, offset + 4, S1); b.Sw(V0, offset, S1);
        }
        b.Lw(V0, 16, S1); b.Lw(V1, 20, S1); b.Lw(A0, 24, S1); b.Lw(GP, 28, S1); b.Lw(RA, 32, S1); b.Nop();
        mix({V0, V1, A0, GP, RA});
        b.Sw(V0, 28, S1); b.Sw(A0, 24, S1); b.Sw(GP, 20, S1); b.Sw(ZERO, 16, S1); b.Sw(ZERO, 12, S1);
        b.Lw(V0, 40, S1); b.Lw(V1, 36, S1); b.Sw(V0, 36, S1); b.Sw(V1, 40, S1); b.Nop(); mix({V0, V1});
        b.Lw(V0, 12, S1); b.Lw(V1, 20, S1); b.Lh(A0, 24, S1); b.Lh(A1, 28, S1); b.Nop(); mix({V0, V1, A0, A1});
        for (int offset : {-0x6ED4, -0x6E00, -0x7FFC, -0x6EC0}) {  // too far for the instruction of the host
          b.Lw(V0, offset, S1); b.Lw(T4, offset + 4, S1); b.Lhu(K1, offset + 10, S1); b.Nop(); mix({V0, T4, K1});
          b.Sw(S2, offset + 4, S1); b.Sw(V0, offset, S1); b.Sb(S2, offset + 9, S1); b.Lb(A0, offset + 9, S1);
          b.Lw(T4, 4, S1); b.Lw(V0, offset + 8, S1); b.Nop(); mix({T4, A0, V0});
        }
        b.Addiu(T8, S1, 64);  // two pointers, so these are no neighbours
        b.Lw(V0, 48, S1); b.Lw(T4, 8, T8); b.Lw(K1, 52, S1); b.Lw(T5, 56, T8); b.Lw(T6, 60, S1); b.Nop(); mix({V0, T4, K1, T5, T6});
        b.Sw(V0, 48, S1); b.Sw(T4, 52, T8); b.Sw(T5, 56, S1); b.Sw(T6, 60, T8);
      }
      b.Lhu(T5, 0, S5);
      b.Nop();
      b.Subu(T5, T5, S4);
      b.Andi(T5, T5, 0xFFFFu);
      if (!isolated) mix({T5});
      if (isolated) {
        b.Mfc0(T3, 12u);
        b.Li32(T2, 0xFFFEFFFFu);
        b.And(T3, T3, T2);
        b.Mtc0(T3, 12u);
        b.Nop();
        b.Nop();
      }
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
      b.Addiu(S0, S0, 1);
      b.Li32(T0, static_cast<uint32_t>(pointers.size()));
      b.Bne(S0, T0, again);
      b.Nop();
    };
    // Compiled with the first of them in the pointer.
    run({0x80030A00u, 0x80030BFCu, 0x1F800200u, 0x1F8003FCu, 0x801FFFFCu, 0x1F7FFFFCu, 0xA0030A00u, 0x00030BFCu, 0x80051DFCu, 0x80030A00u}, false);
    run({0x1F800200u, 0x1F8003FCu, 0x80030BFCu, 0x9F800200u, 0x801FFFFCu, 0x80051DFCu, 0x1F800120u}, false);
    run({0x80030A00u, 0x1F801080u, 0x1F801090u, 0x1F8003FCu, 0x1F8010A0u, 0x80030A00u, 0x1F801080u}, true);
    run({0x1F801080u, 0x80030FFCu, 0x1F800000u, 0x1F801090u}, true);

    // Several pointers without an offset, first all to the scratchpad and later one by one to RAM.
    {
      static const uint32_t kPointers[4][4] = {{0x1F800010u, 0x1F800120u, 0x1F800230u, 0x1F800340u},
                                               {0x1F800340u, 0x80030A00u, 0x1F800230u, 0x1F800010u},
                                               {0x80030A40u, 0x1F800120u, 0x801FFFFCu, 0x1F8003FCu},
                                               {0x1F800010u, 0x9F800120u, 0x1F800230u, 0x80030A00u}};
      BiosBuilder::Label again, body, picked[4];
      b.Li32(S0, 0u);
      b.Bind(again);
      for (int i = 0; i < 4; i++) {
        b.Addiu(T0, S0, -i);
        b.Li32(T3, kPointers[i][0]);
        b.Li32(T4, kPointers[i][1]);
        b.Li32(T8, kPointers[i][2]);
        b.Li32(T9, kPointers[i][3]);
        b.Beq(T0, ZERO, picked[i]);
        b.Nop();
      }
      for (auto& label : picked) b.Bind(label);
      b.Beq(ZERO, ZERO, body);
      b.Nop();
      b.Nop();
      b.Bind(body);
      b.Lw(V0, 0, T3); b.Lw(V1, 0, T4); b.Lw(A0, 0, T8); b.Lw(A1, 0, T9); b.Nop(); mix({V0, V1, A0, A1});
      b.Sw(S2, 0, T4); b.Sh(V0, 0, T3); b.Sb(V1, 0, T9); b.Lw(K1, 4, T3); b.Lw(V0, 8, T3); b.Nop(); mix({K1, V0});
      b.Lw(V0, 0, T9); b.Lhu(V1, 0, T3); b.Lw(A0, 8, T8); b.Lw(A1, 16, T8); b.Sw(V1, 0, T8); b.Lw(K1, 0, T4);
      b.Nop();
      mix({V0, V1, A0, A1, K1});
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
      b.Addiu(S0, S0, 1);
      b.Li32(T0, 4u);
      b.Bne(S0, T0, again);
      b.Nop();
    }

    // Over the end of the address space, back to the RAM at its start.
    b.Li32(S1, 0xFFFFF000u);
    b.Lw(V0, 0x6ED4, S1); b.Lw(V1, 0x6EC0, S1); b.Lw(A0, 0x6ED8, S1); b.Nop(); mix({V0, V1, A0});

    if (!isolated) {
      // A function that is written by two stores side by side again and again, and called in between.
      BiosBuilder::Label rewrite;
      b.Li32(S0, 0u);
      b.Li32(S1, 0x80061FFCu);  // in two pages
      b.Li32(T0, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
      b.Sw(T0, 8, S1);
      b.Sw(ZERO, 12, S1);
      b.Bind(rewrite);
      b.Li32(T1, BiosBuilder::I(0x09u, A0, V0, 5));
      b.Li32(T2, BiosBuilder::I(0x09u, V0, V0, 9));
      b.Addu(T1, T1, S0);
      b.Addu(T2, T2, S0);
      b.Sw(T1, 0, S1);
      b.Sw(T2, 4, S1);
      b.Addu(A0, S2, ZERO);
      b.Jalr(RA, S1);
      b.Nop();
      mix({V0});
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
      b.Addiu(S0, S0, 1);
      b.Li32(T0, 12u);
      b.Bne(S0, T0, rewrite);
      b.Nop();
    }

    for (uint32_t start : {0x1F800000u, 0x80030800u, 0x801FFC00u, 0x80000400u}) {
      b.Li32(T0, start);
      b.Li32(T1, 256u);
      BiosBuilder::Label sum;
      b.Bind(sum);
      b.Lw(V0, 0, T0);
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Xor(S2, S2, V0);
      b.Addiu(T1, T1, -1);
      b.Bne(T1, ZERO, sum);
      b.Addiu(T0, T0, 4);
      b.Sw(S2, 0, S3);
      b.Addiu(S3, S3, 4);
    }
    EmitDoneMagic(b, kMagicBase + 44u + isolated);
    if (b.cursor * 4u > 0x3C00u) std::abort();  // 0x80051C00 is for data
  }});

  // A block of about a thousand instructions, whose code is longer than the reach of the shorter branches (32 KB), with
  // accesses that leave the usual way: compiled with the scratchpad in the pointer, then run with RAM, a mirror and the
  // cache isolated.
  tests.push_back({"long_block", 6, kMagicBase + 26u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S3, 0x80010004u);
    b.Li32(S0, 0u);
    b.Li32(S2, 0x2468ACE1u);
    for (uint32_t start : {0x1F800000u, 0x80030000u}) {
      b.Li32(T0, start);
      b.Li32(T1, 256u);
      BiosBuilder::Label fill;
      b.Bind(fill);
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Addiu(S2, S2, 0x35);
      b.Sw(S2, 0, T0);
      b.Addiu(T1, T1, -1);
      b.Bne(T1, ZERO, fill);
      b.Addiu(T0, T0, 4);
    }

    BiosBuilder::Label again, body, picked[4];
    b.Bind(again);
    b.Andi(T2, S0, 3u);
    static const uint32_t kPointers[4] = {0x1F800000u, 0x80030000u, 0x9F800000u, 0xA0030000u};
    for (int i = 0; i < 4; i++) {
      b.Addiu(T0, T2, -i);
      b.Li32(S1, kPointers[i]);
      b.Beq(T0, ZERO, picked[i]);
      b.Nop();
    }
    for (auto& label : picked) b.Bind(label);
    b.Mfc0(T3, 12u);
    b.Andi(T2, S0, 4u);
    b.Sll(T2, T2, 14);  // isolates the cache in every other four passes
    b.Or(T3, T3, T2);
    b.Mtc0(T3, 12u);
    b.Nop();
    b.Beq(ZERO, ZERO, body);
    b.Nop();
    b.Nop();
    b.Bind(body);
    for (int i = 0; i < 160; i++) {
      const int32_t offset = (i * 4) & 0x3FC;
      b.Lw(V0, offset, S1);
      b.Sw(S2, (offset * 3 + 8) & 0x3FC, S1);
      b.Addu(S2, S2, V0);
      b.Sb(S2, (offset * 5 + 3) & 0x3FF, S1);
      b.Lh(V1, (offset * 7 + 2) & 0x3FE, S1);
      b.Xor(S2, S2, V1);
    }
    b.Mfc0(T3, 12u);
    b.Li32(T2, 0xFFFEFFFFu);
    b.And(T3, T3, T2);
    b.Mtc0(T3, 12u);
    b.Nop();
    b.Nop();
    b.Sw(S2, 0, S3);
    b.Addiu(S3, S3, 4);
    b.Addiu(S0, S0, 1);
    b.Li32(T0, 16u);
    b.Bne(S0, T0, again);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 26u);
  }});

  // 4. load_delay_hazards
  tests.push_back({"load_delay_hazards", 4, kMagicBase + 4u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x1F800100u);  // Scratchpad
    b.Li32(T0, 0x11112222u);
    b.Li32(T1, 0x33334444u);
    b.Li32(T2, 0x55556666u);
    b.Sw(T0, 0, S0);
    b.Sw(T1, 4, S0);
    b.Sw(T2, 8, S0);

    int off = 4;
    auto Out = [&](uint32_t r) { b.Sw(r, off, S6); off += 4; };

    // Case 1: Immediate read in load-delay slot sees OLD A0, instruction after sees NEW A0
    b.Li32(A0, 0xAAAAAAA0u);
    b.Lw(A0, 0, S0);
    b.Addu(A1, A0, ZERO);  // sees old A0
    b.Addu(A2, A0, ZERO);  // sees new A0
    Out(A1);
    Out(A2);

    // Case 2: Overwriting same register in load-delay slot CANCELS pending load
    b.Li32(A0, 0xBBBBBBB0u);
    b.Lw(A0, 0, S0);
    b.Li32(A0, 0x99998888u);  // LUI cancels load delay! (and ORI completes)
    b.Nop();
    Out(A0);

    // Case 3: Back-to-back LW to same reg: first LW completes, overwritten by second LW
    b.Li32(A0, 0xCCCC0000u);
    b.Lw(A0, 0, S0);       // 0x11112222
    b.Lw(A0, 4, S0);       // 0x33334444; slot reads A0?
    b.Addu(A1, A0, ZERO);  // sees 0x11112222 or old? On R3000A first load writes back during second's slot, so A1 gets 0x11112222? Check golden Interpreter!
    b.Nop();
    Out(A1);
    Out(A0);

    // Case 4: Load delay across branch boundary (LW in delay slot, next block reads target)
    BiosBuilder::Label blk2;
    b.Li32(A0, 0xDDDD0000u);
    b.Beq(ZERO, ZERO, blk2);
    b.Lw(A0, 8, S0);
    b.Bind(blk2);
    b.Addu(A1, A0, ZERO);  // still in load delay slot of delay-slot LW!
    b.Nop();
    Out(A1);
    Out(A0);

    // Case 5: COP0 MFC0 & COP2 MFC2 load delays
    b.Li32(T3, 0x12345678u);
    b.Mtc2(T3, 24u);  // MAC0 = 0x12345678
    b.Nop();
    b.Li32(A0, 0x77770000u);
    b.Mfc2(A0, 24u);
    b.Addu(A1, A0, ZERO);
    b.Nop();
    Out(A1);
    Out(A0);

    // Case 6: COP0 registers that ignore writes, or some bits of them
    b.Li32(T4, 0x00030002u);
    for (const uint32_t reg : {6u, 8u, 14u, 15u, 13u}) {
      b.Mtc0(T4, reg);
      b.Nop();
      b.Mfc0(A0, reg);
      b.Nop();
      b.Sw(A0, 256 + static_cast<int>(reg) * 4, S6);
      b.Mtc0(ZERO, reg);
      b.Nop();
      b.Mfc0(A0, reg);
      b.Nop();
      b.Sw(A0, 320 + static_cast<int>(reg) * 4, S6);
    }

    EmitDoneMagic(b, kMagicBase + 4u);
  }});

  // 5. branches_delay_slots (all 12 branch/jump opcodes + JALR rX,rX + chained loop linking)
  tests.push_back({"branches_delay_slots", 4, kMagicBase + 5u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(V0, 0u);
    b.Li32(T0, 1u);
    b.Li32(T1, 0xFFFFFFFFu);  // -1

    int off = 4;
    auto Out = [&](uint32_t r) { b.Sw(r, off, S6); off += 4; };

    // BEQ/BNE taken and NOT-taken
    b.Beq(T0, T0, 2); b.Addiu(V0, V0, 1); b.Addiu(V0, V0, 100);
    b.Beq(T0, T1, 2); b.Addiu(V0, V0, 2); b.Addiu(V0, V0, 4);
    b.Bne(T0, T1, 2); b.Addiu(V0, V0, 8); b.Addiu(V0, V0, 200);
    b.Bne(T0, T0, 2); b.Addiu(V0, V0, 16); b.Addiu(V0, V0, 32);
    Out(V0);

    // BLEZ / BGTZ / BLTZ / BGEZ (taken + untaken + zero boundary)
    b.Li32(V0, 0u);
    b.Blez(ZERO, 2); b.Addiu(V0, V0, 1); b.Addiu(V0, V0, 1000);
    b.Blez(T0, 2);   b.Addiu(V0, V0, 2); b.Addiu(V0, V0, 4);
    b.Bgtz(T0, 2);   b.Addiu(V0, V0, 8); b.Addiu(V0, V0, 1000);
    b.Bgtz(ZERO, 2); b.Addiu(V0, V0, 16); b.Addiu(V0, V0, 32);
    b.Bltz(T1, 2);   b.Addiu(V0, V0, 64); b.Addiu(V0, V0, 1000);
    b.Bltz(ZERO, 2); b.Addiu(V0, V0, 128); b.Addiu(V0, V0, 256);
    b.Bgez(ZERO, 2); b.Addiu(V0, V0, 512); b.Addiu(V0, V0, 1000);
    b.Bgez(T1, 2);   b.Addiu(V0, V0, 1024); b.Addiu(V0, V0, 2048);
    Out(V0);

    // BLTZAL & BGEZAL (untaken STILL writes $ra!)
    b.Li32(RA, 0x11111111u);
    b.Bltzal(T0, 2);  // NOT taken, still writes $ra
    b.Nop();
    b.Nop();
    Out(RA);

    b.Li32(RA, 0x22222222u);
    b.Bgezal(T1, 2);  // NOT taken, still writes $ra
    b.Nop();
    b.Nop();
    Out(RA);

    b.Bgezal(ZERO, 2);  // taken
    b.Addiu(V0, V0, 1);
    b.Addiu(V0, V0, 999);
    Out(RA);

    // JALR rX, rX (rd == rs): must read old rX for target, write return PC into rX
    const uint32_t target = b.CurrentAddr() + 20u;
    b.Li32(S2, target);
    b.Jalr(S2, S2);
    b.Addiu(V0, V0, 3);
    b.Addiu(V0, V0, 777);  // skipped
    Out(S2);
    Out(V0);

    // Exception inside delay slot -> CAUSE.BD & EPC = branch PC
    b.Li32(A0, 0x7FFFFFFFu);
    b.Li32(A1, 1u);
    b.Beq(ZERO, ZERO, 2);
    b.Add(A2, A0, A1);  // Ov trap in delay slot
    b.Addiu(V0, V0, 500);
    Out(V0);

    // Multi-block loop (1000 iterations) to exercise block linking + downcount exit/resume
    b.Li32(T4, 1000u);
    b.Li32(T5, 0u);
    BiosBuilder::Label loop;
    b.Bind(loop);
    b.Addiu(T4, T4, -1);
    b.Bne(T4, ZERO, loop);
    b.Addu(T5, T5, T4);
    Out(T5);

    EmitDoneMagic(b, kMagicBase + 5u);
  }});

  // 5b. what the recompiler has to leave to the interpreter, or do in another order
  tests.push_back({"block_corner_cases", 4, kMagicBase + 19u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    int off = 4;
    auto Out = [&](uint32_t r) { b.Sw(r, off, S6); off += 4; };
    b.Li32(T0, 1u);

    // Branches in delay slots, after ones that are not taken and one that is.
    for (int i = 0; i < 3; i++) {
      BiosBuilder::Label over;
      b.Li32(V0, 0u);
      b.Beq(ZERO, ZERO, over);  // the case starts a block
      b.Nop();
      b.Bind(over);
      if (i == 0) b.Bltz(T0, 5);
      else if (i == 1) b.Bne(T0, T0, 5);
      else b.Beq(ZERO, ZERO, 5);
      b.Beq(ZERO, ZERO, 2);
      b.Addiu(V0, V0, 1);
      b.Addiu(V0, V0, 10);
      b.Addiu(V0, V0, 100);
      b.Addiu(V0, V0, 1000);
      b.Addiu(V0, V0, 10000);
      Out(V0);
    }

    // The first instruction loads parts of a word through a register that the delay slot before it is loading.
    b.Li32(T3, 0x80012000u);
    b.Li32(T4, 0x80012100u);
    b.Sw(T4, 0, T3);
    b.Li32(T5, 0x11223344u);
    b.Sw(T5, 0, T4);
    b.Li32(T5, 0x55667788u);
    b.Sw(T5, 0x100, T4);
    for (int i = 0; i < 2; i++) {
      BiosBuilder::Label first;
      b.Li32(T1, 0x80012200u);
      b.Li32(T2, 0xAABBCCDDu);
      b.Beq(ZERO, ZERO, first);
      b.Lw(T1, 0, T3);
      b.Bind(first);
      if (i == 0) b.Lwl(T2, 1, T1);
      else b.Lwr(T2, 1, T1);
      b.Addiu(V0, T1, 4);
      b.Nop();
      Out(T1);
      Out(T2);
      Out(V0);
    }

    // The first instruction loads the register that the delay slot before it is loading, and the second one still sees the
    // value from before both. More than once, as the blocks are linked after the first time.
    b.Li32(T3, 0x80012000u);
    b.Li32(S0, 4u);
    BiosBuilder::Label loads;
    b.Bind(loads);
    for (const uint32_t reg : {A0, T8}) {
      BiosBuilder::Label next, other;
      b.Li32(reg, 0x0BADF00Du);
      b.Beq(ZERO, ZERO, next);
      b.Lw(reg, 0, T3);
      b.Bind(next);
      b.Lw(reg, 0x100, T3);
      b.Addiu(V0, reg, 1);
      b.Addiu(V1, reg, 2);
      Out(V0);
      Out(V1);
      b.Li32(reg, 0x0BADF00Du);
      b.Beq(S0, ZERO, other);
      b.Lw(reg, 0, T3);
      b.Lw(reg, 0x100, T3);
      b.Addiu(V0, reg, 1);
      b.Bind(other);
      b.Addiu(V1, reg, 2);
      Out(V0);
      Out(V1);
    }
    b.Addiu(S0, S0, -1);
    b.Bne(S0, ZERO, loads);
    b.Nop();

    // A function that writes to itself in the delay slot of its return.
    b.Li32(S0, 0x80020000u);
    const uint32_t function[] = {BiosBuilder::I(0x09u, A0, V0, 5), BiosBuilder::I(0x0Fu, 0, T1, static_cast<int32_t>(0x8002u)),
                                 BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u), BiosBuilder::I(0x2Bu, T1, A1, 0),
                                 BiosBuilder::I(0x09u, V0, V0, 100), BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u), 0u};
    for (int i = 0; i < 7; i++) {
      b.Li32(T5, function[i]);
      b.Sw(T5, i * 4, S0);
    }
    b.Li32(A1, function[0]);
    b.Li32(A0, 1000u);
    for (int i = 0; i < 3; i++) {
      b.Jalr(RA, S0);
      b.Nop();
      Out(V0);
    }

    // A jump with a load in its delay slot to code that changes, in another page than the jump.
    constexpr uint32_t kJump = 0x80021000u, kChanging = 0x80024000u;
    b.SwImm32(kJump, 0x08000000u | ((kChanging >> 2) & 0x03FFFFFFu));
    b.SwImm32(kJump + 4u, BiosBuilder::I(0x23u, T3, A0, 0));
    b.SwImm32(kChanging + 4u, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.SwImm32(kChanging + 8u, 0u);
    b.Li32(T3, 0x80012000u);
    b.Li32(V0, 0u);
    for (int i = 0; i < 5; i++) {
      b.SwImm32(kChanging, BiosBuilder::I(0x09u, V0, V0, 1 << (i * 2)));
      b.Li32(T9, kJump);
      for (int j = 0; j < 2; j++) {
        b.Li32(A0, 0u);
        b.Jalr(RA, T9);
        b.Nop();
        Out(V0);
        Out(A0);
      }
    }

    // The cache is no longer isolated after code that isn't compiled.
    b.Li32(T5, 0x40410000u);
    b.Li32(T6, 0x40400000u);
    b.Li32(T7, 0x80012300u);
    b.Sw(ZERO, 0, T7);
    b.Mtc0(T5, 12u);
    b.Nop();
    BiosBuilder::Label left;
    b.Beq(ZERO, ZERO, left);
    b.Nop();
    b.Bind(left);
    b.Mtc0(T6, 12u);
    b.Nop();
    b.Beq(ZERO, ZERO, 2);
    b.Beq(ZERO, ZERO, 2);
    b.Nop();
    b.Nop();
    b.Nop();
    b.Sw(T6, 0, T7);
    b.Lw(V0, 0, T7);
    b.Nop();
    Out(V0);

    EmitDoneMagic(b, kMagicBase + 19u);
  }});

  // 5c. Every way to enter a block with a load from the delay slot before it still in progress: through a branch taken and
  // not taken, and through jr. The code is in RAM twice, 4 KiB apart, so that both copies lose the instruction cache to
  // each other, and runs often enough for its blocks to be linked. Timer 2 shows the cycles.
  tests.push_back({"block_entries", 8, kMagicBase + 22u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kCodeRom = 0xBFC03000u, kCodeRam = 0x80050000u, kCopyBytes = 0x1000u;
    b.Li32(T0, kCodeRom);
    b.Li32(T1, kCodeRam);
    b.Li32(T4, kCodeRam + kCopyBytes);
    b.Li32(T2, kCopyBytes / 4u);
    BiosBuilder::Label copy;
    b.Bind(copy);
    b.Lw(T3, 0, T0);
    b.Addiu(T0, T0, 4);
    b.Sw(T3, 0, T1);
    b.Sw(T3, 0, T4);
    b.Addiu(T1, T1, 4);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, copy);
    b.Addiu(T4, T4, 4);

    // A vertex with a precise value: V0 through an identity matrix.
    b.Li32(T0, 0x1000u);
    b.Ctc2(T0, 0u);
    b.Ctc2(ZERO, 1u);
    b.Ctc2(T0, 2u);
    b.Ctc2(ZERO, 3u);
    b.Ctc2(T0, 4u);
    b.Ctc2(ZERO, 5u);
    b.Ctc2(ZERO, 6u);
    b.Ctc2(T0, 7u);
    b.Li32(T1, 160u << 16);
    b.Ctc2(T1, 24u);
    b.Ctc2(T1, 25u);
    b.Li32(T1, 0x200u);
    b.Ctc2(T1, 26u);
    b.Li32(T1, (0x77u << 16) | 0x123u);
    b.Mtc2(T1, 0u);
    b.Li32(T1, 0x333u);
    b.Mtc2(T1, 1u);
    b.Nop();
    b.Nop();
    b.GteCmd(0x0180001u);
    b.Nop();
    b.Li32(S0, 0x80030000u);
    b.Swc2(14u, 0, S0);
    b.Li32(T1, 0x11223344u);
    b.Sw(T1, 4, S0);
    b.Lw(S1, 0, S0);             // the same bits, without the precise value
    b.Li32(T1, 0x5A5A5A5Au);
    b.Xor(S1, S1, T1);
    b.Sw(S1, 8, S0);
    b.Lhu(T2, 8, S0);
    b.Lhu(T3, 10, S0);
    b.Li32(T1, 0x5A5Au);
    b.Xor(T2, T2, T1);
    b.Xor(T3, T3, T1);
    b.Sll(T3, T3, 16);
    b.Or(S1, T3, T2);

    b.Li32(S2, 0u);              // checksum
    b.Li32(S3, 12u);
    b.Li32(S4, 0x1F801120u);
    b.Sw(ZERO, 4, S4);
    b.Li32(S5, 0x80010004u);
    BiosBuilder::Label passes;
    b.Bind(passes);
    b.Li32(T0, kCodeRam);
    b.Andi(T1, S3, 1u);
    b.Sll(T1, T1, 12);
    b.Addu(T0, T0, T1);
    b.Lhu(T9, 0, S4);
    b.Nop();
    b.Jalr(S7, T0);
    b.Nop();
    b.Lhu(T8, 0, S4);
    b.Nop();
    b.Subu(T8, T8, T9);
    b.Andi(T8, T8, 0xFFFFu);
    b.Sw(S2, 0, S5);
    b.Sw(T8, 4, S5);
    b.Addiu(S5, S5, 8);
    b.Addiu(S3, S3, -1);
    b.Bne(S3, ZERO, passes);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 22u);

    b.Seek(kCodeRom - 0xBFC00000u);
    const uint32_t start = b.CurrentWord();
    const auto mix = [&b](uint32_t r) {
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Xor(S2, S2, r);
    };
    int out = 0x100;
    for (int way = 0; way < 3; way++) {
      for (int first = 0; first < 9; first++) {
        BiosBuilder::Label target;
        b.Li32(V0, 0x01020304u + static_cast<uint32_t>(first));
        b.Li32(V1, 0x55667788u);
        b.Lhu(T5, 0, S4);
        if (way == 2) {
          b.Bgezal(ZERO, 1);
          b.Nop();
          b.Addiu(T6, RA, 4 * 4);
          b.Nop();
          b.Jr(T6);
        } else {
          b.Beq(ZERO, way == 0 ? static_cast<uint32_t>(ZERO) : static_cast<uint32_t>(S0), target);
        }
        b.Lw(V0, 0, S0);         // the delay slot
        b.Bind(target);
        switch (first) {
          case 0: b.Nop(); break;
          case 1: b.Addu(V1, V0, ZERO); break;            // the value from before
          case 2: b.Lw(V0, 4, S0); break;                 // the first load is never seen
          case 3: b.Addu(V0, S1, ZERO); break;            // nor here
          case 4: b.Lwl(V0, 5, S0); break;
          case 5: b.Sw(V0, 12, S0); break;
          case 6: b.Mfc2(V0, 8u); break;
          case 7: b.Bne(V0, S1, 1); break;                // decides by the value from before
          case 8: b.Mult(V0, V1); break;
        }
        b.Sw(V0, out, S0);       // with its precise value, if it has one
        out += 4;
        b.Addu(T4, V0, V1);
        b.Mflo(T3);
        b.Lhu(T6, 0, S4);
        b.Nop();
        b.Subu(T6, T6, T5);
        b.Andi(T6, T6, 0xFFFFu);
        for (uint32_t r : {T4, V0, V1, T3, T6}) mix(r);
      }
    }
    b.Lw(V0, 12, S0);
    b.Nop();
    mix(V0);

    // The return address is written before the delay slot, and the condition is still the one from before it.
    for (uint32_t value : {0x80000000u, 0x00000000u}) {
      b.Li32(RA, value);
      b.Li32(V0, 0u);
      b.Bltzal(RA, 2);
      b.Addiu(V0, V0, 1);
      b.Addiu(V0, V0, 2);
      b.Li32(T0, 0x1234u);
      b.Bgezal(RA, 2);
      b.Addiu(V0, V0, 4);
      b.Addiu(V0, V0, 8);
      mix(V0);
    }
    // The delay slot changes what the branch has compared.
    for (int i = 0; i < 4; i++) {
      b.Li32(V0, static_cast<uint32_t>(i & 1));
      b.Li32(V1, static_cast<uint32_t>(i >> 1));
      b.Bne(V0, V1, 2);
      b.Addiu(V0, V0, 1);
      b.Addiu(V1, V1, 0x10);
      b.Bgtz(V1, 2);
      b.Addiu(V1, V1, -1);
      b.Addiu(V0, V0, 0x20);
      mix(V0);
      mix(V1);
    }
    b.Jr(S7);
    b.Nop();
    if ((b.CurrentWord() - start) * 4u > kCopyBytes) std::fprintf(stderr, "block_entries: the code is too long\n");
  }});

  // 5d. What stands behind branches that are not taken, or always are: code changed just before it is reached, data that
  // changes on every pass, and words that are no valid code. The code is in RAM, and timer 2 shows the cycles.
  tests.push_back({"code_behind_branches", 6, kMagicBase + 23u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kCodeRom = 0xBFC03000u, kCodeRam = 0x80050000u;
    b.Li32(T0, kCodeRom);
    b.Li32(T1, kCodeRam);
    b.Li32(T2, 0x200u);
    BiosBuilder::Label copy;
    b.Bind(copy);
    b.Lw(T3, 0, T0);
    b.Addiu(T0, T0, 4);
    b.Sw(T3, 0, T1);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, copy);
    b.Addiu(T1, T1, 4);

    b.Li32(S0, 0x80030000u);
    b.Li32(S1, 1u);
    b.Li32(S2, 0u);              // checksum
    b.Li32(S3, 60u);
    b.Li32(S4, 0x1F801120u);
    b.Sw(ZERO, 4, S4);
    b.Li32(S5, 0x80010004u);
    b.Li32(T0, kCodeRam);
    b.Jr(T0);
    b.Nop();

    b.Seek(kCodeRom - 0xBFC00000u);
    const uint32_t start = b.CurrentWord();
    const auto here = [&] { return kCodeRam + (b.CurrentWord() - start) * 4u; };
    const auto mix = [&b](uint32_t r) {
      b.Sll(T7, S2, 5);
      b.Addu(S2, S2, T7);
      b.Xor(S2, S2, r);
    };
    // Loads an address that is only known later.
    const auto load_address = [&b](uint32_t reg) {
      const uint32_t word = b.CurrentWord();
      b.Lui(reg, 0u);
      b.Ori(reg, reg, 0u);
      return word;
    };
    const auto set_address = [&](uint32_t word, uint32_t reg, uint32_t address) {
      const uint32_t current = b.CurrentWord();
      b.Seek(word * 4u);
      b.Lui(reg, address >> 16);
      b.Ori(reg, reg, address & 0xFFFFu);
      b.Seek(current * 4u);
    };
    // S7 is the address to write to: the instruction on some passes, plain data on the others.
    const auto choose = [&](uint32_t mask, uint32_t value) {
      BiosBuilder::Label data;
      b.Li32(S7, 0x80030100u);
      b.Andi(T0, S3, mask);
      b.Xori(T0, T0, value);
      b.Bne(T0, ZERO, data);
      b.Nop();
      const uint32_t word = load_address(S7);
      b.Bind(data);
      b.J(here() + 8u);  // a block starts behind this
      b.Nop();
      return word;
    };
    const uint32_t loop_word = b.CurrentWord();
    b.Lhu(T9, 0, S4);

    // The instruction behind one branch, two and three, changed on the first pass or only later.
    for (uint32_t i = 0; i < 6u; i++) {
      const uint32_t address = choose(3u, i & 2u);
      b.Li32(T1, BiosBuilder::I(0x09u, V0, V0, 0x100));
      b.Or(T1, T1, S3);
      b.Addiu(V0, S3, 3);
      b.Sw(T1, 0, S7);
      for (uint32_t j = 0; j <= i / 2u; j++) {
        b.Bne(S1, S1, 8);
        b.Addiu(V0, V0, 1);
        b.Sll(V1, V0, 2);
        b.Addu(V0, V0, V1);
      }
      set_address(address, S7, here());
      b.Addiu(V0, V0, 5);        // changed
      b.Xor(V1, V1, V0);
      for (int j = 0; j < 6; j++) b.Nop();
      mix(V0);
      mix(V1);
    }

    // The store in the delay slot of the branch before the instruction.
    for (uint32_t i = 0; i < 2u; i++) {
      const uint32_t address = choose(1u, i);
      b.Li32(T1, BiosBuilder::I(0x09u, V0, V0, 0x200));
      b.Or(T1, T1, S3);
      b.Addiu(V0, S3, 7);
      b.Bltz(S1, 2);
      b.Sw(T1, 0, S7);
      set_address(address, S7, here());
      b.Addiu(V0, V0, 5);        // changed
      b.Nop();
      mix(V0);
    }

    // A function that is written again as a whole, in the end the same up to its branch.
    b.Li32(S7, 0x80020200u);
    b.Sw(ZERO, 0, S7);
    b.Li32(T1, BiosBuilder::I(0x09u, A0, V0, 1));
    b.Sw(T1, 4, S7);
    b.Li32(T1, BiosBuilder::I(0x09u, V0, V0, 0x300));
    b.Or(T1, T1, S3);
    b.Sw(T1, 8, S7);
    b.Li32(T1, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.Sw(T1, 12, S7);
    b.Sw(ZERO, 16, S7);
    b.Li32(T1, BiosBuilder::I(0x01u, A0, 0u, 2));
    b.Sw(T1, 0, S7);
    b.Li32(A0, 5u);
    b.Jalr(RA, S7);
    b.Nop();
    mix(V0);

    // Data behind a branch that is always taken.
    const uint32_t data_address = load_address(T2);
    b.Addu(V0, S3, S2);
    b.Bgtz(S1, 4);
    b.Sw(V0, 0, T2);
    set_address(data_address, T2, here());
    b.Nop();
    b.Nop();
    b.Nop();
    b.Lw(V1, 0, T2);
    b.Nop();
    mix(V1);

    // No code at all: a branch in the delay slot of another, and words that are not instructions.
    b.Bgtz(S1, 5);
    b.Addiu(V0, V0, 9);
    b.Beq(ZERO, ZERO, 3);
    b.Beq(ZERO, ZERO, 3);
    b.Nop();
    b.Nop();
    mix(V0);
    b.Bne(S1, ZERO, 4);
    b.Addiu(V0, V0, 11);
    b.Emit(0xFFFFFFFFu);
    b.Emit(0x7C000000u);
    b.Emit(0x4BFFFFFFu);
    mix(V0);

    // Constants and loads that are still in progress on every way out.
    for (int taken = 0; taken < 2; taken++) {
      b.Li32(V0, 0x12345678u);
      b.Lui(V1, 0x4321u);
      b.Addiu(T3, ZERO, 0);
      b.Addiu(T4, S3, 1);
      b.Sw(S2, 0, S0);
      b.Andi(T5, S3, 1u);
      b.Li32(T6, static_cast<uint32_t>(taken));
      b.Beq(T5, T6, 4);
      b.Lw(V0, 0, S0);
      b.Addu(T3, V0, V1);        // the value from before
      b.Addiu(V1, V1, 3);
      b.Addu(T4, T4, V0);
      b.Addu(T4, T4, V0);
      for (uint32_t r : {V0, V1, T3, T4}) mix(r);
    }

    b.Lhu(T8, 0, S4);
    b.Nop();
    b.Subu(T8, T8, T9);
    b.Andi(T8, T8, 0xFFFFu);
    b.Sw(S2, 0, S5);
    b.Sw(T8, 4, S5);
    b.Addiu(S5, S5, 8);
    b.Addiu(S3, S3, -1);
    b.Beq(S3, ZERO, 3);
    b.Nop();
    b.J(kCodeRam + (loop_word - start) * 4u);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 23u);
    if ((b.CurrentWord() - start) > 0x200u) std::fprintf(stderr, "code_behind_branches: the code is too long\n");
  }});

  // 6. cop0_exceptions_traps (non-alignment traps so runs on Fastmem modes too!)
  tests.push_back({"cop0_exceptions_traps", 4, kMagicBase + 6u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b, false);  // CU2=0 initially to test CpU!
    b.Syscall(0x123u);
    b.Break(0x456u);
    b.Emit(0x7C00003Bu);  // Reserved instruction

    // Trigger CpU (COP2 disabled) -> handler enables CU2 and returns past instruction
    b.Li32(T0, 0xABCDEF01u);
    b.Mtc2(T0, 0u);  // traps CpU!
    b.Mtc2(T0, 0u);  // now succeeds because handler enabled CU2
    b.Mfc2(V1, 0u);
    b.Nop();
    b.Sw(V1, 4, S6);

    // Trigger software interrupt (CAUSE.IP0=1 first with IEc=0, then enable IEc=1 in a
    // branch delay slot so pending-interrupt EPC aligns identically at the branch target
    // across Interpreter (per-insn) and CachedInterpreter/Recompiler (block boundary)).
    b.Li32(T2, 0x00000100u);  // CAUSE.IP0 = 1
    b.Mtc0(T2, 13u);
    b.Nop();
    b.Li32(T1, 0x40400101u);  // CU2 | BEV | IM0 | IEc=1
    BiosBuilder::Label after_sw_irq;
    b.Beq(ZERO, ZERO, after_sw_irq);
    b.Mtc0(T1, 12u);
    b.Bind(after_sw_irq);
    b.Nop();

    b.Mfc0(V0, 12u);
    b.Nop();
    b.Sw(V0, 8, S6);

    EmitDoneMagic(b, kMagicBase + 6u);
  }});

  // 6b. a syscall or break in the delay slot of a branch, and interrupts let in for a few instructions of a block
  tests.push_back({"slot_traps_irq_window", 4, kMagicBase + 24u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(A0, 0u);
    BiosBuilder::Label a, c, d, e;
    b.Beq(ZERO, ZERO, a);
    b.Syscall(1u);
    b.Addiu(A0, A0, 1);  // the handler goes on here: after the delay slot
    b.Bind(a);
    b.Addiu(A0, A0, 16);
    b.Bne(ZERO, ZERO, c);
    b.Break(2u);
    b.Addiu(A0, A0, 2);
    b.Bind(c);
    b.Li32(A1, b.CurrentAddr() + 20u);
    b.Jr(A1);
    b.Syscall(3u);
    b.Addiu(A0, A0, 4);
    b.Addiu(A0, A0, 32);
    b.Sw(A0, 4, S6);

    // The interrupt waits until SR lets it in, and three instructions later SR would shut it out again.
    b.Li32(A2, 0x40400101u);  // CU2 | BEV | IM0 | IEc
    b.Li32(A3, 0x40400100u);
    for (uint32_t i = 0; i < 3; i++) {
      b.Li32(T2, 0x00000100u);
      b.Mtc0(T2, 13u);
      b.Nop();
      b.Nop();
      b.Mtc0(A2, 12u);
      b.Addiu(A0, A0, 64);
      b.Nop();
      b.Nop();
      b.Mtc0(A3, 12u);
      b.Nop();
      b.Nop();
    }
    b.Mfc0(V0, 13u);  // nothing waits any more
    b.Nop();
    b.Sw(V0, 8, S6);
    b.Sw(S7, 12, S6);  // the end of the log
    b.Sw(A0, 16, S6);
    EmitDoneMagic(b, kMagicBase + 24u);
  }});

  // 6c. the cycles an exception takes, with the first instruction of its handler: timer 2 before and after each kind
  tests.push_back({"exception_times", 4, kMagicBase + 29u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x1F801120u);  // timer 2, system clock
    b.Li32(S1, 0x80028000u);  // where the times go
    b.Li32(S2, 12u);
    b.Sw(ZERO, 4, S0);
    const auto log_time = [&b] {
      b.Lhu(T3, 0, S0);
      b.Nop();
      b.Sw(T3, 0, S1);
      b.Addiu(S1, S1, 4);
    };
    BiosBuilder::Label loop, slot;
    b.Bind(loop);
    log_time();
    b.Syscall(1u);
    log_time();
    b.Break(2u);
    log_time();
    b.Emit(0x7C00003Bu);  // no such instruction
    log_time();
    b.Beq(ZERO, ZERO, slot);
    b.Syscall(3u);
    b.Nop();
    b.Bind(slot);
    log_time();
    b.Addiu(S2, S2, -1);
    b.Bne(S2, ZERO, loop);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 29u);
  }});

  // What becomes of the precise value of an operand: a zero makes a copy of the other one, and only the values tell. Each
  // operation runs with every pair of precise values, integers, values of which nothing is known, zeros and ones.
  tests.push_back({"pgxp_copies", 4, kMagicBase + 32u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    // A vertex with a precise value: V0 through an identity matrix.
    b.Li32(T0, 0x1000u);
    for (uint32_t r = 0; r < 8u; r++) b.Ctc2((r == 0u || r == 2u || r == 4u) ? T0 : ZERO, r);
    b.Ctc2(T0, 7u);
    b.Li32(T1, 160u << 16);
    b.Ctc2(T1, 24u);
    b.Ctc2(T1, 25u);
    b.Li32(T1, 0x200u);
    b.Ctc2(T1, 26u);
    b.Li32(T1, (0x77u << 16) | 0x123u);
    b.Mtc2(T1, 0u);
    b.Li32(T1, 0x333u);
    b.Mtc2(T1, 1u);
    b.Nop();
    b.Nop();
    b.GteCmd(0x0180001u);
    b.Nop();
    constexpr int kKinds = 8;
    b.Li32(S0, 0x80030000u);
    b.Swc2(14u, 0, S0);
    b.Li32(T1, 0x11223344u);
    b.Sll(T1, T1, 1);
    b.Sw(T1, 4, S0);     // nothing is known
    b.Li32(T1, 0x00450067u);
    b.Srl(T2, T1, 16);
    b.Sh(T1, 8, S0);
    b.Sh(T2, 10, S0);    // an integer
    b.Sw(ZERO, 12, S0);
    b.Li32(T1, 0x80000000u);
    b.Sll(T1, T1, 1);
    b.Sw(T1, 16, S0);    // a zero of which nothing is known
    b.Li32(T1, 0xFFFFFFFFu);
    b.Sw(T1, 20, S0);
    b.Sh(T1, 24, S0);
    b.Sh(T1, 26, S0);
    b.Swc2(14u, 28, S0);
    b.Sh(T2, 28, S0);    // half of it is precise

    // A state that is known when the block is compiled, right after an instruction that the interpreter runs. The next
    // block doesn't know it any more.
    for (int i = 0; i < 4; i++) {
      if ((i & 1) == 0) b.Lw(V1, 4, S0);
      else b.Lhu(V1, 8, S0);
      b.Nop();
      b.Mfc0((i < 2) ? T5 : ZERO, 20u);  // no such register, and with r0 no load to finish either
      if ((i & 1) == 0) b.Addu(V1, ZERO, ZERO);
      else b.Lui(V1, 0x5678u);
      BiosBuilder::Label next;
      b.Beq(ZERO, ZERO, next);
      b.Nop();
      b.Bind(next);
      b.Sw(V1, 0x40 + i * 4, S0);
    }

    // The instruction behind a load still has the precise value from before it.
    for (uint32_t i = 0, to = 0x80; i < 2u * kKinds; i++, to += 16) {
      const uint32_t x = (i < static_cast<uint32_t>(kKinds)) ? V0 : T8;
      const int from = static_cast<int>(i % kKinds) * 4, other = static_cast<int>((i + 3u) % kKinds) * 4;
      b.Lw(T5, from, S0);
      b.Nop();
      b.Addu(x, T5, ZERO);
      b.Lw(x, other, S0);
      b.Sw(x, to, S0);
      b.Sw(x, to + 4, S0);
      b.Lw(x, from, S0);
      b.Nop();
      b.Lw(x, other, S0);
      b.Sw(x, to + 8, S0);
      b.Sw(x, to + 12, S0);
    }

    b.Li32(S5, 0x80032000u);
    b.Li32(S1, 0u);
    BiosBuilder::Label next_first, next_second;
    b.Bind(next_first);
    b.Li32(S2, 0u);
    b.Bind(next_second);
    b.Addu(S3, S0, S1);
    b.Addu(S4, S0, S2);
    int offset = 0;
    // The result as a word, and as a half of the vertex.
    const auto put = [&](uint32_t r) {
      b.Sw(r, offset, S5);
      b.Swc2(14u, offset + 4, S5);
      b.Sh(r, offset + 4, S5);
      offset += 8;
    };
    static constexpr uint32_t kRegs[][2] = {{V0, V1}, {T8, T9}, {A0, T7}};
    for (uint32_t set = 0; set < 3u; set++) {
      const uint32_t x = kRegs[set][0], y = kRegs[set][1];
      for (uint32_t target = 0; target < 3u; target++) {
        for (uint32_t op = 0; op < 8u; op++) {
          if ((op + target) % 3u != set) continue;
          b.Lw(x, 0, S3);
          b.Lw(y, 0, S4);
          b.Nop();
          // Now and then the state of an operand is known when the block is compiled.
          if ((op % 4u) == 1u) b.Sll(x, x, 0);
          if (op == 2u) b.Mfc2(y, 29u);
          if (op == 6u) b.Lhu(y, 0, S4);
          if ((op % 4u) == 3u) b.Addiu(x, x, 1);
          if ((op % 4u) == 3u) b.Addiu(x, x, -1);
          if (op == 7u) b.Srl(y, y, 1);
          b.Nop();
          const uint32_t d = (target == 0) ? x : ((target == 1) ? y : T5);
          switch (op) {
            case 0: b.Addu(d, x, y); break;
            case 1: b.Or(d, x, y); break;
            case 2: b.Xor(d, x, y); break;
            case 3: b.And(d, x, y); break;
            case 4: b.Subu(d, x, y); break;
            case 5: b.Sllv(d, x, y); break;
            case 6: b.And(d, x, y); break;
            default: b.Addu(d, x, y); break;
          }
          b.Addu(T6, d, ZERO);
          put(d);
          if (op == 0u) put(T6);
        }
      }
    }
    b.Addiu(S5, S5, offset);
    b.Addiu(S2, S2, 4);
    b.Slti(T0, S2, kKinds * 4);
    b.Bne(T0, ZERO, next_second);
    b.Nop();
    b.Addiu(S1, S1, 4);
    b.Slti(T0, S1, kKinds * 4);
    b.Bne(T0, ZERO, next_first);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 32u);
  }});

  // Halves for the GTE keep their sign, wherever the register got its value from, and the instruction behind a load still
  // has the value from before.
  tests.push_back({"gte_half_writes", 4, kMagicBase + 34u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x80012000u);
    static constexpr uint32_t kValues[] = {0x8765C321u, 0x00007FFFu, 0xFFFF8000u, 0x12345678u, 0x8000FFFFu};
    static constexpr uint32_t kNumValues = sizeof(kValues) / sizeof(kValues[0]);
    for (uint32_t i = 0; i < kNumValues; i++) {
      b.Li32(T0, kValues[i]);
      b.Sw(T0, i * 4, S0);
    }
    b.Li32(S5, 0x80032000u);
    int offset = 0;
    static constexpr uint32_t kRegs[] = {V0, T8};
    static constexpr uint32_t kHalves[] = {1u, 3u, 5u, 8u, 9u, 11u, 17u};
    uint32_t number = 0;
    for (uint32_t i = 0; i < kNumValues; i++) {
      for (const uint32_t x : kRegs) {
        const auto check = [&] {
          const uint32_t to = kHalves[number++ % 7u];
          b.Mtc2(x, to);
          b.Nop();
          b.Nop();
          b.Mfc2(T5, to);
          b.Nop();
          b.Sw(T5, offset, S5);
          offset += 4;
        };
        for (uint32_t kind = 0; kind < 14u; kind++) {
          b.Lw(T0, i * 4, S0);
          b.Lw(x, ((i + 1) % kNumValues) * 4, S0);
          b.Nop();
          switch (kind) {
            case 0: b.Lh(x, i * 4, S0); b.Nop(); break;
            case 1: b.Lhu(x, i * 4, S0); b.Nop(); break;
            case 2: b.Lb(x, i * 4, S0); b.Nop(); break;
            case 3: b.Lbu(x, i * 4, S0); b.Nop(); break;
            case 4: b.Lw(x, i * 4, S0); b.Nop(); break;
            case 5: b.Andi(x, T0, 0x7FFFu); break;
            case 6: b.Andi(x, T0, 0xFFFFu); break;
            case 7: b.Sra(x, T0, 16); break;
            case 8: b.Sra(x, T0, 15); break;
            case 9: b.Srl(x, T0, 16); break;
            case 10: b.Lh(x, i * 4, S0); break;   // the value from before
            case 11: b.Lbu(x, i * 4, S0); break;
            case 12:  // the same with a half before, and a word behind it
              b.Lh(x, i * 4, S0);
              b.Nop();
              b.Lw(x, i * 4, S0);
              check();
              break;
            default: b.Lh(x, i * 4, S0); b.Nop(); b.Addiu(x, x, 0x7FFF); break;
          }
          check();
        }
      }
    }
    EmitDoneMagic(b, kMagicBase + 34u);
  }});

  // An interrupt that an instruction itself brings about while the GTE is at work: the time at which it is done stays.
  tests.push_back({"gte_busy_at_interrupt", 4, kMagicBase + 35u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    static constexpr uint32_t kHandlerWords = 16, kCodeWords = 512;
    const auto copy = [&b](uint32_t from, uint32_t to, uint32_t words) {
      BiosBuilder::Label next;
      b.Li32(T0, from);
      b.Li32(T1, to);
      b.Li32(T2, words);
      b.Bind(next);
      b.Lw(T3, 0, T0);
      b.Addiu(T0, T0, 4);
      b.Sw(T3, 0, T1);
      b.Addiu(T2, T2, -1);
      b.Bne(T2, ZERO, next);
      b.Addiu(T1, T1, 4);
    };
    copy(0xBFC01800u, 0x80000080u, kHandlerWords);
    copy(0xBFC02000u, 0x80040000u, kCodeWords);
    b.Li32(S0, 0x1F801120u);  // timer 2, system clock
    b.Sw(ZERO, 4, S0);
    b.Li32(S1, 0x80028000u);  // where the times go
    b.Li32(S2, 12u);
    b.Li32(T0, 0x80040000u);
    b.Jr(T0);
    b.Nop();

    b.Seek(0x1800u);
    b.Mfc2(K0, 24u);
    b.Lhu(K1, 0, S0);
    b.Mtc0(ZERO, 13u);
    b.Sw(K1, 0, S1);
    b.Addiu(S1, S1, 4);
    b.Mfc0(K0, 14u);
    b.Nop();
    b.Jr(K0);
    b.Rfe();

    b.Seek(0x2000u);
    b.Li32(S3, 0x40000100u);  // CU2 and the first software interrupt, but not enabled
    b.Li32(S4, 0x40000101u);
    b.Li32(S5, 0x100u);
    BiosBuilder::Label loop;
    b.Bind(loop);
    for (uint32_t i = 0; i < 10u; i++) {
      b.Mtc0(S3, 12u);
      b.Nop();
      b.Mtc0((i & 1u) ? S5 : ZERO, 13u);
      b.Nop();
      b.GteCmd((i % 3u == 0u) ? 0x0E80413u : ((i % 3u == 1u) ? 0x0F80416u : 0x0280030u));
      for (uint32_t gap = 0; gap < i; gap++) b.Addiu(T4, T4, 1);
      if ((i % 4u) != 1u) {  // the command is in the block before, most of the time
        BiosBuilder::Label next;
        b.Beq(ZERO, ZERO, next);
        b.Nop();
        b.Bind(next);
      }
      b.Mtc0(S4, 12u);
      b.Nop();
      b.Mfc2(T5, 25u);
      b.Lhu(T3, 0, S0);
      b.Nop();
      b.Sw(T3, 0, S1);
      b.Addiu(S1, S1, 4);
    }
    b.Addiu(S2, S2, -1);
    b.Bne(S2, ZERO, loop);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 35u);
  }});

  // A shift and the operation that takes its result can be one instruction of the host if nothing else reads it. All kinds
  // of pairs, and the cases in which something in between or behind them does see the first result or changes its operand.
  tests.push_back({"fused_shifts", 12, kMagicBase + 33u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    static constexpr uint32_t kValues[] = {0x80000001u, 0x7FFF8000u, 0x12345678u, 0xFEDCBA98u, 0xFFFFFFFFu, 0x0000FFF9u};
    static constexpr uint32_t kNumValues = sizeof(kValues) / sizeof(kValues[0]);
    static constexpr uint32_t kAmounts[] = {1, 4, 13, 16, 24, 31};
    static constexpr uint32_t kMasks[] = {1u, 0xFFu, 0x1FFFu, 0xFFFFu, 0xFFF8u, 0u};
    b.Li32(S0, 0x80012000u);
    for (uint32_t i = 0; i < kNumValues; i++) {
      b.Li32(T0, kValues[i]);
      b.Sw(T0, i * 4, S0);
    }
    b.Li32(S5, 0x80032000u);
    b.Li32(S1, 0u);
    BiosBuilder::Label next_value;
    b.Bind(next_value);
    b.Addu(S2, S0, S1);
    int offset = 0;
    uint32_t number = 0;
    // Three sets of registers: pinned ones, others, and both.
    static constexpr uint32_t kRegs[][3] = {{V0, V1, A0}, {T8, T9, T7}, {A1, T6, V0}};
    const auto first = [&](uint32_t kind, uint32_t d, uint32_t x, uint32_t i) {
      switch (kind) {
        case 0: b.Sll(d, x, kAmounts[i]); break;
        case 1: b.Srl(d, x, kAmounts[i]); break;
        case 2: b.Sra(d, x, kAmounts[i]); break;
        default: b.Andi(d, x, kMasks[i]); break;
      }
    };
    for (uint32_t kind = 0; kind < 4u; kind++) {
      for (uint32_t i = 0; i < 6u; i++) {
        for (uint32_t second = 0; second < 36u; second++, number++) {
          const uint32_t x = kRegs[number % 3u][0], y = kRegs[number % 3u][1], z = kRegs[number % 3u][2];
          b.Lw(x, 0, S2);
          b.Lw(z, 8, S0);
          b.Nop();
          // The target of the first one is the operand itself in every fifth case.
          const uint32_t t = ((number % 5u) == 0u) ? x : y;
          // The result goes to the same register, or to another one while that is written later.
          const bool same = (number & 1u) == 0u;
          const uint32_t d = same ? t : T5;
          first(kind, t, x, i);
          if ((number % 7u) == 0u) b.Addiu(T4, z, 5);
          if (second < 24u) {
            first(second / 6u, d, t, second % 6u);
          } else {
            switch (second) {
              case 24: b.Addu(d, z, t); break;
              case 25: b.Addu(d, t, z); break;
              case 26: b.Subu(d, z, t); break;
              case 27: b.Subu(d, t, z); break;
              case 28: b.And(d, t, z); break;
              case 29: b.Or(d, z, t); break;
              case 30: b.Xor(d, t, z); break;
              case 31: b.Subu(d, ZERO, t); break;
              case 32: b.Addu(d, t, ZERO); break;
              case 33: b.Or(d, ZERO, t); break;
              case 34: b.And(d, ZERO, t); break;
              default: b.Addu(d, t, t); break;
            }
          }
          if (!same) b.Addu(t, d, z);
          b.Sw(d, offset, S5);
          b.Sw(t, offset + 4, S5);
          offset += 8;
          if (offset == 0x4000) {
            b.Addiu(S5, S5, offset);
            offset = 0;
          }
        }
      }
    }

    // What must not be put together.
    for (uint32_t i = 0; i < 26u * 3u; i++) {
      const uint32_t x = kRegs[i / 26u][0], y = kRegs[i / 26u][1], z = kRegs[i / 26u][2];
      b.Lw(x, 0, S2);
      b.Lw(z, 8, S0);
      b.Nop();
      BiosBuilder::Label next;
      switch (i % 26u) {
        case 0:  // the operand is written in between
          b.Sll(y, x, 3);
          b.Addiu(x, x, 77);
          b.Addu(y, z, y);
          break;
        case 1:  // a load into the operand ends behind the shift
          b.Lw(x, 4, S0);
          b.Sll(y, x, 3);
          b.Addu(y, z, y);
          break;
        case 2:  // the same over the end of a block
          b.Beq(ZERO, ZERO, next);
          b.Lw(x, 4, S0);
          b.Bind(next);
          b.Sll(y, x, 3);
          b.Addu(y, z, y);
          break;
        case 3:  // the first result is read twice
          b.Srl(y, x, 7);
          b.Addu(T5, z, y);
          b.Sw(y, offset + 8, S5);
          b.Addu(y, T5, y);
          break;
        case 4:  // and is stored in between
          b.Srl(y, x, 7);
          b.Sw(y, offset + 8, S5);
          b.Addu(y, z, y);
          break;
        case 5:  // it is needed in the next block
          b.Sra(y, x, 7);
          b.Addu(T5, z, y);
          b.Beq(ZERO, ZERO, next);
          b.Nop();
          b.Bind(next);
          b.Addu(z, T5, y);
          break;
        case 6:  // and in the slot of a branch
          b.Sra(y, x, 7);
          b.Beq(ZERO, ZERO, next);
          b.Addu(z, z, y);
          b.Bind(next);
          break;
        case 7:  // both operands
          b.Sll(y, x, 2);
          b.Subu(y, y, y);
          break;
        case 8:  // the operand is the other operand too
          b.Sll(y, x, 2);
          b.Addu(y, y, x);
          break;
        case 9:  // two results for one instruction
          b.Sll(y, x, 2);
          b.Srl(T5, z, 9);
          b.Addu(y, y, T5);
          b.Addu(T5, ZERO, y);
          break;
        case 10:  // three in a row
          b.Sll(y, x, 5);
          b.Srl(y, y, 9);
          b.Andi(y, y, 0x3FFu);
          b.Addu(y, z, y);
          break;
        case 11:  // the first result is read by an operation behind the second one
          b.Srl(y, x, 7);
          b.Addu(T5, z, y);
          b.Xor(z, z, y);
          b.Addu(y, T5, z);
          break;
        case 12:  // a load in between, which has nothing to do with it
          b.Srl(y, x, 9);
          b.Lw(T5, 4, S0);
          b.Andi(y, y, 0x1FFCu);
          b.Addu(y, z, y);
          break;
        case 13:  // one into the operand
          b.Srl(y, x, 9);
          b.Lw(x, 4, S0);
          b.Andi(y, y, 0x1FFCu);
          b.Addu(y, z, y);
          break;
        case 14:  // and one into the first result, which the next instruction does not see yet
          b.Srl(y, x, 9);
          b.Lw(y, 4, S0);
          b.Addu(z, z, y);
          b.Addu(T5, z, y);
          break;
        case 15:  // the first result ends with a load, behind which it is still read
          b.Srl(y, x, 9);
          b.Addu(T5, z, y);
          b.Lw(y, 4, S0);
          b.Addu(z, z, y);
          b.Addu(T5, T5, y);
          break;
        case 16:  // offsets into tables
          b.Srl(y, x, 18);
          b.Andi(y, y, 0x3FFCu);
          b.Subu(T5, z, y);
          b.Srl(y, y, 1);
          b.Addu(y, z, y);
          break;
        case 17:
          b.Sll(y, x, 3);
          b.Andi(y, y, 0xFF0u);
          b.Addu(y, z, y);
          break;
        case 18:  // with the sign
          b.Sll(y, x, 16);
          b.Sra(y, y, 14);
          b.Subu(y, z, y);
          break;
        case 19:
          b.Sll(y, x, 20);
          b.Sra(y, y, 25);
          b.Srl(y, y, 3);
          b.Addu(y, y, z);
          break;
        case 20:  // a result that is always zero
          b.Srl(y, x, 20);
          b.Andi(y, y, 0xF000u);
          b.Addu(y, y, z);
          break;
        case 21:  // a branch in between, whose slot has the reader
          b.Srl(y, x, 20);
          b.Beq(x, ZERO, next);
          b.Addu(y, y, z);
          b.Addu(z, z, y);
          b.Bind(next);
          break;
        case 23:  // a half with its sign, and the negative of it
          b.Sll(y, x, 16);
          b.Sra(y, y, 16);
          b.Subu(y, ZERO, y);
          b.Andi(T5, x, 0xFFu);
          b.Addu(T5, ZERO, T5);
          break;
        case 24:
          b.Sll(y, x, 24);
          b.Sra(y, y, 21);
          b.Addu(y, z, y);
          b.Andi(T5, x, 0xFFFFu);
          b.Subu(T5, y, T5);
          break;
        case 22:  // the first instruction of a block, whose operand is loaded in the slot before
          b.Beq(ZERO, ZERO, next);
          b.Lw(y, 4, S0);
          b.Bind(next);
          b.Srl(y, x, 5);
          b.Addu(y, y, z);
          break;
        default:  // a load into the target is still in progress
          b.Lw(y, 4, S0);
          b.Sll(y, x, 5);
          b.Addu(y, z, y);
          break;
      }
      b.Sw(x, offset, S5);
      b.Sw(y, offset + 4, S5);
      b.Sw(z, offset + 12, S5);
      b.Sw(T5, offset + 16, S5);
      offset += 20;
    }

    b.Addiu(S5, S5, offset);
    b.Addiu(S1, S1, 4);
    b.Slti(T0, S1, kNumValues * 4);
    b.Bne(T0, ZERO, next_value);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 33u);
  }});

  // An overflow leaves the register that the result was for as it is, also if it is one of the operands, and a load into
  // it that is still in progress arrives. Then the same without an overflow.
  tests.push_back({"overflow_keeps_register", 4, kMagicBase + 31u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    int off = 4;
    b.Li32(S2, 0x80012000u);
    b.Li32(T5, 0x13572468u);
    b.Sw(T5, 0, S2);
    const auto put = [&](uint32_t r) { b.Sw(r, off, S6); off += 4; };
    static constexpr uint32_t kPairs[][2] = {{V0, V1}, {T8, T9}, {A0, T6}, {T4, S1}};
    static constexpr uint32_t kValues[][2] = {{0x7FFFFFF0u, 0x7FFFFF00u}, {0x80000010u, 0x7FFFFFF1u}, {0x1234u, 0x80000000u},
                                              {0x00001000u, 0x00000234u}};
    for (const auto& registers : kPairs) {
      const uint32_t x = registers[0], y = registers[1];
      for (const auto& values : kValues) {
        const uint32_t vx = values[0], vy = values[1];
        const auto operation = [&](const auto& emit) {
          b.Li32(x, vx);
          b.Li32(y, vy);
          // The recompiler must not know the values, or it needs no registers for them.
          b.Sw(x, 8, S2);
          b.Sw(y, 12, S2);
          b.Lw(x, 8, S2);
          b.Lw(y, 12, S2);
          b.Nop();
          emit();
          b.Xor(T7, x, y);
          b.Sll(T5, x, 7);
          b.Addu(T7, T7, T5);
          b.Addu(S0, S0, T7);
          b.Sll(T5, S0, 3);
          b.Xor(S0, S0, T5);
        };
        operation([&] { b.Add(x, x, y); });
        operation([&] { b.Add(y, x, y); });
        operation([&] { b.Add(x, x, x); });
        operation([&] { b.Sub(x, x, y); });
        operation([&] { b.Sub(y, x, y); });
        operation([&] { b.Sub(x, x, x); });
        operation([&] { b.Addi(x, x, 0x7000); });
        operation([&] { b.Addi(x, x, -0x7000); });
        operation([&] { b.Addi(x, x, 0); });
        operation([&] { b.Addi(x, ZERO, -5); });
        operation([&] { b.Add(x, ZERO, y); });
        operation([&] { b.Lw(x, 0, S2); b.Add(x, x, y); });
        operation([&] { b.Lw(y, 0, S2); b.Sub(x, x, y); });
        operation([&] { b.Lw(y, 0, S2); b.Sub(y, x, y); b.Addu(T5, y, ZERO); b.Addu(S0, S0, T5); });
      }
      put(S0);
    }
    // Two values that are known.
    b.Li32(V0, 0x7FFFFFFFu);
    b.Addi(V0, V0, 1);
    put(V0);
    b.Li32(V0, 0x80000000u);
    b.Li32(V1, 1u);
    b.Sub(V0, V0, V1);
    put(V0);
    b.Add(V0, V0, V1);
    put(V0);
    EmitDoneMagic(b, kMagicBase + 31u);
  }});

  // 7. mem_align_exceptions (AdEL / AdES - requires MemoryExceptions=true)
  tests.push_back({"mem_align_exceptions", 4, kMagicBase + 7u, true, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(T0, 0x80010501u);
    b.Beq(ZERO, ZERO, 1);
    b.Nop();
    b.Lw(T1, 0, T0);   // AdEL (word)
    b.Lh(T1, 0, T0);   // AdEL (half)
    b.Lhu(T1, 0, T0);  // AdEL (half unsigned)
    b.Sw(T2, 0, T0);   // AdES (word)
    b.Sh(T2, 0, T0);   // AdES (half)

    // Unaligned JR target (AdEL on instruction fetch) -> handler advances EPC, wait: BadVaddr check!
    // Put a normal instruction after JR delay slot that handler skips to? No, EPC is the misaligned PC!
    // Handler adds +4 to K1 (making it aligned? no, +4 keeps bit 0!), so don't test unaligned JR with simple +4 handler;
    // instead verify SR & BadVaddr after data AdEL/AdES:
    b.Mfc0(V0, 12u);
    b.Sw(V0, 4, S6);
    b.Mfc0(V1, 8u);
    b.Sw(V1, 8, S6);

    EmitDoneMagic(b, kMagicBase + 7u);
  }});

  // 8. smc_jit_invalidation (with PS1 I-cache flush, matches Interpreter across all modes)
  tests.push_back({"smc_jit_invalidation", 4, kMagicBase + 8u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    // RAM function at 0x80020000: addiu v0, a0, 100; jr ra; nop
    b.Li32(S0, 0x80020000u);
    b.Li32(T0, BiosBuilder::I(0x09u, A0, V0, 100));
    b.Sw(T0, 0, S0);
    b.Li32(T0, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.Sw(T0, 4, S0);
    b.Sw(ZERO, 8, S0);

    // Pass 1: returns 1100
    b.Li32(A0, 1000u);
    b.Jalr(RA, S0);
    b.Nop();
    b.Sw(V0, 4, S6);

    // Pass 2: patch WITH PS1 I-cache flush -> 1777
    b.Li32(T0, BiosBuilder::I(0x09u, A0, V0, 777));
    b.Sw(T0, 0, S0);
    b.Li32(T1, 0x40410000u);
    b.Mtc0(T1, 12u); b.Nop();
    b.Sw(ZERO, 0, S0);
    b.Li32(T1, 0x40400000u);
    b.Mtc0(T1, 12u); b.Nop();

    b.Li32(A0, 1000u);
    b.Jalr(RA, S0);
    b.Nop();
    b.Sw(V0, 8, S6);

    // Pass 3..18: Repeated SMC in a loop (16 times) WITH I-cache isolation
    b.Li32(S1, 0u);  // accumulator
    b.Li32(S2, 16u);
    b.Li32(S3, 1u);
    b.Li32(S4, BiosBuilder::I(0x09u, A0, V0, 0));
    b.Li32(S5, 0x40410000u);
    b.Li32(T8, 0x40400000u);
    BiosBuilder::Label smc_loop;
    b.Bind(smc_loop);
    b.Or(T0, S4, S3);
    b.Sw(T0, 0, S0);       // patch addiu v0, a0, S3
    b.Mtc0(S5, 12u); b.Nop();
    b.Sw(ZERO, 0, S0);     // flush PS1 I-cache line
    b.Mtc0(T8, 12u); b.Nop();
    b.Li32(A0, 100u);
    b.Jalr(RA, S0);
    b.Nop();
    b.Addu(S1, S1, V0);
    b.Addiu(S3, S3, 1);
    b.Addiu(S2, S2, -1);
    b.Bne(S2, ZERO, smc_loop);
    b.Nop();
    b.Sw(S1, 12, S6);

    EmitDoneMagic(b, kMagicBase + 8u);
  }});

  // 8b. smc_codecache_invalidation (16x repeated RAM code patch WITHOUT PS1 I-cache flush,
  //     stresses CodeCache write-invalidation / MMap write-fault / slowmem backpatch vs CachedInterpreter)
  tests.push_back({"smc_codecache_invalid", 4, kMagicBase + 15u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x80020100u);
    b.Li32(T0, BiosBuilder::I(0x09u, A0, V0, 100));
    b.Sw(T0, 0, S0);
    b.Li32(T0, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.Sw(T0, 4, S0);
    b.Sw(ZERO, 8, S0);

    b.Li32(S1, 0u);
    b.Li32(S2, 20u);
    b.Li32(S3, 1u);
    b.Li32(S4, BiosBuilder::I(0x09u, A0, V0, 0));
    BiosBuilder::Label smc_cc_loop;
    b.Bind(smc_cc_loop);
    b.Or(T0, S4, S3);
    b.Sw(T0, 0, S0);       // un-flushed SMC write!
    b.Li32(A0, 100u);
    b.Jalr(RA, S0);
    b.Nop();
    b.Addu(S1, S1, V0);
    b.Addiu(S3, S3, 1);
    b.Addiu(S2, S2, -1);
    b.Bne(S2, ZERO, smc_cc_loop);
    b.Nop();
    b.Sw(S1, 4, S6);

    EmitDoneMagic(b, kMagicBase + 15u);
  }});

  // 8c. A loop that changes its own first instruction on every pass, often enough to be left to the interpreter in the
  //     end. The address comes out of LO, which the recompiler doesn't look into, so it can't foresee the store. The change
  //     is found by turns at the call and on the way back to the start, while that way is being linked. The last time, when
  //     the block is deleted, is at the call for half of the loops, and at the way back for the others. Run it with freed
  //     memory filled too (see the README).
  tests.push_back({"smc_own_loop", 6, kMagicBase + 21u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S1, 0u);
    b.Li32(V0, 0u);
    for (uint32_t i = 0; i < 4u; i++) {
      b.Li32(S0, 0x80020400u + i * 0x2000u);
      const uint32_t code[] = {
        BiosBuilder::I(0x09u, V0, V0, 1),        // addiu v0, v0, 1: the number changes
        BiosBuilder::R(0u, 0u, T1, 0u, 0x12u),   // mflo t1
        BiosBuilder::I(0x2Bu, T1, T0, 0),        // sw t0, 0(t1)
        BiosBuilder::I(0x09u, T0, T0, 1),
        BiosBuilder::R(S1, V0, S1, 0u, 0x21u),   // addu s1, s1, v0
        BiosBuilder::I(0x09u, S2, S2, 0xFFFFu),
        BiosBuilder::I(0x05u, S2, ZERO, 0xFFF9u),  // bne s2, zero, the start
        0u,
        BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u),
        0u,
      };
      for (uint32_t j = 0; j < std::size(code); j++) {
        b.Li32(T0, code[j]);
        b.Sw(T0, static_cast<int16_t>(j * 4u), S0);
      }
      b.Li32(T0, BiosBuilder::I(0x09u, V0, V0, 2));
      b.Mtlo(S0);
      if (i & 1u) {
        b.Li32(S2, 1u);
        b.Jalr(RA, S0);
        b.Nop();
      }
      b.Li32(S3, 14u);  // 20 changes are the most that are compiled
      BiosBuilder::Label calls;
      b.Bind(calls);
      b.Li32(S2, 2u);
      b.Jalr(RA, S0);
      b.Nop();
      b.Addiu(S3, S3, -1);
      b.Bne(S3, ZERO, calls);
      b.Nop();
      b.Sw(S1, static_cast<int16_t>(4u + i * 4u), S6);
    }

    EmitDoneMagic(b, kMagicBase + 21u);
  }});

  // 9. cop2_gte_full (all 22 opcodes + LWC2/SWC2 + SXYP + IRGB/ORGB + LZCS/LZCR + FLAG + 64-reg dump)
  tests.push_back({"cop2_gte_full", 4, kMagicBase + 9u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x80010600u);
    b.Li32(T0, 0xFFAC0040u); b.Sw(T0, 0, S0);   // VXY0
    b.Li32(T0, 0x00000030u); b.Sw(T0, 4, S0);   // VZ0
    b.Li32(T0, 0x0050FF80u); b.Sw(T0, 8, S0);   // VXY1
    b.Li32(T0, 0x00000050u); b.Sw(T0, 12, S0);  // VZ1
    b.Li32(T0, 0x00400060u); b.Sw(T0, 16, S0);  // VXY2
    b.Li32(T0, 0x00000070u); b.Sw(T0, 20, S0);  // VZ2

    // Load V0/V1/V2 via LWC2
    b.Lwc2(0u, 0, S0);
    b.Lwc2(1u, 4, S0);
    b.Lwc2(2u, 8, S0);
    b.Lwc2(3u, 12, S0);
    b.Lwc2(4u, 16, S0);
    b.Lwc2(5u, 20, S0);
    b.Nop();

    auto SetCtrl = [&](uint32_t reg, uint32_t val) {
      b.Li32(T0, val);
      b.Ctc2(T0, reg);
    };
    SetCtrl(0u, 0x00001000u);
    SetCtrl(1u, 0x10000200u);
    SetCtrl(2u, 0xFE000000u);
    SetCtrl(3u, 0x00000000u);
    SetCtrl(4u, 0x00001000u);
    SetCtrl(5u, 10u); SetCtrl(6u, 0xFFFFFFF6u); SetCtrl(7u, 250u);  // TRX/TRY/TRZ
    SetCtrl(8u, 0x08000400u);
    SetCtrl(9u, 0x03000200u);
    SetCtrl(10u, 0x01000600u);
    SetCtrl(11u, 0x04000500u);
    SetCtrl(12u, 0x00000700u);
    SetCtrl(13u, 0x100u); SetCtrl(14u, 0x80u); SetCtrl(15u, 0x40u);  // BK
    SetCtrl(16u, 0x0C000400u); SetCtrl(17u, 0x02000800u);
    SetCtrl(18u, 0x04000200u); SetCtrl(19u, 0x06000A00u);
    SetCtrl(20u, 0x00000800u);
    SetCtrl(21u, 0x200u); SetCtrl(22u, 0x180u); SetCtrl(23u, 0x100u);  // RFC/GFC/BFC
    SetCtrl(24u, 160u << 16);
    SetCtrl(25u, 120u << 16);
    SetCtrl(26u, 320u);
    SetCtrl(27u, 0xFF00u);
    SetCtrl(28u, 0x01400000u);
    SetCtrl(29u, 0x1000u);
    SetCtrl(30u, 0x0800u);

    b.Li32(T0, 0x38C0A080u); b.Mtc2(T0, 6u);   // RGBC
    b.Li32(T0, 0x00000400u); b.Mtc2(T0, 8u);   // IR0
    b.Li32(T0, 0x00000600u); b.Mtc2(T0, 9u);   // IR1
    b.Li32(T0, 0x00000500u); b.Mtc2(T0, 10u);  // IR2
    b.Li32(T0, 0x00000300u); b.Mtc2(T0, 11u);  // IR3
    b.Nop();

    // All 22 GTE opcodes (including multiple MVMVA variants)
    const uint32_t gte_ops[] = {
      0x0180001u,  // 0x01 RTPS (sf=1)
      0x0280030u,  // 0x30 RTPT (sf=1)
      0x1400006u,  // 0x06 NCLIP
      0x158002Du,  // 0x2D AVSZ3 (sf=1)
      0x168002Eu,  // 0x2E AVSZ4 (sf=1)
      0x0492012u,  // 0x12 MVMVA (sf=1, mx=0 RT, v=0 V0, cv=1 BK, lm=1)
      0x042A412u,  // 0x12 MVMVA (sf=0, mx=1 LLM, v=1 V1, cv=2 FC, lm=0)
      0x04C6812u,  // 0x12 MVMVA (sf=1, mx=2 LCM, v=3 IR, cv=0 TR, lm=0)
      0x178000Cu,  // 0x0C OP (sf=1)
      0x0A00428u,  // 0x28 SQR
      0x0780010u,  // 0x10 DPCS (sf=1)
      0x0980011u,  // 0x11 INTPL (sf=1)
      0x0E80413u,  // 0x13 NCDS (sf=1, lm=1)
      0x1280414u,  // 0x14 CDP (sf=1, lm=1)
      0x0F80416u,  // 0x16 NCDT (sf=1, lm=1)
      0x108041Bu,  // 0x1B NCCS (sf=1, lm=1)
      0x138041Cu,  // 0x1C CC (sf=1, lm=1)
      0x0C8041Eu,  // 0x1E NCS (sf=1, lm=1)
      0x0D80420u,  // 0x20 NCT (sf=1, lm=1)
      0x0680029u,  // 0x29 DCPL (sf=1)
      0x0F8002Au,  // 0x2A DPCT (sf=1)
      0x190003Du,  // 0x3D GPF (sf=1)
      0x1A0003Eu,  // 0x3E GPL (sf=1)
      0x118043Fu,  // 0x3F NCCT (sf=1, lm=1)
    };
    int out_off = 4;
    for (uint32_t op : gte_ops) {
      b.GteCmd(op);
      b.Nop();
      b.Cfc2(V0, 31u);  // FLAG
      b.Mfc2(V1, 25u);  // MAC1
      b.Sw(V0, out_off, S6);
      b.Sw(V1, out_off + 4, S6);
      out_off += 8;
    }

    // SXYP FIFO push & SWC2 readback
    b.Li32(T0, 0x00100020u); b.Mtc2(T0, 15u);
    b.Li32(T0, 0x00300040u); b.Mtc2(T0, 15u);
    b.Swc2(12u, 32, S0);
    b.Swc2(13u, 36, S0);
    b.Swc2(14u, 40, S0);
    b.Swc2(15u, 44, S0);
    b.Lw(V0, 32, S0); b.Sw(V0, out_off, S6); out_off += 4;
    b.Lw(V0, 44, S0); b.Sw(V0, out_off, S6); out_off += 4;

    // IRGB <-> ORGB roundtrip + LZCS/LZCR edge cases
    b.Li32(T0, 0x00002A15u);
    b.Mtc2(T0, 28u);  // IRGB sets IR1..IR3
    b.Nop();
    b.Mfc2(V0, 29u);  // ORGB reads clamped 5-bit RGB from IR1..IR3
    b.Nop();
    b.Sw(V0, out_off, S6); out_off += 4;

    const uint32_t lz_inputs[] = {0u, 1u, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x000F0000u};
    for (uint32_t v : lz_inputs) {
      b.Li32(T0, v);
      b.Mtc2(T0, 30u);  // LZCS
      b.Nop();
      b.Mfc2(V0, 31u);  // LZCR
      b.Nop();
      b.Sw(V0, out_off, S6);
      out_off += 4;
    }

    // FLAG manual write & error bit 31 auto-update
    b.Li32(T0, 0x40000000u);  // mac1_overflow -> sets bit 31
    b.Ctc2(T0, 31u);
    b.Nop();
    b.Cfc2(V0, 31u);
    b.Nop();
    b.Sw(V0, out_off, S6); out_off += 4;

    b.Li32(T0, 0x00001000u);  // ir0_saturated ONLY -> bit 31 = 0!
    b.Ctc2(T0, 31u);
    b.Nop();
    b.Cfc2(V0, 31u);
    b.Nop();
    b.Sw(V0, out_off, S6); out_off += 4;

    // Full 64-reg dump
    for (uint32_t r = 0; r < 32u; r++) {
      b.Mfc2(V0, r);
      b.Nop();
      b.Sw(V0, out_off, S6);
      out_off += 4;
    }
    for (uint32_t r = 0; r < 32u; r++) {
      b.Cfc2(V0, r);
      b.Nop();
      b.Sw(V0, out_off, S6);
      out_off += 4;
    }

    EmitDoneMagic(b, kMagicBase + 9u);
  }});

  // The commands that the recompiler does without the GTE's functions, with random and extreme values, so that many of
  // them give flags. Each result goes into a checksum, which is stored every 64 rounds.
  tests.push_back({"cop2_short_commands", 40, kMagicBase + 20u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    BiosBuilder::Label round, keep_going;
    b.Li32(S0, 0x12345678u);  // the random value
    b.Li32(S1, 0u);           // the checksum
    b.Li32(S2, 0u);           // the round
    b.Addiu(S3, S6, 4);
    const auto random = [&b](uint32_t to) {  // xorshift32
      b.Sll(T8, S0, 13); b.Xor(S0, S0, T8);
      b.Srl(T8, S0, 17); b.Xor(S0, S0, T8);
      b.Sll(T8, S0, 5); b.Xor(S0, S0, T8);
      b.Addu(to, S0, ZERO);
    };
    const auto add = [&b](uint32_t value) {
      b.Sll(T8, S1, 5); b.Addu(S1, S1, T8); b.Xor(S1, S1, value);
    };
    // Every other round has halfwords of 7FFF and 8000 instead.
    const auto operand = [&](uint32_t to) {
      BiosBuilder::Label done;
      random(to);
      b.Andi(T9, S2, 1u);
      b.Beq(T9, ZERO, done);
      b.Nop();
      b.Li32(T9, 0x00010001u);
      b.And(to, to, T9);
      b.Li32(T9, 0x7FFF7FFFu);
      b.Addu(to, to, T9);
      b.Bind(done);
    };
    b.Bind(round);
    for (const uint32_t reg : {12u, 13u, 14u, 16u, 17u, 18u, 19u, 9u, 10u, 11u}) { operand(T0); b.Mtc2(T0, reg); }
    for (const uint32_t reg : {29u, 30u}) {
      operand(T0);
      b.Andi(T1, S2, 2u);  // the scales are usually small
      b.Sll(T1, T1, 2);
      b.Sll(T0, T0, 16);
      b.Srav(T0, T0, T1);
      b.Sra(T0, T0, 16);
      b.Ctc2(T0, reg);
    }
    for (const uint32_t command : {0x1400006u, 0x158002Du, 0x168002Eu}) {
      b.GteCmd(command);
      b.Nop();
      b.Cfc2(V0, 31u);
      b.Mfc2(V1, 24u);
      b.Mfc2(T2, 7u);
      b.Nop();
      add(V0); add(V1); add(T2);
    }
    b.Mfc2(V0, 28u);
    b.Mfc2(V1, 29u);
    b.Nop();
    add(V0); add(V1);
    b.Addiu(S2, S2, 1);
    b.Andi(T0, S2, 0x3Fu);
    b.Bne(T0, ZERO, keep_going);
    b.Nop();
    b.Sw(S1, 0, S3);
    b.Addiu(S3, S3, 4);
    b.Bind(keep_going);
    b.Li32(T0, 64u * 16u);
    b.Bne(S2, T0, round);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 20u);
  }});

  // 10. timers_irq_controller
  tests.push_back({"timers_irq_controller", 4, kMagicBase + 10u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    // Clear I_MASK, ack I_STAT
    b.SwImm32(0x1F801074u, 0x0000u);
    b.SwImm32(0x1F801070u, 0x0000u);

    // Timer 2: reset at target (bit 3), irq at target (bit 4), irq_repeat (bit 6), sysclk/8 (bit 9 = 0x200)
    // Mode = 0x0258, target = 16
    b.SwImm32(0x1F801128u, 16u);
    b.SwImm32(0x1F801124u, 0x0258u);
    b.SwImm32(0x1F801120u, 0u);

    // Enable I_MASK bit 6 (TMR2) = 0x40 (keep SR.IEc=0 so no CPU interrupt exception, just poll I_STAT)
    b.SwImm32(0x1F801074u, 0x0040u);

    // Busy loop for enough cycles that Timer 2 hits target 16 (16 * 8 = 128 sysclk ticks)
    b.Li32(T0, 120u);
    BiosBuilder::Label wait_tmr;
    b.Bind(wait_tmr);
    b.Addiu(T0, T0, -1);
    b.Bne(T0, ZERO, wait_tmr);
    b.Nop();

    b.Li32(S0, 0x1F801070u);
    b.Lw(V0, 0, S0);       // I_STAT should have TMR2 (bit 6) set
    b.Nop();
    b.Sw(V0, 4, S6);
    b.Li32(T1, ~0x40u);
    b.Sw(T1, 0, S0);       // Ack TMR2
    b.Lw(V1, 0, S0);       // I_STAT after ack
    b.Nop();
    b.Sw(V1, 8, S6);
    b.Li32(S1, 0x1F801124u);
    b.Lw(V0, 0, S1);       // Read TMR2 mode (clears reached_target bit 11 on read)
    b.Nop();
    b.Sw(V0, 12, S6);

    EmitDoneMagic(b, kMagicBase + 10u);
  }});

  // 11. dma_otc_and_gpu
  tests.push_back({"dma_otc_and_gpu", 4, kMagicBase + 11u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.SwImm32(0x1F801814u, 0x00000000u);  // GP1 Reset GPU
    b.SwImm32(0x1F801814u, 0x04000002u);  // GP1 DMA dir = CPU->GP0
    b.SwImm32(0x1F8010F0u, 0x0F654B21u);  // DPCR: enable master bit (bit 3) for DMA2 & DMA6 (and DMA0..5 base)

    // Build an OTC 16-entry reverse table ending at 0x8003003C
    b.SwImm32(0x1F8010E0u, 0x0003003Cu);  // DMA6 MADR
    b.SwImm32(0x1F8010E4u, 16u);          // DMA6 BCR = 16 words
    b.SwImm32(0x1F8010E8u, 0x11000002u);  // DMA6 CHCR: start + busy + reverse

    b.Li32(S0, 0x1F8010E8u);
    b.Li32(T1, 0x01000000u);
    BiosBuilder::Label wait_otc;
    b.Bind(wait_otc);
    b.Lw(T0, 0, S0);
    b.Nop();
    b.And(T0, T0, T1);
    b.Bne(T0, ZERO, wait_otc);
    b.Nop();

    // Verify generated OTC table at 0x80030000..0x8003003C
    b.Li32(S1, 0x80030000u);
    for (int i = 0; i < 16; i++) {
      b.Lw(V0, i * 4, S1);
      b.Nop();
      b.Sw(V0, 4 + i * 4, S6);
    }

    // Build a tiny GPU linked-list packet at 0x80031000 -> 0x80031020 -> end (0x00FFFFFF)
    b.SwImm32(0x80031000u, (4u << 24) | 0x00031020u);
    b.SwImm32(0x80031004u, 0xE1000400u);
    b.SwImm32(0x80031008u, 0x02112233u);  // FillRect
    b.SwImm32(0x8003100Cu, 0x00100010u);
    b.SwImm32(0x80031010u, 0x00200020u);

    b.SwImm32(0x80031020u, (1u << 24) | 0x00FFFFFFu);
    b.SwImm32(0x80031024u, 0xE6000001u);

    b.SwImm32(0x1F8010A0u, 0x00031000u);  // DMA2 MADR
    b.SwImm32(0x1F8010A4u, 0u);
    b.SwImm32(0x1F8010A8u, 0x01000401u);  // DMA2 CHCR: busy, linked-list, RAM->GPU

    b.Li32(S0, 0x1F8010A8u);
    b.Li32(T1, 0x01000000u);
    BiosBuilder::Label wait_gpu_dma;
    b.Bind(wait_gpu_dma);
    b.Lw(T0, 0, S0);
    b.Nop();
    b.And(T0, T0, T1);
    b.Bne(T0, ZERO, wait_gpu_dma);
    b.Nop();

    // Wait until GPU finishes FillRect + E6 command (ready_for_cmd bit 26 & ready_for_dma bit 28)
    b.Li32(S2, 0x1F801814u);
    b.Li32(T2, 0x14000000u);
    BiosBuilder::Label wait_gpu_idle;
    b.Bind(wait_gpu_idle);
    b.Lw(V0, 0, S2);
    b.Nop();
    b.And(T0, V0, T2);
    b.Bne(T0, T2, wait_gpu_idle);
    b.Nop();

    b.Li32(T3, 0x7FFFFFFFu);  // mask out bit 31 interlace/odd-line parity (cycle-phase dependent)
    b.And(V0, V0, T3);
    b.Sw(V0, 68, S6);

    EmitDoneMagic(b, kMagicBase + 11u);
  }});

  // 12. spu_ram_and_voices
  tests.push_back({"spu_ram_and_voices", 4, kMagicBase + 12u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x1F801C00u);
    // Enable SPU, unmuted, stop transfer first
    b.Li32(T0, 0xC000u);
    b.Sh(T0, 0x1AA, S0);  // SPUCNT
    b.Li32(T0, 0x0004u);
    b.Sh(T0, 0x1AC, S0);  // transfer control

    // Write 16 halfwords to SPU RAM at 0x1000 * 8 = 0x8000 via manual FIFO write
    b.Li32(T0, 0x1000u);
    b.Sh(T0, 0x1A6, S0);  // transfer addr
    for (int i = 0; i < 16; i++) {
      b.Li32(T0, 0xA500u + static_cast<uint32_t>(i) * 17u);
      b.Sh(T0, 0x1A8, S0);
    }
    // Select ManualWrite mode (bits 5:4 = 1 -> 0xC010)
    b.Li32(T0, 0xC010u);
    b.Sh(T0, 0x1AA, S0);

    // Wait for SPUSTAT busy bit (bit 10) to clear (insert Nop for MIPS load delay!)
    BiosBuilder::Label wait_spu;
    b.Bind(wait_spu);
    b.Lhu(T0, 0x1AE, S0);
    b.Nop();
    b.Andi(T0, T0, 0x0400u);
    b.Bne(T0, ZERO, wait_spu);
    b.Nop();

    // Configure Voice 0 registers + key-on, read back regs + SPUSTAT
    b.Li32(T0, 0x3FFFu);
    b.Sh(T0, 0x00, S0);
    b.Sh(T0, 0x02, S0);
    b.Li32(T0, 0x1000u);
    b.Sh(T0, 0x04, S0);
    b.Sh(T0, 0x06, S0);
    b.Li32(T0, 0x80FFu);
    b.Sh(T0, 0x08, S0);
    b.Li32(T0, 0x0001u);
    b.Sw(T0, 0x188, S0);  // Key on voice 0

    b.Lhu(V0, 0x1AA, S0); b.Nop(); b.Sw(V0, 4, S6);
    b.Lhu(V0, 0x1AE, S0); b.Nop(); b.Sw(V0, 8, S6);
    b.Lhu(V0, 0x04, S0);  b.Nop(); b.Sw(V0, 12, S6);
    b.Lhu(V0, 0x06, S0);  b.Nop(); b.Sw(V0, 16, S6);

    EmitDoneMagic(b, kMagicBase + 12u);
  }});

  // 13. mdec_decode (quant + scale tables + 24-bit macroblock decode via CPU I/O)
  tests.push_back({"mdec_decode", 4, kMagicBase + 13u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x1F801820u);  // MDEC data/cmd (0), ctrl/stat (4)
    b.Li32(T0, 0x80000000u);
    b.Sw(T0, 4, S0);          // Soft reset

    // Command 2: SetIqTab (Y + UV = 32 words = 64 bytes)
    b.Li32(T0, 0x40000001u);
    b.Sw(T0, 0, S0);
    for (uint32_t i = 0; i < 32u; i++) {
      b.Li32(T0, 0x08080808u + (i & 7u) * 0x01010101u);
      b.Sw(T0, 0, S0);
    }

    // Command 3: SetScale (32 words = 64 halfwords)
    b.Li32(T0, 0x60000000u);
    b.Sw(T0, 0, S0);
    for (uint32_t i = 0; i < 32u; i++) {
      uint32_t val = (i == 0 || i == 4 || i == 8) ? 0x20002000u : 0x0400FC00u;
      b.Li32(T0, val);
      b.Sw(T0, 0, S0);
    }

    // Command 1: DecodeMacroblock 24-bit unsigned (depth=2 -> bits 28:27 = 2 -> 0x30000000), 12 words (6 blocks * 2 words)
    b.Li32(T0, 0x3000000Cu);
    b.Sw(T0, 0, S0);
    // Feed 6 minimal blocks: each block has DC q=8/dc=0x20 (0x2020) + EOB (0xFE00) -> 0xFE002020 + 0xFE00FE00
    for (int blk = 0; blk < 6; blk++) {
      b.Li32(T0, 0xFE001020u + static_cast<uint32_t>(blk * 4));
      b.Sw(T0, 0, S0);
      b.Li32(T0, 0xFE00FE00u);
      b.Sw(T0, 0, S0);
    }

    // Poll MDECSTAT bit 31 (data_out_fifo_empty) until CopyOutBlock fires (Nop for load delay!), then read 192 words
    BiosBuilder::Label wait_mdec_ready;
    b.Bind(wait_mdec_ready);
    b.Lw(V0, 4, S0);
    b.Nop();
    b.Bltz(V0, wait_mdec_ready);
    b.Nop();

    b.Li32(T2, 192u);
    b.Li32(T3, 0u);  // rolling hash
    BiosBuilder::Label mdec_read;
    b.Bind(mdec_read);
    b.Lw(V0, 0, S0);
    b.Sll(T5, T3, 5);
    b.Addu(T3, T3, T5);
    b.Xor(T3, T3, V0);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, mdec_read);
    b.Nop();

    b.Sw(T3, 4, S6);
    b.Lw(V1, 4, S0);  // MDEC status after drain
    b.Nop();
    b.Sw(V1, 8, S6);

    EmitDoneMagic(b, kMagicBase + 13u);
  }});

  // 14. fastmem_mixed_io_stress (RAM, Scratchpad, BIOS, MMIO interleaved in hot loop)
  tests.push_back({"fastmem_mixed_io_stress", 4, kMagicBase + 14u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(S0, 0x80018000u);  // RAM buffer
    b.Li32(S1, 0x1F800200u);  // Scratchpad
    b.Li32(S2, 0xBFC00000u);  // BIOS ROM
    b.Li32(S3, 0x1F801074u);  // I_MASK MMIO

    // Dynamically compute pointer in loop that alternates RAM <-> Scratchpad <-> BIOS <-> MMIO
    b.Li32(T0, 0u);  // idx
    b.Li32(T1, 64u);
    b.Li32(T2, 0x13579BDFu);  // checksum
    BiosBuilder::Label loop;
    b.Bind(loop);
    b.Sll(T3, T0, 2);
    b.Addu(T4, S0, T3);
    b.Sw(T2, 0, T4);          // RAM write
    b.Lw(V0, 0, T4);          // RAM read
    b.Addu(T5, S1, T3);
    b.Sw(V0, 0, T5);          // Scratchpad write
    b.Lw(V1, 0, T5);          // Scratchpad read
    b.Addu(A0, S2, T3);
    b.Lw(A1, 0, A0);          // BIOS ROM read
    b.Sw(T0, 0, S3);          // I_MASK write (MMIO)
    b.Lw(A2, 0, S3);          // I_MASK read (MMIO)
    b.Xor(T2, T2, V1);
    b.Addu(T2, T2, A1);
    b.Xor(T2, T2, A2);
    b.Addiu(T0, T0, 1);
    b.Bne(T0, T1, loop);
    b.Nop();

    b.Sw(ZERO, 0, S3);
    b.Sw(T2, 4, S6);

    EmitDoneMagic(b, kMagicBase + 14u);
  }});

  // 15. ram_page_reads (every 4 KiB page of RAM, by constant and by register, in every segment and mirror)
  tests.push_back({"ram_page_reads", 6, kMagicBase + 15u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    // Word 0x40 of page N = 0x5A000000 + N * 0x01010101. The page the results are in is left alone.
    b.Li32(T0, 0x80000040u);
    b.Li32(T1, 512u);
    b.Li32(T2, 0x5A000000u);
    b.Li32(T3, 0x01010101u);
    b.Li32(T6, 0x80010040u);
    BiosBuilder::Label fill, skip;
    b.Bind(fill);
    b.Beq(T0, T6, skip);
    b.Nop();
    b.Sw(T2, 0, T0);
    b.Bind(skip);
    b.Addu(T2, T2, T3);
    b.Addiu(T1, T1, -1);
    b.Bne(T1, ZERO, fill);
    b.Addiu(T0, T0, 0x1000);

    // Constant addresses.
    b.Li32(T4, 0x12345678u);
    static const uint32_t kBases[] = {0x00000000u, 0x80000000u, 0xA0000000u, 0x00200000u, 0x80600000u, 0xA0400000u};
    for (uint32_t base : kBases) {
      const uint32_t step = (base & 0x00FFFFFFu) ? 37u : (base == 0 ? 1u : 5u);
      for (uint32_t page = 0; page < 512u; page += step) {
        if (page == 16u) continue;
        const uint32_t addr = base + page * 0x1000u + ((page & 1u) ? 0x42u : 0x40u);
        b.Lui(T5, ((addr + 0x8000u) >> 16) & 0xFFFFu);
        if (page & 1u) b.Lhu(V0, static_cast<int16_t>(addr & 0xFFFFu), T5);
        else b.Lw(V0, static_cast<int16_t>(addr & 0xFFFFu), T5);
        b.Sll(T7, T4, 3);
        b.Addu(T4, T4, T7);
        b.Xor(T4, T4, V0);
      }
    }
    b.Sw(T4, 4, S6);

    // The same addresses out of a register, all pages including the ends of each mirror.
    for (uint32_t i = 0; i < 12u; i++) {
      const uint32_t base = (i / 4u == 0 ? 0u : (i / 4u == 1u ? 0x80000000u : 0xA0000000u)) + (i % 4u) * 0x200000u;
      b.Li32(T0, base + 0x40u);
      b.Li32(T1, 512u);
      b.Li32(T4, 0x9E3779B9u + i);
      b.Li32(T6, base + 0x10040u);
      BiosBuilder::Label loop, over;
      b.Bind(loop);
      b.Beq(T0, T6, over);
      b.Nop();
      b.Lw(V0, 0, T0);
      b.Lbu(V1, 3, T0);
      b.Sll(T7, T4, 3);
      b.Addu(T4, T4, T7);
      b.Xor(T4, T4, V0);
      b.Addu(T4, T4, V1);
      b.Bind(over);
      b.Addiu(T1, T1, -1);
      b.Bne(T1, ZERO, loop);
      b.Addiu(T0, T0, 0x1000);
      b.Sw(T4, 8 + static_cast<int32_t>(i) * 4, S6);
    }
    EmitDoneMagic(b, kMagicBase + 15u);
  }});

  // Random programs. The names are static because a test keeps a plain pointer.
  static const char* const kFuzzNames[] = {"fuzz_0", "fuzz_1", "fuzz_2", "fuzz_3", "fuzz_4", "fuzz_5", "fuzz_6", "fuzz_7"};
  for (uint32_t i = 0; i < g_fuzz_count; i++) {
    const uint32_t seed = g_fuzz_seed + i;
    tests.push_back({kFuzzNames[i % 8u], 10, kMagicBase + 0x100u + i, false, true,
                     [seed, i](BiosBuilder& b) { BuildFuzzProgram(b, seed, kMagicBase + 0x100u + i, false); }});
    static const char* const kFuzzIrqNames[] = {"fuzz_irq_0", "fuzz_irq_1", "fuzz_irq_2", "fuzz_irq_3",
                                                "fuzz_irq_4", "fuzz_irq_5", "fuzz_irq_6", "fuzz_irq_7"};
    tests.push_back({kFuzzIrqNames[i % 8u], 16, kMagicBase + 0x200u + i, false, true,
                     [seed, i](BiosBuilder& b) { BuildFuzzProgram(b, seed, kMagicBase + 0x200u + i, true); }});
  }

  // 16. cache_isolated_access (loads and stores in blocks that cannot know the data cache is isolated)
  // Functions that share their pages with data, rewritten in every way there is. They run uncached, so that the
  // interpreter sees the new code at once as well.
  tests.push_back({"code_beside_data", 6, kMagicBase + 18u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kSpan = 0x3FFF0u;    // 8 instructions over the end of a page, whatever its size
    constexpr uint32_t kBefore = 0x3FE00u;  // in the first of the two pages
    constexpr uint32_t kAfter = 0x40100u;   // in the second one
    constexpr uint32_t kTable = 0x40120u;   // two instructions that a DMA turns into others, after a word of data
    constexpr uint32_t kCached = 0x80000000u, kUncached = 0xA0000000u, kMirror = 0x00200000u;
    const auto addiu = [](uint32_t rs, uint32_t imm) { return BiosBuilder::I(0x09u, rs, V0, imm); };
    const uint32_t jr_ra = BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u);

    const uint32_t span[8] = {addiu(A0, 1), addiu(V0, 2), addiu(V0, 4), 0u, addiu(V0, 8), addiu(V0, 16), jr_ra, addiu(V0, 32)};
    for (uint32_t i = 0; i < 8; i++)
      b.SwImm32(kCached + kSpan + i * 4, span[i]);
    for (const uint32_t address : {kBefore, kAfter}) {
      b.SwImm32(kCached + address, addiu(A0, 64));
      b.SwImm32(kCached + address + 4, jr_ra);
      b.SwImm32(kCached + address + 8, 0u);
    }
    b.SwImm32(kCached + kTable + 12, jr_ra);
    b.SwImm32(kCached + kTable + 16, 0u);
    b.SwImm32(0x1F8010F0u, 0x0F654B21u);

    b.Li32(S0, 0u);          // pass
    b.Li32(S1, kFuzzLog);
    b.Li32(S2, kCached + kSpan);
    BiosBuilder::Label loop;
    b.Bind(loop);

    // Data beside the code: another place and size on every pass.
    b.Andi(T1, S0, 0x3Cu);
    b.Addu(T1, T1, S2);
    b.Sw(S0, 0x90, T1);
    b.Sb(S0, 0x51, T1);
    b.Sh(S0, -0x92, T1);
    // The same code once more.
    b.SwImm32(kCached + kAfter + 4, jr_ra);
    // The code the DMA has overwritten.
    b.Li32(T2, kCached + kTable);
    b.Li32(T0, addiu(V0, 0));
    b.Or(T0, T0, S0);
    b.Sw(T0, 4, T2);
    b.Sw(T0, 8, T2);

    const auto on_pass = [&b](uint32_t pass, const std::function<void()>& body) {
      BiosBuilder::Label skip;
      b.Andi(T1, S0, 7u);
      b.Addiu(T1, T1, static_cast<uint16_t>(-static_cast<int32_t>(pass)));
      b.Bne(T1, ZERO, skip);
      b.Nop();
      body();
      b.Bind(skip);
    };
    const auto patch = [&b](uint32_t address, uint32_t instruction) {
      b.Li32(T0, instruction);
      b.Or(T0, T0, S0);
      b.Li32(T2, address);
      b.Sw(T0, 0, T2);
    };
    on_pass(0, [&] { patch(kCached + kSpan, addiu(A0, 0)); });
    on_pass(1, [&] {
      b.Li32(T2, kUncached + kSpan + 16);
      b.Sh(S0, 0, T2);
    });
    on_pass(2, [&] {
      b.Li32(T2, kCached + kAfter);
      b.Sb(S0, 0, T2);
    });
    on_pass(3, [&] { patch(kCached + kMirror + kBefore, addiu(A0, 0)); });
    on_pass(4, [&] { patch(kCached + kSpan + 28, addiu(V0, 0)); }); // the last instruction
    on_pass(5, [&] { patch(kCached + kSpan + 4, addiu(V0, 0)); });

    const auto call = [&b](uint32_t address) {
      b.Li32(T9, address);
      b.Li32(A0, 0x1000u);
      b.Addu(V0, A0, ZERO);
      b.Jalr(RA, T9);
      b.Nop();
      b.Sw(V0, 0, S1);
      b.Addiu(S1, S1, 4);
    };
    call(kUncached + kSpan);
    call(kUncached + kBefore);
    call(kUncached + kAfter);
    call(kUncached + kMirror + kAfter);
    call(kUncached + kTable + 4);
    on_pass(6, [&] {
      b.SwImm32(0x1F8010E0u, kTable + 8);
      b.SwImm32(0x1F8010E4u, 3u);
      b.SwImm32(0x1F8010E8u, 0x11000002u);
      b.Li32(T2, 0x1F8010E8u);
      b.Li32(T1, 0x01000000u);
      BiosBuilder::Label wait;
      b.Bind(wait);
      b.Lw(T0, 0, T2);
      b.Nop();
      b.And(T0, T0, T1);
      b.Bne(T0, ZERO, wait);
      b.Nop();
      call(kUncached + kTable + 4);
    });

    b.Addiu(S0, S0, 1);
    b.Addiu(T1, S0, static_cast<uint16_t>(-100));
    b.Bne(T1, ZERO, loop);
    b.Nop();
    b.Sw(S1, 4, S6);
    b.Sw(V0, 8, S6);
    EmitDoneMagic(b, kMagicBase + 18u);
  }});
  // Code changed through every address the RAM has: before anything else used that mirror, after data beside the code went
  // through it, and once more after the page was compiled again. The addresses come out of memory, so the recompiler
  // doesn't know them, and every store is an instruction of its own.
  tests.push_back({"code_through_mirrors", 6, kMagicBase + 25u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kCode = 0x21000u, kOther = 0x24000u, kPointers = 0x80022000u;
    static const uint32_t kViews[] = {0x80600000u, 0x00000000u, 0x00200000u, 0xA0400000u, 0x80000000u, 0x80200000u,
                                      0x00600000u, 0xA0000000u, 0x80400000u, 0xA0600000u, 0x00400000u, 0xA0200000u};
    b.SwImm32(0x80000000u + kCode, BiosBuilder::I(0x09u, A0, V0, 0));
    b.SwImm32(0x80000000u + kCode + 4, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.SwImm32(0x80000000u + kCode + 8, 0u);
    for (uint32_t i = 0; i < std::size(kViews); i++)
      b.SwImm32(kPointers + i * 4u, kViews[i] + kCode);
    b.Li32(S0, 0xA0000000u + kCode);  // uncached, so that the interpreter sees the changes at once as well
    b.Li32(S1, 0u);
    b.Li32(S2, kPointers);
    b.Li32(A0, 0x1000u);
    b.Jalr(RA, S0);
    b.Nop();

    uint32_t number = 1;
    const auto check = [&b] {
      b.Jalr(RA, S0);
      b.Nop();
      b.Sll(T7, S1, 3);
      b.Addu(S1, S1, T7);
      b.Xor(S1, S1, V0);
    };
    const auto change = [&](uint32_t view) {
      b.Lw(T2, static_cast<int16_t>(view * 4u), S2);
      b.Li32(T0, BiosBuilder::I(0x09u, A0, V0, static_cast<uint16_t>(number++ * 0x25u)));
      b.Sw(T0, 0, T2);
      check();
    };
    for (uint32_t round = 0; round < 3u; round++) {
      for (uint32_t i = 0; i < std::size(kViews); i++) {
        if (round != 0u || (i & 1u)) {
          // Data in the page of the code and in another one.
          b.Lw(T2, static_cast<int16_t>(i * 4u), S2);
          b.Li32(T0, 0x01010101u * (i + 1u + round * 16u));
          b.Sw(T0, static_cast<int16_t>(kOther - kCode + i * 4u), T2);
          b.Sb(T0, static_cast<int16_t>(0x200u + i), T2);
          b.Lw(T1, static_cast<int16_t>(kOther - kCode + ((i * 7u) % 12u) * 4u), T2);
          b.Lhu(T3, 0x200, T2);
          b.Addu(S1, S1, T1);
          b.Addu(S1, S1, T3);
        }
        change(i);
      }
      b.Sw(S1, static_cast<int16_t>(4u + round * 4u), S6);
    }
    EmitDoneMagic(b, kMagicBase + 25u);
  }});
  // Loads and stores that follow each other through the same register, while that register changes in every way it can:
  // written by an instruction, by a load that is still on its way, by itself, by a link. The addresses go over the end of
  // the address space and back in, from RAM to the scratchpad and to a timer, and are used with the cache isolated.
  tests.push_back({"shared_base_register", 6, kMagicBase + 28u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kTable = 0x80022000u, kNodes = 0x80030000u;
    static const uint32_t kBases[] = {0x80031000u, 0xFFFFF800u, 0x00031000u, 0x1F800100u, 0xA0032000u,
                                      0x1F7FFFF0u, 0x1F801120u, 0x807FF000u, 0x80031000u, 0xFFFFFFF0u};
    b.Li32(S1, 0u);
    b.Li32(S2, kTable);
    for (uint32_t i = 0; i < std::size(kBases); i++)
      b.SwImm32(kTable + i * 4u, kBases[i]);
    for (uint32_t i = 0; i < 64u; i++)
      b.SwImm32(kNodes + i * 4u, (i % 4u == 1u) ? (kNodes + ((i * 5u + 16u) % 48u & ~3u) * 4u) : (0x9E3779B9u * (i + 1u)));
    b.Li32(S3, 0u);
    BiosBuilder::Label again;
    b.Bind(again);
    const auto mix = [&b](uint32_t r) {
      b.Sll(T7, S1, 5);
      b.Addu(S1, S1, T7);
      b.Xor(S1, S1, r);
    };
    // A list, where the register that is read through is loaded through itself.
    b.Li32(T0, kNodes);
    for (uint32_t i = 0; i < 4u; i++) {
      b.Lw(T1, 8, T0);
      b.Lw(T0, 4, T0);
      b.Lw(T2, 12, T0);  // still the node before
      b.Lw(T3, 8, T0);   // the next one
      b.Lhu(T4, 14, T0);
      mix(T1); mix(T2); mix(T3); mix(T4);
    }
    // Pointers that the recompiler doesn't know, with everything in one block.
    for (uint32_t i = 0; i < std::size(kBases); i++) {
      const bool wraps = kBases[i] >= 0xFFFF0000u, timer = kBases[i] == 0x1F801120u, edge = kBases[i] == 0x1F7FFFF0u;
      const int32_t off = wraps ? 0x900 : (timer ? 0 : (edge ? 0x20 : 0x40));
      b.Lw(T0, static_cast<int32_t>(i * 4u), S2);
      b.Li32(T5, 0x01020304u + i);
      b.Addu(T5, T5, S1);
      if (timer) {
        b.Lhu(T1, 4, T0);
        b.Lhu(T2, 8, T0);
        b.Nop();
        continue;
      }
      b.Sw(T5, off, T0);
      b.Sh(T5, off + 6, T0);
      b.Sb(T5, off + 9, T0);
      b.Lw(T1, off, T0);
      b.Lh(T2, off + 6, T0);
      b.Lb(T3, off + 9, T0);
      b.Lbu(T4, off + 1, T0);
      mix(T1); mix(T2); mix(T3); mix(T4);
      b.Addiu(T0, T0, 8);           // the register moves on
      b.Sw(S1, off - 4, T0);
      b.Lw(T1, off - 8, T0);
      b.Lw(T2, off - 4, T0);
      b.Or(T6, T0, ZERO);           // three of them at once
      b.Addiu(FP, T0, 16);
      b.Sw(T1, off + 4, T6);
      b.Sw(T2, off + 8, FP);
      b.Sw(S1, off + 12, T0);
      b.Lw(T1, off + 4, T0);
      b.Lw(T2, off + 8, FP);
      b.Lw(T3, off + 12, T6);
      b.Lw(T4, off + 24, T6);
      mix(T1); mix(T2); mix(T3); mix(T4);
    }
    // The cache is isolated between two accesses, and the next store doesn't reach the RAM. Not the first time, which is
    // when the recompiler sees this code.
    b.Lw(T0, 0, S2);
    b.Li32(T5, 0x55AA1234u);
    b.Mfc0(T3, 12u);
    b.Andi(T4, S3, 1u);
    b.Sll(T4, T4, 16u);
    b.Or(T4, T3, T4);
    b.Sw(T5, 0x80, T0);
    b.Sw(S1, 0x84, T0);
    b.Mtc0(T4, 12u);
    b.Nop();
    b.Sw(ZERO, 0x80, T0);
    b.Sw(ZERO, 0x84, T0);
    b.Mtc0(T3, 12u);
    b.Nop();
    b.Lw(T1, 0x80, T0);
    b.Lw(T2, 0x84, T0);
    b.Nop();
    mix(T1); mix(T2);
    // A link into the register, which the delay slot uses.
    b.Lw(RA, 0, S2);
    b.Nop();
    b.Lw(T1, 0x80, RA);
    b.Lw(T2, 0x84, RA);
    b.Bgezal(ZERO, 1);
    b.Lw(T3, 4, RA);
    b.Nop();
    mix(T1); mix(T2); mix(T3);
    b.Addiu(S3, S3, 1);
    b.Slti(T0, S3, 6);
    b.Bne(T0, ZERO, again);
    b.Sw(S1, 4, S6);
    EmitDoneMagic(b, kMagicBase + 28u);
  }});
  // Functions that run with the scratchpad first, so that the recompiler takes them for ones that work with it, and then
  // with everything else: the scratchpad in KSEG0, the RAM, a timer, and again the scratchpad with the cache isolated.
  // Timer 2 shows the cycles, as the scratchpad takes none.
  tests.push_back({"scratchpad_first", 6, kMagicBase + 30u, false, true, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kTable = 0x80022000u;
    static const uint32_t kBases[][2] = {
      {0x1F800100u, 0x1F800200u}, {0x1F800100u, 0x1F800200u}, {0x9F800110u, 0x1F800240u}, {0x80031000u, 0x1F800200u},
      {0x1F800120u, 0x80032000u}, {0x00031000u, 0xA0032000u}, {0x1F801120u, 0x1F800280u}, {0x1F800000u, 0x1F8003D0u},
      {0x80031000u, 0x1F801120u}, {0x9F800100u, 0x9F800300u}, {0x1F800100u, 0x1F800200u}};
    for (uint32_t i = 0; i < std::size(kBases); i++) {
      b.SwImm32(kTable + i * 8u, kBases[i][0]);
      b.SwImm32(kTable + i * 8u + 4u, kBases[i][1]);
    }
    const auto mix = [&b](uint32_t r) {
      b.Sll(T7, S1, 5);
      b.Addu(S1, S1, T7);
      b.Xor(S1, S1, r);
    };
    b.Li32(S0, 0x1F801120u);
    b.Li32(S1, 0x13579BDFu);
    b.Li32(S3, 0u);
    BiosBuilder::Label over, round, call, normal;
    b.Beq(ZERO, ZERO, over);
    b.Nop();

    // Only the register that a timer has as well.
    const uint32_t first = b.CurrentAddr();
    b.Addiu(T5, S1, 0x111);
    b.Sw(T5, 8, A0);
    b.Lw(T1, 8, A0);
    b.Sh(S1, 8, A0);
    b.Lhu(T2, 8, A0);
    b.Lw(T3, 8, A1);
    b.Sw(T1, 8, A1);
    b.Lh(T4, 8, A1);
    mix(T1); mix(T2); mix(T3); mix(T4);
    b.Jr(RA);
    b.Nop();

    // Every size, with and without an offset, through two registers that change.
    const uint32_t second = b.CurrentAddr();
    b.Sw(S1, 0, A0);
    b.Sw(S3, 0x10, A1);
    b.Lb(T1, 1, A0);
    b.Lbu(T2, 0x11, A1);
    b.Sb(S1, 0x15, A0);
    b.Sh(S1, 0x1A, A1);
    b.Lh(T3, 2, A0);
    b.Lhu(T4, 0x1A, A1);
    mix(T1); mix(T2); mix(T3); mix(T4);
    b.Swl(S1, 0x22, A0);
    b.Swr(S1, 0x25, A0);
    b.Lwl(T1, 0x22, A0);
    b.Lwr(T1, 0x1B, A1);
    b.Lw(T2, 0x20, A0);
    b.Addiu(A0, A0, 4);
    b.Lw(T3, 0x20, A0);
    b.Lw(T4, 0, A1);
    b.Lw(A1, 0, A0);
    b.Sw(S1, 0x24, A0);
    mix(T1); mix(T2); mix(T3); mix(T4); mix(A1);
    b.Jr(RA);
    b.Lw(T1, 0x24, A0);

    // This one never sees anything but the scratchpad, first as usual and later with the cache isolated.
    const uint32_t third = b.CurrentAddr();
    b.Sw(S1, 0x44, A0);
    b.Sh(S1, 0x40, A0);
    b.Sb(S1, 0, A1);
    b.Lw(T1, 0x44, A0);
    b.Lhu(T2, 0x40, A0);
    b.Lbu(T3, 0, A1);
    b.Lwc2(0u, 0x44, A0);
    b.Swc2(0u, 0x48, A0);
    b.Jr(RA);
    b.Lw(T4, 0x48, A0);

    b.Bind(over);
    b.Sw(ZERO, 4, S0);
    b.Bind(round);
    b.Li32(S2, kTable);
    b.Li32(S4, 0u);
    b.Bind(call);
    b.Lw(A0, 0, S2);
    b.Lw(A1, 4, S2);
    // The store with the cache isolated is for the last pair of the later rounds, which is the one of the first call.
    b.Mfc0(S5, 12u);
    b.Slti(T4, S4, static_cast<int32_t>(std::size(kBases)) - 1);
    b.Xori(T4, T4, 1u);
    b.Sltu(T5, ZERO, S3);
    b.And(T4, T4, T5);
    b.Sll(T4, T4, 16u);
    b.Or(T4, T4, S5);
    b.Mtc0(T4, 12u);
    b.Nop();
    b.Lhu(S7, 0, S0);
    b.Li32(T9, first);
    b.Jalr(RA, T9);
    b.Nop();
    b.Mtc0(S5, 12u);
    b.Lw(A0, 0, S2);
    b.Lw(A1, 4, S2);
    b.Li32(T4, 0x1F801120u);
    b.Beq(A0, T4, normal);
    b.Nop();
    b.Beq(A1, T4, normal);
    b.Nop();
    b.Li32(T9, second);
    b.Jalr(RA, T9);
    b.Nop();
    mix(T1);
    b.Bind(normal);
    b.Lhu(T4, 0, S0);
    b.Nop();
    b.Subu(T4, T4, S7);
    b.Andi(T4, T4, 0xFFFFu);
    mix(T4);
    b.Addiu(S4, S4, 1);
    b.Slti(T0, S4, static_cast<int32_t>(std::size(kBases)));
    b.Bne(T0, ZERO, call);
    b.Addiu(S2, S2, 8);
    b.Li32(T9, third);
    b.Li32(A0, 0x1F800300u);
    b.Li32(A1, 0x9F800350u);
    b.Mfc0(S5, 12u);
    b.Slti(T4, S3, 2);
    b.Xori(T4, T4, 1u);
    b.Sll(T4, T4, 16u);
    b.Or(T4, T4, S5);
    b.Mtc0(T4, 12u);
    b.Nop();
    b.Jalr(RA, T9);
    b.Nop();
    b.Mtc0(S5, 12u);
    b.Nop();
    mix(T1); mix(T2); mix(T3); mix(T4);
    b.Addiu(S3, S3, 1);
    b.Slti(T0, S3, 5);
    b.Bne(T0, ZERO, round);
    b.Sw(S1, 4, S6);
    EmitDoneMagic(b, kMagicBase + 30u);
  }});
  // Unaligned accesses over the end of the RAM. The interpreter raises exceptions that the recompiler leaves out, so what
  // they load is thrown away: this asks that nothing beyond the RAM is touched, and that the last words are right.
  tests.push_back({"ram_end", 6, kMagicBase + 27u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    constexpr uint32_t kPointers = 0x80022000u, kLog = 0x80010200u;
    // The last mirror first: the others put one after the RAM where the next word is found.
    static const uint32_t kViews[] = {0x807FFFFCu, 0x007FFFFCu, 0x801FFFFCu, 0x001FFFFCu, 0x803FFFFCu, 0x005FFFFCu, 0xA01FFFFCu};
    b.SwImm32(0x80000000u, 0x01234567u);
    for (uint32_t i = 0; i < std::size(kViews); i++)
      b.SwImm32(kPointers + i * 4u, kViews[i]);
    b.Li32(S0, 0u);
    b.Li32(S1, 0x13579BDFu);
    b.Li32(S2, kPointers);
    BiosBuilder::Label loop;
    b.Bind(loop);
    for (uint32_t i = 0; i < std::size(kViews); i++) {
      b.Lw(T2, static_cast<int16_t>(i * 4u), S2);
      b.Li32(T3, 0x5A5A5A5Au);
      b.Lw(T1, 2, T2);
      b.Lw(T1, 3, T2);
      b.Lh(T1, 3, T2);
      b.Lhu(T1, 3, T2);
      b.Li32(S7, kLog);
      b.Sw(T3, 2, T2);
      b.Sh(T3, 3, T2);
      b.Li32(T1, 0x01010101u * (i + 1u));
      b.Addu(T1, T1, S0);
      b.Sw(T1, 0, T2);  // the word and the one after it are as they were
      b.SwImm32(0x80000000u, 0x01234567u);
      b.Li32(S7, kLog);
      for (const uint32_t offset : {0u, 2u, 3u}) {
        if (offset == 0u)
          b.Lw(V0, 0, T2);
        else if (offset == 2u)
          b.Lhu(V0, 2, T2);
        else
          b.Lbu(V0, 3, T2);
        b.Sll(T6, S1, 5);
        b.Addu(S1, S1, T6);
        b.Xor(S1, S1, V0);
      }
    }
    b.Addiu(S0, S0, 1);
    b.Li32(T5, 4u);
    b.Bne(S0, T5, loop);
    b.Nop();
    for (uint32_t i = 0; i < 16u; i++)
      b.SwImm32(kLog + i * 4u, 0u);
    for (const uint32_t reg : {AT, V1, T9, K0, K1})  // those of the exception handler
      b.Li32(reg, 0u);
    b.Sw(S1, 4, S6);
    EmitDoneMagic(b, kMagicBase + 27u);
  }});
  tests.push_back({"idle_wait_loops", 6, kMagicBase + 17u, false, true, [](BiosBuilder& b) { BuildIdleLoopProgram(b, kMagicBase + 17u); }});

  for (uint32_t seed = 0; seed < 4; seed++) {
    static constexpr const char* kNames[] = {"spu_irq_0", "spu_irq_1", "spu_irq_2", "spu_irq_3"};
    const uint32_t spu_magic = kMagicBase + 0x20u + seed;
    tests.push_back({kNames[seed], 180, spu_magic, false, true,
                     [seed, spu_magic](BiosBuilder& b) { BuildSpuIrqProgram(b, spu_magic, seed); }});
  }

  tests.push_back({"cache_isolated_access", 4, kMagicBase + 16u, false, false, [](BiosBuilder& b) {
    EmitCommonPrologue(b);
    b.Li32(T0, 0x80020000u);
    b.Li32(T1, 0x11223344u);
    b.Li32(T2, 64u);
    BiosBuilder::Label fill;
    b.Bind(fill);
    b.Sw(T1, 0, T0);
    b.Addiu(T1, T1, 0x1357);
    b.Addiu(T2, T2, -1);
    b.Bne(T2, ZERO, fill);
    b.Addiu(T0, T0, 4);

    // A function, so that the variable at 0x80023100 has code in its page.
    b.SwImm32(0x80023000u, BiosBuilder::R(RA, 0u, 0u, 0u, 0x08u));
    b.SwImm32(0x80023004u, 0u);
    b.SwImm32(0x80023100u, 0x24681357u);
    b.Li32(T9, 0xA0023000u);
    b.Jalr(RA, T9);
    b.Nop();

    // Twice normal, twice isolated, then normal again, always through the same code.
    b.Li32(S0, 0u);            // round
    b.Li32(S1, 0x13579BDFu);   // checksum
    BiosBuilder::Label round, normal, body;
    b.Bind(round);
    b.Mfc0(T3, 12u);
    b.Li32(T4, 0xFFFEFFFFu);
    b.And(T3, T3, T4);
    b.Addiu(T5, S0, -2);
    b.Sltiu(T5, T5, 2);        // rounds 2 and 3
    b.Beq(T5, ZERO, normal);
    b.Li32(T4, 0x00010000u);
    b.Or(T3, T3, T4);
    b.Bind(normal);
    b.Mtc0(T3, 12u);
    b.Nop();
    b.Nop();
    b.Beq(ZERO, ZERO, body);   // a new block, where SR is not known
    b.Nop();
    b.Nop();
    b.Bind(body);
    static const uint32_t kAddrs[] = {0x80020000u, 0x00020010u, 0x80020020u, 0xA0020030u, 0x00220040u};
    for (uint32_t addr : kAddrs) {
      b.Li32(A0, addr);
      b.Lui(A1, addr >> 16);
      b.Lw(V0, static_cast<int32_t>(addr & 0x7FFFu), A1);   // constant address
      b.Addu(A2, A0, S0);
      b.Subu(A2, A2, S0);
      b.Lw(V1, 4, A2);                                      // register address
      b.Addu(S1, S1, V0);
      b.Xor(S1, S1, V1);
      b.Addu(S2, S1, S0);
      if (addr < 0xA0000000u) b.Sw(S2, 8, A2);              // dropped while isolated
      b.Lw(V1, 8, A2);
      b.Sll(T6, S1, 5);
      b.Addu(S1, S1, T6);
      b.Xor(S1, S1, V1);
    }
    b.Addu(S2, S1, S0);
    b.Lui(A1, 0x8002u);
    b.Sw(S2, 0x3100, A1);  // constant address, beside code; dropped while isolated
    b.Li32(T4, 0xFFFEFFFFu);
    b.Mfc0(T3, 12u);
    b.And(T3, T3, T4);
    b.Mtc0(T3, 12u);
    b.Nop();
    b.Nop();
    b.Li32(T0, 0xA0023100u);
    b.Lw(V1, 0, T0);
    b.Sll(T6, S1, 3);
    b.Addu(S1, S1, T6);
    b.Xor(S1, S1, V1);
    b.Sll(T6, S0, 2);
    b.Addu(T6, S6, T6);
    b.Sw(S1, 4, T6);
    b.Addiu(S0, S0, 1);
    b.Li32(T5, 6u);
    b.Bne(S0, T5, round);
    b.Nop();
    EmitDoneMagic(b, kMagicBase + 16u);
  }});

  return tests;
}

bool RunInstance(EcrApi& api, const std::string& sys_dir, const std::string& bios_name,
                 const CpuTargetConfig& target, uint32_t frames, const std::string& game_path,
                 CpuCapture* out) {
  EnvConfig cfg;
  cfg.sys_dir = sys_dir;
  cfg.bios_file = bios_name;
  cfg.target = target;
  g_env = &cfg;

  api.ecr_set_environment(EnvironmentCallback);
  api.ecr_set_video_refresh(VideoCallback);
  api.ecr_set_audio_sample([](int16_t, int16_t) {});
  api.ecr_set_audio_sample_batch([](const int16_t*, size_t n) { return n; });
  api.ecr_set_input_poll([]() {});
  api.ecr_set_input_state([](unsigned, unsigned, unsigned, unsigned) { return int16_t(0); });

  api.ecr_init();
  ecr_game_info gi{};
  gi.path = game_path.empty() ? nullptr : game_path.c_str();
  if (!api.ecr_load_game(game_path.empty() ? nullptr : &gi)) {
    std::fprintf(stderr, "ecr_load_game(%s) failed for target=%s\n",
                 game_path.empty() ? "BIOS" : game_path.c_str(), target.name);
    api.ecr_deinit();
    g_env = nullptr;
    return false;
  }

  for (uint32_t f = 0; f < frames; f++) {
    api.ecr_run();
    if (!game_path.empty()) {
      const void* frame_ram = api.ecr_get_memory_data(ECR_MEMORY_SYSTEM_RAM);
      out->frame_hashes.push_back(frame_ram ? HashWords(frame_ram, 2u * 1024u * 1024u) : 0);
    }
  }

  const void* ram = api.ecr_get_memory_data(ECR_MEMORY_SYSTEM_RAM);
  const size_t ram_sz = api.ecr_get_memory_size(ECR_MEMORY_SYSTEM_RAM);
  if (!ram || ram_sz < 2u * 1024u * 1024u) {
    std::fprintf(stderr, "Missing 2 MiB PS1 RAM for target=%s (sz=%zu)\n", target.name, ram_sz);
    api.ecr_unload_game();
    api.ecr_deinit();
    g_env = nullptr;
    return false;
  }

  out->ram_bytes = ram_sz;
  out->ram.assign(static_cast<const uint8_t*>(ram), static_cast<const uint8_t*>(ram) + 2u * 1024u * 1024u);
  out->ram_hash = Fnv1a64(ram, 2u * 1024u * 1024u);
  out->kernel_vectors_hash = Fnv1a64(ram, 0x100u);
  if (target.pgxp_enable && !ReadPreciseValues(api, out->ram, &out->pgxp))
    std::fprintf(stderr, "Cannot read the PGXP values of target=%s\n", target.name);
  out->frame_hash = cfg.last_frame.empty() ? 0ULL : Fnv1a64(cfg.last_frame.data(), cfg.last_frame.size());
  out->results.resize(kResultWords);
  std::memcpy(out->results.data(), static_cast<const uint8_t*>(ram) + kResultRamOffset,
              kResultWords * sizeof(uint32_t));

  api.ecr_unload_game();
  api.ecr_deinit();
  g_env = nullptr;
  return true;
}

bool CopyBinaryFile(const std::string& src, const std::string& dst) {
  FILE* in = std::fopen(src.c_str(), "rb");
  if (!in) return false;
  FILE* out = std::fopen(dst.c_str(), "wb");
  if (!out) { std::fclose(in); return false; }
  std::vector<uint8_t> buf(64 * 1024);
  size_t n = 0;
  while ((n = std::fread(buf.data(), 1, buf.size(), in)) > 0) {
    if (std::fwrite(buf.data(), 1, n, out) != n) {
      std::fclose(in); std::fclose(out); return false;
    }
  }
  std::fclose(in);
  std::fclose(out);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <libecr_android.so> [--bios <path>] [--frames <N>] [--game <path>] [--game-frames <N>] [--bios-only] [--shard <i>/<n>]\n", argv[0]);
    return 2;
  }

  const char* core_path = argv[1];
  std::string real_bios_path;
  std::string game_path;
  uint32_t real_bios_frames = 120u;
  uint32_t game_frames = 180u;
  unsigned shard_index = 0, shard_count = 1;
  bool synthetic = true, fuzz_only = false;
  const char* only = nullptr;
  std::vector<const char*> skip_modes;
  for (int i = 2; i < argc; i++) {
    if (std::strcmp(argv[i], "--bios") == 0 && i + 1 < argc) {
      real_bios_path = argv[++i];
    } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
      real_bios_frames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
      if (real_bios_frames == 0u) real_bios_frames = 120u;
    } else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
      game_path = argv[++i];
    } else if (std::strcmp(argv[i], "--game-frames") == 0 && i + 1 < argc) {
      game_frames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
      if (game_frames == 0u) game_frames = 180u;
    } else if (std::strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) {
      if (std::sscanf(argv[++i], "%u:%u", &g_fuzz_seed, &g_fuzz_count) != 2) return 2;
    } else if (std::strcmp(argv[i], "--fuzz-kinds") == 0 && i + 1 < argc) {
      g_fuzz_kinds = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
    } else if (std::strcmp(argv[i], "--fuzz-only") == 0) {
      fuzz_only = true;
    } else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
      only = argv[++i];
    } else if (std::strcmp(argv[i], "--skip-mode") == 0 && i + 1 < argc) {
      skip_modes.push_back(argv[++i]);
    } else if (std::strcmp(argv[i], "--bios-only") == 0) {
      synthetic = false;
    } else if (std::strcmp(argv[i], "--shard") == 0 && i + 1 < argc) {
      if (std::sscanf(argv[++i], "%u/%u", &shard_index, &shard_count) != 2 || shard_count == 0 ||
          shard_index >= shard_count) {
        std::fprintf(stderr, "Bad --shard, expected <index>/<count>\n");
        return 2;
      }
    }
  }

  EcrApi api;
  if (!api.Load(core_path)) return 2;

  char tmp_template[] = "/data/local/tmp/ecr-cpu-oracle-XXXXXX";
  char* tmp_dir = mkdtemp(tmp_template);
  if (!tmp_dir) { std::perror("mkdtemp"); return 2; }
  const std::string sys_dir(tmp_dir);
  const std::string bios_file = "oracle_bios.bin";
  const std::string bios_full = sys_dir + "/" + bios_file;

  const CpuTargetConfig golden_cfg = {"Interpreter", "Interpreter", "Disabled", true, false, false, false, false, false};
  const CpuTargetConfig golden_icache_cfg = {"CachedInterp_IC", "CachedInterpreter", "Disabled", true, true, true, false, false, true};

  std::vector<CpuTargetConfig> targets = {
    {"CachedInterpreter", "CachedInterpreter", "Disabled", true,  true,  false, false, false, false},
    {"Recompiler_Safe",   "Recompiler",        "Disabled", true,  true,  false, false, false, false},
    {"Recompiler_LUT",    "Recompiler",        "LUT",      false, true,  false, false, false, false},
    {"Recompiler_MMap",   "Recompiler",        "MMap",     false, true,  false, false, false, false},
    {"Recompiler_ICache", "Recompiler",        "MMap",     false, true,  true,  false, false, true},
    {"Recompiler_PGXP_M", "Recompiler",        "MMap",     false, true,  false, true,  false, false},
    {"Recompiler_PGXP_C", "Recompiler",        "MMap",     false, true,  false, true,  true,  false},
    // Same modes with dynamic loads/stores going through fastmem and backpatching.
    {"Recompiler_LUT_RW",  "Recompiler",       "LUT",      false, true,  false, false, false, false, true},
    {"Recompiler_MMap_RW", "Recompiler",       "MMap",     false, true,  false, false, false, false, true},
    {"Recompiler_IC_RW",   "Recompiler",       "MMap",     false, true,  true,  false, false, true,  true},
    {"Recompiler_PGXPM_RW", "Recompiler",      "MMap",     false, true,  false, true,  false, false, true},
    {"Recompiler_PGXPC_RW", "Recompiler",      "MMap",     false, true,  false, true,  true,  false, true},
  };

  // The first one is a reference as well.
  for (const char* skip_mode : skip_modes) {
    targets.erase(std::remove_if(targets.begin() + 1, targets.end(),
                                 [skip_mode](const CpuTargetConfig& t) { return std::strstr(t.name, skip_mode) != nullptr; }),
                  targets.end());
  }

  auto suite = synthetic ? BuildSuite() : std::vector<SyntheticTest>{};
  if (fuzz_only) {
    suite.erase(std::remove_if(suite.begin(), suite.end(),
                               [](const SyntheticTest& t) { return std::strncmp(t.name, "fuzz_", 5) != 0; }), suite.end());
  }
  if (only) {
    suite.erase(std::remove_if(suite.begin(), suite.end(),
                               [only](const SyntheticTest& t) { return !std::strstr(t.name, only); }), suite.end());
    if (suite.empty()) {
      std::fprintf(stderr, "No test has %s in its name\n", only);
      return 2;
    }
  }
  int total_checks = 0;
  int total_failures = 0;

  // The precise values of a PGXP mode against the same PGXP mode in an interpreter.
  using RunFunction = std::function<bool(const CpuTargetConfig&, CpuCapture*)>;
  const auto pgxp_reference = [](const CpuTargetConfig& mode, CpuCapture (&refs)[2], const RunFunction& run) -> const CpuCapture& {
    CpuCapture& ref = refs[mode.pgxp_cpu ? 1 : 0];
    if (ref.pgxp.empty()) {
      const CpuTargetConfig cfg = {"Interpreter_PGXP", "CachedInterpreter", "Disabled", true, true, false, true, mode.pgxp_cpu, false};
      if (!run(cfg, &ref)) ref.pgxp.clear();
    }
    return ref;
  };
  const auto check_pgxp = [&](const char* test, const CpuTargetConfig& mode, const CpuCapture& cand, CpuCapture (&refs)[2],
                              const RunFunction& run) {
    const CpuCapture& ref = pgxp_reference(mode, refs, run);
    total_checks++;
    size_t valid = 0;
    std::string text;
    const size_t differ = ComparePreciseValues(ref, cand, &valid, &text);
    std::printf("%s %-25s mode=%-18s %zu precise values, %zu differ%s\n", differ ? "FAIL" : "PASS",
                (std::string(test) + "+pgxp").c_str(), mode.name, valid, differ, text.c_str());
    if (differ) total_failures++;
  };

  std::printf("=== EmuCoreR ECR Expanded CPU Accuracy Oracle (Golden: Interpreter) ===\n");
  for (const auto& t : suite) {
    BiosBuilder builder;
    t.build(builder);
    if (!builder.WriteFile(bios_full)) {
      std::fprintf(stderr, "Failed writing BIOS for %s\n", t.name);
      return 2;
    }

    const bool is_spu_irq = std::strncmp(t.name, "spu_irq", 7) == 0;
    CpuTargetConfig test_golden_cfg = t.compare_codecache_only ? targets[0] : golden_cfg;
    test_golden_cfg.spu_irq_every_frame = is_spu_irq;
    CpuCapture golden;
    if (!RunInstance(api, sys_dir, bios_file, test_golden_cfg, t.frames, "", &golden)) {
      std::fprintf(stderr, "FAIL [%s] Golden %s failed to run\n", t.name,
                   t.compare_codecache_only ? "CachedInterpreter" : "Interpreter");
      total_failures++;
      continue;
    }
    if (golden.results[0] != t.magic) {
      std::fprintf(stderr, "FAIL [%s] Golden %s magic=0x%08X expected=0x%08X\n",
                   t.name, t.compare_codecache_only ? "CachedInterpreter" : "Interpreter",
                   golden.results[0], t.magic);
      total_failures++;
      continue;
    }

    if (is_spu_irq) {
      const uint32_t interrupts = (golden.results[2] - kFuzzIrqLog) / 8u;
      std::printf("     %s: %u interrupts\n", t.name, interrupts);
      if (interrupts < 150) {
        std::printf("FAIL %-25s too few interrupts\n", t.name);
        total_failures++;
      }
    }

    if (std::strncmp(t.name, "fuzz_irq", 8) == 0) {
      // The test is worth something only if interrupts did arrive on GTE commands.
      uint32_t taken = 0, on_gte = 0;
      for (size_t i = kFuzzIrqLog & 0x1FFFFFu; i + 8 <= golden.ram.size() && i < 0x170000u; i += 8) {
        uint32_t entry[2];
        std::memcpy(entry, &golden.ram[i], sizeof(entry));
        if (entry[0] == 0 && entry[1] == 0) break;
        taken++;
        if (entry[1] == 0) on_gte++;
      }
      std::printf("     %s: %u interrupts, %u on a GTE command\n", t.name, taken, on_gte);
      if (on_gte == 0) {
        std::printf("FAIL %-25s no interrupt arrived on a GTE command\n", t.name);
        total_failures++;
      }
    }

    CpuCapture golden_pgxp[2];
    CpuCapture golden_icache;
    bool have_icache_golden = false;

    for (size_t idx = t.compare_codecache_only ? 1u : 0u; idx < targets.size(); idx++) {
      const auto& mode = targets[idx];
      if (idx % shard_count != shard_index) continue;
      if (t.requires_mem_exceptions && !mode.memory_exceptions) continue;
      if (t.compare_codecache_only && mode.icache && !mode.use_icache_golden) continue;
      total_checks++;

      const CpuCapture* ref = &golden;
      if (mode.use_icache_golden) {
        if (!have_icache_golden) {
          have_icache_golden = RunInstance(api, sys_dir, bios_file, golden_icache_cfg, t.frames, "", &golden_icache);
        }
        if (!have_icache_golden) {
          std::printf("FAIL %-25s mode=%-18s (icache golden error)\n", t.name, mode.name);
          total_failures++;
          continue;
        }
        ref = &golden_icache;
      }

      CpuCapture cand;
      if (!RunInstance(api, sys_dir, bios_file, mode, t.frames, "", &cand)) {
        std::printf("FAIL %-25s mode=%-18s (run error)\n", t.name, mode.name);
        total_failures++;
        continue;
      }
      int first_diff = -1;
      for (size_t w = 0; w < kResultWords; w++) {
        if (ref->results[w] != cand.results[w]) { first_diff = static_cast<int>(w); break; }
      }
      const bool ram_exact = (ref->ram_hash == cand.ram_hash) && (first_diff < 0);
      if (ram_exact) {
        std::printf("PASS %-25s mode=%-18s magic=0x%08X ram_hash=0x%016llX\n",
                    t.name, mode.name, cand.results[0], static_cast<unsigned long long>(cand.ram_hash));
      } else {
        std::printf("FAIL %-25s mode=%-18s diff_word=%d ref=0x%08X cand=0x%08X ram_ref=0x%016llX ram_cand=0x%016llX\n",
                    t.name, mode.name, first_diff,
                    first_diff >= 0 ? ref->results[first_diff] : 0u,
                    first_diff >= 0 ? cand.results[first_diff] : 0u,
                    static_cast<unsigned long long>(ref->ram_hash),
                    static_cast<unsigned long long>(cand.ram_hash));
        PrintDivergence(*ref, cand);
        total_failures++;
      }
      if (mode.pgxp_enable) {
        check_pgxp(t.name, mode, cand, golden_pgxp, [&](const CpuTargetConfig& cfg, CpuCapture* out) {
          return RunInstance(api, sys_dir, bios_file, cfg, t.frames, "", out);
        });
      }
    }
  }

  if (!real_bios_path.empty()) {
    const std::string real_bios_dst = sys_dir + "/real_bios.bin";
    if (!CopyBinaryFile(real_bios_path, real_bios_dst)) {
      std::fprintf(stderr, "FAIL [real_bios_lockstep] Cannot read BIOS: %s\n", real_bios_path.c_str());
      total_failures++;
    } else {
      CpuCapture golden, cached;
      if (!RunInstance(api, sys_dir, "real_bios.bin", golden_cfg, real_bios_frames, "", &golden) ||
          !RunInstance(api, sys_dir, "real_bios.bin", targets[0], real_bios_frames, "", &cached)) {
        std::fprintf(stderr, "FAIL [real_bios_lockstep] BIOS golden/cached run failed\n");
        total_failures++;
      } else {
        total_checks++;
        const bool boot_ok = (golden.kernel_vectors_hash == cached.kernel_vectors_hash) &&
                             (golden.kernel_vectors_hash != 0ULL) && (golden.ram_hash != 0ULL);
        std::printf("%s %-25s mode=%-18s frames=%u vectors=0x%016llX (interp=0x%016llX)\n",
                    boot_ok ? "PASS" : "FAIL",
                    "real_bios_kernel_boot", targets[0].name, real_bios_frames,
                    static_cast<unsigned long long>(cached.kernel_vectors_hash),
                    static_cast<unsigned long long>(golden.kernel_vectors_hash));
        if (!boot_ok) total_failures++;

        for (size_t idx = 1; idx < targets.size(); idx++) {
          const auto& mode = targets[idx];
          if (idx % shard_count != shard_index) continue;
          if (mode.icache) continue;  // ICache timing differs from non-icache CachedInterpreter
          if (mode.pgxp_enable && !game_path.empty()) continue;  // the game's run starts with the same BIOS, and has its own reference
          total_checks++;
          CpuCapture cand;
          if (!RunInstance(api, sys_dir, "real_bios.bin", mode, real_bios_frames, "", &cand)) {
            std::printf("FAIL %-25s mode=%-18s (run error)\n", "real_bios_lockstep", mode.name);
            total_failures++;
            continue;
          }
          const bool lockstep_ok = (cached.ram_hash == cand.ram_hash) &&
                                   (cached.frame_hash == cand.frame_hash) &&
                                   (cand.frame_hash != 0ULL);
          std::printf("%s %-25s mode=%-18s frames=%u ram=0x%016llX fb=0x%016llX (cached ram=0x%016llX fb=0x%016llX)\n",
                      lockstep_ok ? "PASS" : "FAIL",
                      "real_bios_lockstep", mode.name, real_bios_frames,
                      static_cast<unsigned long long>(cand.ram_hash),
                      static_cast<unsigned long long>(cand.frame_hash),
                      static_cast<unsigned long long>(cached.ram_hash),
                      static_cast<unsigned long long>(cached.frame_hash));
          if (!lockstep_ok) total_failures++;
        }
      }

      if (!game_path.empty()) {
        CpuCapture game_cached;
        if (!RunInstance(api, sys_dir, "real_bios.bin", targets[0], game_frames, game_path, &game_cached)) {
          std::fprintf(stderr, "FAIL [real_game_lockstep] CachedInterpreter game run failed: %s\n", game_path.c_str());
          total_failures++;
        } else {
          // Index 0 is the reference mode again: a second run in the same process has to give the same result, or something
          // is left over from the first one.
          CpuCapture game_pgxp[2];
          for (size_t idx = 0; idx < targets.size(); idx++) {
            const auto& mode = targets[idx];
            if (idx % shard_count != shard_index) continue;
            if (mode.icache) continue;
            total_checks++;
            CpuCapture cand;
            if (!RunInstance(api, sys_dir, "real_bios.bin", mode, game_frames, game_path, &cand)) {
              std::printf("FAIL %-25s mode=%-18s (run error)\n", "real_game_lockstep", mode.name);
              total_failures++;
              continue;
            }
            // PGXP culls with its precise values, so a game sees other results from the GTE with it than without.
            const RunFunction run = [&](const CpuTargetConfig& cfg, CpuCapture* out) {
              return RunInstance(api, sys_dir, "real_bios.bin", cfg, game_frames, game_path, out);
            };
            const CpuCapture& ref = mode.pgxp_enable ? pgxp_reference(mode, game_pgxp, run) : game_cached;
            const bool lockstep_ok = (ref.ram_hash == cand.ram_hash) && (ref.frame_hash == cand.frame_hash) &&
                                     (ref.frame_hashes == cand.frame_hashes) && (cand.frame_hash != 0ULL);
            std::printf("%s %-25s mode=%-18s frames=%u ram=0x%016llX fb=0x%016llX (cached ram=0x%016llX fb=0x%016llX)\n",
                        lockstep_ok ? "PASS" : "FAIL",
                        "real_game_lockstep", mode.name, game_frames,
                        static_cast<unsigned long long>(cand.ram_hash),
                        static_cast<unsigned long long>(cand.frame_hash),
                        static_cast<unsigned long long>(ref.ram_hash),
                        static_cast<unsigned long long>(ref.frame_hash));
            if (!lockstep_ok) {
              PrintDivergence(ref, cand);
              total_failures++;
            }
            if (mode.pgxp_enable) check_pgxp("real_game_lockstep", mode, cand, game_pgxp, run);
          }
        }
      }
      std::remove(real_bios_dst.c_str());
    }
  }

  std::error_code ignored;
  std::filesystem::remove_all(tmp_dir, ignored); // the core makes folders of its own in it
  std::printf("CPU Oracle Summary: %d comparisons, %d failures\n", total_checks, total_failures);
  return total_failures == 0 ? 0 : 1;
}
