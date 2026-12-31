#include "core/cpu/gte.h"
#include "common/io/state_wrapper.h"
#include "common/util/bitutils.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/cpu/gte_math.h"
#include "core/cpu/pgxp.h"
#include "core/system/host_display.h"
#include "core/system/host_interface.h"
#include "core/system/settings.h"
#include "core/system/timing_event.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>
namespace GTE {

static constexpr int64_t MAC0_MIN_VALUE = -(INT64_C(1) << 31);
static constexpr int64_t MAC0_MAX_VALUE = (INT64_C(1) << 31) - 1;
static constexpr int64_t MAC123_MIN_VALUE = -(INT64_C(1) << 43);
static constexpr int64_t MAC123_MAX_VALUE = (INT64_C(1) << 43) - 1;
static constexpr int32_t IR0_MIN_VALUE = 0x0000;
static constexpr int32_t IR0_MAX_VALUE = 0x1000;
static constexpr int32_t IR123_MIN_VALUE = -(INT64_C(1) << 15);
static constexpr int32_t IR123_MAX_VALUE = (INT64_C(1) << 15) - 1;

static DisplayAspectRatio s_aspect_ratio = DisplayAspectRatio::R4_3;
static bool s_default_aspect_ratio = true;
static uint32_t s_custom_aspect_ratio_numerator;
static uint32_t s_custom_aspect_ratio_denominator;
static double s_custom_aspect_ratio_d = 1.0;

#define REGS CPU::g_state.gte_regs

template<bool pgxp_check = true>
ALWAYS_INLINE static void SetDataRegister(uint32_t index, uint32_t value)
{
  REGS.dr32[index] = value;
  if constexpr (pgxp_check)
  {
    if (g_settings.gpu_pgxp_enable)
      CPU::g_state.pgxp.gte_data_states[index] = PGXP::ValueState::Integer;
  }
}

template<bool pgxp_known_enabled = false>
ALWAYS_INLINE static void SyncPGXPArithmeticRegisters()
{
  if (pgxp_known_enabled || g_settings.gpu_pgxp_enable)
  {
    for (const uint32_t first : {9u, 25u})
      std::memset(&CPU::g_state.pgxp.gte_data_states[first], static_cast<int>(PGXP::ValueState::Integer), 3);
  }
}

ALWAYS_INLINE static uint32_t CountLeadingBits(uint32_t value)
{
  // if top-most bit is set, we want to count ones not zeros
  if (value & UINT32_C(0x80000000))
    value ^= UINT32_C(0xFFFFFFFF);

  return (value == 0u) ? 32 : CountLeadingZeros(value);
}

template<uint32_t index>
ALWAYS_INLINE static void CheckMACOverflow(int64_t value)
{
  constexpr int64_t MIN_VALUE = (index == 0) ? MAC0_MIN_VALUE : MAC123_MIN_VALUE;
  constexpr int64_t MAX_VALUE = (index == 0) ? MAC0_MAX_VALUE : MAC123_MAX_VALUE;
  if (value < MIN_VALUE)
  {
    if constexpr (index == 0)
      REGS.FLAG.mac0_underflow = true;
    else if constexpr (index == 1)
      REGS.FLAG.mac1_underflow = true;
    else if constexpr (index == 2)
      REGS.FLAG.mac2_underflow = true;
    else if constexpr (index == 3)
      REGS.FLAG.mac3_underflow = true;
  }
  else if (value > MAX_VALUE)
  {
    if constexpr (index == 0)
      REGS.FLAG.mac0_overflow = true;
    else if constexpr (index == 1)
      REGS.FLAG.mac1_overflow = true;
    else if constexpr (index == 2)
      REGS.FLAG.mac2_overflow = true;
    else if constexpr (index == 3)
      REGS.FLAG.mac3_overflow = true;
  }
}

template<uint32_t index>
ALWAYS_INLINE static int64_t SignExtendMACResult(int64_t value)
{
  CheckMACOverflow<index>(value);
  // Sign-extend low 31 bits (MAC0) or 44 bits (MAC1..3) to int64_t.
  // Shift in unsigned space to avoid UB on negative left shift
  // (UB in C++<20; well-defined in C++20+).
  constexpr int shift = index == 0 ? 33 : 20;
  return static_cast<int64_t>(static_cast<uint64_t>(value) << shift) >> shift;
}

template<uint32_t index, bool pgxp_check = true>
ALWAYS_INLINE static void TruncateAndSetMAC(int64_t value, uint8_t shift)
{
  CheckMACOverflow<index>(value);

  // shift should be done before storing to avoid losing precision
  value >>= shift;

  const uint32_t value32 = static_cast<uint32_t>(static_cast<uint64_t>(value));
  if constexpr (index == 0)
    SetDataRegister<pgxp_check>(24, value32);
  else
    REGS.dr32[24 + index] = value32;
}

template<uint32_t index, bool pgxp_check = true>
ALWAYS_INLINE static void TruncateAndSetIR(int32_t value, bool lm)
{
  constexpr int32_t MIN_VALUE = (index == 0) ? IR0_MIN_VALUE : IR123_MIN_VALUE;
  constexpr int32_t MAX_VALUE = (index == 0) ? IR0_MAX_VALUE : IR123_MAX_VALUE;
  const int32_t actual_min_value = lm ? 0 : MIN_VALUE;
  if (value < actual_min_value)
  {
    value = actual_min_value;
    if constexpr (index == 0)
      REGS.FLAG.ir0_saturated = true;
    else if constexpr (index == 1)
      REGS.FLAG.ir1_saturated = true;
    else if constexpr (index == 2)
      REGS.FLAG.ir2_saturated = true;
    else if constexpr (index == 3)
      REGS.FLAG.ir3_saturated = true;
  }
  else if (value > MAX_VALUE)
  {
    value = MAX_VALUE;
    if constexpr (index == 0)
      REGS.FLAG.ir0_saturated = true;
    else if constexpr (index == 1)
      REGS.FLAG.ir1_saturated = true;
    else if constexpr (index == 2)
      REGS.FLAG.ir2_saturated = true;
    else if constexpr (index == 3)
      REGS.FLAG.ir3_saturated = true;
  }

  // store sign-extended 16-bit value as 32-bit
  if constexpr (index == 0)
    SetDataRegister<pgxp_check>(8, value);
  else
    REGS.dr32[8 + index] = value;
}

template<uint32_t index>
ALWAYS_INLINE static void TruncateAndSetMACAndIR(int64_t value, uint8_t shift, bool lm)
{
  CheckMACOverflow<index>(value);

  // shift should be done before storing to avoid losing precision
  value >>= shift;

  // set MAC
  const int32_t value32 = static_cast<int32_t>(value);
  if constexpr (index == 0)
    SetDataRegister(24, value32);
  else
    REGS.dr32[24 + index] = value32;

  // set IR
  TruncateAndSetIR<index>(value32, lm);
}

void Initialize()
{
  UpdateAspectRatio();
  Reset();
}

void Reset()
{
  std::memset(&REGS, 0, sizeof(REGS));
}

bool DoState(StateWrapper& sw)
{
  sw.DoArray(REGS.r32, NUM_DATA_REGS + NUM_CONTROL_REGS);
  return !sw.HasError();
}

void UpdateAspectRatio()
{
  if (!g_settings.gpu_widescreen_hack)
  {
    s_aspect_ratio = DisplayAspectRatio::R4_3;
    s_default_aspect_ratio = true;
    return;
  }

  s_aspect_ratio = g_settings.display_aspect_ratio;
  s_default_aspect_ratio =
    (s_aspect_ratio == DisplayAspectRatio::R4_3 || s_aspect_ratio == DisplayAspectRatio::Auto ||
     s_aspect_ratio == DisplayAspectRatio::PAR1_1);

  uint32_t num, denom;
  switch (s_aspect_ratio)
  {
    case DisplayAspectRatio::MatchWindow:
    {
      const HostDisplay* display = g_host_interface->GetDisplay();
      if (!display)
      {
        s_aspect_ratio = DisplayAspectRatio::R4_3;
        s_default_aspect_ratio = true;
        return;
      }

      num = display->GetWindowWidth();
      denom = display->GetWindowHeight();
    }
    break;

    case DisplayAspectRatio::Custom:
    {
      num = g_settings.display_aspect_ratio_custom_numerator;
      denom = g_settings.display_aspect_ratio_custom_denominator;
    }
    break;

    default:
      return;
  }

  // (4 / 3) / (num / denom) => gcd((4 * denom) / (3 * num))
  const uint32_t x = 4u * denom;
  const uint32_t y = 3u * num;
  const uint32_t gcd = std::gcd(x, y);

  s_custom_aspect_ratio_numerator = x / gcd;
  s_custom_aspect_ratio_denominator = y / gcd;

  s_custom_aspect_ratio_d = (4.0 / 3.0) / (static_cast<double>(num) / static_cast<double>(denom));
}

uint32_t ReadRegister(uint32_t index)
{
  switch (index)
  {
    case 15: // SXY3
    {
      // mirror of SXY2
      return REGS.r32[14];
    }

    case 28: // IRGB
    case 29: // ORGB
    {
      // ORGB register, convert 16-bit to 555
      const uint8_t r = static_cast<uint8_t>(std::clamp(REGS.IR1 / 0x80, 0x00, 0x1F));
      const uint8_t g = static_cast<uint8_t>(std::clamp(REGS.IR2 / 0x80, 0x00, 0x1F));
      const uint8_t b = static_cast<uint8_t>(std::clamp(REGS.IR3 / 0x80, 0x00, 0x1F));
      return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 5) | (static_cast<uint32_t>(b) << 10);
    }

    default:
      return REGS.r32[index];
  }
}

void WriteRegister(uint32_t index, uint32_t value)
{
  switch (index)
  {
    case 1:  // V0[z]
    case 3:  // V1[z]
    case 5:  // V2[z]
    case 8:  // IR0
    case 9:  // IR1
    case 10: // IR2
    case 11: // IR3
    case 36: // RT33
    case 44: // L33
    case 52: // LR33
    case 58: // H       - sign-extended on read but zext on use
    case 59: // DQA
    case 61: // ZSF3
    case 62: // ZSF4
    {
      // sign-extend z component of vector registers
      REGS.r32[index] = static_cast<uint32_t>(static_cast<int16_t>(value));
    }
    break;

    case 7:  // OTZ
    case 16: // SZ0
    case 17: // SZ1
    case 18: // SZ2
    case 19: // SZ3
    {
      // zero-extend unsigned values
      REGS.r32[index] = static_cast<uint32_t>(static_cast<uint16_t>(value));
    }
    break;

    case 15: // SXY3
    {
      // writing to SXYP pushes to the FIFO
      REGS.r32[12] = REGS.r32[13]; // SXY0 <- SXY1
      REGS.r32[13] = REGS.r32[14]; // SXY1 <- SXY2
      REGS.r32[14] = value;        // SXY2 <- SXYP
    }
    break;

    case 28: // IRGB
    {
      // IRGB register, convert 555 to 16-bit
      REGS.IRGB = value & UINT32_C(0x7FFF);
      REGS.r32[9] = static_cast<uint32_t>(static_cast<int16_t>(static_cast<uint16_t>((value & UINT32_C(0x1F)) * UINT32_C(0x80))));
      REGS.r32[10] = static_cast<uint32_t>(static_cast<int16_t>(static_cast<uint16_t>(((value >> 5) & UINT32_C(0x1F)) * UINT32_C(0x80))));
      REGS.r32[11] = static_cast<uint32_t>(static_cast<int16_t>(static_cast<uint16_t>(((value >> 10) & UINT32_C(0x1F)) * UINT32_C(0x80))));
    }
    break;

    case 30: // LZCS
    {
      REGS.LZCS = static_cast<int32_t>(value);
      REGS.LZCR = CountLeadingBits(value);
    }
    break;

    case 29: // ORGB
    case 31: // LZCR
    {
      // read-only registers
    }
    break;

    case 63: // FLAG
    {
      REGS.FLAG.bits = value & UINT32_C(0x7FFFF000);
      REGS.FLAG.UpdateError();
    }
    break;

    default:
    {
      // written as-is, 2x16 or 1x32 bits
      REGS.r32[index] = value;
    }
    break;
  }
}

ALWAYS_INLINE static void SetOTZ(int32_t value)
{
  if (value < 0)
  {
    REGS.FLAG.sz1_otz_saturated = true;
    value = 0;
  }
  else if (value > 0xFFFF)
  {
    REGS.FLAG.sz1_otz_saturated = true;
    value = 0xFFFF;
  }

  SetDataRegister(7, static_cast<uint32_t>(value));
}

ALWAYS_INLINE static void PushSXY(int32_t x, int32_t y)
{
  if (x < -1024)
  {
    REGS.FLAG.sx2_saturated = true;
    x = -1024;
  }
  else if (x > 1023)
  {
    REGS.FLAG.sx2_saturated = true;
    x = 1023;
  }

  if (y < -1024)
  {
    REGS.FLAG.sy2_saturated = true;
    y = -1024;
  }
  else if (y > 1023)
  {
    REGS.FLAG.sy2_saturated = true;
    y = 1023;
  }

  REGS.dr32[12] = REGS.dr32[13]; // SXY0 <- SXY1
  REGS.dr32[13] = REGS.dr32[14]; // SXY1 <- SXY2
  REGS.dr32[14] = (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16);
}

template<bool pgxp_enable>
ALWAYS_INLINE static void PushSZ(int32_t value)
{
  if (value < 0)
  {
    REGS.FLAG.sz1_otz_saturated = true;
    value = 0;
  }
  else if (value > 0xFFFF)
  {
    REGS.FLAG.sz1_otz_saturated = true;
    value = 0xFFFF;
  }

  if constexpr (pgxp_enable)
    PGXP::GTE_PushDataFIFO(16, 4);
  REGS.dr32[16] = REGS.dr32[17];           // SZ0 <- SZ1
  REGS.dr32[17] = REGS.dr32[18];           // SZ1 <- SZ2
  REGS.dr32[18] = REGS.dr32[19];           // SZ2 <- SZ3
  REGS.dr32[19] = static_cast<uint32_t>(value); // SZ3 <- value
}

static void PushRGBFromMAC()
{
  const uint32_t color = Math::ColorFromMAC(REGS);
  if (g_settings.gpu_pgxp_enable)
    PGXP::GTE_PushDataFIFO(20, 3);
  REGS.dr32[20] = REGS.dr32[21];                        // RGB0 <- RGB1
  REGS.dr32[21] = REGS.dr32[22];                        // RGB1 <- RGB2
  REGS.dr32[22] = color;                               // RGB2 <- Value
}

static void MulMatVec(const int16_t M[3][3], const int32_t* T, int16x4_t V, uint8_t shift, bool lm)
{
  if (shift == 12 && Math::Transform(REGS, M, T, V, lm))
    return;

  const int16_t Vx = vget_lane_s16(V, 0), Vy = vget_lane_s16(V, 1), Vz = vget_lane_s16(V, 2);
#define dot3(i)                                                                                                        \
  TruncateAndSetMACAndIR<i + 1>(                                                                                       \
    SignExtendMACResult<i + 1>(                                                                                        \
      SignExtendMACResult<i + 1>((T ? (int64_t(T[i]) << 12) : 0) + (int64_t(M[i][0]) * int64_t(Vx))) +                 \
      (int64_t(M[i][1]) * int64_t(Vy))) +                                                                              \
      (int64_t(M[i][2]) * int64_t(Vz)),                                                                                \
    shift, lm)

  dot3(0);
  dot3(1);
  dot3(2);

#undef dot3
}

static void MulMatVecBuggy(const int16_t M[3][3], const int32_t T[3], int16x4_t V, uint8_t shift, bool lm)
{
  const int16_t Vx = vget_lane_s16(V, 0), Vy = vget_lane_s16(V, 1), Vz = vget_lane_s16(V, 2);
#define dot3(i)                                                                                                        \
  do                                                                                                                   \
  {                                                                                                                    \
    TruncateAndSetIR<i + 1>(static_cast<int32_t>(SignExtendMACResult<i + 1>(SignExtendMACResult<i + 1>(                    \
                                               (int64_t(T[i]) << 12) + (int64_t(M[i][0]) * int64_t(Vx)))) >>                       \
                                             shift),                                                                   \
                            false);                                                                                    \
    TruncateAndSetMACAndIR<i + 1>(SignExtendMACResult<i + 1>((int64_t(M[i][1]) * int64_t(Vy))) + (int64_t(M[i][2]) * int64_t(Vz)),     \
                                  shift, lm);                                                                          \
  } while (0)

  dot3(0);
  dot3(1);
  dot3(2);

#undef dot3
}

static void Execute_MVMVA(Instruction inst)
{
  REGS.FLAG.Clear();

  const int16_t (*M_ptr)[3];
  int16_t buggy_M[4][3]; // one row more, as three columns are loaded at once
  switch (inst.mvmva_multiply_matrix)
  {
    case 0:
      M_ptr = REGS.RT;
      break;
    case 1:
      M_ptr = REGS.LLM;
      break;
    case 2:
      M_ptr = REGS.LCM;
      break;
    default:
    {
      // buggy
      buggy_M[0][0] = -static_cast<int16_t>(static_cast<uint16_t>(REGS.RGBC[0]) << 4);
      buggy_M[0][1] = static_cast<int16_t>(static_cast<uint16_t>(REGS.RGBC[0]) << 4);
      buggy_M[0][2] = REGS.IR0;
      buggy_M[1][0] = REGS.RT[0][2];
      buggy_M[1][1] = REGS.RT[0][2];
      buggy_M[1][2] = REGS.RT[0][2];
      buggy_M[2][0] = REGS.RT[1][1];
      buggy_M[2][1] = REGS.RT[1][1];
      buggy_M[2][2] = REGS.RT[1][1];
      M_ptr = buggy_M;
    }
    break;
  }

  const int16x4_t V =
    (inst.mvmva_multiply_vector == 3) ? Math::LoadIR(REGS) : Math::LoadVector(REGS, inst.mvmva_multiply_vector);
  switch (inst.mvmva_translation_vector)
  {
    case 0:
      MulMatVec(M_ptr, REGS.TR, V, inst.GetShift(), inst.lm);
      break;
    case 1:
      MulMatVec(M_ptr, REGS.BK, V, inst.GetShift(), inst.lm);
      break;
    case 2:
      MulMatVecBuggy(M_ptr, REGS.FC, V, inst.GetShift(), inst.lm);
      break;
    default:
      MulMatVec(M_ptr, nullptr, V, inst.GetShift(), inst.lm);
      break;
  }

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_SQR(Instruction inst)
{
  REGS.FLAG.Clear();

  // 32-bit multiply for speed - 16x16 isn't >32bit, and we know it won't overflow/underflow.
  const uint8_t shift = inst.GetShift();
  REGS.dr32[25] = static_cast<uint32_t>((int32_t(REGS.IR1) * int32_t(REGS.IR1)) >> shift);
  REGS.dr32[26] = static_cast<uint32_t>((int32_t(REGS.IR2) * int32_t(REGS.IR2)) >> shift);
  REGS.dr32[27] = static_cast<uint32_t>((int32_t(REGS.IR3) * int32_t(REGS.IR3)) >> shift);

  const bool lm = inst.lm;
  TruncateAndSetIR<1>(REGS.MAC1, lm);
  TruncateAndSetIR<2>(REGS.MAC2, lm);
  TruncateAndSetIR<3>(REGS.MAC3, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_OP(Instruction inst)
{
  REGS.FLAG.Clear();

  // Take copies since we overwrite them in each step.
  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;
  const int32_t D1 = int32_t(REGS.RT[0][0]);
  const int32_t D2 = int32_t(REGS.RT[1][1]);
  const int32_t D3 = int32_t(REGS.RT[2][2]);
  const int32_t IR1 = int32_t(REGS.IR1);
  const int32_t IR2 = int32_t(REGS.IR2);
  const int32_t IR3 = int32_t(REGS.IR3);

  // [MAC1,MAC2,MAC3] = [IR3*D2-IR2*D3, IR1*D3-IR3*D1, IR2*D1-IR1*D2] SAR (sf*12)
  // [IR1, IR2, IR3] = [MAC1, MAC2, MAC3]; copy result
  TruncateAndSetMACAndIR<1>(int64_t(IR3 * D2) - int64_t(IR2 * D3), shift, lm);
  TruncateAndSetMACAndIR<2>(int64_t(IR1 * D3) - int64_t(IR3 * D1), shift, lm);
  TruncateAndSetMACAndIR<3>(int64_t(IR2 * D1) - int64_t(IR1 * D2), shift, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

/// Makes the picture narrower for a wider screen.
ALWAYS_INLINE static int64_t ScaleProjectedX(int64_t x)
{
  if (s_default_aspect_ratio)
    return x;

  switch (s_aspect_ratio)
  {
    case DisplayAspectRatio::R16_9:
      return (x * 3) / 4;

    case DisplayAspectRatio::R19_9:
      return (x * 12) / 19;

    case DisplayAspectRatio::R20_9:
      return (x * 3) / 5;

    case DisplayAspectRatio::Custom:
    case DisplayAspectRatio::MatchWindow:
      return (x * int64_t(s_custom_aspect_ratio_numerator)) / int64_t(s_custom_aspect_ratio_denominator);

    default:
      return x;
  }
}

ALWAYS_INLINE static double GetPreciseXScale()
{
  if (s_default_aspect_ratio)
    return 1.0;

  switch (s_aspect_ratio)
  {
    case DisplayAspectRatio::MatchWindow:
    case DisplayAspectRatio::Custom:
      return s_custom_aspect_ratio_d;

    case DisplayAspectRatio::R16_9:
      return 0.75;

    case DisplayAspectRatio::R19_9:
      return 12.0 / 19.0;

    case DisplayAspectRatio::R20_9:
      return 0.6;

    default:
      return 1.0;
  }
}

/// What the projection of a vertex gives without rounding. x, y and z are the sums before the shift, ir1, ir2, sz3 and
/// quotient what the GTE has made of them.
ALWAYS_INLINE static void PushPreciseVertex(int64_t x, int64_t y, int64_t z, uint8_t shift, bool lm, int32_t ir1,
                                            int32_t ir2, uint32_t sz3, uint32_t quotient, uint32_t sxy)
{
  double precise_sz3, precise_ir1, precise_ir2;

  if (g_settings.gpu_pgxp_preserve_proj_fp)
  {
    const double inv_shift = (shift != 0) ? (1.0 / 4096.0) : 1.0;
    const double ir_min = lm ? 0.0 : static_cast<double>(IR123_MIN_VALUE);
    precise_sz3 = std::clamp(static_cast<double>(z) * (1.0 / 4096.0), 0.0, 65535.0);
    precise_ir1 = std::clamp(static_cast<double>(x) * inv_shift, ir_min, static_cast<double>(IR123_MAX_VALUE));
    precise_ir2 = std::clamp(static_cast<double>(y) * inv_shift, ir_min, static_cast<double>(IR123_MAX_VALUE));
  }
  else
  {
    precise_sz3 = static_cast<double>(sz3);
    precise_ir1 = static_cast<double>(ir1);
    precise_ir2 = static_cast<double>(ir2);
  }

  // Perform projection divide and OFX/OFY addition in double to avoid float cancellation on large screen offsets.
  const double h_d = static_cast<double>(REGS.H);
  const double precise_z = std::max(h_d * 0.5, precise_sz3);
  const double precise_h_div_sz =
    (precise_z > 0.0) ? (h_d / precise_z) : (static_cast<double>(quotient) / 65536.0);
  double precise_x_d = precise_ir1 * precise_h_div_sz;

  precise_x_d *= GetPreciseXScale();
  precise_x_d += static_cast<double>(REGS.OFX) / 65536.0;
  const double precise_y_d = (static_cast<double>(REGS.OFY) / 65536.0) + (precise_ir2 * precise_h_div_sz);

  const float precise_x = std::clamp<float>(static_cast<float>(precise_x_d), -1024.0f, 1023.0f);
  const float precise_y = std::clamp<float>(static_cast<float>(precise_y_d), -1024.0f, 1023.0f);
  PGXP::GTE_PushSXYZ2f(precise_x, precise_y, static_cast<float>(precise_z), sxy);
}

/// The same for a vertex that has been projected by the short way, which doesn't set IR below 0 apart.
ALWAYS_INLINE static void PushPreciseVertex(const int16_t V[3], uint32_t sz3, uint32_t sxy)
{
  int64_t sums[3];
  for (uint32_t i = 0; i < 3; i++)
  {
    sums[i] = (static_cast<int64_t>(REGS.TR[i]) << 12) + static_cast<int64_t>(REGS.RT[i][0] * V[0]) +
              static_cast<int64_t>(REGS.RT[i][1] * V[1]) + static_cast<int64_t>(REGS.RT[i][2] * V[2]);
  }
  const auto limit = [](int64_t sum) {
    return std::clamp(static_cast<int32_t>(sum >> 12), IR123_MIN_VALUE, IR123_MAX_VALUE);
  };
  // The quotient is only looked at when both the distance and H are 0, which gives the largest one.
  PushPreciseVertex(sums[0], sums[1], sums[2], 12, false, limit(sums[0]), limit(sums[1]), sz3, 0x1FFFFu, sxy);
}

/// PushPreciseVertex() for all vertices of a triangle that has been projected by the short way. The results are the same to
/// the last bit, so y is rounded once and x twice.
static bool PushPreciseTriangle()
{
  // Without H the distance can be zero.
  if (g_settings.gpu_pgxp_vertex_cache || REGS.H == 0)
    return false;

  const bool preserve_fraction = g_settings.gpu_pgxp_preserve_proj_fp;

  struct Lanes
  {
    float64x2_t low; // the first two vertices
    float64x1_t high;
  };
  const int16x4x4_t v = vld4_s16(REGS.V0);
  const auto transform = [&v, preserve_fraction](uint32_t row) {
    const int32x4_t a = vmull_n_s16(v.val[0], REGS.RT[row][0]);
    const int32x4_t b = vmull_n_s16(v.val[1], REGS.RT[row][1]);
    const int32x4_t c = vmull_n_s16(v.val[2], REGS.RT[row][2]);
    const int64x2_t translation = vshlq_n_s64(vdupq_n_s64(REGS.TR[row]), 12);
    const int64x2_t low = vaddw_s32(vaddl_s32(vget_low_s32(a), vget_low_s32(b)), vget_low_s32(c));
    const int64x2_t high = vaddw_high_s32(vaddl_high_s32(a, b), c);
    const Lanes sum = {vcvtq_n_f64_s64(vaddq_s64(low, translation), 12),
                       vcvt_n_f64_s64(vget_low_s64(vaddq_s64(high, translation)), 12)};
    // The GTE itself rounds down.
    return preserve_fraction ? sum : Lanes{vrndmq_f64(sum.low), vrndm_f64(sum.high)};
  };
  const auto limit = [](const Lanes& value, double min, double max) {
    return Lanes{vminq_f64(vmaxq_f64(value.low, vdupq_n_f64(min)), vdupq_n_f64(max)),
                 vmin_f64(vmax_f64(value.high, vdup_n_f64(min)), vdup_n_f64(max))};
  };
  const Lanes ir1 = limit(transform(0), IR123_MIN_VALUE, IR123_MAX_VALUE);
  const Lanes ir2 = limit(transform(1), IR123_MIN_VALUE, IR123_MAX_VALUE);
  const double h = static_cast<double>(REGS.H);
  const Lanes z = limit(transform(2), h * 0.5, 65535.0);
  const Lanes quotient = {vdivq_f64(vdupq_n_f64(h), z.low), vdiv_f64(vdup_n_f64(h), z.high)};

  const double scale = GetPreciseXScale();
  const float64x2_t ofx = vdupq_n_f64(static_cast<double>(REGS.OFX) / 65536.0);
  const float64x2_t ofy = vdupq_n_f64(static_cast<double>(REGS.OFY) / 65536.0);
  const Lanes x = {vaddq_f64(vmulq_n_f64(vmulq_f64(ir1.low, quotient.low), scale), ofx),
                   vadd_f64(vmul_n_f64(vmul_f64(ir1.high, quotient.high), scale), vget_low_f64(ofx))};
  const Lanes y = {vfmaq_f64(ofy, ir2.low, quotient.low), vfma_f64(vget_low_f64(ofy), ir2.high, quotient.high)};

  const auto to_float = [](const Lanes& value) {
    return vcvt_high_f32_f64(vcvt_f32_f64(value.low), vcombine_f64(value.high, value.high));
  };
  const auto limit_position = [](float32x4_t value) {
    return vminq_f32(vmaxq_f32(value, vdupq_n_f32(-1024.0f)), vdupq_n_f32(1023.0f));
  };
  PGXP::GTE_SetSXYZ(limit_position(to_float(x)), limit_position(to_float(y)), to_float(z), &REGS.dr32[12]);
  return true;
}

template<bool pgxp_enable>
static void RTPS(const int16_t V[3], uint8_t shift, bool lm, bool last)
{
#define dot3(i)                                                                                                        \
  SignExtendMACResult<i + 1>(SignExtendMACResult<i + 1>((int64_t(REGS.TR[i]) << 12) + (int64_t(REGS.RT[i][0]) * int64_t(V[0]))) +  \
                             (int64_t(REGS.RT[i][1]) * int64_t(V[1]))) +                                                       \
    (int64_t(REGS.RT[i][2]) * int64_t(V[2]))

  // IR1 = MAC1 = (TRX*1000h + RT11*VX0 + RT12*VY0 + RT13*VZ0) SAR (sf*12)
  // IR2 = MAC2 = (TRY*1000h + RT21*VX0 + RT22*VY0 + RT23*VZ0) SAR (sf*12)
  // IR3 = MAC3 = (TRZ*1000h + RT31*VX0 + RT32*VY0 + RT33*VZ0) SAR (sf*12)
  const int64_t x = dot3(0);
  const int64_t y = dot3(1);
  const int64_t z = dot3(2);
  TruncateAndSetMAC<1>(x, shift);
  TruncateAndSetMAC<2>(y, shift);
  TruncateAndSetMAC<3>(z, shift);
  TruncateAndSetIR<1>(REGS.MAC1, lm);
  TruncateAndSetIR<2>(REGS.MAC2, lm);

  // The command does saturate IR1,IR2,IR3 to -8000h..+7FFFh (regardless of lm bit). When using RTP with sf=0, then the
  // IR3 saturation flag (FLAG.22) gets set <only> if "MAC3 SAR 12" exceeds -8000h..+7FFFh (although IR3 is saturated
  // when "MAC3" exceeds -8000h..+7FFFh).
  const int32_t ir3_unshifted = int32_t(z >> 12);
  if (ir3_unshifted < IR123_MIN_VALUE || ir3_unshifted > IR123_MAX_VALUE)
    REGS.FLAG.ir3_saturated = true;
  REGS.dr32[11] = static_cast<uint32_t>(std::clamp(REGS.MAC3, lm ? 0 : IR123_MIN_VALUE, IR123_MAX_VALUE));
#undef dot3

  // SZ3 = MAC3 SAR ((1-sf)*12)                           ;ScreenZ FIFO 0..+FFFFh
  PushSZ<pgxp_enable>(int32_t(z >> 12));

  // MAC0=(((H*20000h/SZ3)+1)/2)*IR1+OFX, SX2=MAC0/10000h ;ScrX FIFO -400h..+3FFh
  // MAC0=(((H*20000h/SZ3)+1)/2)*IR2+OFY, SY2=MAC0/10000h ;ScrY FIFO -400h..+3FFh
  const int64_t result = static_cast<int64_t>(Math::Divide(REGS.H, REGS.SZ3, REGS.FLAG.bits));
  const int64_t base_sx = result * int64_t(REGS.IR1);

  const int64_t Sx = ScaleProjectedX(base_sx) + int64_t(REGS.OFX);
  const int64_t Sy = result * int64_t(REGS.IR2) + int64_t(REGS.OFY);
  CheckMACOverflow<0>(Sx);
  CheckMACOverflow<0>(Sy);
  PushSXY(int32_t(Sx >> 16), int32_t(Sy >> 16));

  if constexpr (pgxp_enable)
  {
    PushPreciseVertex(x, y, z, shift, lm, REGS.IR1, REGS.IR2, REGS.SZ3, static_cast<uint32_t>(result), REGS.dr32[14]);
  }

  if (last)
  {
    // MAC0=(((H*20000h/SZ3)+1)/2)*DQA+DQB, IR0=MAC0/1000h  ;Depth cueing 0..+1000h
    const int64_t Sz = result * int64_t(REGS.DQA) + int64_t(REGS.DQB);
    TruncateAndSetMAC<0, pgxp_enable>(Sz, 0);
    TruncateAndSetIR<0, pgxp_enable>(int32_t(Sz >> 12), true);
    if constexpr (pgxp_enable)
      SyncPGXPArithmeticRegisters<true>();
  }
}

template<bool pgxp_enable>
static void Execute_RTPS(Instruction inst)
{
  if (inst.sf && !inst.lm && Math::ProjectVertex(REGS, ScaleProjectedX))
  {
    if constexpr (pgxp_enable)
    {
      PushPreciseVertex(REGS.V0, REGS.SZ3, REGS.dr32[14]);
      PGXP::GTE_FinishProjection(1);
    }
    return;
  }

  REGS.FLAG.Clear();
  RTPS<pgxp_enable>(REGS.V0, inst.GetShift(), inst.lm, true);
  REGS.FLAG.UpdateError();
}

template<bool pgxp_enable>
static void Execute_RTPT(Instruction inst)
{
  if (inst.sf && !inst.lm && Math::ProjectTriangle(REGS, !s_default_aspect_ratio, ScaleProjectedX))
  {
    if constexpr (pgxp_enable)
    {
      if (!PushPreciseTriangle())
      {
        PushPreciseVertex(REGS.V0, REGS.SZ1, REGS.dr32[12]);
        PushPreciseVertex(REGS.V1, REGS.SZ2, REGS.dr32[13]);
        PushPreciseVertex(REGS.V2, REGS.SZ3, REGS.dr32[14]);
      }
      PGXP::GTE_FinishProjection(3);
    }
    return;
  }

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  RTPS<pgxp_enable>(REGS.V0, shift, lm, false);
  RTPS<pgxp_enable>(REGS.V1, shift, lm, false);
  RTPS<pgxp_enable>(REGS.V2, shift, lm, true);

  REGS.FLAG.UpdateError();
}

static void Execute_NCLIP(Instruction inst)
{
  // MAC0 =   SX0*SY1 + SX1*SY2 + SX2*SY0 - SX0*SY2 - SX1*SY0 - SX2*SY1
  Math::ClipNormal(REGS);
  if (g_settings.gpu_pgxp_enable)
    CPU::g_state.pgxp.gte_data_states[24] = PGXP::ValueState::Integer;
}

static void Execute_NCLIP_PGXP(Instruction inst)
{
  if (PGXP::GTE_NCLIP_valid(REGS.dr32[12], REGS.dr32[13], REGS.dr32[14]))
  {
    REGS.FLAG.Clear();
    const double area = std::trunc(PGXP::GTE_NCLIP());
    if (area >= double(MAC0_MIN_VALUE) && area <= double(MAC0_MAX_VALUE))
    {
      SetDataRegister(24, static_cast<int32_t>(area));
    }
    else
    {
      REGS.FLAG.mac0_underflow = area < double(MAC0_MIN_VALUE);
      REGS.FLAG.mac0_overflow = area > double(MAC0_MAX_VALUE);
      // Wrap only after recording overflow. The remainder fits int64 even
      // when finite tracked coordinates produce an area outside its range.
      const int64_t wrapped = static_cast<int64_t>(std::fmod(area, 4294967296.0));
      SetDataRegister(24, static_cast<uint32_t>(wrapped));
      REGS.FLAG.UpdateError();
    }
  }
  else
  {
    Execute_NCLIP(inst);
  }
}

static void Execute_AVSZ3(Instruction inst)
{
  REGS.FLAG.Clear();

  const int64_t result = int64_t(REGS.ZSF3) * int32_t(uint32_t(REGS.SZ1) + uint32_t(REGS.SZ2) + uint32_t(REGS.SZ3));
  TruncateAndSetMAC<0>(result, 0);
  SetOTZ(int32_t(result >> 12));

  REGS.FLAG.UpdateError();
}

static void Execute_AVSZ4(Instruction inst)
{
  REGS.FLAG.Clear();

  const int64_t result = int64_t(REGS.ZSF4) * int32_t(uint32_t(REGS.SZ0) + uint32_t(REGS.SZ1) + uint32_t(REGS.SZ2) + uint32_t(REGS.SZ3));
  TruncateAndSetMAC<0>(result, 0);
  SetOTZ(int32_t(result >> 12));

  REGS.FLAG.UpdateError();
}

/// After the quick way of a command that adds colours. PGXP has no precise values for what comes out of it.
ALWAYS_INLINE static bool FinishColors(uint32_t count)
{
  if (g_settings.gpu_pgxp_enable)
    PGXP::GTE_FinishColors(count);
  return true;
}

static ALWAYS_INLINE void InterpolateColor(int32x4_t in_MAC, uint8_t shift, bool lm)
{
  const int64_t in_MAC1 = vgetq_lane_s32(in_MAC, 0);
  const int64_t in_MAC2 = vgetq_lane_s32(in_MAC, 1);
  const int64_t in_MAC3 = vgetq_lane_s32(in_MAC, 2);

  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0
  //   [IR1,IR2,IR3] = (([RFC,GFC,BFC] SHL 12) - [MAC1,MAC2,MAC3]) SAR (sf*12)
  TruncateAndSetMACAndIR<1>((int64_t(REGS.FC[0]) << 12) - in_MAC1, shift, false);
  TruncateAndSetMACAndIR<2>((int64_t(REGS.FC[1]) << 12) - in_MAC2, shift, false);
  TruncateAndSetMACAndIR<3>((int64_t(REGS.FC[2]) << 12) - in_MAC3, shift, false);

  //   [MAC1,MAC2,MAC3] = (([IR1,IR2,IR3] * IR0) + [MAC1,MAC2,MAC3])
  // [MAC1,MAC2,MAC3] = [MAC1,MAC2,MAC3] SAR (sf*12)
  TruncateAndSetMACAndIR<1>(int64_t(int32_t(REGS.IR1) * int32_t(REGS.IR0)) + in_MAC1, shift, lm);
  TruncateAndSetMACAndIR<2>(int64_t(int32_t(REGS.IR2) * int32_t(REGS.IR0)) + in_MAC2, shift, lm);
  TruncateAndSetMACAndIR<3>(int64_t(int32_t(REGS.IR3) * int32_t(REGS.IR0)) + in_MAC3, shift, lm);
}

static void NCS(uint32_t vector, uint8_t shift, bool lm)
{
  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (LLM*V0) SAR (sf*12)
  MulMatVec(REGS.LLM, nullptr, Math::LoadVector(REGS, vector), shift, lm);

  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (BK*1000h + LCM*IR) SAR (sf*12)
  MulMatVec(REGS.LCM, REGS.BK, Math::LoadIR(REGS), shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();
}

static void Execute_NCS(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Light, 1>(REGS, inst.lm) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  NCS(0, inst.GetShift(), inst.lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_NCT(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Light, 3>(REGS, inst.lm) && FinishColors(3))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  NCS(0, shift, lm);
  NCS(1, shift, lm);
  NCS(2, shift, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void NCCS(uint32_t vector, uint8_t shift, bool lm)
{
  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (LLM*V0) SAR (sf*12)
  MulMatVec(REGS.LLM, nullptr, Math::LoadVector(REGS, vector), shift, lm);

  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (BK*1000h + LCM*IR) SAR (sf*12)
  MulMatVec(REGS.LCM, REGS.BK, Math::LoadIR(REGS), shift, lm);

  // [MAC1,MAC2,MAC3] = [R*IR1,G*IR2,B*IR3] SHL 4          ;<--- for NCDx/NCCx
  // [MAC1,MAC2,MAC3] = [MAC1,MAC2,MAC3] SAR (sf*12)       ;<--- for NCDx/NCCx
  Math::SetMACAndIR(REGS, vshlq_s32(Math::MultiplyColor(REGS), vdupq_n_s32(-shift)), lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();
}

static void Execute_NCCS(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Color, 1>(REGS, inst.lm) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  NCCS(0, inst.GetShift(), inst.lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_NCCT(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Color, 3>(REGS, inst.lm) && FinishColors(3))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  NCCS(0, shift, lm);
  NCCS(1, shift, lm);
  NCCS(2, shift, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void NCDS(uint32_t vector, uint8_t shift, bool lm)
{
  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (LLM*V0) SAR (sf*12)
  MulMatVec(REGS.LLM, nullptr, Math::LoadVector(REGS, vector), shift, lm);

  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (BK*1000h + LCM*IR) SAR (sf*12)
  MulMatVec(REGS.LCM, REGS.BK, Math::LoadIR(REGS), shift, lm);

  // No need to assign these to MAC[1-3], as it'll never overflow.
  // [MAC1,MAC2,MAC3] = [R*IR1,G*IR2,B*IR3] SHL 4          ;<--- for NCDx/NCCx
  const int32x4_t in_MAC = Math::MultiplyColor(REGS);

  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0                   ;<--- for NCDx only
  InterpolateColor(in_MAC, shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();
}

static void Execute_NCDS(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Depth, 1>(REGS, inst.lm) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  NCDS(0, inst.GetShift(), inst.lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_NCDT(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Depth, 3>(REGS, inst.lm) && FinishColors(3))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  NCDS(0, shift, lm);
  NCDS(1, shift, lm);
  NCDS(2, shift, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_CC(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Color, 0>(REGS, inst.lm) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (BK*1000h + LCM*IR) SAR (sf*12)
  MulMatVec(REGS.LCM, REGS.BK, Math::LoadIR(REGS), shift, lm);

  // [MAC1,MAC2,MAC3] = [R*IR1,G*IR2,B*IR3] SHL 4
  // [MAC1,MAC2,MAC3] = [MAC1,MAC2,MAC3] SAR (sf*12)
  Math::SetMACAndIR(REGS, vshlq_s32(Math::MultiplyColor(REGS), vdupq_n_s32(-shift)), lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_CDP(Instruction inst)
{
  if (inst.sf && Math::Shade<Math::Shading::Depth, 0>(REGS, inst.lm) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // [IR1,IR2,IR3] = [MAC1,MAC2,MAC3] = (BK*1000h + LCM*IR) SAR (sf*12)
  MulMatVec(REGS.LCM, REGS.BK, Math::LoadIR(REGS), shift, lm);

  // No need to assign these to MAC[1-3], as it'll never overflow.
  // [MAC1,MAC2,MAC3] = [R*IR1,G*IR2,B*IR3] SHL 4
  const int32x4_t in_MAC = Math::MultiplyColor(REGS);

  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0                   ;<--- for CDP only
  // [MAC1, MAC2, MAC3] = [MAC1, MAC2, MAC3] SAR(sf * 12)
  InterpolateColor(in_MAC, shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void DPCS(const uint8_t color[3], uint8_t shift, bool lm)
{
  // In: [IR1,IR2,IR3]=Vector, FC=Far Color, IR0=Interpolation value, CODE=MSB of RGBC
  // [MAC1,MAC2,MAC3] = [R,G,B] SHL 16                     ;<--- for DPCS/DPCT
  TruncateAndSetMAC<1>((int64_t(static_cast<uint64_t>(color[0])) << 16), 0);
  TruncateAndSetMAC<2>((int64_t(static_cast<uint64_t>(color[1])) << 16), 0);
  TruncateAndSetMAC<3>((int64_t(static_cast<uint64_t>(color[2])) << 16), 0);

  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0
  InterpolateColor(Math::Load3(&REGS.MAC1), shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();
}

static void Execute_DPCS(Instruction inst)
{
  if (inst.sf && Math::InterpolateToFarColor(REGS, 1, inst.lm, [] { return Math::ExpandColor(REGS.dr32[6]); }) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  DPCS(REGS.RGBC, inst.GetShift(), inst.lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_DPCT(Instruction inst)
{
  if (inst.sf && Math::InterpolateToFarColor(REGS, 3, inst.lm, [] { return Math::ExpandColor(REGS.dr32[20]); }) && FinishColors(3))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  for (uint32_t i = 0; i < 3; i++)
    DPCS(REGS.RGB0, shift, lm);

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_DCPL(Instruction inst)
{
  if (inst.sf && Math::InterpolateToFarColor(REGS, 1, inst.lm, [] { return Math::MultiplyColor(REGS); }) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // No need to assign these to MAC[1-3], as it'll never overflow.
  // [MAC1,MAC2,MAC3] = [R*IR1,G*IR2,B*IR3] SHL 4          ;<--- for DCPL only
  const int32x4_t in_MAC = Math::MultiplyColor(REGS);

  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0
  InterpolateColor(in_MAC, shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_INTPL(Instruction inst)
{
  if (inst.sf && Math::InterpolateToFarColor(REGS, 1, inst.lm, [] { return vshll_n_s16(Math::LoadIR(REGS), 12); }) && FinishColors(1))
    return;

  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // No need to assign these to MAC[1-3], as it'll never overflow.
  // [MAC1,MAC2,MAC3] = [IR1,IR2,IR3] SHL 12               ;<--- for INTPL only
  // [MAC1,MAC2,MAC3] = MAC+(FC-MAC)*IR0
  InterpolateColor(vshll_n_s16(Math::LoadIR(REGS), 12), shift, lm);

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_GPL(Instruction inst)
{
  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // [MAC1,MAC2,MAC3] = [MAC1,MAC2,MAC3] SHL (sf*12)       ;<--- for GPL only
  // [MAC1,MAC2,MAC3] = (([IR1,IR2,IR3] * IR0) + [MAC1,MAC2,MAC3]) SAR (sf*12)
  if (shift != 12 || !Math::AddScaledIR(REGS, true, lm))
  {
    TruncateAndSetMACAndIR<1>((int64_t(int32_t(REGS.IR1) * int32_t(REGS.IR0)) + (int64_t(REGS.MAC1) << shift)), shift, lm);
    TruncateAndSetMACAndIR<2>((int64_t(int32_t(REGS.IR2) * int32_t(REGS.IR0)) + (int64_t(REGS.MAC2) << shift)), shift, lm);
    TruncateAndSetMACAndIR<3>((int64_t(int32_t(REGS.IR3) * int32_t(REGS.IR0)) + (int64_t(REGS.MAC3) << shift)), shift, lm);
  }

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

static void Execute_GPF(Instruction inst)
{
  REGS.FLAG.Clear();

  const uint8_t shift = inst.GetShift();
  const bool lm = inst.lm;

  // [MAC1,MAC2,MAC3] = [0,0,0]                            ;<--- for GPF only
  // [MAC1,MAC2,MAC3] = (([IR1,IR2,IR3] * IR0) + [MAC1,MAC2,MAC3]) SAR (sf*12)
  if (shift != 12 || !Math::AddScaledIR(REGS, false, lm))
  {
    TruncateAndSetMACAndIR<1>(int64_t(int32_t(REGS.IR1) * int32_t(REGS.IR0)), shift, lm);
    TruncateAndSetMACAndIR<2>(int64_t(int32_t(REGS.IR2) * int32_t(REGS.IR0)), shift, lm);
    TruncateAndSetMACAndIR<3>(int64_t(int32_t(REGS.IR3) * int32_t(REGS.IR0)), shift, lm);
  }

  // Color FIFO = [MAC1/16,MAC2/16,MAC3/16,CODE], [IR1,IR2,IR3] = [MAC1,MAC2,MAC3]
  PushRGBFromMAC();

  SyncPGXPArithmeticRegisters();
  REGS.FLAG.UpdateError();
}

void ExecuteInstruction(uint32_t inst_bits)
{
  const Instruction inst{inst_bits};
  switch (inst.command)
  {
    case 0x01:
      CPU::AddGTETicks(15);
      if (g_settings.gpu_pgxp_enable)
        Execute_RTPS<true>(inst);
      else
        Execute_RTPS<false>(inst);
      break;

    case 0x06:
    {
      CPU::AddGTETicks(8);
      if (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_culling)
        Execute_NCLIP_PGXP(inst);
      else
        Execute_NCLIP(inst);
    }
    break;

    case 0x0C:
      CPU::AddGTETicks(6);
      Execute_OP(inst);
      break;

    case 0x10:
      CPU::AddGTETicks(8);
      Execute_DPCS(inst);
      break;

    case 0x11:
      CPU::AddGTETicks(8);
      Execute_INTPL(inst);
      break;

    case 0x12:
      CPU::AddGTETicks(8);
      Execute_MVMVA(inst);
      break;

    case 0x13:
      CPU::AddGTETicks(19);
      Execute_NCDS(inst);
      break;

    case 0x14:
      CPU::AddGTETicks(13);
      Execute_CDP(inst);
      break;

    case 0x16:
      CPU::AddGTETicks(44);
      Execute_NCDT(inst);
      break;

    case 0x1B:
      CPU::AddGTETicks(17);
      Execute_NCCS(inst);
      break;

    case 0x1C:
      CPU::AddGTETicks(11);
      Execute_CC(inst);
      break;

    case 0x1E:
      CPU::AddGTETicks(14);
      Execute_NCS(inst);
      break;

    case 0x20:
      CPU::AddGTETicks(30);
      Execute_NCT(inst);
      break;

    case 0x28:
      CPU::AddGTETicks(5);
      Execute_SQR(inst);
      break;

    case 0x29:
      CPU::AddGTETicks(8);
      Execute_DCPL(inst);
      break;

    case 0x2A:
      CPU::AddGTETicks(17);
      Execute_DPCT(inst);
      break;

    case 0x2D:
      CPU::AddGTETicks(5);
      Execute_AVSZ3(inst);
      break;

    case 0x2E:
      CPU::AddGTETicks(6);
      Execute_AVSZ4(inst);
      break;

    case 0x30:
      CPU::AddGTETicks(23);
      if (g_settings.gpu_pgxp_enable)
        Execute_RTPT<true>(inst);
      else
        Execute_RTPT<false>(inst);
      break;

    case 0x3D:
      CPU::AddGTETicks(5);
      Execute_GPF(inst);
      break;

    case 0x3E:
      CPU::AddGTETicks(5);
      Execute_GPL(inst);
      break;

    case 0x3F:
      CPU::AddGTETicks(39);
      Execute_NCCT(inst);
      break;

    default:
      break;
  }
}

using CommandFunction = void (*)(Instruction);

template<CommandFunction IMPL>
ECR_JIT_CALL static void ExecuteAny(Instruction inst)
{
  [[clang::always_inline]] IMPL(inst);
}

/// A command whose bits are known when the core is built, so that nothing has to look at them.
template<CommandFunction IMPL, uint32_t BITS>
ECR_JIT_CALL static void ExecuteFixed(Instruction)
{
  [[clang::always_inline]] IMPL(Instruction{BITS});
}

static constexpr uint32_t SF_BIT = 1u << 19, LM_BIT = 1u << 10;

template<CommandFunction IMPL>
static InstructionImpl GetUsualImpl(Instruction inst)
{
  if (!inst.sf)
    return &ExecuteAny<IMPL>;
  return inst.lm ? &ExecuteFixed<IMPL, SF_BIT | LM_BIT> : &ExecuteFixed<IMPL, SF_BIT>;
}

/// The matrix and the two vectors of MVMVA are in bits 13 to 18.
template<size_t... I>
static constexpr std::array<InstructionImpl, sizeof...(I)> MakeMVMVAImpls(std::index_sequence<I...>)
{
  return {&ExecuteFixed<&Execute_MVMVA, SF_BIT | (static_cast<uint32_t>(I & 63) << 13) | ((I & 64) ? LM_BIT : 0)>...};
}

static InstructionImpl GetMVMVAImpl(Instruction inst)
{
  static constexpr auto impls = MakeMVMVAImpls(std::make_index_sequence<128>());
  return inst.sf ? impls[((inst.bits >> 13) & 63) | (inst.lm ? 64 : 0)] : &ExecuteAny<&Execute_MVMVA>;
}

InstructionImpl GetInstructionImpl(uint32_t inst_bits, TickCount* ticks)
{
  const Instruction inst{inst_bits};
  switch (inst.command)
  {
    case 0x01:
      *ticks = 15;
      return g_settings.gpu_pgxp_enable ? GetUsualImpl<&Execute_RTPS<true>>(inst) : GetUsualImpl<&Execute_RTPS<false>>(inst);

    case 0x06:
    {
      *ticks = 8;
      if (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_culling)
        return &ExecuteAny<&Execute_NCLIP_PGXP>;
      else
        return &ExecuteAny<&Execute_NCLIP>;
    }

    case 0x0C:
      *ticks = 6;
      return GetUsualImpl<&Execute_OP>(inst);

    case 0x10:
      *ticks = 8;
      return GetUsualImpl<&Execute_DPCS>(inst);

    case 0x11:
      *ticks = 8;
      return GetUsualImpl<&Execute_INTPL>(inst);

    case 0x12:
      *ticks = 8;
      return GetMVMVAImpl(inst);

    case 0x13:
      *ticks = 19;
      return GetUsualImpl<&Execute_NCDS>(inst);

    case 0x14:
      *ticks = 13;
      return GetUsualImpl<&Execute_CDP>(inst);

    case 0x16:
      *ticks = 44;
      return GetUsualImpl<&Execute_NCDT>(inst);

    case 0x1B:
      *ticks = 17;
      return GetUsualImpl<&Execute_NCCS>(inst);

    case 0x1C:
      *ticks = 11;
      return GetUsualImpl<&Execute_CC>(inst);

    case 0x1E:
      *ticks = 14;
      return GetUsualImpl<&Execute_NCS>(inst);

    case 0x20:
      *ticks = 30;
      return GetUsualImpl<&Execute_NCT>(inst);

    case 0x28:
      *ticks = 5;
      return GetUsualImpl<&Execute_SQR>(inst);

    case 0x29:
      *ticks = 8;
      return GetUsualImpl<&Execute_DCPL>(inst);

    case 0x2A:
      *ticks = 17;
      return GetUsualImpl<&Execute_DPCT>(inst);

    case 0x2D:
      *ticks = 5;
      return &ExecuteAny<&Execute_AVSZ3>;

    case 0x2E:
      *ticks = 6;
      return &ExecuteAny<&Execute_AVSZ4>;

    case 0x30:
      *ticks = 23;
      return g_settings.gpu_pgxp_enable ? GetUsualImpl<&Execute_RTPT<true>>(inst) : GetUsualImpl<&Execute_RTPT<false>>(inst);

    case 0x3D:
      *ticks = 5;
      return GetUsualImpl<&Execute_GPF>(inst);

    case 0x3E:
      *ticks = 5;
      return GetUsualImpl<&Execute_GPL>(inst);

    case 0x3F:
      *ticks = 39;
      return GetUsualImpl<&Execute_NCCT>(inst);

    default:
      break;
  }
  return nullptr;
}

} // namespace GTE
