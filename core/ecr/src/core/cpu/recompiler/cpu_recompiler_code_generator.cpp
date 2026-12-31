#include "core/cpu/recompiler/cpu_recompiler_code_generator.h"
#include "common/util/bitutils.h"
#include "common/util/log.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/cpu/gte.h"
#include "core/cpu/pgxp.h"
#include "core/system/settings.h"
#include <array>
#include <cstring>
#include <optional>
Log_SetChannel(CPU::Recompiler);

// TODO: Turn load+sext/zext into a single signed/unsigned load
// TODO: mulx/shlx/etc
// TODO: when writing to the same register, don't allocate a temporary and copy it (mainly for shifts)

namespace CPU::Recompiler {

bool CodeGenerator::CompileBlock(CodeBlock* block, CodeBlock::HostCodePointer* out_host_code, uint32_t* out_host_code_size)
{
  // TODO: Align code buffer.

  m_block = block;
  m_block_start = block->instructions.data();
  m_block_end = block->instructions.data() + block->instructions.size();

  m_pc = block->GetPC();
  m_pc_valid = true;

  EmitBeginBlock(true);
  BlockPrologue();
  AnalyzeIdleLoop();

  m_current_instruction = m_block_start;
  while (m_current_instruction != m_block_end)
  {
    if (!CompileInstruction(*m_current_instruction) || m_register_cache.IsOutOfRegisters())
    {
      m_current_instruction = nullptr;
      m_block_end = nullptr;
      m_block_start = nullptr;
      m_block = nullptr;
      return false;
    }

    m_current_instruction++;
  }

  if (!m_block_linked)
  {
    /* A block that stops in straight-line code (too long, or before an instruction it cannot compile)
     * carries on at the next instruction; branches and exceptions have set the PC themselves. */
    const CodeBlockInstruction& last = *(m_block_end - 1);
    if (m_pc_valid && !last.is_branch_instruction && !last.is_branch_delay_slot &&
        !IsExitBlockInstruction(last.instruction))
    {
      WriteNewPC(CalculatePC(), true);
    }

    if (g_settings.cpu_recompiler_block_linking && last.is_branch_delay_slot)
    {
      const bool leaves_load_delay = m_load_delay_dirty || m_register_cache.HasLoadDelay();
      Value target;
      if (m_indirect_target != Reg::count)
      {
        // Everything is written while the target still has its host register, as constants take one for that.
        target = m_register_cache.ReadGuestRegister(m_indirect_target, true, true);
        m_register_cache.FlushAllGuestRegisters(false, true);
        m_register_cache.WriteLoadDelayToCPU(true);
      }
      FlushRegistersAtBlockEnd();
      EmitIndirectBlockEnd(target, leaves_load_delay);
    }
    else
    {
      BlockEpilogue();
      EmitEndBlock(true, true);
    }
  }

  const bool result = !m_register_cache.IsOutOfRegisters() && EmitFarCodeLabels();
  if (result)
    FinalizeBlock(out_host_code, out_host_code_size);

  m_current_instruction = nullptr;
  m_block_end = nullptr;
  m_block_start = nullptr;
  m_block = nullptr;
  return result;
}

bool CodeGenerator::CompileInstruction(const CodeBlockInstruction& cbi)
{
  if (IsNopInstruction(cbi.instruction))
  {
    InstructionPrologue(cbi, 1);
    InstructionEpilogue(cbi);
    return true;
  }

  if (Compile_FusedShift(cbi))
    return true;

  bool result;
  switch (cbi.instruction.op)
  {
    case InstructionOp::ori:
    case InstructionOp::andi:
    case InstructionOp::xori:
      result = Compile_Bitwise(cbi);
      break;

    case InstructionOp::lb:
    case InstructionOp::lbu:
    case InstructionOp::lh:
    case InstructionOp::lhu:
    case InstructionOp::lw:
      result = Compile_Load(cbi);
      break;

    case InstructionOp::lwl:
    case InstructionOp::lwr:
      result = Compile_LoadLeftRight(cbi);
      break;

    case InstructionOp::swl:
    case InstructionOp::swr:
      result = Compile_StoreLeftRight(cbi);
      break;

    case InstructionOp::sb:
    case InstructionOp::sh:
    case InstructionOp::sw:
      result = Compile_Store(cbi);
      break;

    case InstructionOp::j:
    case InstructionOp::jal:
    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bne:
    case InstructionOp::bgtz:
    case InstructionOp::blez:
      result = Compile_Branch(cbi);
      break;

    case InstructionOp::addi:
    case InstructionOp::addiu:
      result = Compile_Add(cbi);
      break;

    case InstructionOp::slti:
    case InstructionOp::sltiu:
      result = Compile_SetLess(cbi);
      break;

    case InstructionOp::lui:
      result = Compile_lui(cbi);
      break;

    case InstructionOp::cop0:
      result = Compile_cop0(cbi);
      break;

    case InstructionOp::cop2:
    case InstructionOp::lwc2:
    case InstructionOp::swc2:
      result = Compile_cop2(cbi);
      break;

    case InstructionOp::funct:
    {
      switch (cbi.instruction.r.funct)
      {
        case InstructionFunct::and_:
        case InstructionFunct::or_:
        case InstructionFunct::xor_:
        case InstructionFunct::nor:
          result = Compile_Bitwise(cbi);
          break;

        case InstructionFunct::sll:
        case InstructionFunct::srl:
        case InstructionFunct::sra:
        case InstructionFunct::sllv:
        case InstructionFunct::srlv:
        case InstructionFunct::srav:
          result = Compile_Shift(cbi);
          break;

        case InstructionFunct::mfhi:
        case InstructionFunct::mflo:
        case InstructionFunct::mthi:
        case InstructionFunct::mtlo:
          result = Compile_MoveHiLo(cbi);
          break;

        case InstructionFunct::add:
        case InstructionFunct::addu:
          result = Compile_Add(cbi);
          break;

        case InstructionFunct::sub:
        case InstructionFunct::subu:
          result = Compile_Subtract(cbi);
          break;

        case InstructionFunct::mult:
        case InstructionFunct::multu:
          result = Compile_Multiply(cbi);
          break;

        case InstructionFunct::div:
          result = Compile_SignedDivide(cbi);
          break;

        case InstructionFunct::divu:
          result = Compile_Divide(cbi);
          break;

        case InstructionFunct::slt:
        case InstructionFunct::sltu:
          result = Compile_SetLess(cbi);
          break;

        case InstructionFunct::jr:
        case InstructionFunct::jalr:
        case InstructionFunct::syscall:
        case InstructionFunct::break_:
          result = Compile_Branch(cbi);
          break;

        default:
          result = Compile_Fallback(cbi);
          break;
      }
    }
    break;

    default:
      result = Compile_Fallback(cbi);
      break;
  }

  return result;
}

Value CodeGenerator::ConvertValueSize(const Value& value, RegSize size, bool sign_extend)
{
  if (value.IsConstant())
  {
    // compile-time conversion, woo!
    switch (size)
    {
      case RegSize_8:
        return Value::FromConstantU8(value.constant_value & 0xFF);

      case RegSize_16:
      {
        switch (value.size)
        {
          case RegSize_8:
            return Value::FromConstantU16(sign_extend ? static_cast<uint16_t>(static_cast<int8_t>(value.constant_value)) :
                                                        static_cast<uint16_t>(static_cast<uint8_t>(value.constant_value)));

          default:
            return Value::FromConstantU16(value.constant_value & 0xFFFF);
        }
      }
      break;

      case RegSize_32:
      {
        switch (value.size)
        {
          case RegSize_8:
            return Value::FromConstantU32(sign_extend ? static_cast<uint32_t>(static_cast<int8_t>(value.constant_value)) :
                                                        static_cast<uint32_t>(static_cast<uint8_t>(value.constant_value)));
          case RegSize_16:
            return Value::FromConstantU32(sign_extend ? static_cast<uint32_t>(static_cast<int16_t>(value.constant_value)) :
                                                        static_cast<uint32_t>(static_cast<uint16_t>(value.constant_value)));

          case RegSize_32:
            return value;

          default:
            break;
        }
      }
      break;

      default:
        break;
    }

    return Value{};
  }

  Value new_value = m_register_cache.AllocateScratch(size);
  if (size < value.size)
  {
    EmitCopyValue(new_value.host_reg, value);
  }
  else
  {
    if (sign_extend)
      EmitSignExtend(new_value.host_reg, size, value.host_reg, value.size);
    else
      EmitZeroExtend(new_value.host_reg, size, value.host_reg, value.size);
  }

  return new_value;
}

void CodeGenerator::ConvertValueSizeInPlace(Value* value, RegSize size, bool sign_extend)
{
  // We don't want to mess up the register cache value, so generate a new value if it's not scratch.
  if (value->IsConstant() || !value->IsScratch())
  {
    *value = ConvertValueSize(*value, size, sign_extend);
    return;
  }

  // If the size is smaller and the value is in a register, we can just "view" the lower part.
  if (size < value->size)
  {
    value->size = size;
  }
  else
  {
    if (sign_extend)
      EmitSignExtend(value->host_reg, size, value->host_reg, value->size);
    else
      EmitZeroExtend(value->host_reg, size, value->host_reg, value->size);
  }

  value->size = size;
}

void* CodeGenerator::GetCurrentCodePointer() const
{
  if (m_emit == &m_near_emitter)
    return GetCurrentNearCodePointer();
  else if (m_emit == &m_far_emitter)
    return GetCurrentFarCodePointer();
  return nullptr;
}

Value CodeGenerator::AddValues(const Value& lhs, const Value& rhs, bool set_flags)
{
  if (lhs.IsConstant() && rhs.IsConstant() && !set_flags)
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value + rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (lhs.HasConstantValue(0) && !set_flags)
  {
    EmitCopyValue(res.host_reg, rhs);
    return res;
  }
  else if (rhs.HasConstantValue(0) && !set_flags)
  {
    EmitCopyValue(res.host_reg, lhs);
    return res;
  }
  else
  {
    if (lhs.IsInHostRegister())
    {
      EmitAdd(res.host_reg, lhs.host_reg, rhs, set_flags);
    }
    else if (rhs.IsInHostRegister())
    {
      EmitAdd(res.host_reg, rhs.host_reg, lhs, set_flags);
    }
    else
    {
      EmitCopyValue(res.host_reg, lhs);
      EmitAdd(res.host_reg, res.host_reg, rhs, set_flags);
    }
    return res;
  }
}

Value CodeGenerator::SubValues(const Value& lhs, const Value& rhs, bool set_flags)
{
  if (lhs.IsConstant() && rhs.IsConstant() && !set_flags)
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value - rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (rhs.HasConstantValue(0) && !set_flags)
  {
    EmitCopyValue(res.host_reg, lhs);
    return res;
  }
  else
  {
    if (lhs.IsInHostRegister())
    {
      EmitSub(res.host_reg, lhs.host_reg, rhs, set_flags);
    }
    else
    {
      EmitCopyValue(res.host_reg, lhs);
      EmitSub(res.host_reg, res.host_reg, rhs, set_flags);
    }

    return res;
  }
}

std::pair<Value, Value> CodeGenerator::MulValues(const Value& lhs, const Value& rhs, bool signed_multiply)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    switch (lhs.size)
    {
      case RegSize_8:
      {
        uint16_t res;
        if (signed_multiply)
          res = uint16_t(int16_t(int8_t(lhs.constant_value)) * int16_t(int8_t(rhs.constant_value)));
        else
          res = uint16_t(uint8_t(lhs.constant_value)) * uint16_t(uint8_t(rhs.constant_value));

        return std::make_pair(Value::FromConstantU8(static_cast<uint8_t>(res >> 8)), Value::FromConstantU8(static_cast<uint8_t>(res)));
      }

      case RegSize_16:
      {
        uint32_t res;
        if (signed_multiply)
          res = uint32_t(int32_t(int16_t(lhs.constant_value)) * int32_t(int16_t(rhs.constant_value)));
        else
          res = uint32_t(uint16_t(lhs.constant_value)) * uint32_t(uint16_t(rhs.constant_value));

        return std::make_pair(Value::FromConstantU16(static_cast<uint16_t>(res >> 16)), Value::FromConstantU16(static_cast<uint16_t>(res)));
      }

      case RegSize_32:
      {
        uint64_t res;
        if (signed_multiply)
          res = uint64_t(int64_t(int32_t(lhs.constant_value)) * int64_t(int32_t(rhs.constant_value)));
        else
          res = uint64_t(uint32_t(lhs.constant_value)) * uint64_t(uint32_t(rhs.constant_value));

        return std::make_pair(Value::FromConstantU32(static_cast<uint32_t>(res >> 32)), Value::FromConstantU32(static_cast<uint32_t>(res)));
      }
      break;

      case RegSize_64:
      {
        uint64_t res;
        if (signed_multiply)
          res = uint64_t(int64_t(lhs.constant_value) * int64_t(rhs.constant_value));
        else
          res = lhs.constant_value * rhs.constant_value;

        // TODO: 128-bit multiply...
        return std::make_pair(Value::FromConstantU64(0), Value::FromConstantU64(res));
      }

      default:
        return std::make_pair(Value::FromConstantU64(0), Value::FromConstantU64(0));
    }
  }

  // We need two registers for both components.
  Value hi = m_register_cache.AllocateScratch(lhs.size);
  Value lo = m_register_cache.AllocateScratch(lhs.size);
  EmitMul(hi.host_reg, lo.host_reg, lhs, rhs, signed_multiply);
  return std::make_pair(std::move(hi), std::move(lo));
}

Value CodeGenerator::ShlValues(const Value& lhs, const Value& rhs, bool assume_amount_masked /* = true */)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value << (rhs.constant_value & 0x1F);
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (rhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, lhs);
  }
  else
  {
    if (lhs.IsInHostRegister())
    {
      EmitShl(res.host_reg, lhs.host_reg, res.size, rhs, assume_amount_masked);
    }
    else
    {
      EmitCopyValue(res.host_reg, lhs);
      EmitShl(res.host_reg, res.host_reg, res.size, rhs, assume_amount_masked);
    }
  }
  return res;
}

Value CodeGenerator::ShrValues(const Value& lhs, const Value& rhs, bool assume_amount_masked /* = true */)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value >> (rhs.constant_value & 0x1F);
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (rhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, lhs);
  }
  else
  {
    if (lhs.IsInHostRegister())
    {
      EmitShr(res.host_reg, lhs.host_reg, res.size, rhs, assume_amount_masked);
    }
    else
    {
      EmitCopyValue(res.host_reg, lhs);
      EmitShr(res.host_reg, res.host_reg, res.size, rhs, assume_amount_masked);
    }
  }
  return res;
}

Value CodeGenerator::SarValues(const Value& lhs, const Value& rhs, bool assume_amount_masked /* = true */)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(
          static_cast<uint8_t>(static_cast<int8_t>(static_cast<uint8_t>(lhs.constant_value)) >> (rhs.constant_value & 0x1F)));

      case RegSize_16:
        return Value::FromConstantU16(
          static_cast<uint16_t>(static_cast<int16_t>(static_cast<uint16_t>(lhs.constant_value)) >> (rhs.constant_value & 0x1F)));

      case RegSize_32:
        return Value::FromConstantU32(
          static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint32_t>(lhs.constant_value)) >> (rhs.constant_value & 0x1F)));

      case RegSize_64:
        return Value::FromConstantU64(
          static_cast<uint64_t>(static_cast<int64_t>(lhs.constant_value) >> (rhs.constant_value & 0x3F)));

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (rhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, lhs);
  }
  else
  {
    if (lhs.IsInHostRegister())
    {
      EmitSar(res.host_reg, lhs.host_reg, res.size, rhs, assume_amount_masked);
    }
    else
    {
      EmitCopyValue(res.host_reg, lhs);
      EmitSar(res.host_reg, res.host_reg, res.size, rhs, assume_amount_masked);
    }
  }
  return res;
}

Value CodeGenerator::OrValues(const Value& lhs, const Value& rhs)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value | rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (lhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, rhs);
    return res;
  }
  else if (rhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, lhs);
    return res;
  }

  if (lhs.IsInHostRegister())
  {
    EmitOr(res.host_reg, lhs.host_reg, rhs);
  }
  else if (rhs.IsInHostRegister())
  {
    EmitOr(res.host_reg, rhs.host_reg, lhs);
  }
  else
  {
    EmitCopyValue(res.host_reg, lhs);
    EmitOr(res.host_reg, res.host_reg, rhs);
  }
  return res;
}

void CodeGenerator::OrValueInPlace(Value& lhs, const Value& rhs)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value | rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        lhs = Value::FromConstantU8(static_cast<uint8_t>(new_cv));
        break;

      case RegSize_16:
        lhs = Value::FromConstantU16(static_cast<uint16_t>(new_cv));
        break;

      case RegSize_32:
        lhs = Value::FromConstantU32(static_cast<uint32_t>(new_cv));
        break;

      case RegSize_64:
        lhs = Value::FromConstantU64(new_cv);
        break;

      default:
        lhs = Value();
        break;
    }
    return;
  }

  // unlikely
  if (rhs.HasConstantValue(0))
    return;

  if (lhs.IsInHostRegister())
  {
    EmitOr(lhs.host_reg, lhs.host_reg, rhs);
  }
  else
  {
    Value new_lhs = m_register_cache.AllocateScratch(lhs.size);
    EmitCopyValue(new_lhs.host_reg, lhs);
    EmitOr(new_lhs.host_reg, new_lhs.host_reg, rhs);
    lhs = std::move(new_lhs);
  }
}

Value CodeGenerator::AndValues(const Value& lhs, const Value& rhs)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value & rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  const uint64_t all_ones = (lhs.size == RegSize_8) ? UINT64_C(0xFF) :
                            (lhs.size == RegSize_16) ? UINT64_C(0xFFFF) :
                            (lhs.size == RegSize_32) ? UINT64_C(0xFFFFFFFF) : UINT64_C(0xFFFFFFFFFFFFFFFF);
  if (lhs.HasConstantValue(all_ones))
  {
    Value res = m_register_cache.AllocateScratch(lhs.size);
    EmitCopyValue(res.host_reg, rhs);
    return res;
  }
  if (rhs.HasConstantValue(all_ones))
  {
    Value res = m_register_cache.AllocateScratch(lhs.size);
    EmitCopyValue(res.host_reg, lhs);
    return res;
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (lhs.HasConstantValue(0) || rhs.HasConstantValue(0))
  {
    EmitXor(res.host_reg, res.host_reg, res);
    return res;
  }

  if (lhs.IsInHostRegister())
  {
    EmitAnd(res.host_reg, lhs.host_reg, rhs);
  }
  else if (rhs.IsInHostRegister())
  {
    EmitAnd(res.host_reg, rhs.host_reg, lhs);
  }
  else
  {
    EmitCopyValue(res.host_reg, lhs);
    EmitAnd(res.host_reg, res.host_reg, rhs);
  }
  return res;
}

void CodeGenerator::AndValueInPlace(Value& lhs, const Value& rhs)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value & rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        lhs = Value::FromConstantU8(static_cast<uint8_t>(new_cv));
        break;

      case RegSize_16:
        lhs = Value::FromConstantU16(static_cast<uint16_t>(new_cv));
        break;

      case RegSize_32:
        lhs = Value::FromConstantU32(static_cast<uint32_t>(new_cv));
        break;

      case RegSize_64:
        lhs = Value::FromConstantU64(new_cv);
        break;

      default:
        lhs = Value();
        break;
    }
    return;
  }

  const uint64_t all_ones = (lhs.size == RegSize_8) ? UINT64_C(0xFF) :
                            (lhs.size == RegSize_16) ? UINT64_C(0xFFFF) :
                            (lhs.size == RegSize_32) ? UINT64_C(0xFFFFFFFF) : UINT64_C(0xFFFFFFFFFFFFFFFF);
  if (rhs.HasConstantValue(all_ones))
    return;

  if (lhs.HasConstantValue(0) || rhs.HasConstantValue(0))
  {
    if (lhs.IsInHostRegister())
      EmitXor(lhs.host_reg, lhs.host_reg, lhs);
    else
      lhs.constant_value = 0;
    return;
  }

  if (lhs.IsInHostRegister())
  {
    EmitAnd(lhs.host_reg, lhs.host_reg, rhs);
  }
  else
  {
    Value new_lhs = m_register_cache.AllocateScratch(lhs.size);
    EmitCopyValue(new_lhs.host_reg, lhs);
    EmitAnd(new_lhs.host_reg, new_lhs.host_reg, rhs);
    lhs = std::move(new_lhs);
  }
}

Value CodeGenerator::XorValues(const Value& lhs, const Value& rhs)
{
  if (lhs.IsConstant() && rhs.IsConstant())
  {
    // compile-time
    uint64_t new_cv = lhs.constant_value ^ rhs.constant_value;
    switch (lhs.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  Value res = m_register_cache.AllocateScratch(lhs.size);
  if (lhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, rhs);
    return res;
  }
  else if (rhs.HasConstantValue(0))
  {
    EmitCopyValue(res.host_reg, lhs);
    return res;
  }

  if (lhs.IsInHostRegister())
  {
    EmitXor(res.host_reg, lhs.host_reg, rhs);
  }
  else if (rhs.IsInHostRegister())
  {
    EmitXor(res.host_reg, rhs.host_reg, lhs);
  }
  else
  {
    EmitCopyValue(res.host_reg, lhs);
    EmitXor(res.host_reg, res.host_reg, rhs);
  }

  return res;
}

Value CodeGenerator::NotValue(const Value& val)
{
  if (val.IsConstant())
  {
    uint64_t new_cv = ~val.constant_value;
    switch (val.size)
    {
      case RegSize_8:
        return Value::FromConstantU8(static_cast<uint8_t>(new_cv));

      case RegSize_16:
        return Value::FromConstantU16(static_cast<uint16_t>(new_cv));

      case RegSize_32:
        return Value::FromConstantU32(static_cast<uint32_t>(new_cv));

      case RegSize_64:
        return Value::FromConstantU64(new_cv);

      default:
        return Value();
    }
  }

  // TODO: Don't allocate scratch if the lhs is a scratch?
  Value res = m_register_cache.AllocateScratch(RegSize_32);
  EmitNot(res.host_reg, val.host_reg, val.size);
  return res;
}

Value CodeGenerator::EmitOverflowingOperation(const CodeBlockInstruction& cbi, bool subtract, Reg dest, const Value& lhs,
                                              const Value& rhs)
{
  const uint32_t lhs_constant = static_cast<uint32_t>(lhs.constant_value);
  const uint32_t rhs_constant = static_cast<uint32_t>(rhs.constant_value);
  int32_t unused;
  if (rhs.HasConstantValue(0) || (!subtract && lhs.HasConstantValue(0)) ||
      (lhs.IsConstant() && rhs.IsConstant() &&
       !(subtract ? __builtin_sub_overflow(static_cast<int32_t>(lhs_constant), static_cast<int32_t>(rhs_constant), &unused) :
                    __builtin_add_overflow(static_cast<int32_t>(lhs_constant), static_cast<int32_t>(rhs_constant), &unused))))
  {
    // It can't.
    return subtract ? SubValues(lhs, rhs, false) : AddValues(lhs, rhs, false);
  }

  // PGXP looks at the operands afterwards. It can do without the one that is replaced if it has a constant next to it,
  // and the left side of a subtraction is only of interest where the right side leaves it as it is.
  const bool can_replace = !g_settings.gpu_pgxp_enable || !IsPGXPStateUsed(static_cast<uint32_t>(dest)) ||
                           (!g_settings.UsingPGXPCPUMode() &&
                            (cbi.instruction.op == InstructionOp::addi || (subtract && cbi.instruction.r.rt != dest)));
  if (m_register_cache.IsPinned(dest) && can_replace)
  {
    const HostReg host_reg = m_register_cache.GetPinnedHostRegister(dest);
    const bool replaces_lhs = lhs.IsInHostRegister() && lhs.host_reg == host_reg;
    const bool replaces_rhs = rhs.IsInHostRegister() && rhs.host_reg == host_reg;
    if (replaces_lhs != replaces_rhs && (replaces_lhs || lhs.IsInHostRegister()))
    {
      const Value& other = replaces_lhs ? rhs : lhs;
      if (!subtract)
        EmitAdd(host_reg, host_reg, other, true);
      else
        EmitSub(host_reg, lhs.host_reg, rhs, true);

      GenerateExceptionExit(cbi, Exception::Ov, Condition::Overflow, [&]() {
        if (subtract && replaces_lhs)
          EmitAdd(host_reg, host_reg, other, false);
        else if (subtract)
          EmitSub(host_reg, other.host_reg, Value::FromHostReg(&m_register_cache, host_reg, RegSize_32), false);
        else
          EmitSub(host_reg, host_reg, other, false);
      });
      return Value::FromHostReg(&m_register_cache, host_reg, RegSize_32);
    }
  }

  Value result = subtract ? SubValues(lhs, rhs, true) : AddValues(lhs, rhs, true);
  GenerateExceptionExit(cbi, Exception::Ov, Condition::Overflow);
  return result;
}

void CodeGenerator::GenerateExceptionExit(const CodeBlockInstruction& cbi, Exception excode,
                                          Condition condition /* = Condition::Always */,
                                          const std::function<void()>& before /* = {} */)
{
  const Value CAUSE_bits = Value::FromConstantU32(
    Cop0Registers::CAUSE::MakeValueForException(excode, cbi.is_branch_delay_slot, false, cbi.instruction.cop.cop_n));

  if (condition == Condition::Always)
  {
    // no need to use far code if we're always raising the exception
    m_register_cache.FlushAllGuestRegisters(true, true);
    m_register_cache.FlushLoadDelay(true);

    EmitRaiseException(CAUSE_bits,
                     GetCurrentInstructionPC());
    return;
  }

  EmitConditionalBranch(condition, false, AddFarCodeLabel());
  EmitExceptionInFarCode(cbi, excode, before);
}

void CodeGenerator::EmitExceptionInFarCode(const CodeBlockInstruction& cbi, Exception excode,
                                           const std::function<void()>& before)
{
  m_register_cache.PushState();

  SwitchToFarCode();
  if (before)
    before();
  m_register_cache.FlushAllGuestRegisters(true, true);
  m_register_cache.FlushLoadDelay(true);
  EmitRaiseException(Value::FromConstantU32(Cop0Registers::CAUSE::MakeValueForException(
                       excode, cbi.is_branch_delay_slot, false, cbi.instruction.cop.cop_n)),
                   GetCurrentInstructionPC());
  EmitExceptionExit();
  SwitchToNearCode();

  m_register_cache.PopState();
}

// lw v, offset(b); nop; addiu v, v, -1; sw v, offset(b); lw v, offset(b); nop; bne v, limit, second_pc; nop
static std::unique_ptr<CountdownLoop> MatchCountdown(uint32_t pc, uint32_t second_pc)
{
  std::array<uint32_t, CountdownLoop::INSTRUCTION_COUNT> code;
  for (uint32_t i = 0; i < CountdownLoop::INSTRUCTION_COUNT; i++)
  {
    if (!SafeReadInstruction(pc + i * sizeof(uint32_t), &code[i]))
      return {};
  }

  const auto at = [&code](uint32_t index) {
    Instruction inst;
    inst.bits = code[index];
    return inst;
  };
  const Instruction load = at(0), decrement = at(2), store = at(3), branch = at(6);
  const Reg value = load.i.rt, base = load.i.rs, limit = branch.i.rt;
  if (code[1] != 0 || code[5] != 0 || code[7] != 0 || load.op != InstructionOp::lw || code[4] != code[0] ||
      decrement.op != InstructionOp::addiu || decrement.i.rs != value || decrement.i.rt != value ||
      decrement.i.imm != UINT16_C(0xFFFF) || store.op != InstructionOp::sw || store.i.rs != base ||
      store.i.rt != value || store.i.imm != load.i.imm || branch.op != InstructionOp::bne || branch.i.rs != value ||
      GetDirectBranchTarget(branch, pc + 6 * sizeof(uint32_t)) != second_pc || value == Reg::zero || value == base ||
      value == limit)
  {
    return {};
  }

  auto loop = std::make_unique<CountdownLoop>();
  loop->pc = pc;
  loop->code = code;
  loop->value = value;
  loop->limit = limit;
  loop->base = base;
  loop->offset = load.i.imm_sext32();
  return loop;
}

void CodeGenerator::AnalyzeIdleLoop()
{
  constexpr size_t MAX_INSTRUCTIONS = 16;
  m_idle_loop = {};
  m_block->countdown_loop.reset();

  // Fetches from a cold instruction cache would make the first pass longer than the others.
  const std::vector<CodeBlockInstruction>& code = m_block->instructions;
  if (g_settings.cpu_recompiler_icache || code.size() < 2 || code.size() > MAX_INSTRUCTIONS)
    return;

  const CodeBlockInstruction& branch = code[code.size() - 2];
  if (!branch.is_direct_branch_instruction)
    return;

  const uint32_t target = GetDirectBranchTarget(branch.instruction, branch.pc);
  std::unique_ptr<CountdownLoop> countdown;
  if (target != m_block->GetPC())
  {
    // The precise values of a counter depend on every single step.
    if (g_settings.UsingPGXPCPUMode() || !(countdown = MatchCountdown(target, m_block->GetPC())))
      return;
  }

  struct Operands
  {
    uint32_t reads;
    Reg dest;
    bool is_load;
  };
  const auto bit = [](Reg reg) { return UINT32_C(1) << static_cast<uint32_t>(reg); };
  const auto get_operands = [&bit](const Instruction inst, Operands* out) {
    const uint32_t rs = bit(inst.r.rs), rt = bit(inst.r.rt);
    switch (inst.op)
    {
      case InstructionOp::funct:
        switch (inst.r.funct)
        {
          case InstructionFunct::sll: case InstructionFunct::srl: case InstructionFunct::sra:
            *out = {rt, inst.r.rd, false};
            return true;
          case InstructionFunct::sllv: case InstructionFunct::srlv: case InstructionFunct::srav:
          case InstructionFunct::addu: case InstructionFunct::subu: case InstructionFunct::and_:
          case InstructionFunct::or_: case InstructionFunct::xor_: case InstructionFunct::nor:
          case InstructionFunct::slt: case InstructionFunct::sltu:
            *out = {rs | rt, inst.r.rd, false};
            return true;
          default:
            return false;
        }
      case InstructionOp::addiu: case InstructionOp::slti: case InstructionOp::sltiu:
      case InstructionOp::andi: case InstructionOp::ori: case InstructionOp::xori:
        *out = {rs, inst.i.rt, false};
        return true;
      case InstructionOp::lui:
        *out = {0, inst.i.rt, false};
        return true;
      case InstructionOp::lb: case InstructionOp::lbu: case InstructionOp::lh: case InstructionOp::lhu:
      case InstructionOp::lw:
        *out = {rs, inst.i.rt, true};
        return true;
      case InstructionOp::beq: case InstructionOp::bne:
        *out = {rs | rt, Reg::zero, false};
        return true;
      case InstructionOp::blez: case InstructionOp::bgtz:
        *out = {rs, Reg::zero, false};
        return true;
      case InstructionOp::b: // without the variants that link
        *out = {rs, Reg::zero, false};
        return (static_cast<uint32_t>(inst.i.rt.GetValue()) & 0x1Eu) != 0x10u;
      case InstructionOp::j:
        *out = {0, Reg::zero, false};
        return true;
      default:
        return false;
    }
  };

  std::array<Operands, MAX_INSTRUCTIONS> operands;
  uint32_t written = 0;
  for (size_t i = 0; i < code.size(); i++)
  {
    if ((code[i].is_branch_instruction && &code[i] != &branch) || !get_operands(code[i].instruction, &operands[i]))
      return;
    written |= bit(operands[i].dest);
  }
  written &= ~bit(Reg::zero);
  if (countdown)
  {
    // The second block has to replace the value that the first one leaves, and not to change what that one uses.
    if ((written & bit(countdown->value)) == 0 || (written & (bit(countdown->limit) | bit(countdown->base))) != 0)
      return;
  }

  // Every pass does the same if none reads a register that the pass before it has written.
  IdleLoop loop;
  std::array<std::optional<uint32_t>, 32> constants = {};
  constants[0] = 0;
  uint32_t defined = 0;      // written earlier in the same pass
  uint32_t delayed_load = 0; // written, but not visible yet
  for (size_t i = 0; i < code.size(); i++)
  {
    const Instruction inst = code[i].instruction;
    const Operands& op = operands[i];
    if ((op.reads & written & ~defined) != 0)
      return;

    loop.ticks++;
    const std::optional<uint32_t> base = constants[static_cast<uint32_t>(inst.i.rs.GetValue())];
    if (op.is_load)
    {
      // Only RAM and only through events: registers of the devices change by themselves, and reading some has effects.
      if (base.has_value())
      {
        const uint32_t address = *base + inst.i.imm_sext32();
        const Segment segment = GetSegmentForAddress(address);
        if ((address & UINT32_C(0x7F800000)) != 0 && (segment != Segment::KSEG1 || (address & UINT32_C(0x1F800000)) != 0))
          return;
        if (countdown)
          countdown->read_addresses.push_back(address);
      }
      else if ((written & bit(inst.i.rs)) != 0)
      {
        return;
      }
      else
      {
        loop.addresses.emplace_back(inst.i.rs, inst.i.imm_sext32());
      }
      loop.ticks += Bus::RAM_READ_TICKS;
    }

    defined |= delayed_load;
    delayed_load = 0;
    if (op.dest == Reg::zero)
      continue;

    std::optional<uint32_t>& constant = constants[static_cast<uint32_t>(op.dest)];
    if (op.is_load)
    {
      delayed_load = bit(op.dest);
      constant.reset();
      continue;
    }
    defined |= bit(op.dest);
    if (inst.op == InstructionOp::lui)
      constant = inst.i.imm_zext32() << 16;
    else if (inst.op == InstructionOp::addiu && base.has_value())
      constant = *base + inst.i.imm_sext32();
    else if (inst.op == InstructionOp::ori && base.has_value())
      constant = *base | inst.i.imm_zext32();
    else
      constant.reset();
  }

  if (countdown)
  {
    if ((operands[0].reads & ~bit(Reg::zero)) != 0 || !loop.addresses.empty())
      return;
    countdown->ticks = loop.ticks + static_cast<TickCount>(CountdownLoop::INSTRUCTION_COUNT) + 2 * Bus::RAM_READ_TICKS;
    m_block->countdown_loop = std::move(countdown);
    return;
  }

  m_idle_loop = std::move(loop);
}

void CodeGenerator::BlockPrologue()
{
  InitSpeculativeRegs();

  // The code below starts without a load delay in progress. Blocks that leave none enter behind the check.
  EmitLoadDelayCheck();
  m_block->host_code_link_offset = static_cast<uint32_t>(static_cast<uint8_t*>(GetCurrentNearCodePointer()) -
                                                         static_cast<uint8_t*>(m_code_buffer->GetFreeCodePointer()));

  if (m_block->uncached_fetch_ticks > 0 || m_block->icache_line_count > 0)
    EmitICacheCheckAndUpdate();

  m_current_instruction_in_branch_delay_slot_dirty = g_settings.cpu_recompiler_memory_exceptions;
  m_branch_was_taken_dirty = g_settings.cpu_recompiler_memory_exceptions;
  m_current_instruction_was_branch_taken_dirty = false;
  m_load_delay_dirty = false;
  ForgetPGXPStates();
  FindUsedPGXPStates();
  m_pgxp_pending = {};
  m_fused_shifts.assign(m_block->instructions.size(), {});
  m_pgxp_far_labels.clear();
  m_gte_busy_cycles_dirty = true;
  m_cop2_enabled_checked = false;
  ForgetHostBases();
}

void CodeGenerator::BlockEpilogue()
{
  FlushRegistersAtBlockEnd();
  AddPendingCycles();
}

void CodeGenerator::FlushRegistersAtBlockEnd()
{
  FlushPGXPStates();
  m_register_cache.FlushAllGuestRegisters(true, true);
  if (m_register_cache.HasLoadDelay())
    m_register_cache.WriteLoadDelayToCPU(true);
}

void CodeGenerator::InstructionPrologue(const CodeBlockInstruction& cbi, TickCount cycles,
                                        bool force_sync /* = false */)
{
  m_pgxp_access_base = HostReg_Invalid;

  // move instruction offsets forward
  if (m_pc_valid)
    m_pc += 4;

  // reset dirty flags
  if (m_branch_was_taken_dirty)
  {
    Value temp = m_register_cache.AllocateScratch(RegSize_8);
    EmitLoadCPUStructField(temp.host_reg, RegSize_8, offsetof(State, branch_was_taken));
    EmitStoreCPUStructField(offsetof(State, current_instruction_was_branch_taken), temp);
    EmitStoreCPUStructField(offsetof(State, branch_was_taken), Value::FromConstantU8(0));
    m_current_instruction_was_branch_taken_dirty = true;
    m_branch_was_taken_dirty = false;
  }
  else if (m_current_instruction_was_branch_taken_dirty)
  {
    EmitStoreCPUStructField(offsetof(State, current_instruction_was_branch_taken), Value::FromConstantU8(0));
    m_current_instruction_was_branch_taken_dirty = false;
  }

  if (m_current_instruction_in_branch_delay_slot_dirty && !cbi.is_branch_delay_slot)
  {
    EmitStoreCPUStructField(offsetof(State, current_instruction_in_branch_delay_slot), Value::FromConstantU8(0));
    m_current_instruction_in_branch_delay_slot_dirty = false;
  }

  if (!force_sync)
  {
    // Defer updates for non-faulting instructions.
    m_delayed_cycles_add += cycles;
    return;
  }

  if (cbi.is_branch_delay_slot && g_settings.cpu_recompiler_memory_exceptions)
  {
    // m_current_instruction_in_branch_delay_slot = true
    EmitStoreCPUStructField(offsetof(State, current_instruction_in_branch_delay_slot), Value::FromConstantU8(1));
    m_current_instruction_in_branch_delay_slot_dirty = true;
  }

  m_delayed_cycles_add += cycles;
  AddPendingCycles();
}

// What an instruction does with the states of the registers. It only looks at those in operands to find out the one of
// its result. Returns false if it may do anything.
static bool GetPGXPStateUses(const Instruction inst, bool cpu_mode, uint32_t* operands, uint32_t* reads, uint32_t* writes)
{
  uint32_t registers;
  *operands = 0;
  *reads = 0;
  if (!GetInstructionRegisters(inst, &registers, writes))
    return false;

  switch (inst.op)
  {
    case InstructionOp::funct:
    {
      switch (inst.r.funct)
      {
        case InstructionFunct::sll:
        case InstructionFunct::srl:
        case InstructionFunct::sra:
          *operands = (cpu_mode || inst.r.shamt == 0) ? registers : 0;
          return true;

        case InstructionFunct::nor:
        case InstructionFunct::slt:
        case InstructionFunct::sltu:
          *operands = cpu_mode ? registers : 0;
          return true;

        case InstructionFunct::sllv:
        case InstructionFunct::srlv:
        case InstructionFunct::srav:
        case InstructionFunct::add:
        case InstructionFunct::addu:
        case InstructionFunct::sub:
        case InstructionFunct::subu:
        case InstructionFunct::and_:
        case InstructionFunct::or_:
        case InstructionFunct::xor_:
          *operands = registers;
          return true;

        case InstructionFunct::jr:
        case InstructionFunct::jalr:
          *writes = 0; // not on every way
          return true;

        default: // multiplications, divisions, hi and lo
          *reads = registers;
          return true;
      }
    }

    case InstructionOp::addi:
    case InstructionOp::addiu:
    case InstructionOp::ori:
    case InstructionOp::xori:
      *operands = (cpu_mode || inst.i.imm_zext32() == 0) ? registers : 0;
      return true;

    case InstructionOp::slti:
    case InstructionOp::sltiu:
    case InstructionOp::andi:
      *operands = cpu_mode ? registers : 0;
      return true;

    case InstructionOp::lui:
    case InstructionOp::lb:
    case InstructionOp::lh:
    case InstructionOp::lw:
    case InstructionOp::lbu:
    case InstructionOp::lhu:
      return true;

    case InstructionOp::sb:
    case InstructionOp::sh:
    case InstructionOp::sw:
    case InstructionOp::swl:
    case InstructionOp::swr:
    case InstructionOp::cop2:
      *reads = registers;
      return true;

    case InstructionOp::lwc2:
    case InstructionOp::swc2:
      return true;

    case InstructionOp::j:
    case InstructionOp::jal:
    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bne:
    case InstructionOp::blez:
    case InstructionOp::bgtz:
      *writes = 0;
      return true;

    default:
      return false;
  }
}

void CodeGenerator::FindUsedPGXPStates()
{
  m_pgxp_used.clear();
  if (!g_settings.gpu_pgxp_enable)
    return;

  m_pgxp_used.resize(m_block_end - m_block_start);
  uint32_t used = UINT32_MAX;
  for (const CodeBlockInstruction* cbi = m_block_end; cbi != m_block_start;)
  {
    cbi--;
    m_pgxp_used[cbi - m_block_start] = used;
    uint32_t operands, reads, writes;
    if (!GetPGXPStateUses(cbi->instruction, g_settings.UsingPGXPCPUMode(), &operands, &reads, &writes))
    {
      used = UINT32_MAX;
      continue;
    }
    if (writes != 0 && (!cbi->has_load_delay || CanFinishPGXPLoadNow(*cbi)))
    {
      if ((used & writes) == 0)
        operands = 0;
      used &= ~writes;
    }
    used |= operands | reads;
  }
}

/// Returns false if the current instruction writes the register, and another one does so before anything looks at its
/// state. An exception in between leaves it unknown.
bool CodeGenerator::IsPGXPStateUsed(uint32_t reg) const
{
  return reg >= static_cast<uint32_t>(Reg::hi) ||
         (m_pgxp_used[m_current_instruction - m_block_start] & (UINT32_C(1) << reg)) != 0;
}

void CodeGenerator::EmitPGXPMemoryALU(const CodeBlockInstruction& cbi, const Value& lhs, const Value& rhs)
{
  if (!g_settings.gpu_pgxp_enable || g_settings.UsingPGXPCPUMode())
    return;
  const Instruction inst = cbi.instruction;
  const Reg dest = inst.op == InstructionOp::funct ? inst.r.rd : inst.i.rt;
  if (dest == Reg::zero)
    return;
  if (!IsPGXPStateUsed(static_cast<uint32_t>(dest)))
  {
    EmitPGXPSetUnknown(static_cast<uint32_t>(dest));
    return;
  }
  const auto move = [&](Reg source, const Value& value) {
    EmitPGXPMove(static_cast<uint32_t>(dest), static_cast<uint32_t>(source), value);
  };
  if (inst.op != InstructionOp::funct)
  {
    if ((inst.op == InstructionOp::addi || inst.op == InstructionOp::addiu ||
         inst.op == InstructionOp::ori || inst.op == InstructionOp::xori) && inst.i.imm_zext32() == 0)
      move(inst.i.rs, lhs);
    else
      EmitPGXPRegisterInvalidation(dest);
    return;
  }
  switch (inst.r.funct)
  {
    case InstructionFunct::sll: case InstructionFunct::srl: case InstructionFunct::sra:
      if (inst.r.shamt == 0)
        move(inst.r.rt, rhs);
      else
        EmitPGXPRegisterInvalidation(dest);
      return;
    case InstructionFunct::sllv: case InstructionFunct::srlv: case InstructionFunct::srav:
      if (inst.r.rs == Reg::zero)
      {
        move(inst.r.rt, rhs);
        return;
      }
      if (lhs.IsConstant() && (lhs.constant_value & 31u) != 0)
      {
        EmitPGXPRegisterInvalidation(dest);
        return;
      }
      break;
    case InstructionFunct::or_: case InstructionFunct::and_:
      if (inst.r.rs == inst.r.rt)
      {
        move(inst.r.rs, lhs);
        return;
      }
      if (inst.r.funct == InstructionFunct::and_)
      {
        if (inst.r.rs == Reg::zero || inst.r.rt == Reg::zero)
        {
          EmitPGXPRegisterInvalidation(dest);
          return;
        }
        if (lhs.IsConstant() && static_cast<uint32_t>(lhs.constant_value) != UINT32_MAX &&
            rhs.IsConstant() && static_cast<uint32_t>(rhs.constant_value) != UINT32_MAX)
        {
          EmitPGXPRegisterInvalidation(dest);
          return;
        }
        break;
      }
      [[fallthrough]];
    case InstructionFunct::add: case InstructionFunct::addu: case InstructionFunct::xor_:
      if (inst.r.funct == InstructionFunct::xor_ && inst.r.rs == inst.r.rt)
      {
        EmitPGXPRegisterInvalidation(dest);
        return;
      }
      if (inst.r.rs == Reg::zero)
      {
        move(inst.r.rt, rhs);
        return;
      }
      if (inst.r.rt == Reg::zero)
      {
        move(inst.r.rs, lhs);
        return;
      }
      if (lhs.IsConstant() && static_cast<uint32_t>(lhs.constant_value) != 0 &&
          rhs.IsConstant() && static_cast<uint32_t>(rhs.constant_value) != 0)
      {
        EmitPGXPRegisterInvalidation(dest);
        return;
      }
      break;
    case InstructionFunct::sub: case InstructionFunct::subu:
      if (inst.r.rt == Reg::zero)
      {
        move(inst.r.rs, lhs);
        return;
      }
      if (rhs.IsConstant() && static_cast<uint32_t>(rhs.constant_value) != 0)
      {
        EmitPGXPRegisterInvalidation(dest);
        return;
      }
      break;
    default:
      EmitPGXPRegisterInvalidation(dest);
      return;
  }

  // Only an operand that leaves the other one unchanged makes this a copy, and few values do.
  const bool shift = (inst.r.funct == InstructionFunct::sllv || inst.r.funct == InstructionFunct::srlv ||
                      inst.r.funct == InstructionFunct::srav);
  const bool subtract = (inst.r.funct == InstructionFunct::sub || inst.r.funct == InstructionFunct::subu);
  const uint32_t neutral = (inst.r.funct == InstructionFunct::and_) ? UINT32_MAX : 0;
  const uint32_t mask = shift ? 31u : UINT32_MAX;
  const uint32_t target = static_cast<uint32_t>(dest), rs = static_cast<uint32_t>(inst.r.rs.GetValue()),
                 rt = static_cast<uint32_t>(inst.r.rt.GetValue());
  const auto can_be_neutral = [&](const Value& value) {
    return !value.IsConstant() || (static_cast<uint32_t>(value.constant_value) & mask) == neutral;
  };
  const auto branch_if_neutral = [&](const Value& value, LabelType* label) {
    if (value.IsConstant())
      EmitBranch(label);
    else if (neutral == 0 && !shift)
      EmitConditionalBranch(Condition::Zero, false, value.GetHostRegister(), RegSize_32, label);
    else
    {
      if (shift)
        EmitTest(value.GetHostRegister(), Value::FromConstantU32(mask));
      else
        EmitCmp(value.GetHostRegister(), Value::FromConstantU32(neutral));
      EmitConditionalBranch(Condition::Equal, false, label);
    }
  };

  // The first operand goes before the second one. What nothing is known of makes no difference to any other result.
  const bool can_copy_rs = !shift && can_be_neutral(rhs), can_copy_rt = !subtract && can_be_neutral(lhs);
  LabelType* const copies_rs =
    (can_copy_rs && m_pgxp_known[rs] != PGXPKnown::Unknown) ? AddPGXPFarCodeLabel() : nullptr;
  LabelType* const copies_rt =
    (can_copy_rt && m_pgxp_known[rt] != PGXPKnown::Unknown) ? AddPGXPFarCodeLabel() : nullptr;
  if (copies_rs)
    branch_if_neutral(rhs, copies_rs);
  if (copies_rt)
    branch_if_neutral(lhs, copies_rt);

  const auto known = m_pgxp_known;
  EmitPGXPSetUnknown(target, copies_rs || copies_rt);
  const auto known_after = m_pgxp_known;
  const auto copy = [&](LabelType* label, uint32_t source, bool unknown_first) {
    EmitPGXPFarCode(label, [&]() {
      m_pgxp_known = known;
      LabelType unknown, precise, done;
      if (unknown_first)
        branch_if_neutral(rhs, &unknown);
      // The function finds out what to do with a precise value.
      bool can_be_precise = false;
      for (const uint32_t reg : {rs, rt})
      {
        if (m_pgxp_known[reg] == PGXPKnown::Nothing)
        {
          EmitBranchIfPGXPPrecise(reg, &precise);
          can_be_precise = true;
        }
      }
      const PGXPPendingStates pending = m_pgxp_pending;
      EmitPGXPCopyState(target, source, true);
      if (can_be_precise)
      {
        EmitBranch(&done);
        EmitBindLabel(&precise);
        m_pgxp_pending = pending;
        EmitPGXPFunctionCall(PGXP::CPU_MemoryALU, Value::FromConstantU32(inst.bits), lhs, rhs);
      }
      if (unknown_first)
      {
        EmitBranch(&done);
        EmitBindLabel(&unknown);
        m_pgxp_known = known;
        m_pgxp_pending = pending;
        EmitPGXPSetUnknown(target, true);
      }
      EmitBindLabel(&done);
    });
  };
  copy(copies_rs, rs, false);
  copy(copies_rt, rt, can_copy_rs && !copies_rs);
  m_pgxp_known = known_after;
  if (copies_rs || copies_rt)
    m_pgxp_known[target] = PGXPKnown::Nothing;
}

void CodeGenerator::EmitPGXPRegisterInvalidation(Reg reg)
{
  if (!g_settings.gpu_pgxp_enable || reg == Reg::zero || reg == Reg::count)
    return;

  // like PGXP::CPU_InvalidateRegister()
  if (g_settings.UsingPGXPCPUMode())
    EmitPGXPSetInteger(static_cast<uint32_t>(reg));
  else
    EmitPGXPSetUnknown(static_cast<uint32_t>(reg));
}

void CodeGenerator::EmitRaiseException(const Value& cause, const Value& epc)
{
  const auto function = static_cast<void (*)(uint32_t, uint32_t)>(&CPU::RaiseException);
  EmitStorePinnedRegisters();
  // It finishes a load, and fetches the first instruction of the handler, which takes time.
  if (g_settings.gpu_pgxp_enable)
    EmitStorePGXPStates();
  EmitFunctionCall(nullptr, function, cause, epc);
  if (g_settings.gpu_pgxp_enable)
    EmitLoadPGXPStates();
  EmitLoadPinnedRegisters();
}

void CodeGenerator::EmitPGXPLoadDelayCancellation(Reg reg)
{
  if (!g_settings.gpu_pgxp_enable || m_pgxp_load_delay_updated || reg == Reg::zero || reg == Reg::count)
    return;
  const uint32_t pending = offsetof(State, pgxp.load_delay.reg);
  if (m_register_cache.GetLoadDelayRegister() == reg)
  {
    EmitStoreCPUStructField(pending, Value::FromConstantU32(static_cast<uint32_t>(Reg::count)));
  }
  else if (m_load_delay_dirty)
  {
    Value target = m_register_cache.AllocateScratch(RegSize_32);
    EmitLoadCPUStructField(target.GetHostRegister(), RegSize_32, pending);
    EmitCmp(target.GetHostRegister(), Value::FromConstantU32(static_cast<uint32_t>(reg)));
    LabelType skip_cancel;
    EmitConditionalBranch(Condition::NotEqual, false, &skip_cancel);
    EmitStoreCPUStructField(pending, Value::FromConstantU32(static_cast<uint32_t>(Reg::count)));
    EmitBindLabel(&skip_cancel);
  }
}

void CodeGenerator::EmitPGXPUpdateLoadDelay(const CodeBlockInstruction& cbi)
{
  // A load run by the interpreter leaves its value in the next slot. Anything else only has the pending load of the
  // instruction before it to finish.
  if (cbi.has_load_delay)
  {
    if (m_load_delay_dirty || m_register_cache.HasLoadDelay() || cbi.instruction.i.rt != Reg::zero)
    {
      EmitPGXPFunctionCall(PGXP::CPU_UpdateLoadDelay);
      ForgetPGXPStates();
    }
    return;
  }

  if (m_load_delay_dirty)
  {
    // The block before this one rarely ends in a load.
    FlushPGXPStates();
    LabelType no_load_delay;
    {
      Value pending = m_register_cache.AllocateScratch(RegSize_32);
      EmitLoadCPUStructField(pending.GetHostRegister(), RegSize_32, offsetof(State, pgxp.load_delay.reg));
      EmitCmp(pending.GetHostRegister(), Value::FromConstantU32(static_cast<uint32_t>(Reg::count)));
    }
    EmitConditionalBranch(Condition::Equal, false, &no_load_delay);
    EmitPGXPFunctionCall(PGXP::CPU_CommitLoadDelay);
    ForgetPGXPStates();
    EmitBindLabel(&no_load_delay);
  }
  else if (m_register_cache.HasLoadDelay() && !m_pgxp_load_finished)
  {
    EmitPGXPCommitLoadDelay(m_register_cache.GetLoadDelayRegister());
  }
}

void CodeGenerator::EmitPGXPFinishLoadDelay(Reg replaced_reg)
{
  if (m_load_delay_dirty)
  {
    FlushPGXPStates();
    LabelType no_load_delay;
    {
      Value pending = m_register_cache.AllocateScratch(RegSize_32);
      EmitLoadCPUStructField(pending.GetHostRegister(), RegSize_32, offsetof(State, pgxp.load_delay.reg));
      EmitCmp(pending.GetHostRegister(), Value::FromConstantU32(static_cast<uint32_t>(Reg::count)));
    }
    EmitConditionalBranch(Condition::Equal, false, &no_load_delay);
    EmitPGXPFunctionCall(PGXP::CPU_FinishLoadDelay, Value::FromConstantU32(static_cast<uint32_t>(replaced_reg)));
    ForgetPGXPStates();
    EmitBindLabel(&no_load_delay);
  }
  else if (m_register_cache.HasLoadDelay() && !m_pgxp_load_finished)
  {
    if (m_register_cache.GetLoadDelayRegister() == replaced_reg)
      EmitStoreCPUStructField(offsetof(State, pgxp.load_delay.reg),
                              Value::FromConstantU32(static_cast<uint32_t>(Reg::count)));
    else
      EmitPGXPCommitLoadDelay(m_register_cache.GetLoadDelayRegister());
  }
}

bool CodeGenerator::CanFinishPGXPLoadNow(const CodeBlockInstruction& cbi) const
{
  uint32_t reads, writes;
  return !cbi.is_branch_delay_slot && (&cbi + 1) < m_block_end &&
         GetInstructionRegisters((&cbi + 1)->instruction, &reads, &writes) &&
         ((reads | writes) & (UINT32_C(1) << static_cast<uint32_t>(cbi.instruction.i.rt.GetValue()))) == 0;
}

void CodeGenerator::EmitPGXPLoad(const CodeBlockInstruction& cbi, const Value& address, const Value& value)
{
  const Reg rt = cbi.instruction.i.rt;
  if (!g_settings.gpu_pgxp_enable || rt == Reg::zero)
    return;

  const bool now = CanFinishPGXPLoadNow(cbi);
  const uint32_t target = static_cast<uint32_t>(rt);
  const auto call = [&]() {
    EmitPGXPMemoryCall(now ? PGXP::CPU_LoadNow : PGXP::CPU_LoadDelayAndUpdate, cbi.instruction.bits, value,
                       address);
  };
  EmitPGXPFinishLoadDelay(rt);
  m_pgxp_load_delay_updated = true;
  m_pgxp_next_load_finished = now;
  if (now && !IsPGXPStateUsed(target))
  {
    EmitPGXPSetUnknown(target);
    return;
  }

  switch (cbi.instruction.op)
  {
    case InstructionOp::lb:
    case InstructionOp::lbu:
      EmitPGXPLoadByte(target, now);
      break;

    case InstructionOp::lh:
    case InstructionOp::lhu:
      EmitPGXPLoadHalfWord(target, address, now, call);
      break;

    case InstructionOp::lw:
      EmitPGXPLoadWord(target, address, value, now);
      break;

    default: // mfc2, cfc2
    {
      const uint32_t rd = static_cast<uint32_t>(cbi.instruction.r.rd.GetValue());
      const bool control = (cbi.instruction.cop.CommonOp() == CopCommonInstruction::cfcn);
      EmitPGXPLoadGTE(target, rd, control, value, now);
    }
    break;
  }
}

void CodeGenerator::EmitPGXPStoreWord(const CodeBlockInstruction& cbi, const Value& address, const Value& value)
{
  if (!g_settings.gpu_pgxp_enable)
    return;

  const uint32_t rt = static_cast<uint32_t>(cbi.instruction.i.rt.GetValue());
  const bool from_gte = (cbi.instruction.op == InstructionOp::swc2);
  const auto call = [&]() {
    EmitPGXPMemoryCall(from_gte ? PGXP::CPU_SWC2 : PGXP::CPU_SW, cbi.instruction.bits, value, address);
  };
  EmitPGXPStoreWord(rt, from_gte, address, value, call);
}

// lwc2 if there is an address, otherwise mtc2 or ctc2.
void CodeGenerator::EmitPGXPWriteGTE(const CodeBlockInstruction& cbi, const Value* address, const Value& value)
{
  if (!g_settings.gpu_pgxp_enable)
    return;

  const bool control = !address && (cbi.instruction.cop.CommonOp() == CopCommonInstruction::ctcn);
  const uint32_t source = static_cast<uint32_t>(cbi.instruction.r.rt.GetValue());
  const uint32_t reg = address ? source : static_cast<uint32_t>(cbi.instruction.r.rd.GetValue());
  const auto call = [&]() {
    EmitPGXPMemoryCall(address ? PGXP::CPU_LWC2 : (control ? PGXP::CPU_CTC2 : PGXP::CPU_MTC2), cbi.instruction.bits,
                       value, address ? *address : value);
  };

  static constexpr uint32_t DATA_HALVES =
    (1u << 1) | (1u << 3) | (1u << 5) | (1u << 7) | (0xFu << 8) | (0xFu << 16);
  static constexpr uint32_t DATA_OTHER = (1u << 15) | (1u << 28) | (1u << 29) | (1u << 31);
  static constexpr uint32_t CONTROL_HALVES =
    (1u << 4) | (1u << 12) | (1u << 20) | (1u << 26) | (1u << 27) | (1u << 29) | (1u << 30);
  static constexpr uint32_t CONTROL_OTHER = 1u << 31;
  const uint32_t bit = 1u << reg;
  if ((bit & (control ? CONTROL_OTHER : DATA_OTHER)) != 0)
  {
    call();
    return;
  }

  const bool half = (bit & (control ? CONTROL_HALVES : DATA_HALVES)) != 0;
  EmitPGXPStoreGTE(reg, control, half, source, address, value, call);
}

void CodeGenerator::InstructionEpilogue(const CodeBlockInstruction& cbi)
{
  if (g_settings.gpu_pgxp_enable && !m_pgxp_load_delay_updated)
    EmitPGXPUpdateLoadDelay(cbi);
  m_pgxp_load_delay_updated = false;
  m_pgxp_load_finished = m_pgxp_next_load_finished;
  m_pgxp_next_load_finished = false;

  m_register_cache.UpdateLoadDelay();

  if (m_load_delay_dirty)
  {
    // we have to invalidate the register cache, since the load delayed register might've been cached
    EmitFlushInterpreterLoadDelay();
    m_register_cache.InvalidateAllNonDirtyGuestRegisters();
    m_load_delay_dirty = false;
  }

  // copy if the previous instruction was a load, reset the current value on the next instruction
  if (m_next_load_delay_dirty)
  {
    EmitMoveNextInterpreterLoadDelay();
    m_next_load_delay_dirty = false;
    m_load_delay_dirty = true;
  }
}

void CodeGenerator::TruncateBlockAtCurrentInstruction()
{
  m_block_end = m_current_instruction + 1;
  WriteNewPC(CalculatePC(), true);
}

void CodeGenerator::AddPendingCycles()
{
  EmitStoreGTECompletionTick();
  EmitAddTicks(m_delayed_cycles_add);
  m_gte_done_cycle = std::max<TickCount>(m_gte_done_cycle - m_delayed_cycles_add, 0);
  m_delayed_cycles_add = 0;
}

void CodeGenerator::AddGTETicks(TickCount ticks)
{
  m_gte_done_cycle = m_delayed_cycles_add + ticks;
}

void CodeGenerator::PrepareForUnknownTicks()
{
  // The GTE is still busy and the next access takes a time only known when it runs, so the length of the stall can't
  // be worked out here any more. Store when the GTE will be done, and compare against that.
  if (m_gte_done_cycle > m_delayed_cycles_add)
  {
    AddPendingCycles();
    m_gte_done_cycle = 0;
    m_gte_busy_cycles_dirty = true;
  }
}

void CodeGenerator::StallUntilGTEComplete()
{
  if (!m_gte_busy_cycles_dirty)
  {
    // simple case - in block scheduling
    if (m_gte_done_cycle > m_delayed_cycles_add)
      m_delayed_cycles_add += (m_gte_done_cycle - m_delayed_cycles_add);

    return;
  }

  // switch to in block scheduling
  EmitStallUntilGTEComplete();
  m_gte_done_cycle = 0;
  m_gte_busy_cycles_dirty = false;
}

Value CodeGenerator::CalculatePC(uint32_t offset /* = 0 */)
{
  return Value::FromConstantU32(m_pc + offset);
}

Value CodeGenerator::GetCurrentInstructionPC(uint32_t offset /* = 0 */)
{
  return Value::FromConstantU32(m_current_instruction->pc);
}

void CodeGenerator::WriteNewPC(const Value& value, bool commit)
{
  // TODO: This _could_ be moved into the register cache, but would it gain anything?
  EmitStoreGuestRegister(Reg::pc, value);
  if (commit)
  {
    m_pc_valid = value.IsConstant();
    if (m_pc_valid)
      m_pc = static_cast<uint32_t>(value.constant_value);
  }
}

bool CodeGenerator::Compile_Fallback(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1, true);

  // flush and invalidate all guest registers, since the fallback could change any of them
  m_register_cache.FlushAllGuestRegisters(true, true);
  ForgetHostBases();
  if (m_register_cache.HasLoadDelay())
  {
    m_load_delay_dirty = true;
    m_register_cache.WriteLoadDelayToCPU(true);
  }

  EmitStoreCPUStructField(offsetof(State, current_instruction_pc), Value::FromConstantU32(cbi.pc));
  EmitStoreCPUStructField(offsetof(State, current_instruction.bits), Value::FromConstantU32(cbi.instruction.bits));

  // emit the function call
  EmitStorePinnedRegisters();
  if (g_settings.gpu_pgxp_enable)
    EmitStorePGXPStates();
  if (CanInstructionTrap(cbi.instruction, m_block->key.user_mode))
  {
    EmitStoreCPUStructField(offsetof(State, exception_raised), Value::FromConstantU8(0));

    // TODO: Use carry flag or something here too
    Value return_value = m_register_cache.AllocateScratch(RegSize_8);
    EmitFunctionCall(&return_value,
                     g_settings.gpu_pgxp_enable ? &Thunks::InterpretInstructionPGXP : &Thunks::InterpretInstruction);
    if (g_settings.gpu_pgxp_enable)
      EmitLoadPGXPStates();
    EmitLoadPinnedRegisters();
    EmitExceptionExitOnBool(return_value);
  }
  else
  {
    EmitFunctionCall(nullptr,
                     g_settings.gpu_pgxp_enable ? &Thunks::InterpretInstructionPGXP : &Thunks::InterpretInstruction);
    if (g_settings.gpu_pgxp_enable)
      EmitLoadPGXPStates();
    EmitLoadPinnedRegisters();
  }
  ForgetPGXPStates();

  m_current_instruction_in_branch_delay_slot_dirty = cbi.is_branch_instruction;
  m_branch_was_taken_dirty = cbi.is_branch_instruction;
  m_next_load_delay_dirty = cbi.has_load_delay;
  InvalidateSpeculativeValues();
  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_Bitwise(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const InstructionOp op = cbi.instruction.op;
  Value lhs;
  Value rhs;
  Reg dest;

  SpeculativeValue spec_lhs, spec_rhs;
  SpeculativeValue spec_value;

  if (op != InstructionOp::funct)
  {
    // rt <- rs op zext(imm)
    lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
    rhs = Value::FromConstantU32(cbi.instruction.i.imm_zext32());
    dest = cbi.instruction.i.rt;

    spec_lhs = SpeculativeReadReg(cbi.instruction.i.rs);
    spec_rhs = cbi.instruction.i.imm_zext32();
  }
  else
  {
    lhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
    rhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
    dest = cbi.instruction.r.rd;

    spec_lhs = SpeculativeReadReg(cbi.instruction.r.rs);
    spec_rhs = SpeculativeReadReg(cbi.instruction.r.rt);
  }

  const bool pgxp_cpu = g_settings.UsingPGXPCPUMode() && dest != Reg::zero;
  const auto emit_pgxp = [&](const auto function) {
    const uint32_t target = static_cast<uint32_t>(dest);
    const uint32_t rs = static_cast<uint32_t>(cbi.instruction.r.rs.GetValue());
    const uint32_t rt = (op == InstructionOp::funct) ? static_cast<uint32_t>(cbi.instruction.r.rt.GetValue()) : rs;
    if constexpr (std::is_same_v<decltype(function), void (*const)(uint32_t, uint32_t)>)
    {
      if (cbi.instruction.i.imm_zext32() == 0 && op != InstructionOp::andi)
      {
        EmitPGXPMove(target, rs, lhs);
        return;
      }
      EmitPGXPOperation({target}, rs, rt, false, nullptr, 0, [&]() {
        EmitPGXPFunctionCall(function, Value::FromConstantU32(cbi.instruction.bits), lhs);
      });
    }
    else
    {
      EmitPGXPOperation({target}, rs, rt, false, nullptr, 0, [&]() {
        EmitPGXPFunctionCall(function, Value::FromConstantU32(cbi.instruction.bits), lhs, rhs);
      });
    }
  };
  // Before the result, which then goes right where it belongs.
  EmitPGXPMemoryALU(cbi, lhs, rhs);

  Value result;
  switch (cbi.instruction.op)
  {
    case InstructionOp::ori:
    {
      if (pgxp_cpu)
        emit_pgxp(&PGXP::CPU_ORI);

      result = OrValues(lhs, rhs);
      if (spec_lhs && spec_rhs)
        spec_value = *spec_lhs | *spec_rhs;
    }
    break;

    case InstructionOp::andi:
    {
      if (pgxp_cpu)
        emit_pgxp(&PGXP::CPU_ANDI);

      result = AndValues(lhs, rhs);
      if (spec_lhs && spec_rhs)
        spec_value = *spec_lhs & *spec_rhs;
    }
    break;

    case InstructionOp::xori:
    {
      if (pgxp_cpu)
        emit_pgxp(&PGXP::CPU_XORI);

      result = XorValues(lhs, rhs);
      if (spec_lhs && spec_rhs)
        spec_value = *spec_lhs ^ *spec_rhs;
    }
    break;

    case InstructionOp::funct:
    {
      switch (cbi.instruction.r.funct)
      {
        case InstructionFunct::or_:
        {
          if (pgxp_cpu)
            emit_pgxp(&PGXP::CPU_OR_);

          result = OrValues(lhs, rhs);
          if (spec_lhs && spec_rhs)
            spec_value = *spec_lhs | *spec_rhs;
        }
        break;

        case InstructionFunct::and_:
        {
          if (pgxp_cpu)
            emit_pgxp(&PGXP::CPU_AND_);

          result = AndValues(lhs, rhs);
          if (spec_lhs && spec_rhs)
            spec_value = *spec_lhs & *spec_rhs;
        }
        break;

        case InstructionFunct::xor_:
        {
          if (pgxp_cpu)
            emit_pgxp(&PGXP::CPU_XOR_);

          result = XorValues(lhs, rhs);
          if (spec_lhs && spec_rhs)
            spec_value = *spec_lhs ^ *spec_rhs;
        }
        break;

        case InstructionFunct::nor:
        {
          if (pgxp_cpu)
            emit_pgxp(&PGXP::CPU_NOR);

          if (rhs.HasConstantValue(0))
            result = NotValue(lhs);
          else if (lhs.HasConstantValue(0))
            result = NotValue(rhs);
          else
            result = NotValue(OrValues(lhs, rhs));
          if (spec_lhs && spec_rhs)
            spec_value = ~(*spec_lhs | *spec_rhs);
        }
        break;

        default:
          break;
      }
    }
    break;

    default:
      break;
  }

  m_register_cache.WriteGuestRegister(dest, std::move(result), true);
  SpeculativeWriteReg(dest, spec_value);

  InstructionEpilogue(cbi);
  return true;
}

void CodeGenerator::EmitPGXPShift(const CodeBlockInstruction& cbi, const Value& rt, const Value& shamt)
{
  const Instruction inst = cbi.instruction;
  if (!g_settings.UsingPGXPCPUMode() || inst.r.rd == Reg::zero)
    return;

  const uint32_t target = static_cast<uint32_t>(inst.r.rd.GetValue());
  const uint32_t source = static_cast<uint32_t>(inst.r.rt.GetValue());
  if (!IsPGXPStateUsed(target))
  {
    EmitPGXPSetInteger(target);
    return;
  }

  void (*function)(uint32_t, uint32_t);
  switch (inst.r.funct)
  {
    case InstructionFunct::sllv:
      EmitPGXPFunctionCall(&PGXP::CPU_SLLV, Value::FromConstantU32(inst.bits), rt, shamt);
      m_pgxp_known[target] = PGXPKnown::Nothing;
      return;
    case InstructionFunct::srlv:
      EmitPGXPFunctionCall(&PGXP::CPU_SRLV, Value::FromConstantU32(inst.bits), rt, shamt);
      m_pgxp_known[target] = PGXPKnown::Nothing;
      return;
    case InstructionFunct::srav:
      EmitPGXPFunctionCall(&PGXP::CPU_SRAV, Value::FromConstantU32(inst.bits), rt, shamt);
      m_pgxp_known[target] = PGXPKnown::Nothing;
      return;
    case InstructionFunct::sll:
      function = &PGXP::CPU_SLL;
      break;
    case InstructionFunct::srl:
      function = &PGXP::CPU_SRL;
      break;
    default:
      function = &PGXP::CPU_SRA;
      break;
  }

  const uint32_t shift = inst.r.shamt;
  if (shift == 0)
  {
    EmitPGXPMove(target, source, rt);
    return;
  }

  // A shift to the right keeps what it moves out of either half as a fraction.
  uint32_t lost_bits = 0;
  if (inst.r.funct != InstructionFunct::sll)
    lost_bits = (shift < 16) ? (((1u << shift) - 1u) * 0x10001u) : (((1u << (shift - 16u)) - 1u) << 16);
  EmitPGXPOperation({target}, source, source, shift < 16, &rt, lost_bits, [&]() {
    EmitPGXPFunctionCall(function, Value::FromConstantU32(inst.bits), rt);
  });
}

uint32_t CodeGenerator::CalculateFusedShift(const FusedShift& shift, uint32_t value)
{
  const uint32_t above = 32u - shift.num_bits;
  const uint32_t bits = (value >> shift.first_bit) << above;
  return (shift.sign_extend ? static_cast<uint32_t>(static_cast<int32_t>(bits) >> above) : (bits >> above)) << shift.shift;
}

// Does the operation to the value. Returns false if that isn't one, or if the result can't be described.
bool CodeGenerator::AddToFusedShift(FusedShift* shift, const Instruction instruction)
{
  FusedShift result = *shift;
  if (instruction.op == InstructionOp::andi)
  {
    const uint32_t mask = instruction.i.imm_zext32();
    if (mask == 0)
      return false;
    const uint32_t first = static_cast<uint32_t>(__builtin_ctz(mask));
    const uint32_t end = 32u - static_cast<uint32_t>(__builtin_clz(mask));
    if (static_cast<uint32_t>(__builtin_popcount(mask)) != end - first)
      return false;

    const uint32_t old_end = shift->shift + shift->num_bits;
    const uint32_t new_first = std::max(first, shift->shift), new_end = std::min(end, old_end);
    if (new_first >= new_end || (shift->sign_extend && end > old_end))
      return false;
    result.first_bit += new_first - shift->shift;
    result.num_bits = new_end - new_first;
    result.shift = new_first;
    result.sign_extend = false;
  }
  else if (instruction.op == InstructionOp::funct && instruction.r.shamt != 0)
  {
    const uint32_t amount = instruction.r.shamt;
    switch (instruction.r.funct)
    {
      case InstructionFunct::sll:
        if (shift->shift + amount >= 32u)
          return false;
        result.shift += amount;
        if (result.shift + result.num_bits >= 32u)
        {
          result.num_bits = 32u - result.shift;
          result.sign_extend = false;
        }
        break;

      case InstructionFunct::srl:
      case InstructionFunct::sra:
      {
        const bool arithmetic = (instruction.r.funct == InstructionFunct::sra);
        if (shift->sign_extend && !arithmetic)
          return false;
        result.sign_extend = arithmetic && (shift->sign_extend || shift->shift + shift->num_bits == 32u);
        if (amount <= shift->shift)
        {
          result.shift -= amount;
          break;
        }
        const uint32_t lost = amount - shift->shift;
        if (lost >= shift->num_bits)
          return false;
        result.shift = 0;
        result.first_bit += lost;
        result.num_bits -= lost;
      }
      break;

      default:
        return false;
    }
  }
  else
  {
    return false;
  }

  *shift = result;
  return true;
}

// Whether the instruction can have such a value as an operand.
bool CodeGenerator::CanFuseOperand(const Instruction instruction, Reg operand) const
{
  if (instruction.op != InstructionOp::funct || instruction.r.rs == instruction.r.rt)
    return false;
  switch (instruction.r.funct)
  {
    case InstructionFunct::addu:
    case InstructionFunct::and_:
    case InstructionFunct::or_:
    case InstructionFunct::xor_:
      return true;

    case InstructionFunct::subu:
      return instruction.r.rt == operand;

    default:
      return false;
  }
}

bool CodeGenerator::Compile_FusedShift(const CodeBlockInstruction& cbi)
{
  const Instruction inst = cbi.instruction;
  FusedShift shift = m_fused_shifts[&cbi - m_block_start];
  const bool has_fused_operand = (shift.source != Reg::count);
  const Reg operand = shift.target;
  if (!has_fused_operand)
    shift.source = (inst.op == InstructionOp::andi) ? inst.i.rs : inst.r.rt;

  const bool is_shift = AddToFusedShift(&shift, inst);
  SpeculativeValue result_spec;
  if (is_shift)
  {
    shift.target = (inst.op == InstructionOp::andi) ? inst.i.rt : inst.r.rd;

    // The operand is known as it would be in its register.
    FusedShift this_shift;
    const SpeculativeValue value_spec = SpeculativeReadReg((inst.op == InstructionOp::andi) ? inst.i.rs : inst.r.rt);
    if (value_spec && AddToFusedShift(&this_shift, inst))
      result_spec = CalculateFusedShift(this_shift, *value_spec);
  }
  if (is_shift && DelayShift(cbi, shift, result_spec))
    return true;
  if (!has_fused_operand)
    return false;

  InstructionPrologue(cbi, 1);
  const Value source = m_register_cache.ReadGuestRegister(shift.source, true, true);
  Value result;
  Reg dest;
  if (is_shift)
  {
    dest = shift.target;
    EmitPGXPRegisterInvalidation(dest);
    result = m_register_cache.AllocateScratch(RegSize_32);
    EmitFusedShift(result.GetHostRegister(), source.GetHostRegister(), shift);
  }
  else
  {
    dest = inst.r.rd;
    const Reg other = (operand == inst.r.rs) ? inst.r.rt : inst.r.rs;
    const Value lhs = GetValueInHostRegister(m_register_cache.ReadGuestRegister(other));
    const SpeculativeValue lhs_spec = SpeculativeReadReg(other), rhs_spec = SpeculativeReadReg(operand);
    if (lhs_spec && rhs_spec)
    {
      switch (inst.r.funct)
      {
        case InstructionFunct::addu:
          result_spec = *lhs_spec + *rhs_spec;
          break;
        case InstructionFunct::subu:
          result_spec = *lhs_spec - *rhs_spec;
          break;
        case InstructionFunct::and_:
          result_spec = *lhs_spec & *rhs_spec;
          break;
        case InstructionFunct::or_:
          result_spec = *lhs_spec | *rhs_spec;
          break;
        default:
          result_spec = *lhs_spec ^ *rhs_spec;
          break;
      }
    }
    EmitPGXPRegisterInvalidation(dest);
    result = m_register_cache.AllocateScratch(RegSize_32);
    EmitFusedOperation(result.GetHostRegister(), lhs.GetHostRegister(), source.GetHostRegister(), inst.r.funct, shift);
  }

  m_register_cache.WriteGuestRegister(dest, std::move(result), true);
  SpeculativeWriteReg(dest, result_spec);
  InstructionEpilogue(cbi);
  return true;
}

// Leaves the value to the one instruction that reads it, if there is nothing else that could tell. What would be written
// is never seen then: the register is written again before an exception, a store or the end of the block.
bool CodeGenerator::DelayShift(const CodeBlockInstruction& cbi, const FusedShift& shift,
                               const SpeculativeValue& result_spec)
{
  const Reg target = shift.target;
  if (target == Reg::zero || g_settings.UsingPGXPCPUMode() || m_load_delay_dirty ||
      m_register_cache.IsGuestRegisterConstant(shift.source) ||
      (m_register_cache.HasLoadDelay() && m_register_cache.GetLoadDelayRegister() == shift.source))
  {
    return false;
  }

  const auto bit = [](Reg reg) { return UINT32_C(1) << static_cast<uint32_t>(reg); };
  const auto is_load = [](const Instruction instruction) {
    return instruction.op == InstructionOp::lb || instruction.op == InstructionOp::lbu ||
           instruction.op == InstructionOp::lh || instruction.op == InstructionOp::lhu ||
           instruction.op == InstructionOp::lw;
  };
  const auto is_harmless = [this, &is_load](const Instruction instruction) {
    if (is_load(instruction))
      return !g_settings.cpu_recompiler_memory_exceptions;
    return !IsMemoryStoreInstruction(instruction) && !IsBranchInstruction(instruction) &&
           !CanInstructionTrap(instruction, m_block->key.user_mode) && instruction.op != InstructionOp::cop0 &&
           instruction.op != InstructionOp::cop2;
  };
  static constexpr ptrdiff_t MAX_DISTANCE = 16;
  const CodeBlockInstruction* const end = std::min(m_block_end, &cbi + MAX_DISTANCE);
  const CodeBlockInstruction* user = &cbi + 1;
  uint32_t reads, writes;
  for (;; user++)
  {
    if (user >= end || !GetInstructionRegisters(user->instruction, &reads, &writes))
      return false;
    if ((reads & bit(target)) != 0)
      break;
    if ((writes & (bit(target) | bit(shift.source))) != 0 || !is_harmless(user->instruction))
      return false;
  }

  const size_t index = user - m_block_start;
  if (writes == 0 || m_fused_shifts[index].source != Reg::count)
    return false;
  if (FusedShift together = shift; !AddToFusedShift(&together, user->instruction))
  {
    // PGXP would look at the operands.
    if (!CanFuseOperand(user->instruction, target) ||
        (g_settings.gpu_pgxp_enable && (m_pgxp_used[index] & writes) != 0))
    {
      return false;
    }
  }

  if (writes != bit(target))
  {
    for (const CodeBlockInstruction* later = user + 1;; later++)
    {
      if (later >= end || !GetInstructionRegisters(later->instruction, &reads, &writes) ||
          (reads & bit(target)) != 0 || !is_harmless(later->instruction))
      {
        return false;
      }
      if (writes == bit(target))
      {
        // The one behind a load still reads the old value.
        if (is_load(later->instruction))
          return false;
        break;
      }
    }
  }

  InstructionPrologue(cbi, 1);
  m_fused_shifts[index] = shift;
  EmitPGXPRegisterInvalidation(target);
  m_register_cache.CancelLoadDelay(target);
  ForgetHostBase(target);
  SpeculativeWriteReg(target, result_spec);
  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_Shift(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const InstructionFunct funct = cbi.instruction.r.funct;
  Value rt = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
  SpeculativeValue rt_spec = SpeculativeReadReg(cbi.instruction.r.rt);
  Value shamt;
  SpeculativeValue shamt_spec;
  if (funct == InstructionFunct::sll || funct == InstructionFunct::srl || funct == InstructionFunct::sra)
  {
    // rd <- rt op shamt
    shamt = Value::FromConstantU32(cbi.instruction.r.shamt);
    shamt_spec = cbi.instruction.r.shamt;
  }
  else
  {
    // rd <- rt op (rs & 0x1F)
    shamt = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
    shamt_spec = SpeculativeReadReg(cbi.instruction.r.rs);
  }

  EmitPGXPShift(cbi, rt, shamt);
  EmitPGXPMemoryALU(cbi, shamt, rt);
  Value result;
  SpeculativeValue result_spec;
  switch (cbi.instruction.r.funct)
  {
    case InstructionFunct::sll:
    case InstructionFunct::sllv:
    {
      result = ShlValues(rt, shamt, false);
      if (rt_spec && shamt_spec)
        result_spec = *rt_spec << (*shamt_spec & 31u);
    }
    break;

    case InstructionFunct::srl:
    case InstructionFunct::srlv:
    {
      result = ShrValues(rt, shamt, false);
      if (rt_spec && shamt_spec)
        result_spec = *rt_spec >> (*shamt_spec & 31u);
    }
    break;

    case InstructionFunct::sra:
    case InstructionFunct::srav:
    {
      result = SarValues(rt, shamt, false);
      if (rt_spec && shamt_spec)
        result_spec = static_cast<uint32_t>(static_cast<int32_t>(*rt_spec) >> (*shamt_spec & 31u));
    }
    break;

    default:
      break;
  }

  m_register_cache.WriteGuestRegister(cbi.instruction.r.rd, std::move(result), true);
  SpeculativeWriteReg(cbi.instruction.r.rd, result_spec);

  InstructionEpilogue(cbi);
  return true;
}

Value CodeGenerator::EmitAddress(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec)
{
  if (EmitHostBase(cbi, address_spec))
  {
    if (g_settings.gpu_pgxp_enable)
    {
      m_pgxp_access_base = m_access_base;
      m_pgxp_access_is_scratchpad = m_host_base_is_scratchpad[m_last_host_base];
    }
    return {};
  }

  // rs + sext(imm)
  Value base = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
  if (cbi.instruction.i.imm_sext32() == 0 && base.IsInHostRegister() && g_settings.IsUsingFastmem() &&
      g_settings.cpu_fastmem_rewrite && !g_settings.cpu_recompiler_memory_exceptions &&
      (!g_settings.gpu_pgxp_enable || m_register_cache.IsPinned(cbi.instruction.i.rs) || m_register_cache.HasFreeHostRegisters(2)) &&
      !SpeculativeIsCacheIsolated() &&
      (!address_spec || Bus::CanUseFastmemForAddress(*address_spec) || CanUseScratchpadRegion(address_spec)))
  {
    // Nothing takes registers between here and the access, so the address can stay where it is. PGXP needs it afterwards
    // as well: the value and the pending load may take a register each, and neither may be this one.
    return base;
  }

  return AddValues(base, Value::FromConstantU32(cbi.instruction.i.imm_sext32()), false);
}

uint32_t CodeGenerator::GetDistanceToNextRead(Reg reg) const
{
  uint32_t distance = 0;
  for (const CodeBlockInstruction* cbi = m_current_instruction; cbi != m_block_end; cbi++, distance++)
  {
    uint32_t reads, writes;
    if (m_fused_shifts[cbi - m_block_start].source == reg)
      return distance;
    if (reg >= Reg::hi)
    {
      // Only the instructions for the registers of the multiplier.
      const InstructionFunct funct = cbi->instruction.r.funct;
      if (cbi->instruction.op == InstructionOp::funct && funct >= InstructionFunct::mfhi && funct <= InstructionFunct::divu)
        return distance;
    }
    else if (!GetInstructionRegisters(cbi->instruction, &reads, &writes) ||
             ((reads | (distance == 0 ? writes : 0)) & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      return distance;
    }
    else if ((writes & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      break;
    }
  }
  return std::numeric_limits<uint32_t>::max();
}

// Whether nothing can tell that the value of a load is in its register before the next instruction is done.
bool CodeGenerator::CanWriteLoadNow(Reg reg) const
{
  const CodeBlockInstruction* const next = m_current_instruction + 1;
  uint32_t reads, writes;
  return next < m_block_end && GetInstructionRegisters(next->instruction, &reads, &writes) &&
         ((reads | writes) & (UINT32_C(1) << static_cast<uint32_t>(reg))) == 0;
}

bool CodeGenerator::Compile_Load(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  // rt <- mem[rs + sext(imm)]
  SpeculativeValue address_spec = SpeculativeReadReg(cbi.instruction.i.rs);
  SpeculativeValue value_spec;
  if (address_spec)
    address_spec = *address_spec + cbi.instruction.i.imm_sext32();

  const Value address = EmitAddress(cbi, address_spec);
  Value result;
  const Reg target = cbi.instruction.i.rt;
  const bool write_now = m_register_cache.IsPinned(target) && !g_settings.cpu_recompiler_memory_exceptions &&
                         !(g_settings.gpu_pgxp_enable && target == cbi.instruction.i.rs) && CanWriteLoadNow(target);
  if (write_now)
    m_load_result_reg = m_register_cache.GetPinnedHostRegister(target);
  switch (cbi.instruction.op)
  {
    case InstructionOp::lb:
    case InstructionOp::lbu:
    {
      const bool sign_extend = (cbi.instruction.op == InstructionOp::lb);
      result = EmitLoadGuestMemory(cbi, address, address_spec, RegSize_8, sign_extend);
      if (result.size != RegSize_32)
        ConvertValueSizeInPlace(&result, RegSize_32, sign_extend);
      EmitPGXPLoad(cbi, Value::FromConstantU32(0), Value::FromConstantU32(0));

      if (address_spec)
      {
        value_spec = SpeculativeReadMemory(*address_spec & ~3u);
        if (value_spec)
          value_spec = (*value_spec >> ((*address_spec & 3u) * 8u)) & 0xFFu;
      }
    }
    break;

    case InstructionOp::lh:
    case InstructionOp::lhu:
    {
      const bool sign_extend = (cbi.instruction.op == InstructionOp::lh);
      result = EmitLoadGuestMemory(cbi, address, address_spec, RegSize_16, sign_extend);
      if (result.size != RegSize_32)
        ConvertValueSizeInPlace(&result, RegSize_32, sign_extend);

      EmitPGXPLoad(cbi, address, result);

      if (address_spec)
      {
        value_spec = SpeculativeReadMemory(*address_spec & ~3u);
        if (value_spec)
          value_spec = (*value_spec >> ((*address_spec & 3u) * 8u)) & 0xFFFFu;
      }
    }
    break;

    case InstructionOp::lw:
    {
      result = EmitLoadGuestMemory(cbi, address, address_spec, RegSize_32);
      EmitPGXPLoad(cbi, address, result);

      if (address_spec && (*address_spec & 3u) == 0)
        value_spec = SpeculativeReadMemory(*address_spec);
    }
    break;

    default:
      break;
  }

  if (write_now)
    m_register_cache.WriteGuestRegister(target, std::move(result));
  else
    m_register_cache.WriteGuestRegisterDelayed(target, std::move(result));
  m_load_result_reg = HostReg_Invalid;
  SpeculativeWriteReg(cbi.instruction.i.rt, value_spec);

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_Store(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  // mem[rs + sext(imm)] <- rt
  SpeculativeValue address_spec = SpeculativeReadReg(cbi.instruction.i.rs);
  SpeculativeValue value_spec = SpeculativeReadReg(cbi.instruction.i.rt);
  if (address_spec)
    address_spec = *address_spec + cbi.instruction.i.imm_sext32();

  const Value address = EmitAddress(cbi, address_spec);
  Value value = m_register_cache.ReadGuestRegister(cbi.instruction.i.rt);

  switch (cbi.instruction.op)
  {
    case InstructionOp::sb:
    {
      if (g_settings.gpu_pgxp_enable)
      {
        EmitPGXPStorePart(static_cast<uint32_t>(cbi.instruction.i.rt.GetValue()), address, RegSize_8, [&]() {
          EmitPGXPMemoryCall(PGXP::CPU_SB, cbi.instruction.bits, value.ViewAsSize(RegSize_8), address);
        });
      }

      EmitStoreGuestMemory(cbi, address, address_spec, RegSize_8, value);

      if (address_spec)
      {
        const VirtualMemoryAddress aligned_addr = (*address_spec & ~3u);
        const SpeculativeValue aligned_existing_value = SpeculativeReadMemory(aligned_addr);
        if (aligned_existing_value)
        {
          if (value_spec)
          {
            const uint32_t shift = (*address_spec & 3u) * 8u;
            SpeculativeWriteMemory(aligned_addr,
                                   (*aligned_existing_value & ~(0xFFu << shift)) | ((*value_spec & 0xFFu) << shift));
          }
          else
          {
            SpeculativeWriteMemory(aligned_addr, std::nullopt);
          }
        }
      }
    }
    break;

    case InstructionOp::sh:
    {
      if (g_settings.gpu_pgxp_enable)
      {
        EmitPGXPStorePart(static_cast<uint32_t>(cbi.instruction.i.rt.GetValue()), address, RegSize_16, [&]() {
          EmitPGXPMemoryCall(PGXP::CPU_SH, cbi.instruction.bits, value.ViewAsSize(RegSize_16), address);
        });
      }

      EmitStoreGuestMemory(cbi, address, address_spec, RegSize_16, value);

      if (address_spec)
      {
        const VirtualMemoryAddress aligned_addr = (*address_spec & ~3u);
        const SpeculativeValue aligned_existing_value = SpeculativeReadMemory(aligned_addr);
        if (aligned_existing_value)
        {
          if (value_spec)
          {
            const uint32_t shift = (*address_spec & 2u) * 8u;
            SpeculativeWriteMemory(aligned_addr, (*aligned_existing_value & ~(0xFFFFu << shift)) |
                                                   ((*value_spec & 0xFFFFu) << shift));
          }
          else
          {
            SpeculativeWriteMemory(aligned_addr, std::nullopt);
          }
        }
      }
    }
    break;

    case InstructionOp::sw:
    {
      if (IsFollowedByNeighbour(cbi) && m_access_base != HostReg_Invalid)
      {
        // Both are stored by one instruction, so the other value has to be there already.
        const Reg next_reg = (&cbi + 1)->instruction.i.rt;
        if (!m_load_delay_dirty && (!m_register_cache.HasLoadDelay() || m_register_cache.GetLoadDelayRegister() != next_reg))
          m_register_cache.ReadGuestRegister(next_reg);
      }

      EmitPGXPStoreWord(cbi, address, value);
      EmitStoreGuestMemory(cbi, address, address_spec, RegSize_32, value);

      if (address_spec)
        SpeculativeWriteMemory(*address_spec, value_spec);
    }
    break;

    default:
      break;
  }

  InstructionEpilogue(cbi);

  if (address_spec)
  {
    const CPU::Segment seg = GetSegmentForAddress(*address_spec);
    if (seg == Segment::KUSEG || seg == Segment::KSEG0 || seg == Segment::KSEG1)
    {
      const PhysicalMemoryAddress phys_addr = VirtualAddressToPhysical(*address_spec);
      const PhysicalMemoryAddress block_start = VirtualAddressToPhysical(m_block->GetPC());
      const PhysicalMemoryAddress block_end = VirtualAddressToPhysical(
        m_block->GetPC() + static_cast<uint32_t>(m_block->instructions.size()) * sizeof(Instruction));
      // A delay slot ends the block anyway, and the branch has set the PC.
      if (phys_addr >= block_start && phys_addr < block_end && !cbi.is_branch_delay_slot)
      {
        Log_WarningPrintf("Instruction %08X speculatively writes to %08X inside block %08X-%08X. Truncating block.",
                          cbi.pc, phys_addr, block_start, block_end);
        TruncateBlockAtCurrentInstruction();
      }
    }
  }

  return true;
}

bool CodeGenerator::Compile_LoadLeftRight(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  Value base = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
  const Value offset = Value::FromConstantU32(cbi.instruction.i.imm_sext32());

  SpeculativeValue address_spec = SpeculativeReadReg(cbi.instruction.i.rs);
  if (address_spec)
    address_spec = *address_spec + cbi.instruction.i.imm_sext32();

  // If this is the first instruction in the block, the load before it has to finish. It can be the one of any register,
  // also of the base, which is still the old one for this instruction.
  if (m_load_delay_dirty)
  {
    if (base.IsInHostRegister())
    {
      Value copy = m_register_cache.AllocateScratch(RegSize_32);
      EmitCopyValue(copy.GetHostRegister(), base);
      base = std::move(copy);
    }
    if (g_settings.gpu_pgxp_enable)
    {
      EmitPGXPFunctionCall(PGXP::CPU_CommitLoadDelay);
      ForgetPGXPStates();
    }
    EmitFlushInterpreterLoadDelay();
    m_register_cache.InvalidateAllNonDirtyGuestRegisters();
    m_load_delay_dirty = false;
  }

  const Value address = AndValues(AddValues(base, offset, false), Value::FromConstantU32(~uint32_t(3)));
  Value mem = EmitLoadGuestMemory(cbi, address, address_spec, RegSize_32);

  // The access can take the host registers away from the guest registers.
  if (!base.IsScratch())
    base = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);

  // These instructions don't wait for a load of the same register.
  Value value;
  if (cbi.instruction.i.rt == m_register_cache.GetLoadDelayRegister())
  {
    const Value& ld_value = m_register_cache.GetLoadDelayValue();
    if (ld_value.IsInHostRegister())
      value.SetHostReg(&m_register_cache, ld_value.GetHostRegister(), ld_value.size);
    else
      value = ld_value;
  }
  else
  {
    value = m_register_cache.ReadGuestRegister(cbi.instruction.i.rt);
  }

  EmitMergeLeftRight(cbi.instruction, mem.GetHostRegister(), base, value);
  value.ReleaseAndClear();

  if (g_settings.gpu_pgxp_enable && cbi.instruction.i.rt != Reg::zero)
  {
    // Precision tracking needs the byte offset as well as the aligned word.
    EmitPGXPFunctionCall(PGXP::CPU_LoadDelayAndUpdate, Value::FromConstantU32(cbi.instruction.bits), mem,
                         AddValues(base, offset, false));
    ForgetPGXPStates();
    m_pgxp_load_delay_updated = true;
  }

  m_register_cache.WriteGuestRegisterDelayed(cbi.instruction.i.rt, std::move(mem));

  // TODO: Speculative values
  SpeculativeWriteReg(cbi.instruction.r.rt, std::nullopt);

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_StoreLeftRight(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  Value base = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
  const Value offset = Value::FromConstantU32(cbi.instruction.i.imm_sext32());

  // TODO: Speculative values
  SpeculativeValue address_spec = SpeculativeReadReg(cbi.instruction.i.rs);
  if (address_spec)
  {
    address_spec = *address_spec + cbi.instruction.i.imm_sext32();
    SpeculativeWriteMemory(*address_spec & ~3u, std::nullopt);
  }

  const Value address = AndValues(AddValues(base, offset, false), Value::FromConstantU32(~uint32_t(3)));
  Value mem = EmitLoadGuestMemory(cbi, address, address_spec, RegSize_32);

  // The access can take the host registers away from the guest registers.
  base = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
  EmitMergeLeftRight(cbi.instruction, mem.GetHostRegister(), base, m_register_cache.ReadGuestRegister(cbi.instruction.r.rt));

  if (g_settings.gpu_pgxp_enable)
  {
    EmitPGXPFunctionCall(PGXP::CPU_SW, Value::FromConstantU32(cbi.instruction.bits), mem, AddValues(base, offset, false));
  }
  EmitStoreGuestMemory(cbi, address, address_spec, RegSize_32, mem);

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_MoveHiLo(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  switch (cbi.instruction.r.funct)
  {
    case InstructionFunct::mfhi:
    {
      Value hi = m_register_cache.ReadGuestRegister(Reg::hi);
      if (g_settings.UsingPGXPCPUMode())
      {
        if (cbi.instruction.r.rd != Reg::zero)
          EmitPGXPMove(static_cast<uint32_t>(cbi.instruction.r.rd.GetValue()), static_cast<uint32_t>(Reg::hi), hi);
      }
      else
      {
        EmitPGXPRegisterInvalidation(cbi.instruction.r.rd);
      }

      m_register_cache.WriteGuestRegister(cbi.instruction.r.rd, std::move(hi));
      SpeculativeWriteReg(cbi.instruction.r.rd, std::nullopt);
    }
    break;

    case InstructionFunct::mthi:
    {
      Value rs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
      if (g_settings.UsingPGXPCPUMode())
        EmitPGXPMove(static_cast<uint32_t>(Reg::hi), static_cast<uint32_t>(cbi.instruction.r.rs.GetValue()), rs);

      m_register_cache.WriteGuestRegister(Reg::hi, std::move(rs));
    }
    break;

    case InstructionFunct::mflo:
    {
      Value lo = m_register_cache.ReadGuestRegister(Reg::lo);
      if (g_settings.UsingPGXPCPUMode())
      {
        if (cbi.instruction.r.rd != Reg::zero)
          EmitPGXPMove(static_cast<uint32_t>(cbi.instruction.r.rd.GetValue()), static_cast<uint32_t>(Reg::lo), lo);
      }
      else
      {
        EmitPGXPRegisterInvalidation(cbi.instruction.r.rd);
      }

      m_register_cache.WriteGuestRegister(cbi.instruction.r.rd, std::move(lo));
      SpeculativeWriteReg(cbi.instruction.r.rd, std::nullopt);
    }
    break;

    case InstructionFunct::mtlo:
    {
      Value rs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
      if (g_settings.UsingPGXPCPUMode())
        EmitPGXPMove(static_cast<uint32_t>(Reg::lo), static_cast<uint32_t>(cbi.instruction.r.rs.GetValue()), rs);

      m_register_cache.WriteGuestRegister(Reg::lo, std::move(rs));
    }
    break;

    default:
      break;
  }

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_Add(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const bool check_overflow =
    (cbi.instruction.op == InstructionOp::addi ||
     (cbi.instruction.op == InstructionOp::funct && cbi.instruction.r.funct == InstructionFunct::add));

  Value lhs, rhs;
  Reg lhs_src;
  SpeculativeValue lhs_spec, rhs_spec;
  Reg dest;

  switch (cbi.instruction.op)
  {
    case InstructionOp::addi:
    case InstructionOp::addiu:
    {
      // rt <- rs + sext(imm)
      dest = cbi.instruction.i.rt;
      lhs_src = cbi.instruction.i.rs;
      lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs);
      rhs = Value::FromConstantU32(cbi.instruction.i.imm_sext32());

      lhs_spec = SpeculativeReadReg(cbi.instruction.i.rs);
      rhs_spec = cbi.instruction.i.imm_sext32();
    }
    break;

    case InstructionOp::funct:
    {
      dest = cbi.instruction.r.rd;
      lhs_src = cbi.instruction.r.rs;
      lhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
      rhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
      lhs_spec = SpeculativeReadReg(cbi.instruction.r.rs);
      rhs_spec = SpeculativeReadReg(cbi.instruction.r.rt);
    }
    break;

    default:
      return false;
  }

  Value result;
  if (check_overflow)
    result = EmitOverflowingOperation(cbi, false, dest, lhs, rhs);

  // detect register moves and handle them for pgxp, once it is clear that the instruction does not trap
  if (g_settings.UsingPGXPCPUMode() && dest != Reg::zero)
  {
    const uint32_t source = static_cast<uint32_t>(lhs_src);
    if (cbi.instruction.op != InstructionOp::funct)
    {
      if (cbi.instruction.i.imm_zext32() == 0)
      {
        EmitPGXPMove(static_cast<uint32_t>(dest), source, lhs);
      }
      else
      {
        EmitPGXPOperation({static_cast<uint32_t>(dest)}, source, source, true, nullptr, 0, [&]() {
          EmitPGXPFunctionCall(&PGXP::CPU_ADDI, Value::FromConstantU32(cbi.instruction.bits), lhs);
        });
      }
    }
    else
    {
      const uint32_t rt = static_cast<uint32_t>(cbi.instruction.r.rt.GetValue());
      EmitPGXPOperation({static_cast<uint32_t>(dest)}, source, rt, true, nullptr, 0, [&]() {
        EmitPGXPFunctionCall(&PGXP::CPU_ADD, Value::FromConstantU32(cbi.instruction.bits), lhs, rhs);
      });
    }
  }

  EmitPGXPMemoryALU(cbi, lhs, rhs);
  if (!check_overflow)
    result = AddValues(lhs, rhs, false);
  m_register_cache.WriteGuestRegister(dest, std::move(result), true);

  SpeculativeValue value_spec;
  if (lhs_spec && rhs_spec)
    value_spec = *lhs_spec + *rhs_spec;
  SpeculativeWriteReg(dest, value_spec);

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_Subtract(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const bool check_overflow = (cbi.instruction.r.funct == InstructionFunct::sub);

  Value lhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
  Value rhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);

  SpeculativeValue lhs_spec = SpeculativeReadReg(cbi.instruction.r.rs);
  SpeculativeValue rhs_spec = SpeculativeReadReg(cbi.instruction.r.rt);

  Value result;
  if (check_overflow)
    result = EmitOverflowingOperation(cbi, true, cbi.instruction.r.rd, lhs, rhs);

  if (g_settings.UsingPGXPCPUMode() && cbi.instruction.r.rd != Reg::zero)
  {
    EmitPGXPOperation({static_cast<uint32_t>(cbi.instruction.r.rd.GetValue())},
                      static_cast<uint32_t>(cbi.instruction.r.rs.GetValue()),
                      static_cast<uint32_t>(cbi.instruction.r.rt.GetValue()), true, nullptr, 0, [&]() {
                        EmitPGXPFunctionCall(&PGXP::CPU_SUB, Value::FromConstantU32(cbi.instruction.bits), lhs,
                                         rhs);
                      });
  }

  EmitPGXPMemoryALU(cbi, lhs, rhs);
  if (!check_overflow)
    result = SubValues(lhs, rhs, false);
  m_register_cache.WriteGuestRegister(cbi.instruction.r.rd, std::move(result), true);

  SpeculativeValue value_spec;
  if (lhs_spec && rhs_spec)
    value_spec = *lhs_spec - *rhs_spec;
  SpeculativeWriteReg(cbi.instruction.r.rd, value_spec);

  InstructionEpilogue(cbi);
  return true;
}

void CodeGenerator::EmitPGXPMultiplyDivide(const CodeBlockInstruction& cbi,
                                           void (*function)(uint32_t, uint32_t, uint32_t), const Value& rs,
                                           const Value& rt)
{
  if (!g_settings.UsingPGXPCPUMode())
    return;

  EmitPGXPOperation({static_cast<uint32_t>(Reg::hi), static_cast<uint32_t>(Reg::lo)},
                    static_cast<uint32_t>(cbi.instruction.r.rs.GetValue()),
                    static_cast<uint32_t>(cbi.instruction.r.rt.GetValue()), false, nullptr, 0, [&]() {
                      EmitPGXPFunctionCall(function, Value::FromConstantU32(cbi.instruction.bits), rs, rt);
                    });
}

bool CodeGenerator::Compile_Multiply(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const bool signed_multiply = (cbi.instruction.r.funct == InstructionFunct::mult);
  Value rs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
  Value rt = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
  EmitPGXPMultiplyDivide(cbi, signed_multiply ? &PGXP::CPU_MULT : &PGXP::CPU_MULTU, rs, rt);

  std::pair<Value, Value> result = MulValues(rs, rt, signed_multiply);
  rs.ReleaseAndClear();
  rt.ReleaseAndClear();
  m_register_cache.WriteGuestRegister(Reg::hi, std::move(result.first));
  m_register_cache.WriteGuestRegister(Reg::lo, std::move(result.second));

  InstructionEpilogue(cbi);
  return true;
}

static std::tuple<uint32_t, uint32_t> MIPSDivide(uint32_t num, uint32_t denom)
{
  uint32_t lo, hi;

  if (denom == 0)
  {
    // divide by zero
    lo = UINT32_C(0xFFFFFFFF);
    hi = static_cast<uint32_t>(num);
  }
  else
  {
    lo = num / denom;
    hi = num % denom;
  }

  return std::tie(lo, hi);
}

static std::tuple<int32_t, int32_t> MIPSDivide(int32_t num, int32_t denom)
{
  int32_t lo, hi;
  if (denom == 0)
  {
    // divide by zero
    lo = (num >= 0) ? UINT32_C(0xFFFFFFFF) : UINT32_C(1);
    hi = static_cast<uint32_t>(num);
  }
  else if (static_cast<uint32_t>(num) == UINT32_C(0x80000000) && denom == -1)
  {
    // unrepresentable
    lo = UINT32_C(0x80000000);
    hi = 0;
  }
  else
  {
    lo = num / denom;
    hi = num % denom;
  }

  return std::tie(lo, hi);
}

bool CodeGenerator::Compile_Divide(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  Value num = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
  Value denom = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);

  EmitPGXPMultiplyDivide(cbi, &PGXP::CPU_DIVU, num, denom);

  if (num.IsConstant() && denom.IsConstant())
  {
    const auto [lo, hi] = MIPSDivide(static_cast<uint32_t>(num.constant_value), static_cast<uint32_t>(denom.constant_value));
    m_register_cache.WriteGuestRegister(Reg::lo, Value::FromConstantU32(lo));
    m_register_cache.WriteGuestRegister(Reg::hi, Value::FromConstantU32(hi));
  }
  else
  {
    Value num_reg = GetValueInHostRegister(num, false);
    Value denom_reg = GetValueInHostRegister(denom, false);

    m_register_cache.InvalidateGuestRegister(Reg::lo);
    m_register_cache.InvalidateGuestRegister(Reg::hi);

    Value lo = m_register_cache.AllocateScratch(RegSize_32);
    Value hi = m_register_cache.AllocateScratch(RegSize_32);
    m_register_cache.InhibitAllocation();

    LabelType do_divide, done;

    if (!denom.IsConstant() || denom.HasConstantValue(0))
    {
      // if (denom == 0)
      EmitConditionalBranch(Condition::NotEqual, false, denom_reg.GetHostRegister(), Value::FromConstantU32(0),
                            &do_divide);
      {
        // unrepresentable
        EmitCopyValue(lo.GetHostRegister(), Value::FromConstantU32(0xFFFFFFFF));
        EmitCopyValue(hi.GetHostRegister(), num_reg);
        EmitBranch(&done);
      }
    }

    // else
    {
      EmitBindLabel(&do_divide);
      EmitDiv(lo.GetHostRegister(), hi.GetHostRegister(), num_reg.GetHostRegister(), denom_reg.GetHostRegister(),
              RegSize_32, false);
    }

    EmitBindLabel(&done);

    m_register_cache.UninhibitAllocation();
    m_register_cache.WriteGuestRegister(Reg::lo, std::move(lo));
    m_register_cache.WriteGuestRegister(Reg::hi, std::move(hi));
  }

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_SignedDivide(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  Value num = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
  Value denom = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);

  EmitPGXPMultiplyDivide(cbi, &PGXP::CPU_DIV, num, denom);

  if (num.IsConstant() && denom.IsConstant())
  {
    const auto [lo, hi] = MIPSDivide(num.GetS32ConstantValue(), denom.GetS32ConstantValue());
    m_register_cache.WriteGuestRegister(Reg::lo, Value::FromConstantU32(static_cast<uint32_t>(lo)));
    m_register_cache.WriteGuestRegister(Reg::hi, Value::FromConstantU32(static_cast<uint32_t>(hi)));
  }
  else
  {
    Value num_reg = GetValueInHostRegister(num, false);
    Value denom_reg = GetValueInHostRegister(denom, false);

    m_register_cache.InvalidateGuestRegister(Reg::lo);
    m_register_cache.InvalidateGuestRegister(Reg::hi);

    Value lo = m_register_cache.AllocateScratch(RegSize_32);
    Value hi = m_register_cache.AllocateScratch(RegSize_32);
    m_register_cache.InhibitAllocation();

    // we need this in a register on ARM because it won't fit in an immediate
    EmitCopyValue(lo.GetHostRegister(), Value::FromConstantU32(0x80000000u));

    LabelType do_divide, done;

    LabelType not_zero;
    if (!denom.IsConstant() || denom.HasConstantValue(0))
    {
      // if (denom == 0)
      EmitConditionalBranch(Condition::NotEqual, false, denom_reg.GetHostRegister(), Value::FromConstantU32(0),
                            &not_zero);
      {
        // hi = static_cast<uint32_t>(num);
        EmitCopyValue(hi.GetHostRegister(), num_reg);

        // lo = (num >= 0) ? UINT32_C(0xFFFFFFFF) : UINT32_C(1);
        LabelType greater_equal_zero;
        EmitConditionalBranch(Condition::GreaterEqual, false, num_reg.GetHostRegister(), Value::FromConstantU32(0),
                              &greater_equal_zero);
        EmitCopyValue(lo.GetHostRegister(), Value::FromConstantU32(1));
        EmitBranch(&done);
        EmitBindLabel(&greater_equal_zero);
        EmitCopyValue(lo.GetHostRegister(), Value::FromConstantU32(0xFFFFFFFFu));
        EmitBranch(&done);
      }
    }

    // else if (static_cast<uint32_t>(num) == UINT32_C(0x80000000) && denom == -1)
    {
      EmitBindLabel(&not_zero);
      EmitConditionalBranch(Condition::NotEqual, false, denom_reg.GetHostRegister(), Value::FromConstantS32(-1),
                            &do_divide);
      EmitConditionalBranch(Condition::NotEqual, false, num_reg.GetHostRegister(), lo, &do_divide);

      // unrepresentable
      // EmitCopyValue(lo.GetHostRegister(), Value::FromConstantU32(0x80000000u)); // done above
      EmitCopyValue(hi.GetHostRegister(), Value::FromConstantU32(0));
      EmitBranch(&done);
    }

    // else
    {
      EmitBindLabel(&do_divide);
      EmitDiv(lo.GetHostRegister(), hi.GetHostRegister(), num_reg.GetHostRegister(), denom_reg.GetHostRegister(),
              RegSize_32, true);
    }

    EmitBindLabel(&done);

    m_register_cache.UninhibitAllocation();
    m_register_cache.WriteGuestRegister(Reg::lo, std::move(lo));
    m_register_cache.WriteGuestRegister(Reg::hi, std::move(hi));
  }

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_SetLess(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  const bool signed_comparison =
    (cbi.instruction.op == InstructionOp::slti ||
     (cbi.instruction.op == InstructionOp::funct && cbi.instruction.r.funct == InstructionFunct::slt));

  Reg dest;
  Value lhs, rhs;
  SpeculativeValue lhs_spec, rhs_spec;
  if (cbi.instruction.op == InstructionOp::slti || cbi.instruction.op == InstructionOp::sltiu)
  {
    // rt <- rs < {z,s}ext(imm)
    dest = cbi.instruction.i.rt;
    lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs, true, true);
    rhs = Value::FromConstantU32(cbi.instruction.i.imm_sext32());
    lhs_spec = SpeculativeReadReg(cbi.instruction.i.rs);
    rhs_spec = cbi.instruction.i.imm_sext32();

    // flush the old value which might free up a register
    if (dest != cbi.instruction.r.rs)
      m_register_cache.InvalidateGuestRegister(dest);
  }
  else
  {
    // rd <- rs < rt
    dest = cbi.instruction.r.rd;
    lhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs, true, true);
    rhs = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
    lhs_spec = SpeculativeReadReg(cbi.instruction.r.rs);
    rhs_spec = SpeculativeReadReg(cbi.instruction.r.rt);

    // flush the old value which might free up a register
    if (dest != cbi.instruction.i.rs && dest != cbi.instruction.r.rt)
      m_register_cache.InvalidateGuestRegister(dest);
  }

  if (g_settings.UsingPGXPCPUMode() && dest != Reg::zero)
    EmitPGXPSetInteger(static_cast<uint32_t>(dest));

  Value result = m_register_cache.AllocateScratch(RegSize_32);
  EmitCmp(lhs.host_reg, rhs);
  EmitSetConditionResult(result.host_reg, result.size, signed_comparison ? Condition::Less : Condition::Below);

  EmitPGXPMemoryALU(cbi, lhs, rhs);
  m_register_cache.WriteGuestRegister(dest, std::move(result), true);

  SpeculativeValue value_spec;
  if (lhs_spec && rhs_spec)
  {
    value_spec = static_cast<uint32_t>(signed_comparison ? (static_cast<int32_t>(*lhs_spec) < static_cast<int32_t>(*rhs_spec)) :
                                                  (*lhs_spec < *rhs_spec));
  }
  SpeculativeWriteReg(dest, value_spec);

  InstructionEpilogue(cbi);
  return true;
}

// Whether the target of a jump can stay in the register it comes from until the end of the block: neither the link nor the
// delay slot changes it, and nothing in the delay slot can leave the block or look at the PC.
bool CodeGenerator::CanKeepIndirectTarget(const CodeBlockInstruction& cbi, Reg lr_reg) const
{
  const Reg target = cbi.instruction.r.rs;
  if (!g_settings.cpu_recompiler_block_linking || g_settings.cpu_recompiler_memory_exceptions || target == Reg::zero ||
      target == lr_reg || m_load_delay_dirty ||
      (m_register_cache.HasLoadDelay() && m_register_cache.GetLoadDelayRegister() == target))
  {
    return false;
  }

  const Instruction slot = (&cbi + 1)->instruction;
  uint32_t reads, writes;
  return GetInstructionRegisters(slot, &reads, &writes) &&
         (writes & (UINT32_C(1) << static_cast<uint32_t>(target))) == 0 && slot.op != InstructionOp::cop0 &&
         slot.op != InstructionOp::cop2 && slot.op != InstructionOp::lwc2 && slot.op != InstructionOp::swc2 &&
         (!CanInstructionTrap(slot, false) || IsMemoryLoadInstruction(slot) || IsMemoryStoreInstruction(slot));
}

bool CodeGenerator::CompileDirectBranch(const CodeBlockInstruction& cbi, Condition condition, const Value& lhs,
                                        const Value& rhs, Reg lr_reg, uint32_t target)
{
  const uint32_t next_pc = static_cast<uint32_t>(CalculatePC(4).constant_value);

  // The condition can be tested after the delay slot if the registers are still the same by then.
  uint32_t reads, writes, slot_reads, slot_writes;
  const uint32_t pending =
    m_register_cache.HasLoadDelay() ? (UINT32_C(1) << static_cast<uint32_t>(m_register_cache.GetLoadDelayRegister())) : 0;
  const bool late_test = !m_load_delay_dirty && GetInstructionRegisters(cbi.instruction, &reads, &writes) &&
                         GetInstructionRegisters((&cbi + 1)->instruction, &slot_reads, &slot_writes) &&
                         (reads & (writes | slot_writes | pending)) == 0;

  Value take_branch;
  if (condition != Condition::Always && !late_test)
  {
    take_branch = m_register_cache.AllocateScratch(RegSize_32);
    if (rhs.IsValid())
      EmitCmp(lhs.GetHostRegister(), rhs);
    else
      EmitTest(lhs.GetHostRegister(), lhs);
    EmitSetConditionResult(take_branch.GetHostRegister(), take_branch.size, condition);
  }

  if (lr_reg != Reg::count)
  {
    EmitPGXPRegisterInvalidation(lr_reg);
    m_register_cache.WriteGuestRegister(lr_reg, Value::FromConstantU32(next_pc));
    SpeculativeWriteReg(lr_reg, next_pc);
  }

  InstructionEpilogue(cbi);
  m_current_instruction++;
  if (!CompileInstruction(*m_current_instruction))
    return false;

  // The values stay in the host registers for the test.
  m_block_linked = true;
  FlushPGXPStates();
  const bool leaves_load_delay = m_load_delay_dirty || m_register_cache.HasLoadDelay();
  m_register_cache.FlushAllGuestRegisters(false, true);

  // The value of a load in the delay slot stays in its host register if there is a chance to write it at once.
  Value load;
  if (m_register_cache.HasLoadDelay() && m_register_cache.GetLoadDelayValue().IsInHostRegister() && !m_load_delay_dirty &&
      !g_settings.gpu_pgxp_enable && m_idle_loop.ticks == 0 && !m_block->countdown_loop)
  {
    load.SetHostReg(&m_register_cache, m_register_cache.GetLoadDelayValue().GetHostRegister(), RegSize_32);
  }
  else
  {
    m_register_cache.WriteLoadDelayToCPU(true);
  }

  Value test_lhs, test_rhs;
  if (condition != Condition::Always && late_test)
  {
    test_lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs, true, true);
    if (rhs.IsValid())
    {
      test_rhs = (cbi.instruction.op == InstructionOp::beq || cbi.instruction.op == InstructionOp::bne) ?
                   m_register_cache.ReadGuestRegister(cbi.instruction.i.rt) :
                   Value::FromConstantU32(0);
    }
  }
  // Returns where the branch itself is.
  const auto branch_if_taken = [&](LabelType* label) {
    if (!late_test)
      EmitConditionalBranch(Condition::NotZero, false, take_branch.GetHostRegister(), take_branch.size, label);
    else if (!rhs.IsValid())
      EmitBranchOnSign(test_lhs.GetHostRegister(), condition == Condition::Negative, label);
    else if (test_rhs.HasConstantValue(0) && (condition == Condition::Equal || condition == Condition::NotEqual))
      EmitConditionalBranch((condition == Condition::Equal) ? Condition::Zero : Condition::NotZero, false,
                            test_lhs.GetHostRegister(), RegSize_32, label);
    else
      EmitConditionalBranch(condition, false, test_lhs.GetHostRegister(), test_rhs, label);
    return static_cast<uint8_t*>(GetCurrentCodePointer()) - sizeof(uint32_t);
  };

  // What seldom runs is in the far code, so that the blocks take less of the instruction cache.
  EmitAddPendingCyclesAndTestEvents();
  LabelType* const event = AddFarCodeLabel();
  const bool compares_with_event = condition != Condition::Always && late_test && rhs.IsValid() &&
                                   CanCompareUnlessEvent(condition, test_rhs);
  if (!compares_with_event)
    EmitConditionalBranch(Condition::GreaterEqual, false, event);
  SwitchToFarCode();
  if (load.IsValid())
    EmitStoreLoadAtBlockEnd(m_register_cache.GetLoadDelayRegister(), load.GetHostRegister());
  if (condition != Condition::Always)
  {
    LabelType taken;
    branch_if_taken(&taken);
    EmitReturnToDispatcher(next_pc);
    EmitBindLabel(&taken);
  }
  EmitReturnToDispatcher(target);
  SwitchToNearCode();

  LabelType branch_taken, event_nearby;
  void* host_branch_pc = nullptr;
  if (condition != Condition::Always)
  {
    if (compares_with_event)
      host_branch_pc = EmitCompareUnlessEvent(condition, test_lhs.GetHostRegister(), test_rhs, &branch_taken, &event_nearby);
    else
      host_branch_pc = branch_if_taken(&branch_taken);
    EmitBlockExit(next_pc, leaves_load_delay, nullptr, load);
    EmitBindLabel(&branch_taken);
  }

  // we're committed at this point :D
  if (m_idle_loop.ticks > 0)
  {
    LabelType* const idle = AddFarCodeLabel();
    SwitchToFarCode();
    EmitReturnToDispatcher(target);
    SwitchToNearCode();
    EmitIdleLoopSkip(idle);
  }
  if (m_block->countdown_loop)
    EmitCountdownSkip();
  if (m_idle_loop.ticks > 0 || m_block->countdown_loop)
    host_branch_pc = nullptr;
  EmitBlockExit(target, leaves_load_delay, host_branch_pc, load);
  if (compares_with_event)
  {
    // The test of a single bit doesn't reach the far code.
    EmitBindLabel(&event_nearby);
    EmitBranch(event);
  }
  return true;
}

bool CodeGenerator::Compile_Branch(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  auto DoBranch = [this, &cbi](Condition condition, const Value& lhs, const Value& rhs, Reg lr_reg,
                               Value&& branch_target) {
    const bool constant_jump = !cbi.is_direct_branch_instruction && condition == Condition::Always &&
                               branch_target.IsConstant() && (branch_target.constant_value & 0x3) == 0;
    if ((cbi.is_direct_branch_instruction || constant_jump) && g_settings.cpu_recompiler_block_linking)
    {
      return CompileDirectBranch(cbi, condition, lhs, rhs, (lr_reg == Reg::zero) ? Reg::count : lr_reg,
                                 static_cast<uint32_t>(branch_target.constant_value));
    }

    // ensure the lr register is flushed, since we want it's correct value after the branch
    // we don't want to invalidate it yet because of "jalr r0, r0", branch_target could be the lr_reg.
    if (lr_reg != Reg::count && lr_reg != Reg::zero)
      m_register_cache.FlushGuestRegister(lr_reg, false, true);

    // compute return address, which is also set as the new pc when the branch isn't taken
    Value next_pc = CalculatePC(4);
    if (condition != Condition::Always)
    {
      next_pc = m_register_cache.AllocateScratch(RegSize_32);
      EmitCopyValue(next_pc.GetHostRegister(), CalculatePC(4));
    }

    LabelType branch_not_taken;
    if (condition != Condition::Always)
    {
      FlushPGXPStates();
      // condition is inverted because we want the case for skipping it
      if (lhs.IsValid() && rhs.IsValid())
        EmitConditionalBranch(condition, true, lhs.host_reg, rhs, &branch_not_taken);
      else if (lhs.IsValid())
        EmitConditionalBranch(condition, true, lhs.host_reg, lhs.size, &branch_not_taken);
      else
        EmitConditionalBranch(condition, true, &branch_not_taken);
    }

    // save the old PC if we want to
    if (lr_reg != Reg::count && lr_reg != Reg::zero)
    {
      // Can't cache because we have two branches. Load delay cancel is due to the immediate flush afterwards,
      // if we don't cancel it, at the end of the instruction the value we write can be overridden.
      m_register_cache.CancelLoadDelay(lr_reg);
      EmitPGXPRegisterInvalidation(lr_reg);
      if (condition != Condition::Always)
      {
        FlushPGXPStates();
        m_pgxp_known[static_cast<uint32_t>(lr_reg)] = PGXPKnown::Nothing; // it is so only on this way
      }
      if (lr_reg == cbi.instruction.r.rs && m_register_cache.IsPinned(lr_reg) && !branch_target.IsConstant())
        branch_target = m_register_cache.ReadGuestRegisterToScratch(lr_reg);
      EmitStoreGuestRegister(lr_reg, next_pc);

      // now invalidate lr because it was possibly written in the branch
      m_register_cache.InvalidateGuestRegister(lr_reg);
      SpeculativeWriteReg(lr_reg, next_pc.IsConstant() ? SpeculativeValue(static_cast<uint32_t>(next_pc.constant_value)) :
                                                         std::nullopt);
    }

    // we don't need to test the address of constant branches unless they're definitely misaligned, which would be
    // strange.
    /* Checked even without memory exceptions: the dispatcher indexes its block table with the PC, and a
     * misaligned one (jr to a pointer read from unmapped memory, say) makes it read outside the table. */
    if (!branch_target.IsConstant() || (branch_target.constant_value & 0x3) != 0)
    {
      if (branch_target.IsConstant())
      {
        Log_WarningPrintf("Misaligned constant target branch 0x%08X, this is strange",
                          static_cast<uint32_t>(branch_target.constant_value));
        EmitBranch(GetCurrentFarCodePointer());
      }
      else
      {
        // check the alignment of the target
        EmitTest(branch_target.host_reg, Value::FromConstantU32(0x3));
        EmitConditionalBranch(Condition::NotZero, false, AddFarCodeLabel());
      }

      // exception exit for misaligned target
      m_register_cache.PushState();

      SwitchToFarCode();
      EmitStoreCPUStructField(offsetof(State, cop0_regs.BadVaddr), branch_target);
      EmitRaiseException(Value::FromConstantU32(Cop0Registers::CAUSE::MakeValueForException(Exception::AdEL, false, false, 0)),
        branch_target);
      EmitExceptionExit();
      SwitchToNearCode();

      m_register_cache.PopState();
    }

    if (condition != Condition::Always)
    {
      // branch taken path - modify the next pc
      EmitCopyValue(next_pc.GetHostRegister(), branch_target);

      // converge point
      EmitBindLabel(&branch_not_taken);
      WriteNewPC(next_pc, true);
    }
    else
    {
      // next_pc is not used for unconditional branches
      if (CanKeepIndirectTarget(cbi, lr_reg))
      {
        m_indirect_target = cbi.instruction.r.rs;
        m_pc_valid = false;
      }
      else
      {
        WriteNewPC(branch_target, true);
      }
    }

    InstructionEpilogue(cbi);
    return true;
  };

  // Compute the branch target.
  // This depends on the form of the instruction.
  switch (cbi.instruction.op)
  {
    case InstructionOp::j:
    case InstructionOp::jal:
    {
      // npc = (pc & 0xF0000000) | (target << 2)
      Value branch_target = OrValues(AndValues(CalculatePC(), Value::FromConstantU32(0xF0000000)),
                                     Value::FromConstantU32(cbi.instruction.j.target << 2));

      return DoBranch(Condition::Always, Value(), Value(),
                      (cbi.instruction.op == InstructionOp::jal) ? Reg::ra : Reg::count, std::move(branch_target));
    }

    case InstructionOp::funct:
    {
      if (cbi.instruction.r.funct == InstructionFunct::jr || cbi.instruction.r.funct == InstructionFunct::jalr)
      {
        // npc = rs, link to rt
        Value branch_target = m_register_cache.ReadGuestRegister(cbi.instruction.r.rs);
        return DoBranch(Condition::Always, Value(), Value(),
                        (cbi.instruction.r.funct == InstructionFunct::jalr) ? cbi.instruction.r.rd : Reg::count,
                        std::move(branch_target));
      }
      else if (cbi.instruction.r.funct == InstructionFunct::syscall ||
               cbi.instruction.r.funct == InstructionFunct::break_)
      {
        const Exception excode =
          (cbi.instruction.r.funct == InstructionFunct::syscall) ? Exception::Syscall : Exception::BP;
        GenerateExceptionExit(cbi, excode);
        InstructionEpilogue(cbi);
        return true;
      }
      return false;
    }

    case InstructionOp::beq:
    case InstructionOp::bne:
    {
      // npc = pc + (sext(imm) << 2)
      Value branch_target = CalculatePC(cbi.instruction.i.imm_sext32() << 2);

      // beq zero, zero, addr -> unconditional branch
      if (cbi.instruction.op == InstructionOp::beq && cbi.instruction.i.rs == Reg::zero &&
          cbi.instruction.i.rt == Reg::zero)
      {
        return DoBranch(Condition::Always, Value(), Value(), Reg::count, std::move(branch_target));
      }
      else
      {
        // branch <- rs op rt
        Value lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs, true, true);
        Value rhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rt);
        const Condition condition = (cbi.instruction.op == InstructionOp::beq) ? Condition::Equal : Condition::NotEqual;
        return DoBranch(condition, lhs, rhs, Reg::count, std::move(branch_target));
      }
    }

    case InstructionOp::bgtz:
    case InstructionOp::blez:
    {
      // npc = pc + (sext(imm) << 2)
      Value branch_target = CalculatePC(cbi.instruction.i.imm_sext32() << 2);

      // branch <- rs op 0
      Value lhs = m_register_cache.ReadGuestRegister(cbi.instruction.i.rs, true, true);

      const Condition condition =
        (cbi.instruction.op == InstructionOp::bgtz) ? Condition::Greater : Condition::LessEqual;
      return DoBranch(condition, lhs, Value::FromConstantU32(0), Reg::count, std::move(branch_target));
    }

    case InstructionOp::b:
    {
      // npc = pc + (sext(imm) << 2)
      Value branch_target = CalculatePC(cbi.instruction.i.imm_sext32() << 2);

      const uint8_t rt = static_cast<uint8_t>(cbi.instruction.i.rt.GetValue());
      const bool bgez = static_cast<bool>(rt & uint8_t(1));
      const Condition condition = (bgez && cbi.instruction.r.rs == Reg::zero) ?
                                    Condition::Always :
                                    (bgez ? Condition::PositiveOrZero : Condition::Negative);
      const bool link = (rt & uint8_t(0x1E)) == uint8_t(0x10);

      // Read has to happen before the link as the compare can use ra.
      Value lhs;
      if (condition != Condition::Always)
        lhs = m_register_cache.ReadGuestRegisterToScratch(cbi.instruction.i.rs);

      // The return address is always written if link is set, regardless of whether the branch is taken.
      if (link)
      {
        Value return_pc = CalculatePC(4);
        const SpeculativeValue return_pc_spec =
          return_pc.IsConstant() ? SpeculativeValue(static_cast<uint32_t>(return_pc.constant_value)) : std::nullopt;
        EmitPGXPRegisterInvalidation(Reg::ra);
        m_register_cache.WriteGuestRegister(Reg::ra, std::move(return_pc));
        SpeculativeWriteReg(Reg::ra, return_pc_spec);
      }

      return DoBranch(condition, lhs, Value(), Reg::count, std::move(branch_target));
    }

    default:
      return false;
  }
}

bool CodeGenerator::Compile_lui(const CodeBlockInstruction& cbi)
{
  InstructionPrologue(cbi, 1);

  if (g_settings.UsingPGXPCPUMode())
  {
    if (cbi.instruction.i.rt != Reg::zero)
      EmitPGXPSetInteger(static_cast<uint32_t>(cbi.instruction.i.rt.GetValue()));
  }
  else
  {
    EmitPGXPRegisterInvalidation(cbi.instruction.i.rt);
  }

  // rt <- (imm << 16)
  const uint32_t value = cbi.instruction.i.imm_zext32() << 16;
  m_register_cache.WriteGuestRegister(cbi.instruction.i.rt, Value::FromConstantU32(value));
  SpeculativeWriteReg(cbi.instruction.i.rt, value);

  InstructionEpilogue(cbi);
  return true;
}

bool CodeGenerator::Compile_cop0(const CodeBlockInstruction& cbi)
{
  if (cbi.instruction.cop.IsCommonInstruction())
  {
    switch (cbi.instruction.cop.CommonOp())
    {
      case CopCommonInstruction::mfcn:
      case CopCommonInstruction::mtcn:
      {
        uint32_t offset;
        uint32_t write_mask = UINT32_C(0xFFFFFFFF);

        const Cop0Reg reg = static_cast<Cop0Reg>(cbi.instruction.r.rd.GetValue());
        switch (reg)
        {
          case Cop0Reg::BPC:
            offset = offsetof(State, cop0_regs.BPC);
            break;

          case Cop0Reg::BPCM:
            offset = offsetof(State, cop0_regs.BPCM);
            break;

          case Cop0Reg::BDA:
            offset = offsetof(State, cop0_regs.BDA);
            break;

          case Cop0Reg::BDAM:
            offset = offsetof(State, cop0_regs.BDAM);
            break;

          case Cop0Reg::DCIC:
            offset = offsetof(State, cop0_regs.dcic.bits);
            write_mask = Cop0Registers::DCIC::WRITE_MASK;
            break;

          case Cop0Reg::JUMPDEST:
            offset = offsetof(State, cop0_regs.TAR);
            write_mask = 0;
            break;

          case Cop0Reg::BadVaddr:
            offset = offsetof(State, cop0_regs.BadVaddr);
            write_mask = 0;
            break;

          case Cop0Reg::SR:
            offset = offsetof(State, cop0_regs.sr.bits);
            write_mask = Cop0Registers::SR::WRITE_MASK;
            break;

          case Cop0Reg::CAUSE:
            offset = offsetof(State, cop0_regs.cause.bits);
            write_mask = Cop0Registers::CAUSE::WRITE_MASK;
            break;

          case Cop0Reg::EPC:
            offset = offsetof(State, cop0_regs.EPC);
            write_mask = 0;
            break;

          case Cop0Reg::PRID:
            offset = offsetof(State, cop0_regs.PRID);
            write_mask = 0;
            break;

          default:
            return Compile_Fallback(cbi);
        }

        InstructionPrologue(cbi, 1);

        if (cbi.instruction.cop.CommonOp() == CopCommonInstruction::mfcn)
        {
          // coprocessor loads are load-delayed
          Value value = m_register_cache.AllocateScratch(RegSize_32);
          EmitLoadCPUStructField(value.host_reg, value.size, offset);

          if (g_settings.gpu_pgxp_enable && cbi.instruction.r.rt != Reg::zero)
          {
            EmitPGXPFunctionCall(PGXP::CPU_LoadDelayAndUpdate, Value::FromConstantU32(cbi.instruction.bits), value,
                             Value::FromConstantU32(0));
            ForgetPGXPStates();
            m_pgxp_load_delay_updated = true;
          }

          m_register_cache.WriteGuestRegisterDelayed(cbi.instruction.r.rt, std::move(value));

          if (reg == Cop0Reg::SR)
            SpeculativeWriteReg(cbi.instruction.r.rt, m_speculative_constants.cop0_sr);
          else
            SpeculativeWriteReg(cbi.instruction.r.rt, std::nullopt);
        }
        else
        {
          // some registers are not writable, so ignore those
          if (write_mask != 0)
          {
            Value value = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
            if (write_mask != UINT32_C(0xFFFFFFFF))
            {
              // need to adjust the mask
              Value masked_value = AndValues(value, Value::FromConstantU32(write_mask));
              {
                Value old_value = m_register_cache.AllocateScratch(RegSize_32);
                EmitLoadCPUStructField(old_value.GetHostRegister(), RegSize_32, offset);
                EmitAnd(old_value.GetHostRegister(), old_value.GetHostRegister(), Value::FromConstantU32(~write_mask));
                OrValueInPlace(masked_value, old_value);
              }

              if (g_settings.UsingPGXPCPUMode())
              {
                EmitPGXPFunctionCall(&PGXP::CPU_MTC0, Value::FromConstantU32(cbi.instruction.bits), masked_value,
                                 value);
              }
              value = std::move(masked_value);
            }
            else
            {
              if (g_settings.UsingPGXPCPUMode())
                EmitPGXPFunctionCall(&PGXP::CPU_MTC0, Value::FromConstantU32(cbi.instruction.bits), value, value);
            }

            if (reg == Cop0Reg::SR)
            {
              m_speculative_constants.cop0_sr = SpeculativeReadReg(cbi.instruction.r.rt);
              m_cop2_enabled_checked = false;
            }

            // changing SR[Isc] needs to update fastmem views
            if (reg == Cop0Reg::SR && g_settings.IsUsingFastmem())
            {
              LabelType skip_fastmem_update;
              Value old_value = m_register_cache.AllocateScratch(RegSize_32);
              EmitLoadCPUStructField(old_value.host_reg, RegSize_32, offset);
              EmitStoreCPUStructField(offset, value);
              EmitXor(old_value.host_reg, old_value.host_reg, value);
              EmitBranchIfBitClear(old_value.host_reg, RegSize_32, 16, &skip_fastmem_update);
              m_register_cache.InhibitAllocation();
              EmitFunctionCall(nullptr, &UpdateFastmemBase, m_register_cache.GetCPUPtr());
              EmitUpdateFastmemBase();
              EmitBindLabel(&skip_fastmem_update);
              m_register_cache.UninhibitAllocation();
            }
            else
            {
              EmitStoreCPUStructField(offset, value);
            }
          }
          else if (g_settings.UsingPGXPCPUMode())
          {
            Value current_value = m_register_cache.AllocateScratch(RegSize_32);
            EmitLoadCPUStructField(current_value.GetHostRegister(), RegSize_32, offset);
            EmitPGXPFunctionCall(&PGXP::CPU_MTC0, Value::FromConstantU32(cbi.instruction.bits), current_value,
                             m_register_cache.ReadGuestRegister(cbi.instruction.r.rt));
          }
        }

        if (cbi.instruction.cop.CommonOp() == CopCommonInstruction::mtcn)
        {
          if (reg == Cop0Reg::CAUSE || reg == Cop0Reg::SR)
          {
            // Emit an interrupt check on load of CAUSE/SR.
            Value sr_value = m_register_cache.AllocateScratch(RegSize_32);
            Value cause_value = m_register_cache.AllocateScratch(RegSize_32);

            // m_cop0_regs.sr.IEc && ((m_cop0_regs.cause.Ip & m_cop0_regs.sr.Im) != 0)
            LabelType no_interrupt;
            EmitLoadCPUStructField(sr_value.host_reg, sr_value.size, offsetof(State, cop0_regs.sr.bits));
            EmitLoadCPUStructField(cause_value.host_reg, cause_value.size, offsetof(State, cop0_regs.cause.bits));
            EmitBranchIfBitClear(sr_value.host_reg, sr_value.size, 0, &no_interrupt);
            m_register_cache.InhibitAllocation();
            EmitAnd(sr_value.host_reg, sr_value.host_reg, cause_value);
            EmitTest(sr_value.host_reg, Value::FromConstantU32(0xFF00));
            EmitConditionalBranch(Condition::Zero, false, &no_interrupt);
            EmitClearDowncount();
            EmitBindLabel(&no_interrupt);
            m_register_cache.UninhibitAllocation();
          }
          else if (reg == Cop0Reg::DCIC && g_settings.cpu_recompiler_memory_exceptions)
          {
            Value dcic_value = m_register_cache.AllocateScratch(RegSize_32);
            m_register_cache.InhibitAllocation();

            FlushPGXPStates();

            // if ((dcic & master_enable_bits) != master_enable_bits) goto not_enabled;
            LabelType not_enabled;
            EmitLoadCPUStructField(dcic_value.GetHostRegister(), dcic_value.size, offsetof(State, cop0_regs.dcic.bits));
            EmitAnd(dcic_value.GetHostRegister(), dcic_value.GetHostRegister(),
                    Value::FromConstantU32(Cop0Registers::DCIC::MASTER_ENABLE_BITS));
            EmitConditionalBranch(Condition::NotEqual, false, dcic_value.host_reg,
                                  Value::FromConstantU32(Cop0Registers::DCIC::MASTER_ENABLE_BITS), &not_enabled);

            // if ((dcic & breakpoint_bits) == 0) goto not_enabled;
            EmitLoadCPUStructField(dcic_value.GetHostRegister(), dcic_value.size, offsetof(State, cop0_regs.dcic.bits));
            EmitTest(dcic_value.GetHostRegister(),
                     Value::FromConstantU32(Cop0Registers::DCIC::ANY_BREAKPOINTS_ENABLED_BITS));
            EmitConditionalBranch(Condition::Zero, false, &not_enabled);

            // update dispatcher flag, if enabled, exit block
            EmitFunctionCall(nullptr, &UpdateDebugDispatcherFlag);
            EmitLoadCPUStructField(dcic_value.GetHostRegister(), RegSize_8, offsetof(State, use_debug_dispatcher));
            EmitBranchIfBitClear(dcic_value.GetHostRegister(), RegSize_8, 0, &not_enabled);

            m_register_cache.UninhibitAllocation();

            // exit block early if enabled
            EmitBranch(GetCurrentFarCodePointer());
            SwitchToFarCode();
            WriteNewPC(CalculatePC(), false);
            EmitExceptionExit();
            SwitchToNearCode();

            EmitBindLabel(&not_enabled);
          }
        }

        InstructionEpilogue(cbi);
        return true;
      }

      // only mfc/mtc for cop0
      default:
        return Compile_Fallback(cbi);
    }
  }
  else
  {
    switch (cbi.instruction.cop.Cop0Op())
    {
      case Cop0Instruction::rfe:
      {
        InstructionPrologue(cbi, 1);

        // shift mode bits right two, preserving upper bits
        static constexpr uint32_t mode_bits_mask = UINT32_C(0b1111);
        Value sr = m_register_cache.AllocateScratch(RegSize_32);
        EmitLoadCPUStructField(sr.host_reg, RegSize_32, offsetof(State, cop0_regs.sr.bits));
        {
          Value new_mode_bits = m_register_cache.AllocateScratch(RegSize_32);
          EmitShr(new_mode_bits.host_reg, sr.host_reg, new_mode_bits.size, Value::FromConstantU32(2));
          EmitAnd(new_mode_bits.host_reg, new_mode_bits.host_reg, Value::FromConstantU32(mode_bits_mask));
          EmitAnd(sr.host_reg, sr.host_reg, Value::FromConstantU32(~mode_bits_mask));
          EmitOr(sr.host_reg, sr.host_reg, new_mode_bits);
        }

        EmitStoreCPUStructField(offsetof(State, cop0_regs.sr.bits), sr);

        Value cause_value = m_register_cache.AllocateScratch(RegSize_32);
        EmitLoadCPUStructField(cause_value.host_reg, cause_value.size, offsetof(State, cop0_regs.cause.bits));

        LabelType no_interrupt;
        EmitAnd(sr.host_reg, sr.host_reg, cause_value);
        EmitTest(sr.host_reg, Value::FromConstantU32(0xFF00));
        EmitConditionalBranch(Condition::Zero, false, &no_interrupt);
        m_register_cache.InhibitAllocation();
        EmitClearDowncount();
        EmitBindLabel(&no_interrupt);
        m_register_cache.UninhibitAllocation();

        InstructionEpilogue(cbi);
        return true;
      }

      default:
        return Compile_Fallback(cbi);
    }
  }
}

Value CodeGenerator::DoGTERegisterRead(uint32_t index)
{
  Value value = AllocateLoadResult(RegSize_32);

  // Most GTE registers can be read directly. Handle the special cases here.
  if (index == 15) // SXY3
  {
    // mirror of SXY2
    index = 14;
  }

  switch (index)
  {
    case 28: // IRGB
    case 29: // ORGB
    {
      EmitReadGTEColor(value.host_reg);
    }
    break;

    default:
    {
      EmitLoadCPUStructField(value.host_reg, RegSize_32, State::GTERegisterOffset(index));
    }
    break;
  }

  return value;
}

// Returns true if the register can only have a sign-extended half at the current instruction.
bool CodeGenerator::IsSignedHalf(Reg reg) const
{
  for (const CodeBlockInstruction* cbi = m_current_instruction; cbi != m_block_start;)
  {
    cbi--;
    uint32_t reads, writes;
    if (!GetInstructionRegisters(cbi->instruction, &reads, &writes))
      return false;
    if ((writes & (UINT32_C(1) << static_cast<uint32_t>(reg))) == 0 ||
        (cbi->has_load_delay && (cbi + 1) == m_current_instruction))
    {
      continue;
    }

    const Instruction inst = cbi->instruction;
    return inst.op == InstructionOp::lh || inst.op == InstructionOp::lb || inst.op == InstructionOp::lbu ||
           (inst.op == InstructionOp::andi && inst.i.imm_zext32() <= 0x7FFFu) ||
           (inst.op == InstructionOp::funct && inst.r.funct == InstructionFunct::sra && inst.r.shamt >= 16);
  }
  return false;
}

void CodeGenerator::DoGTERegisterWrite(uint32_t index, const Value& value, bool is_signed_half)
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
      if (is_signed_half)
      {
        EmitStoreCPUStructField(State::GTERegisterOffset(index), value);
        return;
      }

      // sign-extend z component of vector registers
      Value temp = ConvertValueSize(value.ViewAsSize(RegSize_16), RegSize_32, true);
      EmitStoreCPUStructField(State::GTERegisterOffset(index), temp);
      return;
    }
    break;

    case 7:  // OTZ
    case 16: // SZ0
    case 17: // SZ1
    case 18: // SZ2
    case 19: // SZ3
    {
      // zero-extend unsigned values
      Value temp = ConvertValueSize(value.ViewAsSize(RegSize_16), RegSize_32, false);
      EmitStoreCPUStructField(State::GTERegisterOffset(index), temp);
      return;
    }
    break;

    case 15: // SXY3
    {
      // writing to SXYP pushes to the FIFO
      Value temp = m_register_cache.AllocateScratch(RegSize_32);

      // SXY0 <- SXY1
      EmitLoadCPUStructField(temp.host_reg, RegSize_32, State::GTERegisterOffset(13));
      EmitStoreCPUStructField(State::GTERegisterOffset(12), temp);

      // SXY1 <- SXY2
      EmitLoadCPUStructField(temp.host_reg, RegSize_32, State::GTERegisterOffset(14));
      EmitStoreCPUStructField(State::GTERegisterOffset(13), temp);

      // SXY2 <- SXYP
      EmitStoreCPUStructField(State::GTERegisterOffset(14), value);
      return;
    }
    break;

    case 28: // IRGB
    {
      const Value masked = AndValues(value, Value::FromConstantU32(UINT32_C(0x7FFF)));
      EmitStoreCPUStructField(State::GTERegisterOffset(28), masked);
      EmitStoreCPUStructField(
        State::GTERegisterOffset(9),
        ShlValues(AndValues(masked, Value::FromConstantU32(UINT32_C(0x1F))), Value::FromConstantU8(7)));
      EmitStoreCPUStructField(
        State::GTERegisterOffset(10),
        ShlValues(AndValues(ShrValues(masked, Value::FromConstantU8(5)), Value::FromConstantU32(UINT32_C(0x1F))),
                  Value::FromConstantU8(7)));
      EmitStoreCPUStructField(
        State::GTERegisterOffset(11),
        ShlValues(AndValues(ShrValues(masked, Value::FromConstantU8(10)), Value::FromConstantU32(UINT32_C(0x1F))),
                  Value::FromConstantU8(7)));
      return;
    }

    case 30: // LZCS
    {
      EmitStoreCPUStructField(State::GTERegisterOffset(30), value);
      if (value.IsConstant())
      {
        uint32_t v = static_cast<uint32_t>(value.constant_value);
        if (v & UINT32_C(0x80000000))
          v = ~v;
        const uint32_t lzcr = (v == 0u) ? 32u : CountLeadingZeros(v);
        EmitStoreCPUStructField(State::GTERegisterOffset(31), Value::FromConstantU32(lzcr));
      }
      else
      {
        Value lzcr = m_register_cache.AllocateScratch(RegSize_32);
        EmitCountLeadingSignBits(lzcr.host_reg, value.host_reg);
        EmitStoreCPUStructField(State::GTERegisterOffset(31), lzcr);
      }
      return;
    }

    case 63: // FLAG
    {
      if (value.IsConstant())
      {
        uint32_t bits = static_cast<uint32_t>(value.constant_value) & UINT32_C(0x7FFFF000);
        if ((bits & UINT32_C(0x7F87E000)) != 0)
          bits |= UINT32_C(0x80000000);
        EmitStoreCPUStructField(State::GTERegisterOffset(63), Value::FromConstantU32(bits));
      }
      else
      {
        Value masked = AndValues(value, Value::FromConstantU32(UINT32_C(0x7FFFF000)));
        LabelType no_error;
        EmitTest(masked.host_reg, Value::FromConstantU32(UINT32_C(0x7F87E000)));
        EmitConditionalBranch(Condition::Zero, false, &no_error);
        OrValueInPlace(masked, Value::FromConstantU32(UINT32_C(0x80000000)));
        EmitBindLabel(&no_error);
        EmitStoreCPUStructField(State::GTERegisterOffset(63), masked);
      }
      return;
    }

    case 29: // ORGB
    case 31: // LZCR
    {
      // read-only registers
      return;
    }

    default:
    {
      // written as-is, 2x16 or 1x32 bits
      EmitStoreCPUStructField(State::GTERegisterOffset(index), value);
      return;
    }
  }
}

void CodeGenerator::EmitCOP2EnabledCheck(const CodeBlockInstruction& cbi)
{
  if (m_cop2_enabled_checked)
    return;

  Value sr = m_register_cache.AllocateScratch(RegSize_32);
  EmitLoadCPUStructField(sr.host_reg, RegSize_32, offsetof(State, cop0_regs.sr.bits));
  EmitBranchIfBitToFarCode(sr.host_reg, 30, false, AddFarCodeLabel());
  EmitExceptionInFarCode(cbi, Exception::CpU);
  m_cop2_enabled_checked = true;
}

bool CodeGenerator::Compile_cop2(const CodeBlockInstruction& cbi)
{
  if (cbi.instruction.op == InstructionOp::lwc2 || cbi.instruction.op == InstructionOp::swc2)
  {
    // lwc2 needs the GTE only once the word has arrived, so the read overlaps with whatever the GTE is doing. Its own
    // cycle is added after the wait, as the wait is measured up to the start of an instruction.
    const bool is_load = (cbi.instruction.op == InstructionOp::lwc2);
    if (!is_load)
      StallUntilGTEComplete();
    InstructionPrologue(cbi, is_load ? 0 : 1);
    EmitCOP2EnabledCheck(cbi);

    const uint32_t reg = static_cast<uint32_t>(cbi.instruction.i.rt.GetValue());
    SpeculativeValue spec_address = SpeculativeReadReg(cbi.instruction.i.rs);
    if (spec_address)
      spec_address = *spec_address + cbi.instruction.i.imm_sext32();
    const Value address = EmitAddress(cbi, spec_address);

    if (is_load)
    {
      Value value = EmitLoadGuestMemory(cbi, address, spec_address, RegSize_32);
      StallUntilGTEComplete();
      m_delayed_cycles_add += 1;
      DoGTERegisterWrite(reg, value);

      EmitPGXPWriteGTE(cbi, &address, value);
    }
    else
    {
      Value value = DoGTERegisterRead(reg);
      EmitPGXPStoreWord(cbi, address, value);
      EmitStoreGuestMemory(cbi, address, spec_address, RegSize_32, value);

      if (spec_address)
        SpeculativeWriteMemory(*spec_address, std::nullopt);
    }

    InstructionEpilogue(cbi);
    return true;
  }

  if (cbi.instruction.cop.IsCommonInstruction())
  {
    switch (cbi.instruction.cop.CommonOp())
    {
      case CopCommonInstruction::mfcn:
      case CopCommonInstruction::cfcn:
      {
        const uint32_t reg = static_cast<uint32_t>(cbi.instruction.r.rd.GetValue()) +
                        ((cbi.instruction.cop.CommonOp() == CopCommonInstruction::cfcn) ? 32 : 0);

        StallUntilGTEComplete();
        InstructionPrologue(cbi, 1);
        EmitCOP2EnabledCheck(cbi);

        const Reg target = cbi.instruction.r.rt;
        const bool write_now = m_register_cache.IsPinned(target) && CanWriteLoadNow(target);
        if (write_now)
          m_load_result_reg = m_register_cache.GetPinnedHostRegister(target);
        Value value = DoGTERegisterRead(reg);

        // PGXP done first here before ownership is transferred.
        EmitPGXPLoad(cbi, Value::FromConstantU32(0), value);

        if (write_now)
          m_register_cache.WriteGuestRegister(target, std::move(value));
        else
          m_register_cache.WriteGuestRegisterDelayed(target, std::move(value));
        m_load_result_reg = HostReg_Invalid;
        SpeculativeWriteReg(cbi.instruction.r.rt, std::nullopt);

        InstructionEpilogue(cbi);
        return true;
      }

      case CopCommonInstruction::mtcn:
      case CopCommonInstruction::ctcn:
      {
        const uint32_t reg = static_cast<uint32_t>(cbi.instruction.r.rd.GetValue()) +
                        ((cbi.instruction.cop.CommonOp() == CopCommonInstruction::ctcn) ? 32 : 0);

        StallUntilGTEComplete();
        InstructionPrologue(cbi, 1);
        EmitCOP2EnabledCheck(cbi);

        Value value = m_register_cache.ReadGuestRegister(cbi.instruction.r.rt);
        DoGTERegisterWrite(reg, value, IsSignedHalf(cbi.instruction.r.rt));

        EmitPGXPWriteGTE(cbi, nullptr, value);

        InstructionEpilogue(cbi);
        return true;
      }

      default:
        return Compile_Fallback(cbi);
    }
  }
  else
  {
    TickCount func_ticks;
    GTE::InstructionImpl func = GTE::GetInstructionImpl(cbi.instruction.bits, &func_ticks);

    // forward everything to the GTE.
    StallUntilGTEComplete();
    InstructionPrologue(cbi, 1);
    EmitCOP2EnabledCheck(cbi);

    EmitGTECommand(GTE::Instruction{cbi.instruction.bits & GTE::Instruction::REQUIRED_BITS_MASK}, func);
    AddGTETicks(func_ticks);

    InstructionEpilogue(cbi);
    return true;
  }
}

void CodeGenerator::InitSpeculativeRegs()
{
  for (uint8_t i = 0; i < static_cast<uint8_t>(Reg::count); i++)
    m_speculative_constants.regs[i] = g_state.regs.r[i];

  m_speculative_constants.cop0_sr = g_state.cop0_regs.sr.bits;
}

void CodeGenerator::InvalidateSpeculativeValues()
{
  m_speculative_constants.regs.fill(std::nullopt);
  m_speculative_constants.memory.clear();
  m_speculative_constants.cop0_sr.reset();
}

CodeGenerator::SpeculativeValue CodeGenerator::SpeculativeReadReg(Reg reg)
{
  return m_speculative_constants.regs[static_cast<uint8_t>(reg)];
}

void CodeGenerator::SpeculativeWriteReg(Reg reg, SpeculativeValue value)
{
  m_speculative_constants.regs[static_cast<uint8_t>(reg)] = value;
}

CodeGenerator::SpeculativeValue CodeGenerator::SpeculativeReadMemory(VirtualMemoryAddress address)
{
  PhysicalMemoryAddress phys_addr = address & PHYSICAL_MEMORY_ADDRESS_MASK;

  auto it = m_speculative_constants.memory.find(address);
  if (it != m_speculative_constants.memory.end())
    return it->second;

  uint32_t value;
  if ((phys_addr & DCACHE_LOCATION_MASK) == DCACHE_LOCATION)
  {
    uint32_t scratchpad_offset = phys_addr & DCACHE_OFFSET_MASK;
    std::memcpy(&value, &CPU::g_state.dcache[scratchpad_offset], sizeof(value));
    return value;
  }

  if (Bus::IsRAMAddress(phys_addr))
  {
    uint32_t ram_offset = phys_addr & Bus::g_ram_mask;
    std::memcpy(&value, &Bus::g_ram[ram_offset], sizeof(value));
    return value;
  }

  return std::nullopt;
}

void CodeGenerator::SpeculativeWriteMemory(uint32_t address, SpeculativeValue value)
{
  PhysicalMemoryAddress phys_addr = address & PHYSICAL_MEMORY_ADDRESS_MASK;

  auto it = m_speculative_constants.memory.find(address);
  if (it != m_speculative_constants.memory.end())
  {
    it->second = value;
    return;
  }

  if ((phys_addr & DCACHE_LOCATION_MASK) == DCACHE_LOCATION || Bus::IsRAMAddress(phys_addr))
    m_speculative_constants.memory.emplace(address, value);
}

bool CodeGenerator::SpeculativeIsCacheIsolated()
{
  if (!m_speculative_constants.cop0_sr.has_value())
    return false;

  const Cop0Registers::SR sr{m_speculative_constants.cop0_sr.value()};
  return sr.Isc;
}

} // namespace CPU::Recompiler
