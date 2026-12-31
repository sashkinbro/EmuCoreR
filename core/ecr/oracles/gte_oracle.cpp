// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// GTE oracle: runs every command of the GTE (core/cpu/gte.cpp) with random registers and compares all 64 of them with a
// plain model, which knows no usual cases. The registers are random, extreme, or like those of a game, and the commands
// have all combinations of their bits. The precise vertices of PGXP are compared to the last bit as well. It also gives
// the time of the commands that games use most, without and with PGXP. Needs no core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -static-libstdc++ -ffunction-sections
//         -Wl,--gc-sections -Icore/ecr/src -Icore/ecr/dep/libecr-common/include core/ecr/oracles/gte_oracle.cpp
//         -o gte_oracle
#include "core/cpu/gte.cpp"
#undef REGS
#include "core/cpu/pgxp.cpp"

#include <chrono>
#include <cstdio>
#include <random>

// What they use of the core.
CPU::State CPU::g_state;
Common::MemoryArena::MemoryArena() = default;
Common::MemoryArena::~MemoryArena() = default;
Settings::Settings() = default;
Settings g_settings;
HostInterface* g_host_interface;

namespace {

struct Model {
  uint32_t r[64];
  uint32_t flag;
  int32_t numerator = 1, denominator = 1;  // of the width of the picture

  int32_t S16(uint32_t reg, bool high = false) const { return static_cast<int16_t>(r[reg] >> (high ? 16 : 0)); }
  int32_t S32(uint32_t reg) const { return static_cast<int32_t>(r[reg]); }
  int32_t Matrix(uint32_t base, uint32_t row, uint32_t column) const {
    const uint32_t i = row * 3 + column;
    return S16(base + i / 2, (i & 1) != 0);
  }
  int32_t Vector(uint32_t index, uint32_t i) const {
    return index == 3 ? S16(9 + i) : i == 2 ? S16(index * 2 + 1) : S16(index * 2, i == 1);
  }
  int32_t Color(uint32_t reg, uint32_t i) const { return static_cast<int32_t>((r[reg] >> (i * 8)) & 0xFF); }

  // A step of the sum for MAC1 to MAC3, which has 44 bits.
  int64_t Add(uint32_t i, int64_t a, int64_t b) {
    const int64_t sum = a + b;
    if (sum > (int64_t(1) << 43) - 1) flag |= 1u << (30 - i);
    if (sum < -(int64_t(1) << 43)) flag |= 1u << (27 - i);
    return static_cast<int64_t>(static_cast<uint64_t>(sum) << 20) >> 20;
  }
  int64_t MAC0(int64_t value) {
    if (value > 0x7FFFFFFF) flag |= 1u << 16;
    if (value < -int64_t(0x80000000)) flag |= 1u << 15;
    return value;
  }
  int32_t Limit(int32_t value, int32_t min, int32_t max, uint32_t bit) {
    if (value >= min && value <= max) return value;
    flag |= 1u << bit;
    return value < min ? min : max;
  }
  void SetMAC(uint32_t i, int64_t value, uint32_t shift) { r[25 + i] = static_cast<uint32_t>(value >> shift); }
  void SetIR(uint32_t i, int32_t value, bool lm) {
    r[9 + i] = static_cast<uint32_t>(Limit(value, lm ? 0 : -0x8000, 0x7FFF, 24 - i));
  }
  void SetBoth(uint32_t i, int64_t value, uint32_t shift, bool lm) {
    Add(i, value, 0);
    SetMAC(i, value, shift);
    SetIR(i, S32(25 + i), lm);
  }

  uint32_t Divide(uint32_t h, uint32_t sz) {
    if (h >= sz * 2) { flag |= 1u << 17; return 0x1FFFF; }
    uint32_t z = 0;
    while (((sz << z) & 0x8000) == 0) z++;
    const uint64_t n = uint64_t(h) << z;
    uint32_t d = sz << z;
    const int32_t index = static_cast<int32_t>((d - 0x7FC0) >> 7);
    const uint32_t u = static_cast<uint32_t>(std::max(0, (0x40000 / (index + 0x100) + 1) / 2 - 0x101)) + 0x101;
    d = (0x2000080 - d * u) >> 8;
    d = (0x0000080 + d * u) >> 8;
    return static_cast<uint32_t>(std::min<uint64_t>(0x1FFFF, (n * d + 0x8000) >> 16));
  }

  void Project(uint32_t vertex, uint32_t shift, bool lm, bool last) {
    int64_t sum[3];
    for (uint32_t i = 0; i < 3; i++) {
      sum[i] = Add(i, int64_t(S32(37 + i)) * 4096, int64_t(Matrix(32, i, 0)) * Vector(vertex, 0));
      sum[i] = Add(i, sum[i], int64_t(Matrix(32, i, 1)) * Vector(vertex, 1));
      sum[i] += int64_t(Matrix(32, i, 2)) * Vector(vertex, 2);
      Add(i, sum[i], 0);
      SetMAC(i, sum[i], shift);
    }
    SetIR(0, S32(25), lm);
    SetIR(1, S32(26), lm);
    // The flag of IR3 looks at the value with 12 bits less in any case.
    Limit(static_cast<int32_t>(sum[2] >> 12), -0x8000, 0x7FFF, 22);
    r[11] = static_cast<uint32_t>(std::clamp(S32(27), lm ? 0 : -0x8000, 0x7FFF));

    const uint32_t sz = static_cast<uint32_t>(Limit(static_cast<int32_t>(sum[2] >> 12), 0, 0xFFFF, 18));
    r[16] = r[17]; r[17] = r[18]; r[18] = r[19]; r[19] = sz;

    const int64_t quotient = Divide(r[58] & 0xFFFF, sz);
    const int64_t x = MAC0(quotient * S16(9) * numerator / denominator + S32(56));
    const int64_t y = MAC0(quotient * S16(10) + S32(57));
    const int32_t sx = Limit(static_cast<int32_t>(x >> 16), -1024, 1023, 14);
    const int32_t sy = Limit(static_cast<int32_t>(y >> 16), -1024, 1023, 13);
    r[12] = r[13]; r[13] = r[14]; r[14] = (static_cast<uint32_t>(sx) & 0xFFFF) | (static_cast<uint32_t>(sy) << 16);
    if (last) {
      const int64_t depth = MAC0(quotient * S16(59) + S32(60));
      r[24] = static_cast<uint32_t>(depth);
      r[8] = static_cast<uint32_t>(Limit(static_cast<int32_t>(depth >> 12), 0, 0x1000, 12));
    }
  }

  void Multiply(const int32_t m[3][3], const int32_t t[3], const int32_t v[3], uint32_t shift, bool lm) {
    for (uint32_t i = 0; i < 3; i++) {
      int64_t sum = Add(i, int64_t(t[i]) * 4096, int64_t(m[i][0]) * v[0]);
      sum = Add(i, sum, int64_t(m[i][1]) * v[1]);
      SetBoth(i, sum + int64_t(m[i][2]) * v[2], shift, lm);
    }
  }
  void Multiply(uint32_t matrix, uint32_t translation, uint32_t vector, uint32_t shift, bool lm) {
    int32_t m[3][3], t[3], v[3];
    for (uint32_t i = 0; i < 3; i++) {
      for (uint32_t j = 0; j < 3; j++) m[i][j] = Matrix(matrix, i, j);
      t[i] = translation ? S32(translation + i) : 0;
      v[i] = Vector(vector, i);
    }
    Multiply(m, t, v, shift, lm);
  }

  void Interpolate(const int64_t in[3], uint32_t shift, bool lm) {
    for (uint32_t i = 0; i < 3; i++) {
      SetBoth(i, int64_t(S32(53 + i)) * 4096 - in[i], shift, false);
      SetBoth(i, int64_t(S16(9 + i)) * S16(8) + in[i], shift, lm);
    }
  }
  void PushColor() {
    uint32_t color = r[6] & 0xFF000000;
    for (uint32_t i = 0; i < 3; i++) color |= static_cast<uint32_t>(Limit(S32(25 + i) >> 4, 0, 0xFF, 21 - i)) << (i * 8);
    r[20] = r[21]; r[21] = r[22]; r[22] = color;
  }
  void Shade(uint32_t shift, bool lm, bool depth) {
    int64_t in[3];
    for (uint32_t i = 0; i < 3; i++) in[i] = int64_t(Color(6, i)) * S16(9 + i) * 16;
    if (depth) Interpolate(in, shift, lm);
    else for (uint32_t i = 0; i < 3; i++) SetBoth(i, in[i], shift, lm);
  }
  void Light(uint32_t vector, uint32_t shift, bool lm) {
    Multiply(40, 0, vector, shift, lm);
    Multiply(48, 45, 3, shift, lm);
  }
  void Average(uint32_t scale, uint32_t first) {
    int32_t sum = 0;
    for (uint32_t i = first; i < 20; i++) sum += static_cast<int32_t>(r[i] & 0xFFFF);
    const int64_t value = MAC0(int64_t(S16(scale)) * sum);
    r[24] = static_cast<uint32_t>(value);
    r[7] = static_cast<uint32_t>(Limit(static_cast<int32_t>(value >> 12), 0, 0xFFFF, 18));
  }

  void Run(uint32_t bits) {
    const uint32_t shift = (bits & (1u << 19)) ? 12 : 0;
    const bool lm = (bits & (1u << 10)) != 0;
    flag = 0;
    switch (bits & 0x3F) {
      case 0x01: Project(0, shift, lm, true); break;
      case 0x30: for (uint32_t i = 0; i < 3; i++) Project(i, shift, lm, i == 2); break;
      case 0x06: {
        const auto x = [this](uint32_t i) { return int64_t(S16(12 + i)); };
        const auto y = [this](uint32_t i) { return int64_t(S16(12 + i, true)); };
        r[24] = static_cast<uint32_t>(MAC0(x(0) * y(1) + x(1) * y(2) + x(2) * y(0) - x(0) * y(2) - x(1) * y(0) - x(2) * y(1)));
        break;
      }
      case 0x0C: {
        const int64_t d[3] = {Matrix(32, 0, 0), Matrix(32, 1, 1), Matrix(32, 2, 2)}, ir[3] = {S16(9), S16(10), S16(11)};
        for (uint32_t i = 0; i < 3; i++) {
          const uint32_t j = (i + 1) % 3, k = (i + 2) % 3;
          SetBoth(i, ir[k] * d[j] - ir[j] * d[k], shift, lm);
        }
        break;
      }
      case 0x10:
      case 0x2A:
        for (uint32_t n = 0; n < ((bits & 0x3F) == 0x2A ? 3u : 1u); n++) {
          int64_t in[3];
          for (uint32_t i = 0; i < 3; i++) in[i] = int64_t(Color((bits & 0x3F) == 0x2A ? 20 : 6, i)) << 16;
          Interpolate(in, shift, lm);
          PushColor();
        }
        break;
      case 0x11: {
        const int64_t in[3] = {int64_t(S16(9)) * 4096, int64_t(S16(10)) * 4096, int64_t(S16(11)) * 4096};
        Interpolate(in, shift, lm);
        PushColor();
        break;
      }
      case 0x12: {
        int32_t m[3][3], t[3], v[3];
        const uint32_t matrix = (bits >> 17) & 3, vector = (bits >> 15) & 3, translation = (bits >> 13) & 3;
        for (uint32_t i = 0; i < 3; i++) {
          for (uint32_t j = 0; j < 3; j++) m[i][j] = matrix == 3 ? 0 : Matrix(32 + matrix * 8, i, j);
          t[i] = translation == 3 ? 0 : S32(37 + translation * 8 + i);
          v[i] = Vector(vector, i);
        }
        if (matrix == 3) {  // there is no such matrix, and what comes out is this
          m[0][0] = -(Color(6, 0) << 4); m[0][1] = Color(6, 0) << 4; m[0][2] = S16(8);
          for (uint32_t j = 0; j < 3; j++) { m[1][j] = Matrix(32, 0, 2); m[2][j] = Matrix(32, 1, 1); }
        }
        if (translation == 2) {  // the far colour doesn't work: the first product only gives flags
          for (uint32_t i = 0; i < 3; i++) {
            SetIR(i, static_cast<int32_t>(Add(i, Add(i, int64_t(t[i]) * 4096, int64_t(m[i][0]) * v[0]), 0) >> shift), false);
            SetBoth(i, int64_t(m[i][1]) * v[1] + int64_t(m[i][2]) * v[2], shift, lm);
          }
        } else {
          Multiply(m, t, v, shift, lm);
        }
        break;
      }
      case 0x13: Light(0, shift, lm); Shade(shift, lm, true); PushColor(); break;
      case 0x16: for (uint32_t i = 0; i < 3; i++) { Light(i, shift, lm); Shade(shift, lm, true); PushColor(); } break;
      case 0x14: Multiply(48, 45, 3, shift, lm); Shade(shift, lm, true); PushColor(); break;
      case 0x1B: Light(0, shift, lm); Shade(shift, lm, false); PushColor(); break;
      case 0x3F: for (uint32_t i = 0; i < 3; i++) { Light(i, shift, lm); Shade(shift, lm, false); PushColor(); } break;
      case 0x1C: Multiply(48, 45, 3, shift, lm); Shade(shift, lm, false); PushColor(); break;
      case 0x1E: Light(0, shift, lm); PushColor(); break;
      case 0x20: for (uint32_t i = 0; i < 3; i++) { Light(i, shift, lm); PushColor(); } break;
      case 0x28: for (uint32_t i = 0; i < 3; i++) SetBoth(i, int64_t(S16(9 + i)) * S16(9 + i), shift, lm); break;
      case 0x29: Shade(shift, lm, true); PushColor(); break;
      case 0x2D: Average(61, 17); break;
      case 0x2E: Average(62, 16); break;
      case 0x3D:
      case 0x3E:
        for (uint32_t i = 0; i < 3; i++)
          SetBoth(i, int64_t(S16(9 + i)) * S16(8) + ((bits & 0x3F) == 0x3E ? int64_t(S32(25 + i)) * (1 << shift) : 0), shift, lm);
        PushColor();
        break;
    }
    if (flag & 0x7F87E000) flag |= 0x80000000;
    r[63] = flag;
  }
};

constexpr uint32_t kCommands[] = {0x01, 0x06, 0x0C, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x1B, 0x1C,
                                  0x1E, 0x20, 0x28, 0x29, 0x2A, 0x2D, 0x2E, 0x30, 0x3D, 0x3E, 0x3F};

void RandomRegisters(std::mt19937& rng, uint32_t kind) {
  const auto extreme16 = [&rng] {
    static constexpr uint32_t values[] = {0, 1, 0xFFFF, 0x7FFF, 0x8000, 0x8001, 0x7FFE, 0x1000};
    return values[rng() % 8];
  };
  for (uint32_t i = 0; i < 63; i++) {
    if (i == 15 || (i >= 28 && i < 32)) continue;
    uint32_t value = rng();
    const uint32_t k = kind == 3 ? rng() % 3 : kind;
    if (k == 1) value = extreme16() | (extreme16() << 16);
    if (k == 2) {  // like a game
      const auto small = [&rng](uint32_t bits) { return static_cast<uint32_t>(static_cast<int32_t>(rng()) >> (32 - bits)); };
      if (i < 6 || (i >= 9 && i < 12)) value = (small(12) & 0xFFFF) | (small(12) << 16);
      else if (i >= 12 && i < 15) value = (small(10) & 0xFFFF) | (small(10) << 16);
      else if (i >= 16 && i < 20) value = rng() % 0x4000;
      else if (i == 8) value = rng() % 0x1001;
      else if (i >= 24 && i < 28) value = small(16);
      else if (i >= 37 && i < 40) value = i == 39 ? rng() % 0x4000 : small(13);
      else if ((i >= 32 && i < 37) || (i >= 40 && i < 45) || (i >= 48 && i < 53)) value = (small(14) & 0xFFFF) | (small(14) << 16);
      else if ((i >= 45 && i < 48) || (i >= 53 && i < 56)) value = rng() % 0x1000;
      else if (i == 56 || i == 57) value = 160u << 16;
      else if (i == 58) value = 300 + rng() % 700;
    }
    GTE::WriteRegister(i, value);
  }
  for (uint32_t i = 37; i < 56; i++)  // near the values where the usual case ends
    if (rng() % 8 == 0 && (i < 40 || (i >= 45 && i < 48) || i >= 53))
      GTE::WriteRegister(i, (rng() % 2 ? 0x40000000u : 0xC0000000u) + rng() % 5 - 2);
}

/// What PGXP knows of a register. An outdated value counts as an unknown one.
struct Known {
  PGXP::ValueState state = PGXP::ValueState::Integer;
  PGXP::PreciseValue value = {};
  bool operator==(const Known& other) const {
    return state == other.state && (state != PGXP::ValueState::Precise || std::memcmp(&value, &other.value, sizeof(value)) == 0);
  }
};
Known GetKnown(PGXP::ValueState state, const PGXP::PreciseValue& value, uint32_t raw) {
  return {state == PGXP::ValueState::Precise && value.value != raw ? PGXP::ValueState::Unknown : state, value};
}

// The vertices of RTPS and RTPT without rounding, from the registers before the command and the quotients after it.
void ProjectPrecise(const uint32_t* r, uint32_t bits, bool preserve_fraction, double scale, uint32_t count, PGXP::PreciseValue* out) {
  Model m;
  std::memcpy(m.r, r, sizeof(m.r));
  const bool sf = (bits & (1u << 19)) != 0, lm = (bits & (1u << 10)) != 0;
  for (uint32_t vertex = 0; vertex < count; vertex++) {
    double value[3];
    uint32_t sz = 0;  // of the GTE, where the sum can overflow
    m.flag = 0;
    for (uint32_t i = 0; i < 3; i++) {
      int64_t sum = m.Add(i, int64_t(m.S32(37 + i)) * 4096, int64_t(m.Matrix(32, i, 0)) * m.Vector(vertex, 0));
      sum = m.Add(i, sum, int64_t(m.Matrix(32, i, 1)) * m.Vector(vertex, 1)) + int64_t(m.Matrix(32, i, 2)) * m.Vector(vertex, 2);
      const uint32_t shift = (sf || i == 2) ? 12 : 0;
      value[i] = preserve_fraction ? static_cast<double>(sum) / (1 << shift) : static_cast<double>(static_cast<int32_t>(sum >> shift));
      if (i == 2) sz = static_cast<uint32_t>(std::clamp(static_cast<int32_t>(sum >> 12), 0, 0xFFFF));
      value[i] = i == 2 ? std::clamp(value[i], 0.0, 65535.0) : std::clamp(value[i], lm ? 0.0 : -32768.0, 32767.0);
    }
    const double h = m.r[58] & 0xFFFF, z = std::max(h * 0.5, value[2]);
    const double quotient = z > 0 ? h / z : m.Divide(m.r[58] & 0xFFFF, sz) / 65536.0;
    const double x = value[0] * quotient * scale;
    out[vertex].x = std::clamp(static_cast<float>(x + m.S32(56) / 65536.0), -1024.0f, 1023.0f);
    out[vertex].y = std::clamp(static_cast<float>(std::fma(value[1], quotient, m.S32(57) / 65536.0)), -1024.0f, 1023.0f);
    out[vertex].z = static_cast<float>(z);
    out[vertex].flags = z > 0 ? VALID_012 : VALID_01;
  }
}

}  // namespace

int main() {
  struct Aspect { DisplayAspectRatio ratio; int32_t numerator, denominator; };
  static constexpr Aspect aspects[] = {{DisplayAspectRatio::R4_3, 1, 1}, {DisplayAspectRatio::R16_9, 3, 4},
                                       {DisplayAspectRatio::R19_9, 12, 19}, {DisplayAspectRatio::R20_9, 3, 5}};
  std::mt19937 rng(1);
  int failures = 0;
  Model model;
  uint32_t* const registers = CPU::g_state.gte_regs.r32;
  GTE::Reset();
  for (const uint32_t command : kCommands) {
    uint32_t wrong = 0, flagged = 0;
    constexpr uint32_t kRounds = 200000;
    for (uint32_t n = 0; n < kRounds; n++) {
      if (n % 1000 == 0) {
        const Aspect& aspect = aspects[(n / 1000) % 4];
        g_settings.gpu_widescreen_hack = true;
        g_settings.display_aspect_ratio = aspect.ratio;
        GTE::UpdateAspectRatio();
        model.numerator = aspect.numerator;
        model.denominator = aspect.denominator;
      }
      RandomRegisters(rng, n % 4);
      const uint32_t bits = (n % 8 == 2 ? 0x80000u : rng() & 0xFFFC0u) | command;
      std::memcpy(model.r, registers, sizeof(model.r));
      const Model before = model;
      model.Run(bits);
      TickCount ticks;
      GTE::GetInstructionImpl(bits, &ticks)(GTE::Instruction{bits});
      flagged += model.r[63] != 0;
      if (std::memcmp(model.r, registers, sizeof(model.r)) != 0 && wrong++ == 0) {
        std::printf("  command %05X\n", bits);
        for (uint32_t i = 0; i < 64; i++)
          if (model.r[i] != registers[i]) std::printf("  r%u: %08X, should be %08X, was %08X\n", i, registers[i], model.r[i], before.r[i]);
      }
    }
    const bool ok = wrong == 0 && flagged != 0 && flagged != kRounds;
    failures += !ok;
    std::printf("%s command %02X: %u runs, %u with flags, %u wrong\n", ok ? "PASS" : "FAIL", command, kRounds, flagged, wrong);
  }

  // With PGXP: the registers get the same values, there are precise vertices, and what else is known of a register moves
  // on with its FIFO or is forgotten.
  g_settings.gpu_pgxp_enable = true;
  g_settings.gpu_pgxp_culling = false;
  PGXP::PreciseValue* const values = CPU::g_state.pgxp.gte_data_registers;
  PGXP::ValueState* const states = CPU::g_state.pgxp.gte_data_states;
  for (const uint32_t command : kCommands) {
    const uint32_t vertices = command == 0x30 ? 3 : command == 0x01 ? 1 : 0;
    for (const bool preserve_fraction : {false, true}) {
      if (preserve_fraction && vertices == 0) break;
      constexpr uint32_t kRounds = 200000;
      uint32_t wrong = 0, limited = 0;
      g_settings.gpu_pgxp_preserve_proj_fp = preserve_fraction;
      for (uint32_t n = 0; n < kRounds; n++) {
        const Aspect& aspect = aspects[(n / 1000) % 4];
        if (n % 1000 == 0) {
          g_settings.gpu_widescreen_hack = true;
          g_settings.display_aspect_ratio = aspect.ratio;
          GTE::UpdateAspectRatio();
          model.numerator = aspect.numerator;
          model.denominator = aspect.denominator;
        }
        RandomRegisters(rng, n % 4);
        if (n % 64 == 5) GTE::WriteRegister(58, 0);
        const uint32_t bits = (n % 8 < 5 ? 0x80000u : rng() & 0xFFFC0u) | command;
        std::memcpy(model.r, registers, sizeof(model.r));

        Known expected[32];
        for (uint32_t i = 0; i < 32; i++) {
          states[i] = static_cast<PGXP::ValueState>(rng() % 3);
          values[i] = {static_cast<float>(rng() % 5000) / 16, static_cast<float>(rng() % 5000) / 16, 1.0f + rng() % 500, {VALID_012},
                       registers[i] + (rng() % 8 == 0)};
          expected[i] = GetKnown(states[i], values[i], registers[i]);
        }
        PGXP::PreciseValue precise[3] = {};
        ProjectPrecise(model.r, bits, preserve_fraction, static_cast<double>(aspect.numerator) / aspect.denominator, vertices, precise);
        model.Run(bits);

        const auto push = [&expected](uint32_t first, uint32_t end, uint32_t count) {
          for (uint32_t i = first; i < end; i++) expected[i] = i + count < end ? expected[i + count] : Known{};
        };
        const auto forget = [&expected](uint32_t first, uint32_t end) { std::fill(&expected[first], &expected[end], Known{}); };
        if (vertices != 0) {
          push(12, 15, vertices);
          for (uint32_t i = 0; i < vertices; i++) {
            precise[i].value = model.r[15 - vertices + i];
            expected[15 - vertices + i] = {PGXP::ValueState::Precise, precise[i]};
          }
          push(16, 20, vertices);
          forget(8, 12);
          forget(24, 28);
        } else if (command == 0x06) {
          forget(24, 25);
        } else if (command == 0x2D || command == 0x2E) {
          forget(7, 8);
          forget(24, 25);
        } else {
          const bool colors = command != 0x0C && command != 0x12 && command != 0x28;
          const bool three = command == 0x16 || command == 0x20 || command == 0x2A || command == 0x3F;
          if (colors) push(20, 23, three ? 3 : 1);
          forget(9, 12);
          forget(25, 28);
        }

        TickCount ticks;
        GTE::GetInstructionImpl(bits, &ticks)(GTE::Instruction{bits});
        uint32_t wrong_register = std::memcmp(model.r, registers, sizeof(model.r)) == 0 ? 32 : 0;
        for (uint32_t i = 0; i < 28 && wrong_register == 32; i++)
          if (i != 15 && !(GetKnown(states[i], values[i], registers[i]) == expected[i])) wrong_register = i;
        limited += std::fabs(values[14].x) >= 1023.0f || std::fabs(values[14].y) >= 1023.0f;
        if (wrong_register != 32 && wrong++ == 0) {
          const PGXP::PreciseValue &found = values[wrong_register], &right = expected[wrong_register].value;
          std::printf("  command %05X, run %u, r%u: state %u %.9g %.9g %.9g %X %08X, should be %u %.9g %.9g %.9g %X %08X\n", bits, n,
                      wrong_register, static_cast<uint32_t>(states[wrong_register]), found.x, found.y, found.z, found.flags, found.value,
                      static_cast<uint32_t>(expected[wrong_register].state), right.x, right.y, right.z, right.flags, right.value);
        }
      }
      const bool ok = wrong == 0 && (vertices == 0 || (limited != 0 && limited != kRounds));
      failures += !ok;
      std::printf("%s command %02X with PGXP%s: %u runs, %u wrong\n", ok ? "PASS" : "FAIL", command,
                  preserve_fraction ? " and its fractions" : "", kRounds, wrong);
    }
  }

  g_settings.gpu_widescreen_hack = false;
  GTE::UpdateAspectRatio();
  // A game writes the inputs of a command just before it, one register at a time.
  struct Timed { const char* name; uint32_t bits, first_input, inputs; };
  static constexpr Timed timed[] = {{"RTPS", 0x80001, 0, 2}, {"RTPT", 0x80030, 0, 6}, {"NCLIP", 0x00006, 12, 3},
                                    {"MVMVA", 0x86012, 0, 2}, {"INTPL", 0x80011, 8, 4}, {"NCDS", 0x80413, 0, 2},
                                    {"NCDT", 0x80416, 0, 6}, {"NCCS", 0x8041B, 0, 2}, {"DPCS", 0x80010, 6, 1},
                                    {"AVSZ3", 0x8002D, 17, 3}, {"GPF", 0x8003D, 8, 4}, {"DPCT", 0x8002A, 20, 3},
                                    {"DCPL", 0x80029, 8, 4}, {"CC", 0x8001C, 9, 3}, {"GPL", 0x8003E, 8, 4}};
  static GTE::Regs sets[64];
  for (GTE::Regs& set : sets) {
    RandomRegisters(rng, 2);
    // Things in front of the camera, with light on them, which rarely reach a limit.
    const auto small = [&rng](uint32_t range) { return static_cast<uint32_t>(rng() % (range * 2) - range) & 0xFFFF; };
    for (uint32_t i : {37, 38, 45, 46, 47, 53, 54, 55}) GTE::WriteRegister(i, rng() % 0x200);
    GTE::WriteRegister(39, 0x2000);
    for (uint32_t i = 0; i < 6; i++) GTE::WriteRegister(i, small(500) | (small(500) << 16));
    for (uint32_t i = 32; i < 37; i++) GTE::WriteRegister(i, small(0xA00) | (small(0xA00) << 16));
    for (uint32_t i = 9; i < 12; i++) GTE::WriteRegister(i, rng() % 0x1000);
    GTE::WriteRegister(8, rng() % 0x1000);
    GTE::WriteRegister(58, 320);
    GTE::WriteRegister(59, 0xFF00);
    GTE::WriteRegister(60, 0x1400000);
    set = CPU::g_state.gte_regs;
  }
  std::fill_n(states, 32, PGXP::ValueState::Integer);
  for (uint32_t n = 0; n < std::size(timed) * 2 + 2; n++) {
    // Once more with PGXP, and the first two also with the fractions
    const Timed& t = timed[n % std::size(timed)];
    g_settings.gpu_pgxp_enable = n >= std::size(timed);
    g_settings.gpu_pgxp_preserve_proj_fp = n >= std::size(timed) * 2;
    TickCount ticks;
    const GTE::InstructionImpl run = GTE::GetInstructionImpl(t.bits, &ticks);
    double best = 1e9;
    for (uint32_t round = 0; round < 5; round++) {
      const auto start = std::chrono::steady_clock::now();
      for (uint32_t i = 0; i < 100000; i++) {
        const uint32_t* const set = sets[(i / 16) % 64].r32;
        if (i % 16 == 0) std::memcpy(registers, set, sizeof(GTE::Regs));
        for (uint32_t j = t.first_input; j < t.first_input + t.inputs; j++) static_cast<volatile uint32_t*>(registers)[j] = set[j];
        run(GTE::Instruction{t.bits});
      }
      best = std::min(best, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / 100000);
    }
    std::printf("time of %s%s: %.1f ns\n", t.name,
                !g_settings.gpu_pgxp_enable ? "" : g_settings.gpu_pgxp_preserve_proj_fp ? " with PGXP and its fractions" : " with PGXP", best);
  }
  std::printf("GTE Oracle Summary: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
