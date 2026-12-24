/***************************************************************************
 *   Original copyright notice from PGXP code from Beetle PSX.             *
 *   Copyright (C) 2016 by iCatButler                                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.           *
 ***************************************************************************/

#pragma once
#include "core/types.h"

class StateWrapper;

namespace PGXP {

// gpu_restarts: the GPU starts over as well, so no word in its queue can still hold the handle of an old vertex.
void Initialize(bool gpu_restarts);
void Reset();
void Shutdown();

/// Serializes the tracked precision state so loading a save state does not
/// throw away the vertex data the game has already computed.
bool DoState(StateWrapper& sw);

/// Compact precision snapshots for same-process runahead states.
bool DoMemoryState(StateWrapper& sw);
void OnStateWithoutPGXPLoaded();

// GPU FIFO words retain their precision independently of later RAM writes.
inline constexpr uint32_t GPU_VERTEX_SNAPSHOT_COUNT = 4096;
inline constexpr uint32_t INVALID_GPU_VERTEX_TOKEN = 0xffffffffu;
uint32_t CaptureGPUVertex(uint32_t address, uint32_t value);
// Words of the RAM on their way to the GPU: each goes into out with its token in the upper half.
void CaptureGPUVertices(uint64_t* out, const uint32_t* words, uint32_t address, uint32_t increment, uint32_t count);
uint32_t ConsumeGPUWrite(uint32_t value);
void DiscardGPUWrite();

// -- GTE functions
// Transforms
void GTE_PushSXYZ2f(float x, float y, float z, uint32_t v);
// Arithmetic results replace old register geometry even when raw bits match.
void GTE_SetDataRegister(uint32_t index, uint32_t value);
void GTE_PushDataFIFO(uint32_t first, uint32_t count, uint32_t value);
// After a projection of that many vertices: the distances have moved on, and the results are integers.
void GTE_FinishProjection(uint32_t vertices);
int GTE_NCLIP_valid(uint32_t sxy0, uint32_t sxy1, uint32_t sxy2);
double GTE_NCLIP();

// Data transfer tracking
void CPU_MTC2(uint32_t instr, uint32_t rdVal, uint32_t rtVal); // copy GPR reg to GTE data reg (MTC2)
void CPU_CTC2(uint32_t instr, uint32_t rdVal, uint32_t rtVal); // copy GPR reg to GTE ctrl reg (CTC2)
// Memory Access
void CPU_LWC2(uint32_t instr, uint32_t rtVal, uint32_t addr); // copy memory to GTE reg
void CPU_SWC2(uint32_t instr, uint32_t rtVal, uint32_t addr); // copy GTE reg to memory

bool GetPreciseVertex(uint32_t addr, uint32_t value, int x, int y, int xOffs, int yOffs, float* out_x, float* out_y,
                      float* out_w);

// -- CPU functions
// Stage a successful CPU load without replacing the value visible in its slot.
void CPU_LoadDelay(uint32_t instr, uint32_t value, uint32_t addr);
void CPU_LoadDelayAndUpdate(uint32_t instr, uint32_t value, uint32_t addr);
void CPU_UpdateLoadDelay();
void CPU_CommitLoadDelay();
void CPU_FlushLoadDelay();
void CPU_CancelLoadDelay(uint32_t reg);
// A load whose value nothing reads or writes in the next instruction, so it can have it at once.
void CPU_LoadNow(uint32_t instr, uint32_t value, uint32_t addr);
// Finishes the load before one of the given register, which replaces a pending value of the same one.
void CPU_FinishLoadDelay(uint32_t replaced_reg);
uint32_t* CPU_GetLoadDelayRegister();
// Layout for generated code: the pending value follows its register number and is copied whole to the register. All that
// the functions below return is in one page, with the pending load.
inline constexpr uint32_t LOAD_DELAY_VALUE_OFFSET = 4;
inline constexpr uint32_t REGISTER_SIZE = 20;
inline constexpr uint32_t FLAGS_OFFSET = 12;
inline constexpr uint32_t VALUE_OFFSET = 16;
inline constexpr uint32_t INTEGER_FLAG = 2; // all that an exact integer without a depth has set
void* CPU_GetRegister(uint32_t reg);
void* GTE_GetDataRegister(uint32_t reg);
void* GTE_GetControlRegister(uint32_t reg);
// Where the address of the values of the memory is. Those of the RAM come first, one for every word.
void* GetMemoryPointer();
void CPU_SB(uint32_t instr, uint8_t rtVal, uint32_t addr);
void CPU_SH(uint32_t instr, uint16_t rtVal, uint32_t addr);
void CPU_SW(uint32_t instr, uint32_t rtVal, uint32_t addr);
void CPU_MOVE(uint32_t rd_and_rs, uint32_t rsVal);
// Memory mode follows exact copies and invalidates other integer results.
void CPU_MemoryALU(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_InvalidateRegister(uint32_t reg);
// The fixed precision array also permits generated flag stores without a call.
uint32_t* CPU_GetRegisterFlags(uint32_t reg);

// Arithmetic with immediate value
void CPU_ADDI(uint32_t instr, uint32_t rsVal);
void CPU_ANDI(uint32_t instr, uint32_t rsVal);
void CPU_ORI(uint32_t instr, uint32_t rsVal);
void CPU_XORI(uint32_t instr, uint32_t rsVal);
void CPU_SLTI(uint32_t instr, uint32_t rsVal);
void CPU_SLTIU(uint32_t instr, uint32_t rsVal);

// Load Upper
void CPU_LUI(uint32_t instr);

// Register Arithmetic
void CPU_ADD(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_SUB(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_AND_(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_OR_(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_XOR_(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_NOR(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_SLT(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_SLTU(uint32_t instr, uint32_t rsVal, uint32_t rtVal);

// Register mult/div
void CPU_MULT(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_MULTU(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_DIV(uint32_t instr, uint32_t rsVal, uint32_t rtVal);
void CPU_DIVU(uint32_t instr, uint32_t rsVal, uint32_t rtVal);

// Shift operations (sa)
void CPU_SLL(uint32_t instr, uint32_t rtVal);
void CPU_SRL(uint32_t instr, uint32_t rtVal);
void CPU_SRA(uint32_t instr, uint32_t rtVal);

// Shift operations variable
void CPU_SLLV(uint32_t instr, uint32_t rtVal, uint32_t rsVal);
void CPU_SRLV(uint32_t instr, uint32_t rtVal, uint32_t rsVal);
void CPU_SRAV(uint32_t instr, uint32_t rtVal, uint32_t rsVal);

// Move registers
void CPU_MFHI(uint32_t instr, uint32_t hiVal);
void CPU_MTHI(uint32_t instr, uint32_t rsVal);
void CPU_MFLO(uint32_t instr, uint32_t loVal);
void CPU_MTLO(uint32_t instr, uint32_t rsVal);

// CP0 Data transfer tracking
void CPU_MTC0(uint32_t instr, uint32_t rdVal, uint32_t rtVal);

} // namespace PGXP
