#include "core/cpu/cpu_types.h"

namespace CPU {
bool IsNopInstruction(const Instruction& instruction)
{
  // TODO: Handle other types of nop.
  return (instruction.bits == 0);
}

bool IsBranchInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::j:
    case InstructionOp::jal:
    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bgtz:
    case InstructionOp::blez:
    case InstructionOp::bne:
      return true;

    case InstructionOp::funct:
    {
      switch (instruction.r.funct)
      {
        case InstructionFunct::jr:
        case InstructionFunct::jalr:
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

bool IsDirectBranchInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::j:
    case InstructionOp::jal:
    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bgtz:
    case InstructionOp::blez:
    case InstructionOp::bne:
      return true;

    default:
      return false;
  }
}

VirtualMemoryAddress GetDirectBranchTarget(const Instruction& instruction, VirtualMemoryAddress instruction_pc)
{
  const VirtualMemoryAddress pc = instruction_pc + 4;

  switch (instruction.op)
  {
    case InstructionOp::j:
    case InstructionOp::jal:
      return (pc & UINT32_C(0xF0000000)) | (instruction.j.target << 2);

    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bgtz:
    case InstructionOp::blez:
    case InstructionOp::bne:
      return (pc + (instruction.i.imm_sext32() << 2));

    default:
      return pc;
  }
}

bool IsMemoryLoadInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::lb:
    case InstructionOp::lh:
    case InstructionOp::lw:
    case InstructionOp::lbu:
    case InstructionOp::lhu:
    case InstructionOp::lwl:
    case InstructionOp::lwr:
      return true;

    case InstructionOp::lwc2:
      return true;

    default:
      return false;
  }
}

bool IsMemoryStoreInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::sb:
    case InstructionOp::sh:
    case InstructionOp::sw:
    case InstructionOp::swl:
    case InstructionOp::swr:
      return true;

    case InstructionOp::swc2:
      return true;

    default:
      return false;
  }
}

bool InstructionHasLoadDelay(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::lb:
    case InstructionOp::lh:
    case InstructionOp::lw:
    case InstructionOp::lbu:
    case InstructionOp::lhu:
    case InstructionOp::lwl:
    case InstructionOp::lwr:
      return true;

    case InstructionOp::cop0:
    case InstructionOp::cop2:
    {
      if (instruction.cop.IsCommonInstruction())
      {
        const CopCommonInstruction common_op = instruction.cop.CommonOp();
        return (common_op == CopCommonInstruction::cfcn || common_op == CopCommonInstruction::mfcn);
      }

      return false;
    }

    default:
      return false;
  }
}

bool IsExitBlockInstruction(const Instruction& instruction)
{
  switch (instruction.op)
  {
    case InstructionOp::funct:
    {
      switch (instruction.r.funct)
      {
        case InstructionFunct::syscall:
        case InstructionFunct::break_:
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

bool CanInstructionUnmaskInterrupt(const Instruction& instruction)
{
  if (instruction.op != InstructionOp::cop0 || !instruction.cop.IsCommonInstruction() ||
      instruction.cop.CommonOp() != CopCommonInstruction::mtcn)
  {
    return false;
  }

  const Cop0Reg reg = static_cast<Cop0Reg>(instruction.r.rd.GetValue());
  return (reg == Cop0Reg::SR || reg == Cop0Reg::CAUSE);
}

bool CanInstructionTrap(const Instruction& instruction, bool in_user_mode)
{
  switch (instruction.op)
  {
    case InstructionOp::lui:
    case InstructionOp::andi:
    case InstructionOp::ori:
    case InstructionOp::xori:
    case InstructionOp::addiu:
    case InstructionOp::slti:
    case InstructionOp::sltiu:
      return false;

    case InstructionOp::cop0:
    case InstructionOp::cop2:
    case InstructionOp::lwc2:
    case InstructionOp::swc2:
      return in_user_mode;

      // swc0/lwc0/cop1/cop3 are essentially no-ops
    case InstructionOp::cop1:
    case InstructionOp::cop3:
    case InstructionOp::lwc0:
    case InstructionOp::lwc1:
    case InstructionOp::lwc3:
    case InstructionOp::swc0:
    case InstructionOp::swc1:
    case InstructionOp::swc3:
      return false;

    case InstructionOp::addi:
    case InstructionOp::lb:
    case InstructionOp::lh:
    case InstructionOp::lw:
    case InstructionOp::lbu:
    case InstructionOp::lhu:
    case InstructionOp::lwl:
    case InstructionOp::lwr:
    case InstructionOp::sb:
    case InstructionOp::sh:
    case InstructionOp::sw:
    case InstructionOp::swl:
    case InstructionOp::swr:
      return true;

      // These can fault on the branch address. Perhaps we should move this to the next instruction?
    case InstructionOp::j:
    case InstructionOp::jal:
    case InstructionOp::b:
    case InstructionOp::beq:
    case InstructionOp::bgtz:
    case InstructionOp::blez:
    case InstructionOp::bne:
      return false;

    case InstructionOp::funct:
    {
      switch (instruction.r.funct)
      {
        case InstructionFunct::sll:
        case InstructionFunct::srl:
        case InstructionFunct::sra:
        case InstructionFunct::sllv:
        case InstructionFunct::srlv:
        case InstructionFunct::srav:
        case InstructionFunct::and_:
        case InstructionFunct::or_:
        case InstructionFunct::xor_:
        case InstructionFunct::nor:
        case InstructionFunct::addu:
        case InstructionFunct::subu:
        case InstructionFunct::slt:
        case InstructionFunct::sltu:
        case InstructionFunct::mfhi:
        case InstructionFunct::mthi:
        case InstructionFunct::mflo:
        case InstructionFunct::mtlo:
        case InstructionFunct::mult:
        case InstructionFunct::multu:
        case InstructionFunct::div:
        case InstructionFunct::divu:
          return false;

        case InstructionFunct::jr:
        case InstructionFunct::jalr:
          return true;

        case InstructionFunct::add:
        case InstructionFunct::sub:
        case InstructionFunct::syscall:
        case InstructionFunct::break_:
        default:
          return true;
      }
    }

    default:
      return true;
  }
}

bool GetInstructionRegisters(const Instruction& instruction, uint32_t* reads, uint32_t* writes)
{
  const auto bit = [](Reg reg) { return (UINT32_C(1) << static_cast<uint32_t>(reg)) & ~UINT32_C(1); };
  const uint32_t rs = bit(instruction.r.rs), rt = bit(instruction.r.rt), rd = bit(instruction.r.rd);
  *reads = 0;
  *writes = 0;

  switch (instruction.op)
  {
    case InstructionOp::funct:
    {
      switch (instruction.r.funct)
      {
        case InstructionFunct::sll:
        case InstructionFunct::srl:
        case InstructionFunct::sra:
          *reads = rt;
          *writes = rd;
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
        case InstructionFunct::nor:
        case InstructionFunct::slt:
        case InstructionFunct::sltu:
          *reads = rs | rt;
          *writes = rd;
          return true;

        case InstructionFunct::mult:
        case InstructionFunct::multu:
        case InstructionFunct::div:
        case InstructionFunct::divu:
          *reads = rs | rt;
          return true;

        case InstructionFunct::mfhi:
        case InstructionFunct::mflo:
          *writes = rd;
          return true;

        case InstructionFunct::mthi:
        case InstructionFunct::mtlo:
        case InstructionFunct::jr:
          *reads = rs;
          return true;

        case InstructionFunct::jalr:
          *reads = rs;
          *writes = rd;
          return true;

        default:
          return false;
      }
    }

    case InstructionOp::lui:
      *writes = rt;
      return true;

    case InstructionOp::addi:
    case InstructionOp::addiu:
    case InstructionOp::slti:
    case InstructionOp::sltiu:
    case InstructionOp::andi:
    case InstructionOp::ori:
    case InstructionOp::xori:
    case InstructionOp::lb:
    case InstructionOp::lh:
    case InstructionOp::lw:
    case InstructionOp::lbu:
    case InstructionOp::lhu:
      *reads = rs;
      *writes = rt;
      return true;

    case InstructionOp::lwl:
    case InstructionOp::lwr:
      *reads = rs | rt;
      *writes = rt;
      return true;

    case InstructionOp::sb:
    case InstructionOp::sh:
    case InstructionOp::sw:
    case InstructionOp::swl:
    case InstructionOp::swr:
    case InstructionOp::beq:
    case InstructionOp::bne:
      *reads = rs | rt;
      return true;

    case InstructionOp::lwc2:
    case InstructionOp::swc2:
    case InstructionOp::blez:
    case InstructionOp::bgtz:
      *reads = rs;
      return true;

    case InstructionOp::b:
      *reads = rs;
      if ((static_cast<uint32_t>(instruction.i.rt.GetValue()) & 0x1Eu) == 0x10u)
        *writes = bit(Reg::ra);
      return true;

    case InstructionOp::j:
      return true;

    case InstructionOp::jal:
      *writes = bit(Reg::ra);
      return true;

    case InstructionOp::cop0:
    case InstructionOp::cop2:
    {
      if (!instruction.cop.IsCommonInstruction())
        return true;

      switch (instruction.cop.CommonOp())
      {
        case CopCommonInstruction::mfcn:
        case CopCommonInstruction::cfcn:
          *writes = rt;
          return true;

        case CopCommonInstruction::mtcn:
        case CopCommonInstruction::ctcn:
          *reads = rt;
          return true;

        default:
          return false;
      }
    }

    default:
      return false;
  }
}

} // namespace CPU
