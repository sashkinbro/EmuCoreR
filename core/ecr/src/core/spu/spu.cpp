#include "core/spu/spu.h"
#include "common/io/state_wrapper.h"
#include "common/util/log.h"
#include "core/cdrom/cdrom.h"
#include "core/cpu/cpu_core.h"
#include "core/system/dma.h"
#include "core/system/host_interface.h"
#include "core/system/interrupt_controller.h"
#include "core/system/system.h"
#include "libecr/libecr_audio_stream.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <tuple>
#include <arm_neon.h>
#define SPU_TriggerRAMIRQ() \
  m_SPUSTAT.irq9_flag = true; \
  g_interrupt_controller.InterruptRequest(InterruptController::IRQ::SPU)

Log_SetChannel(SPU);

SPU g_spu;

SPU::SPU() = default;

SPU::~SPU()
{
  StopThread();
}

void SPU::Initialize()
{
  // (X * D) / N / 768 -> (X * D) / (N * 768)
  m_cpu_ticks_per_spu_tick = System::ScaleTicksToOverclock(SYSCLK_TICKS_PER_SPU_TICK);
  m_cpu_tick_divider = static_cast<TickCount>(g_settings.cpu_overclock_numerator * SYSCLK_TICKS_PER_SPU_TICK);
  m_ticks_to_mix_ahead = static_cast<TickCount>(FRAMES_TO_MIX_AHEAD) * m_cpu_ticks_per_spu_tick;
  m_tick_event = TimingEvents::CreateTimingEvent(
    "SPU Sample", m_cpu_ticks_per_spu_tick, m_cpu_ticks_per_spu_tick,
    [](void* param, TickCount ticks, TickCount ticks_late) {
      SPU* const spu = static_cast<SPU*>(param);
      spu->Execute(ticks);
      if (spu->IsRAMIRQTimed())
        spu->ScheduleRAMIRQ();
    },
    this, false);
  m_transfer_event = TimingEvents::CreateTimingEvent(
    "SPU Transfer", TRANSFER_TICKS_PER_HALFWORD, TRANSFER_TICKS_PER_HALFWORD,
    [](void* param, TickCount ticks, TickCount ticks_late) { static_cast<SPU*>(param)->ExecuteTransfer(ticks); }, this,
    false);
  m_audio_stream = g_host_interface->GetAudioStream();

  Reset();
  if (g_settings.spu_thread)
    StartThread();
}

void SPU::CPUClockChanged()
{
  FinishWork();
  // (X * D) / N / 768 -> (X * D) / (N * 768)
  m_cpu_ticks_per_spu_tick = System::ScaleTicksToOverclock(SYSCLK_TICKS_PER_SPU_TICK);
  m_cpu_tick_divider = static_cast<TickCount>(g_settings.cpu_overclock_numerator * SYSCLK_TICKS_PER_SPU_TICK);
  m_ticks_to_mix_ahead = static_cast<TickCount>(FRAMES_TO_MIX_AHEAD) * m_cpu_ticks_per_spu_tick;
  m_ticks_carry = 0;
  UpdateEventInterval();
}

void SPU::Shutdown()
{
  StopThread();
  m_tick_event.reset();
  m_transfer_event.reset();
  m_audio_stream = nullptr;
}

void SPU::Reset()
{
  FinishWork();
  m_ticks_carry = 0;
  m_mix_ahead_frames = 0;

  m_SPUCNT.bits = 0;
  m_SPUSTAT.bits = 0;
  m_transfer_control.bits = 0;
  m_transfer_address = 0;
  m_transfer_address_reg = 0;
  m_irq_address = 0;
  m_irq_frames = 0;
  m_irq_pages.fill(0);
  m_capture_buffer_position = 0;
  m_capture_frames = 0;
  m_main_volume_left_reg.bits = 0;
  m_main_volume_right_reg.bits = 0;
  m_main_volume_left = {};
  m_main_volume_right = {};
  m_cd_audio_volume_left = 0;
  m_cd_audio_volume_right = 0;
  m_external_volume_left = 0;
  m_external_volume_right = 0;
  m_key_on_register = 0;
  m_key_off_register = 0;
  m_endx_register = 0;
  m_pitch_modulation_enable_register = 0;

  m_noise_mode_register = 0;
  m_noise_phase = 0;
  m_noise_level = 1;

  m_reverb_on_register = 0;
  m_reverb_registers = {};
  m_reverb_registers.mBASE = 0;
  m_reverb_base_address = m_reverb_current_address = static_cast<uint32_t>(m_reverb_registers.mBASE) << 2;
  m_reverb_places.known = false;
  m_reverb_downsample_buffer = {};
  m_reverb_upsample_buffer = {};
  m_reverb_resample_buffer_position = 0;

  for (uint32_t i = 0; i < NUM_VOICES; i++)
  {
    Voice& v = m_voices[i];
    v.current_address = 0;
    std::fill_n(v.regs.index, NUM_VOICE_REGISTERS, uint16_t(0));
    v.counter.bits = 0;
    v.current_block_flags.bits = 0;
    v.is_first_block = 0;
    v.current_block_samples.fill(int16_t(0));
    v.adpcm_last_samples.fill(int32_t(0));
    v.last_volume = 0;
    v.left_volume = {};
    v.right_volume = {};
    v.adsr_envelope = {};
    v.adsr_envelope.Reset(0, false, false, 0);
    v.adsr_phase = ADSRPhase::Off;
    v.adsr_target = 0;
    v.has_samples = false;
    v.ignore_loop_address = false;
  }

  m_transfer_fifo.Clear();
  m_transfer_event->Deactivate();
  m_ram.fill(0);
  UpdateEventInterval();
}

bool SPU::DoState(StateWrapper& sw)
{
  FinishWork();
  sw.Do(&m_ticks_carry);
  sw.Do(&m_SPUCNT.bits);
  sw.Do(&m_SPUSTAT.bits);
  sw.Do(&m_transfer_control.bits);
  sw.Do(&m_transfer_address);
  sw.Do(&m_transfer_address_reg);
  sw.Do(&m_irq_address);
  sw.Do(&m_capture_buffer_position);
  sw.Do(&m_main_volume_left_reg.bits);
  sw.Do(&m_main_volume_right_reg.bits);
  sw.DoPOD(&m_main_volume_left);
  sw.DoPOD(&m_main_volume_right);
  sw.Do(&m_cd_audio_volume_left);
  sw.Do(&m_cd_audio_volume_right);
  sw.Do(&m_external_volume_left);
  sw.Do(&m_external_volume_right);
  sw.Do(&m_key_on_register);
  sw.Do(&m_key_off_register);
  sw.Do(&m_endx_register);
  sw.Do(&m_pitch_modulation_enable_register);
  sw.Do(&m_noise_mode_register);
  sw.Do(&m_noise_phase);
  sw.Do(&m_noise_level);
  sw.Do(&m_reverb_on_register);
  sw.Do(&m_reverb_base_address);
  sw.Do(&m_reverb_current_address);
  sw.Do(&m_reverb_registers.vLOUT);
  sw.Do(&m_reverb_registers.vROUT);
  sw.Do(&m_reverb_registers.mBASE);
  sw.DoArray(m_reverb_registers.rev, NUM_REVERB_REGS);
  m_reverb_places.known = false;
  for (uint32_t i = 0; i < 2; i++)
    sw.DoArray(m_reverb_downsample_buffer.data(), m_reverb_downsample_buffer.size());
  for (uint32_t i = 0; i < 2; i++)
    sw.DoArray(m_reverb_upsample_buffer.data(), m_reverb_upsample_buffer.size());
  sw.Do(&m_reverb_resample_buffer_position);
  for (uint32_t i = 0; i < NUM_VOICES; i++)
  {
    Voice& v = m_voices[i];
    sw.Do(&v.current_address);
    sw.DoArray(v.regs.index, NUM_VOICE_REGISTERS);
    sw.Do(&v.counter.bits);
    sw.Do(&v.current_block_flags.bits);
    sw.DoEx(&v.is_first_block, 47, false);
    sw.DoArray(&v.current_block_samples[NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK], NUM_SAMPLES_PER_ADPCM_BLOCK);
    sw.DoArray(&v.current_block_samples[0], NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK);
    sw.Do(&v.adpcm_last_samples);
    sw.Do(&v.last_volume);
    sw.DoPOD(&v.left_volume);
    sw.DoPOD(&v.right_volume);
    sw.DoPOD(&v.adsr_envelope);
    sw.Do(&v.adsr_phase);
    sw.Do(&v.adsr_target);
    sw.Do(&v.has_samples);
    sw.Do(&v.ignore_loop_address);
  }

  sw.Do(&m_transfer_fifo);
  sw.DoBytes(m_ram.data(), RAM_SIZE);

  std::array<uint64_t, RAM_SIZE / IRQ_PAGE_SIZE / 64> any_page;
  any_page.fill(~uint64_t(0));
  sw.DoEx(&m_irq_frames, 61, uint32_t(0));
  sw.DoEx(&m_irq_pages, 61, any_page);

  if (sw.IsReading())
  {
    // Older versions counted both of these in another way, and had longer times between the steps.
    m_noise_phase %= 0x20000;
    const auto limit_counter = [](VolumeEnvelope& envelope) {
      envelope.counter = std::max(envelope.counter, 0);
      if (envelope.rate != VolumeEnvelope::RATE_NEVER)
        envelope.counter = std::min(envelope.counter, 0x8000);
    };
    limit_counter(m_main_volume_left.envelope);
    limit_counter(m_main_volume_right.envelope);
    for (Voice& v : m_voices)
    {
      limit_counter(v.left_volume.envelope);
      limit_counter(v.right_volume.envelope);
      limit_counter(v.adsr_envelope);
    }

    /* A carry under a different overclock is kept modulo the current divider. */
    if (m_ticks_carry < 0)
      return false;
    m_ticks_carry %= std::max<TickCount>(m_cpu_tick_divider, SYSCLK_TICKS_PER_SPU_TICK);

    if (m_transfer_address >= RAM_SIZE || (m_transfer_address & 1u) != 0 ||
        m_reverb_base_address >= RAM_SIZE / 2 || m_reverb_current_address >= RAM_SIZE / 2 ||
        static_cast<uint32_t>(m_reverb_resample_buffer_position) > 0x3F || !m_main_volume_left.IsValid() ||
        !m_main_volume_right.IsValid())
    {
      return false;
    }
    for (const Voice& v : m_voices)
    {
      if (v.counter.sample_index >= NUM_SAMPLES_PER_ADPCM_BLOCK || !v.left_volume.IsValid() ||
          !v.right_volume.IsValid() || !v.adsr_envelope.IsValid())
      {
        return false;
      }
    }

    m_capture_frames = m_capture_buffer_position / sizeof(int16_t);

    // The time of the tick event is loaded with the other events.
    if (m_irq_frames > g_host_interface->GetAudioStream()->GetBufferSize())
      m_irq_frames = 0;
    ScheduleTransferEvent(); // no frames before the times of the events are loaded
  }

  return !sw.HasError();
}

uint16_t SPU::ReadRegister(uint32_t offset)
{
  // These are never left to the other thread.
  switch (offset)
  {
    case 0x1F801DA4 - SPU_BASE:
      return m_irq_address;

    case 0x1F801DA6 - SPU_BASE:
      return m_transfer_address_reg;

    case 0x1F801DA8 - SPU_BASE:
      return UINT16_C(0xFFFF);

    case 0x1F801DAA - SPU_BASE:
      return m_SPUCNT.bits;

    case 0x1F801DAC - SPU_BASE:
      return m_transfer_control.bits;

    case 0x1F801DAE - SPU_BASE:
      GeneratePendingSamples();
      return m_SPUSTAT.bits;

    default:
      break;
  }

  FinishWork();
  switch (offset)
  {
    case 0x1F801D80 - SPU_BASE:
      return m_main_volume_left_reg.bits;

    case 0x1F801D82 - SPU_BASE:
      return m_main_volume_right_reg.bits;

    case 0x1F801D84 - SPU_BASE:
      return m_reverb_registers.vLOUT;

    case 0x1F801D86 - SPU_BASE:
      return m_reverb_registers.vROUT;

    // The frames clear these.
    case 0x1F801D88 - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_key_on_register);

    case 0x1F801D8A - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_key_on_register >> 16);

    case 0x1F801D8C - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_key_off_register);

    case 0x1F801D8E - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_key_off_register >> 16);

    case 0x1F801D90 - SPU_BASE:
      return static_cast<uint16_t>(m_pitch_modulation_enable_register);

    case 0x1F801D92 - SPU_BASE:
      return static_cast<uint16_t>(m_pitch_modulation_enable_register >> 16);

    case 0x1F801D94 - SPU_BASE:
      return static_cast<uint16_t>(m_noise_mode_register);

    case 0x1F801D96 - SPU_BASE:
      return static_cast<uint16_t>(m_noise_mode_register >> 16);

    case 0x1F801D98 - SPU_BASE:
      return static_cast<uint16_t>(m_reverb_on_register);

    case 0x1F801D9A - SPU_BASE:
      return static_cast<uint16_t>(m_reverb_on_register >> 16);

    case 0x1F801D9C - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_endx_register);

    case 0x1F801D9E - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return static_cast<uint16_t>(m_endx_register >> 16);

    case 0x1F801DA2 - SPU_BASE:
      return m_reverb_registers.mBASE;

    case 0x1F801DB0 - SPU_BASE:
      return m_cd_audio_volume_left;

    case 0x1F801DB2 - SPU_BASE:
      return m_cd_audio_volume_right;

    case 0x1F801DB4 - SPU_BASE:
      return m_external_volume_left;

    case 0x1F801DB6 - SPU_BASE:
      return m_external_volume_right;

    case 0x1F801DB8 - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return m_main_volume_left.current_level;

    case 0x1F801DBA - SPU_BASE:
      GeneratePendingSamples();
      FinishWork();
      return m_main_volume_right.current_level;

    default:
    {
      if (offset < (0x1F801D80 - SPU_BASE))
        return ReadVoiceRegister(offset);

      if (offset >= (0x1F801DC0 - SPU_BASE) && offset < (0x1F801E00 - SPU_BASE))
        return m_reverb_registers.rev[(offset - (0x1F801DC0 - SPU_BASE)) / 2];

      if (offset >= (0x1F801E00 - SPU_BASE) && offset < (0x1F801E60 - SPU_BASE))
      {
        const uint32_t voice_index = (offset - (0x1F801E00 - SPU_BASE)) / 4;
        GeneratePendingSamples();
        FinishWork();
        if (offset & 0x02)
          return m_voices[voice_index].right_volume.current_level;
        return m_voices[voice_index].left_volume.current_level;
      }

      return UINT16_C(0xFFFF);
    }
  }
}

bool SPU::IsFrameRegister(uint32_t offset)
{
  return offset < (0x1F801D9C - SPU_BASE) || offset == (0x1F801DA2 - SPU_BASE) || offset == (0x1F801DB0 - SPU_BASE) ||
         offset == (0x1F801DB2 - SPU_BASE) ||
         (offset >= (0x1F801DC0 - SPU_BASE) && offset < (0x1F801E00 - SPU_BASE));
}

void SPU::WriteRegister(uint32_t offset, uint16_t value)
{
  if (IsFrameRegister(offset))
  {
    GeneratePendingSamples();
    if (IsBusy())
      GiveWork({Work::Type::Register, static_cast<uint16_t>(offset), value});
    else
      WriteFrameRegister(offset, value);
    return;
  }

  switch (offset)
  {
    case 0x1F801DA4 - SPU_BASE:
    {
      GeneratePendingSamples();
      FinishWork();
      m_irq_address = value;

      if (IsRAMIRQTriggerable())
      {
        if (CheckRAMIRQ(m_transfer_address))
        {
          SPU_TriggerRAMIRQ();
        }
        else
          CheckForLateRAMIRQs();
      }

      InvalidateRAMIRQPrediction();
      return;
    }

    case 0x1F801DA6 - SPU_BASE:
    {
      m_transfer_event->InvokeEarly();
      m_transfer_address_reg = value;
      m_transfer_address = static_cast<uint32_t>(value) * 8;
      if (IsRAMIRQTriggerable() && CheckRAMIRQ(m_transfer_address))
      {
        SPU_TriggerRAMIRQ();
      }
      return;
    }

    case 0x1F801DA8 - SPU_BASE:
    {
      ManualTransferWrite(value);
      return;
    }

    case 0x1F801DAA - SPU_BASE:
    {
      GeneratePendingSamples();
      FinishWork();

      const SPUCNT new_value{value};
      if (new_value.ram_transfer_mode != m_SPUCNT.ram_transfer_mode &&
          new_value.ram_transfer_mode == RAMTransferMode::Stopped)
      {
        // clear the fifo here?
        if (!m_transfer_fifo.IsEmpty())
        {
          if (m_SPUCNT.ram_transfer_mode == RAMTransferMode::DMAWrite)
          {
            // I would guess on the console it would gradually write the FIFO out. Hopefully nothing relies on this
            // level of timing granularity if we force it all out here.
            TickCount ticks = std::numeric_limits<TickCount>::max();
            while (!m_transfer_fifo.IsEmpty())
              ExecuteFIFOWriteToRAM(ticks);
          }
          else
            m_transfer_fifo.Clear();
        }
      }

      if (!new_value.enable && m_SPUCNT.enable)
      {
        // Mute all voices.
        // Interestingly, hardware tests found this seems to happen immediately, not on the next 44100hz cycle.
        for (uint32_t i = 0; i < NUM_VOICES; i++)
          m_voices[i].ForceOff();
      }

      m_SPUCNT.bits = new_value.bits;
      m_SPUSTAT.mode = m_SPUCNT.mode.GetValue();

      if (!m_SPUCNT.irq9_enable)
        m_SPUSTAT.irq9_flag = false;
      else if (IsRAMIRQTriggerable())
      {
        // Only a transfer (DMA/manual) sitting exactly on the IRQ address fires
        // immediately on irq9 enable. We must NOT additionally synthesize a voice
        // RAM-IRQ here via CheckForLateRAMIRQs(): a voice parked on the IRQ address
        // (e.g. a looping streaming voice on a dummy loop block) already fires the
        // IRQ from its own block read on access, and re-firing it on every irq9
        // enable double-counts, desyncing games that toggle irq9 to poll a
        // streaming buffer. This hangs Shockwave Assault's in-game FMVs (#40):
        // the spurious extra IRQ throws off the game's double-buffer bookkeeping
        // so it stops refilling and spins forever waiting on an IRQ that already
        // (wrongly) fired. The voice's own read still raises the IRQ correctly.
        if (CheckRAMIRQ(m_transfer_address))
        {
          SPU_TriggerRAMIRQ();
        }
      }

      UpdateEventInterval();
      UpdateDMARequest();
      UpdateTransferEvent();
      return;
    }

    case 0x1F801DAC - SPU_BASE:
    {
      m_transfer_control.bits = value;
      return;
    }

    case 0x1F801DB4 - SPU_BASE:
    {
      // External volumes aren't used, so don't bother syncing.
      m_external_volume_left = value;
    }
    break;

    case 0x1F801DB6 - SPU_BASE:
    {
      // External volumes aren't used, so don't bother syncing.
      m_external_volume_right = value;
    }
    break;

      // read-only registers
    case 0x1F801DAE - SPU_BASE:
    {
      return;
    }

    default:
      return;
  }
}

void SPU::WriteFrameRegister(uint32_t offset, uint16_t value)
{
  switch (offset)
  {
    case 0x1F801D80 - SPU_BASE:
    {
      m_main_volume_left_reg.bits = value;
      m_main_volume_left.Reset(m_main_volume_left_reg);
      return;
    }

    case 0x1F801D82 - SPU_BASE:
    {
      m_main_volume_right_reg.bits = value;
      m_main_volume_right.Reset(m_main_volume_right_reg);
      return;
    }

    case 0x1F801D84 - SPU_BASE:
    {
      m_reverb_registers.vLOUT = value;
      return;
    }

    case 0x1F801D86 - SPU_BASE:
    {
      m_reverb_registers.vROUT = value;
      return;
    }

    case 0x1F801D88 - SPU_BASE:
    {
      m_key_on_register = (m_key_on_register & 0xFFFF0000) | static_cast<uint32_t>(value);
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x1F801D8A - SPU_BASE:
    {
      m_key_on_register = (m_key_on_register & 0x0000FFFF) | (static_cast<uint32_t>(value) << 16);
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x1F801D8C - SPU_BASE:
    {
      m_key_off_register = (m_key_off_register & 0xFFFF0000) | static_cast<uint32_t>(value);
    }
    break;

    case 0x1F801D8E - SPU_BASE:
    {
      m_key_off_register = (m_key_off_register & 0x0000FFFF) | (static_cast<uint32_t>(value) << 16);
    }
    break;

    case 0x1F801D90 - SPU_BASE:
    {
      m_pitch_modulation_enable_register = (m_pitch_modulation_enable_register & 0xFFFF0000) | static_cast<uint32_t>(value);
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x1F801D92 - SPU_BASE:
    {
      m_pitch_modulation_enable_register =
        (m_pitch_modulation_enable_register & 0x0000FFFF) | (static_cast<uint32_t>(value) << 16);
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x1F801D94 - SPU_BASE:
    {
      m_noise_mode_register = (m_noise_mode_register & 0xFFFF0000) | static_cast<uint32_t>(value);
    }
    break;

    case 0x1F801D96 - SPU_BASE:
    {
      m_noise_mode_register = (m_noise_mode_register & 0x0000FFFF) | (static_cast<uint32_t>(value) << 16);
    }
    break;

    case 0x1F801D98 - SPU_BASE:
    {
      m_reverb_on_register = (m_reverb_on_register & 0xFFFF0000) | static_cast<uint32_t>(value);
    }
    break;

    case 0x1F801D9A - SPU_BASE:
    {
      m_reverb_on_register = (m_reverb_on_register & 0x0000FFFF) | (static_cast<uint32_t>(value) << 16);
    }
    break;

    case 0x1F801DA2 - SPU_BASE:
    {
      m_reverb_registers.mBASE = value;
      m_reverb_base_address = static_cast<uint32_t>(value << 2) & 0x3FFFFu;
      m_reverb_current_address = m_reverb_base_address;
      m_reverb_places.known = false;
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x1F801DB0 - SPU_BASE:
    {
      m_cd_audio_volume_left = value;
    }
    break;

    case 0x1F801DB2 - SPU_BASE:
    {
      m_cd_audio_volume_right = value;
    }
    break;

    default:
    {
      if (offset < (0x1F801D80 - SPU_BASE))
      {
        WriteVoiceRegister(offset, value);
        return;
      }

      m_reverb_registers.rev[(offset - (0x1F801DC0 - SPU_BASE)) / 2] = value;
      m_reverb_places.known = false;
      return;
    }
  }
}

uint16_t SPU::ReadVoiceRegister(uint32_t offset)
{
  const uint32_t reg_index = (offset % 0x10) / 2; //(offset & 0x0F) / 2;
  const uint32_t voice_index = (offset / 0x10);   //((offset >> 4) & 0x1F);

  // ADSR volume needs to be updated when reading. A voice might be off as well, but key on is pending.
  const Voice& voice = m_voices[voice_index];
  // The interrupt keeps all of them going.
  if (reg_index >= 6 && (voice.IsOn() || IsRAMIRQTimed() || m_key_on_register & (1u << voice_index)))
  {
    GeneratePendingSamples();
    FinishWork();
  }

  return voice.regs.index[reg_index];
}

void SPU::WriteVoiceRegister(uint32_t offset, uint16_t value)
{
  // per-voice registers
  const uint32_t reg_index = (offset % 0x10);
  const uint32_t voice_index = (offset / 0x10);

  Voice& voice = m_voices[voice_index];
  switch (reg_index)
  {
    case 0x00: // volume left
    {
      voice.regs.volume_left.bits = value;
      voice.left_volume.Reset(voice.regs.volume_left);
    }
    break;

    case 0x02: // volume right
    {
      voice.regs.volume_right.bits = value;
      voice.right_volume.Reset(voice.regs.volume_right);
    }
    break;

    case 0x04: // sample rate
    {
      voice.regs.adpcm_sample_rate = value;
      InvalidateRAMIRQPrediction();
    }
    break;

    case 0x06: // start address
    {
      voice.regs.adpcm_start_address = value;
    }
    break;

    case 0x08: // adsr low
    {
      voice.regs.adsr.bits_low = value;
      if (voice.IsOn())
        voice.UpdateADSREnvelope();
    }
    break;

    case 0x0A: // adsr high
    {
      voice.regs.adsr.bits_high = value;
      if (voice.IsOn())
        voice.UpdateADSREnvelope();
    }
    break;

    case 0x0C: // adsr volume
    {
      voice.regs.adsr_volume = value;
    }
    break;

    case 0x0E: // repeat address
    {
      // There is a short window of time here between the voice being keyed on and the first block finishing decoding
      // where setting the repeat address will *NOT* ignore the block/loop start flag. Games sensitive to this are:
      //  - The Misadventures of Tron Bonne
      //  - Re-Loaded - The Hardcore Sequel
      //  - Valkyrie Profile

      const bool ignore_loop_address = voice.IsOn() && !voice.is_first_block;
      voice.regs.adpcm_repeat_address = value;
      voice.ignore_loop_address |= ignore_loop_address;
      InvalidateRAMIRQPrediction();
    }
    break;

    default:
    break;
  }
}

void SPU::CheckForLateRAMIRQs()
{
  for (uint32_t i = 0; i < NUM_VOICES; i++)
  {
    // we skip voices which haven't started this block yet - because they'll check
    // the next time they're sampled, and the delay might be important.
    const Voice& v = m_voices[i];
    if (!v.has_samples)
      continue;

    const uint32_t address = v.current_address * 8;
    if (CheckRAMIRQ(address) || CheckRAMIRQ((address + 8) & RAM_MASK))
    {
      SPU_TriggerRAMIRQ();
      return;
    }
  }
}

void SPU::WriteToCaptureBuffers(int16_t cd_left, int16_t cd_right, int16_t voice_1, int16_t voice_3)
{
  // All four capture channels advance in lockstep, so resolve the write
  // position and the IRQ target once for the whole frame instead of
  // reloading them (and re-testing the IRQ enable) on every store.
  const std::array<int16_t, 4> values = {cd_left, cd_right, voice_1, voice_3};
  const uint32_t position = static_cast<uint16_t>(m_capture_buffer_position);
  const uint32_t irq_address = static_cast<uint32_t>(m_irq_address) * 8;
  bool irq_triggerable = IsRAMIRQTriggerable();

  for (uint32_t index = 0; index < values.size(); index++)
  {
    const uint32_t ram_address = (index * CAPTURE_BUFFER_SIZE_PER_CHANNEL) | position;
    std::memcpy(&m_ram[ram_address], &values[index], sizeof(values[index]));
    if (irq_triggerable && irq_address == ram_address)
    {
      SPU_TriggerRAMIRQ();
      irq_triggerable = false;
    }
  }

  // A frame is two bytes per channel, and the position is a power-of-two mask.
  m_capture_buffer_position = (position + sizeof(int16_t)) & (CAPTURE_BUFFER_SIZE_PER_CHANNEL - 1);
}

void ALWAYS_INLINE SPU::ExecuteFIFOReadFromRAM(TickCount& ticks)
{
  uint16_t value;
  std::memcpy(&value, &m_ram[m_transfer_address], sizeof(uint16_t));
  m_transfer_address = (m_transfer_address + sizeof(uint16_t)) & RAM_MASK;
  m_transfer_fifo.Push(value);
  ticks -= TRANSFER_TICKS_PER_HALFWORD;

  if (IsRAMIRQTriggerable() && CheckRAMIRQ(m_transfer_address))
  {
    SPU_TriggerRAMIRQ();
  }
}

void ALWAYS_INLINE SPU::ExecuteFIFOWriteToRAM(TickCount& ticks)
{
  uint16_t value = m_transfer_fifo.Pop();
  std::memcpy(&m_ram[m_transfer_address], &value, sizeof(uint16_t));
  const uint32_t page = m_transfer_address / IRQ_PAGE_SIZE;
  if ((m_irq_pages[page / 64] >> (page % 64)) & 1u)
    m_irq_frames = 0;
  m_transfer_address = (m_transfer_address + sizeof(uint16_t)) & RAM_MASK;
  ticks -= TRANSFER_TICKS_PER_HALFWORD;

  if (IsRAMIRQTriggerable() && CheckRAMIRQ(m_transfer_address))
  {
    SPU_TriggerRAMIRQ();
  }
}

void SPU::ExecuteTransfer(TickCount ticks)
{
  // The frames before this read the RAM as it was.
  FinishWork();

  const RAMTransferMode mode = m_SPUCNT.ram_transfer_mode;
  const bool irq_timed = IsRAMIRQTimed();

  // Here those that are only due now matter too, and they write to the capture buffers that this may read.
  if (irq_timed)
    ExecutePendingFrames();

  if (mode == RAMTransferMode::DMARead)
  {
    while (ticks > 0 && !m_transfer_fifo.IsFull())
    {
      ExecuteFIFOReadFromRAM(ticks);

      // this can result in the FIFO being emptied, hence double the while loop
      UpdateDMARequestInTransfer(&ticks);
    }

    // we're done if we have no more data to read
    if (m_transfer_fifo.IsFull())
    {
      m_SPUSTAT.transfer_busy = false;
      m_transfer_event->Deactivate();
      return;
    }

    m_SPUSTAT.transfer_busy = true;
    const TickCount ticks_until_complete =
      TickCount(m_transfer_fifo.GetSpace() * uint32_t(TRANSFER_TICKS_PER_HALFWORD)) + ((ticks < 0) ? -ticks : 0);
    m_transfer_event->Schedule(ticks_until_complete);
  }
  else
  {
    // write the fifo to ram, request dma again when empty
    while (ticks > 0 && !m_transfer_fifo.IsEmpty())
    {
      ExecuteFIFOWriteToRAM(ticks);

      // similar deal here, the FIFO can be written out in a long slice
      UpdateDMARequestInTransfer(&ticks);
    }
    if (irq_timed && m_irq_frames == 0)
      ScheduleRAMIRQ();

    // we're done if we have no more data to write
    if (m_transfer_fifo.IsEmpty())
    {
      m_SPUSTAT.transfer_busy = false;
      m_transfer_event->Deactivate();
      return;
    }

    m_SPUSTAT.transfer_busy = true;
    const TickCount ticks_until_complete =
      TickCount(m_transfer_fifo.GetSize() * uint32_t(TRANSFER_TICKS_PER_HALFWORD)) + ((ticks < 0) ? -ticks : 0);
    m_transfer_event->Schedule(ticks_until_complete);
  }
}

void SPU::ManualTransferWrite(uint16_t value)
{
  if (m_transfer_fifo.IsFull())
    return;

  m_transfer_fifo.Push(value);
  UpdateTransferEvent();
}

void SPU::UpdateTransferEvent()
{
  // The frames up to now have the RAM as it is before the transfer.
  if (!m_transfer_event->IsActive())
    ExecutePendingFrames();

  ScheduleTransferEvent();
}

void SPU::ScheduleTransferEvent()
{
  const RAMTransferMode mode = m_SPUCNT.ram_transfer_mode;
  if (mode == RAMTransferMode::Stopped)
  {
    m_transfer_event->Deactivate();
  }
  else if (mode == RAMTransferMode::DMARead)
  {
    // transfer event fills the fifo
    if (m_transfer_fifo.IsFull())
      m_transfer_event->Deactivate();
    else if (!m_transfer_event->IsActive())
      m_transfer_event->Schedule(TickCount(m_transfer_fifo.GetSpace() * uint32_t(TRANSFER_TICKS_PER_HALFWORD)));
  }
  else
  {
    // transfer event copies from fifo to ram
    if (m_transfer_fifo.IsEmpty())
      m_transfer_event->Deactivate();
    else if (!m_transfer_event->IsActive())
      m_transfer_event->Schedule(TickCount(m_transfer_fifo.GetSize() * uint32_t(TRANSFER_TICKS_PER_HALFWORD)));
  }

  m_SPUSTAT.transfer_busy = m_transfer_event->IsActive();
}

void SPU::UpdateDMARequestInTransfer(TickCount* ticks)
{
  /* Time a DMA spends on the bus comes out of this slice, or an oversized block size never lets the loop finish. */
  const TickCount pending_before = CPU::GetPendingTicks();
  UpdateDMARequest();
  *ticks -= CPU::GetPendingTicks() - pending_before;
}

void SPU::UpdateDMARequest()
{
  switch (m_SPUCNT.ram_transfer_mode)
  {
    case RAMTransferMode::DMARead:
      m_SPUSTAT.dma_read_request = m_transfer_fifo.IsFull();
      m_SPUSTAT.dma_write_request = false;
      m_SPUSTAT.dma_request = m_SPUSTAT.dma_read_request;
      break;

    case RAMTransferMode::DMAWrite:
      m_SPUSTAT.dma_read_request = false;
      m_SPUSTAT.dma_write_request = m_transfer_fifo.IsEmpty();
      m_SPUSTAT.dma_request = m_SPUSTAT.dma_write_request;
      break;

    case RAMTransferMode::Stopped:
    case RAMTransferMode::ManualWrite:
    default:
      m_SPUSTAT.dma_read_request = false;
      m_SPUSTAT.dma_write_request = false;
      m_SPUSTAT.dma_request = false;
      break;
  }

  // This might call us back directly.
  g_dma.SetRequest(DMA::Channel::SPU, m_SPUSTAT.dma_request);
}

void SPU::DMARead(uint32_t* words, uint32_t word_count)
{
  /*
    From @JaCzekanski - behavior when block size is larger than the FIFO size
    for blocks <= 0x16 - all data is transferred correctly
    using block size 0x20 transfer behaves strange:
    % Writing 524288 bytes to SPU RAM to 0x00000000 using DMA... ok
    % Reading 256 bytes from SPU RAM from 0x00001000 using DMA... ok
    % 0x00001000: 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f ................
    % 0x00001010: 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f ................
    % 0x00001020: 20 21 22 23 24 25 26 27 28 29 2a 2b 2c 2d 2e 2f  !"#$%&'()*+,-./
    % 0x00001030: 30 31 32 33 34 35 36 37 38 39 3a 3b 3c 3d 3e 3f 0123456789:;<=>?
    % 0x00001040: 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f >?>?>?>?>?>?>?>?
    % 0x00001050: 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f >?>?>?>?>?>?>?>?
    % 0x00001060: 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f >?>?>?>?>?>?>?>?
    % 0x00001070: 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f 3e 3f >?>?>?>?>?>?>?>?
    % 0x00001080: 40 41 42 43 44 45 46 47 48 49 4a 4b 4c 4d 4e 4f @ABCDEFGHIJKLMNO
    % 0x00001090: 50 51 52 53 54 55 56 57 58 59 5a 5b 5c 5d 5e 5f PQRSTUVWXYZ[\]^_
    % 0x000010a0: 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f `abcdefghijklmno
    % 0x000010b0: 70 71 72 73 74 75 76 77 78 79 7a 7b 7c 7d 7e 7f pqrstuvwxyz{|}~.
    % 0x000010c0: 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f ~.~.~.~.~.~.~.~.
    % 0x000010d0: 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f ~.~.~.~.~.~.~.~.
    % 0x000010e0: 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f ~.~.~.~.~.~.~.~.
    % 0x000010f0: 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f 7e 7f ~.~.~.~.~.~.~.~.
    Using Block size = 0x10 (correct data)
    % Reading 256 bytes from SPU RAM from 0x00001000 using DMA... ok
    % 0x00001000: 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f ................
    % 0x00001010: 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f ................
    % 0x00001020: 20 21 22 23 24 25 26 27 28 29 2a 2b 2c 2d 2e 2f  !"#$%&'()*+,-./
    % 0x00001030: 30 31 32 33 34 35 36 37 38 39 3a 3b 3c 3d 3e 3f 0123456789:;<=>?
    % 0x00001040: 40 41 42 43 44 45 46 47 48 49 4a 4b 4c 4d 4e 4f @ABCDEFGHIJKLMNO
    % 0x00001050: 50 51 52 53 54 55 56 57 58 59 5a 5b 5c 5d 5e 5f PQRSTUVWXYZ[\]^_
    % 0x00001060: 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f `abcdefghijklmno
    % 0x00001070: 70 71 72 73 74 75 76 77 78 79 7a 7b 7c 7d 7e 7f pqrstuvwxyz{|}~.
    % 0x00001080: 80 81 82 83 84 85 86 87 88 89 8a 8b 8c 8d 8e 8f ................
    % 0x00001090: 90 91 92 93 94 95 96 97 98 99 9a 9b 9c 9d 9e 9f ................
    % 0x000010a0: a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 aa ab ac ad ae af ................
    % 0x000010b0: b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 ba bb bc bd be bf ................
    % 0x000010c0: c0 c1 c2 c3 c4 c5 c6 c7 c8 c9 ca cb cc cd ce cf ................
    % 0x000010d0: d0 d1 d2 d3 d4 d5 d6 d7 d8 d9 da db dc dd de df ................
    % 0x000010e0: e0 e1 e2 e3 e4 e5 e6 e7 e8 e9 ea eb ec ed ee ef ................
    % 0x000010f0: f0 f1 f2 f3 f4 f5 f6 f7 f8 f9 fa fb fc fd fe ff ................
   */

  uint16_t* halfwords = reinterpret_cast<uint16_t*>(words);
  uint32_t halfword_count = word_count * 2;

  const uint32_t size = m_transfer_fifo.GetSize();
  if (halfword_count > size)
  {
    uint16_t fill_value = 0;
    if (size > 0)
    {
      m_transfer_fifo.PopRange(halfwords, size);
      fill_value = halfwords[size - 1];
    }

    std::fill_n(&halfwords[size], halfword_count - size, fill_value);
  }
  else
    m_transfer_fifo.PopRange(halfwords, halfword_count);

  UpdateDMARequest();
  UpdateTransferEvent();
}

void SPU::DMAWrite(const uint32_t* words, uint32_t word_count)
{
  const uint16_t* halfwords = reinterpret_cast<const uint16_t*>(words);
  uint32_t halfword_count = word_count * 2;

  const uint32_t words_to_transfer = std::min(m_transfer_fifo.GetSpace(), halfword_count);
  m_transfer_fifo.PushRange(halfwords, words_to_transfer);

  UpdateDMARequest();
  UpdateTransferEvent();
}

void SPU::GeneratePendingSamples()
{
  if (m_transfer_event->IsActive())
    m_transfer_event->InvokeEarly();

  ExecutePendingFrames();
}

void SPU::ExecuteAhead()
{
  // Depends on how fast the threads are, so nothing of the console may notice it: the event keeps its time, whatever
  // reads or changes what the frames use has them done first, and so much is left that it has something to do then.
  // While a transfer runs, that isn't so: it changes the RAM without a look at the frames.
  if (CanUseThread() && !m_transfer_event->IsActive())
    m_tick_event->RunPart(2 * m_cpu_ticks_per_spu_tick);
}

void SPU::ExecutePendingFrames()
{
  const TickCount ticks_pending = m_tick_event->GetTicksSinceLastExecution();
  TickCount frames_to_execute;
  if (g_settings.cpu_overclock_active)
  {
    frames_to_execute = static_cast<uint32_t>((static_cast<uint64_t>(ticks_pending) * g_settings.cpu_overclock_denominator) +
                                         static_cast<uint32_t>(m_ticks_carry)) /
                        static_cast<uint32_t>(m_cpu_tick_divider);
  }
  else
  {
    frames_to_execute = (m_tick_event->GetTicksSinceLastExecution() + m_ticks_carry) / SYSCLK_TICKS_PER_SPU_TICK;
  }

  const bool force_exec = (frames_to_execute > 0);
  m_tick_event->InvokeEarly(force_exec);
}

void SPU::Voice::KeyOn()
{
  current_address = regs.adpcm_start_address & ~uint16_t(1);
  counter.bits = 0;
  regs.adsr_volume = 0;
  adpcm_last_samples.fill(0);

  // Samples from the previous block for interpolation should be zero. Fixes clicks in audio in Breath of Fire III.
  std::fill_n(&current_block_samples[NUM_SAMPLES_PER_ADPCM_BLOCK], NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK,
              static_cast<int16_t>(0));

  has_samples = false;
  is_first_block = true;
  ignore_loop_address = false;
  adsr_phase = ADSRPhase::Attack;
  UpdateADSREnvelope();
}

void SPU::Voice::KeyOff()
{
  if (adsr_phase == ADSRPhase::Off || adsr_phase == ADSRPhase::Release)
    return;

  adsr_phase = ADSRPhase::Release;
  UpdateADSREnvelope();
}

void SPU::Voice::ForceOff()
{
  if (adsr_phase == ADSRPhase::Off)
    return;

  regs.adsr_volume = 0;
  adsr_phase = ADSRPhase::Off;
}

SPU::ADSRPhase SPU::GetNextADSRPhase(ADSRPhase phase)
{
  switch (phase)
  {
    case ADSRPhase::Attack:
      // attack -> decay
      return ADSRPhase::Decay;

    case ADSRPhase::Decay:
      // decay -> sustain
      return ADSRPhase::Sustain;

    case ADSRPhase::Sustain:
      // sustain stays in sustain until key off
      return ADSRPhase::Sustain;

    default:
    case ADSRPhase::Release:
      // end of release disables the voice
      break;
  }

  return ADSRPhase::Off;
}

int32_t SPU::VolumeEnvelope::GetFramesUntilStep(int16_t current_level) const
{
  static constexpr int32_t MAX_FRAMES = 0x8000;
  if (rate == RATE_NEVER)
    return std::numeric_limits<int32_t>::max();

  // The hardware adds this to a counter in each frame and steps when that gets to bit 15; it is never less than one.
  const int32_t shift = rate >> 2;
  int32_t frames = (shift > 11) ? std::min(1 << std::min(shift - 11, 15), MAX_FRAMES) : 1;

  // An exponential increase is a linear one that gets slower near the top: smaller steps for the fast rates, and more
  // time between them for the others.
  if (exponential && !decreasing && current_level >= 0x6000 && shift >= 10)
    frames = (shift == 10) ? 2 : std::min(frames * 4, MAX_FRAMES);
  return frames;
}

void SPU::VolumeEnvelope::Reset(uint8_t rate_, bool decreasing_, bool exponential_, int16_t current_level)
{
  rate = rate_;
  decreasing = decreasing_;
  exponential = exponential_;
  counter = GetFramesUntilStep(current_level);
}

/* Raw bytes from a save state: a bool must be 0 or 1, the rate must index the table. */
static bool IsValidBool(const bool& value)
{
  uint8_t byte;
  std::memcpy(&byte, &value, sizeof(byte));
  return byte <= 1;
}

bool SPU::VolumeEnvelope::IsValid() const
{
  return rate <= RATE_NEVER && IsValidBool(decreasing) && IsValidBool(exponential);
}

bool SPU::VolumeSweep::IsValid() const
{
  return envelope.IsValid() && IsValidBool(envelope_active);
}

int16_t SPU::VolumeEnvelope::Tick(int16_t current_level, int16_t min_level, int16_t max_level, bool inverted)
{
  counter--;
  if (counter > 0)
    return current_level;

  if (rate == RATE_NEVER)
  {
    counter = GetFramesUntilStep(current_level);
    return current_level;
  }

  const int32_t shift = rate >> 2;
  int32_t step = 7 - (rate & 3);
  if (decreasing != inverted)
    step = ~step;
  step *= 1 << std::max(11 - shift, 0);

  if (exponential)
  {
    if (decreasing)
      step = (step * current_level) >> 15;
    else if (current_level >= 0x6000 && shift <= 10)
      step >>= (shift < 10) ? 2 : 1;
  }

  const int16_t new_level =
    static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>(current_level) + step, min_level, max_level));
  counter = GetFramesUntilStep(new_level);
  return new_level;
}

void SPU::VolumeSweep::Reset(VolumeRegister reg)
{
  if (!reg.sweep_mode)
  {
    current_level = reg.fixed_volume_shr1 * 2;
    envelope_active = false;
    return;
  }

  envelope.Reset(reg.sweep_rate, reg.sweep_direction_decrease, reg.sweep_exponential, current_level);
  envelope_active = (envelope.rate != VolumeEnvelope::RATE_NEVER);
}

void SPU::VolumeSweep::TickEnvelope(VolumeRegister reg)
{
  static constexpr int16_t LOWEST = std::numeric_limits<int16_t>::min();
  static constexpr int16_t HIGHEST = std::numeric_limits<int16_t>::max();
  const bool inverted = reg.sweep_phase_negative;
  if (!envelope.decreasing)
  {
    // Away from zero, to the side that the phase says. A level on the other side goes through zero.
    current_level = envelope.Tick(current_level, LOWEST, HIGHEST, inverted);
    envelope_active = (current_level != (inverted ? LOWEST : HIGHEST));
    return;
  }

  // A part of the level is taken off when exponential, so with the negative phase it nears zero from either side.
  // Everything else ends at once when it starts on the wrong side of zero.
  if (envelope.exponential && inverted)
    current_level = envelope.Tick(current_level, LOWEST, HIGHEST);
  else if (inverted)
    current_level = (current_level < 0) ? envelope.Tick(current_level, LOWEST, 0, true) : int16_t(0);
  else
    current_level = (current_level > 0) ? envelope.Tick(current_level, 0, HIGHEST) : int16_t(0);
  envelope_active = (current_level != 0);
}

void SPU::Voice::UpdateADSREnvelope()
{
  switch (adsr_phase)
  {
    case ADSRPhase::Off:
      adsr_target = 0;
      adsr_envelope.Reset(0, false, false, 0);
      return;

    case ADSRPhase::Attack:
      adsr_target = 32767; // 0 -> max
      adsr_envelope.Reset(regs.adsr.attack_rate, false, regs.adsr.attack_exponential, regs.adsr_volume);
      break;

    case ADSRPhase::Decay:
      adsr_target = static_cast<int16_t>(std::min<int32_t>((uint32_t(regs.adsr.sustain_level.GetValue()) + 1) * 0x800,
                                                   ENVELOPE_MAX_VOLUME)); // max -> sustain level
      adsr_envelope.Reset(regs.adsr.decay_rate_shr2 << 2, true, true, regs.adsr_volume);
      break;

    case ADSRPhase::Sustain:
      adsr_target = 0;
      adsr_envelope.Reset(regs.adsr.sustain_rate, regs.adsr.sustain_direction_decrease, regs.adsr.sustain_exponential,
                          regs.adsr_volume);
      break;

    case ADSRPhase::Release:
      adsr_target = 0;
      // Only the shift can be set here, and all bits of that are enough to stop.
      adsr_envelope.Reset((regs.adsr.release_rate_shr2 == 0x1F) ? VolumeEnvelope::RATE_NEVER :
                                                                  static_cast<uint8_t>(regs.adsr.release_rate_shr2 << 2),
                          true, regs.adsr.release_exponential, regs.adsr_volume);
      break;

    default:
      break;
  }
}

void SPU::Voice::TickADSR()
{
  regs.adsr_volume = adsr_envelope.Tick(regs.adsr_volume, ENVELOPE_MIN_VOLUME, ENVELOPE_MAX_VOLUME);

  if (adsr_phase != ADSRPhase::Sustain)
  {
    const bool reached_target =
      adsr_envelope.decreasing ? (regs.adsr_volume <= adsr_target) : (regs.adsr_volume >= adsr_target);
    if (reached_target)
    {
      adsr_phase = GetNextADSRPhase(adsr_phase);
      UpdateADSREnvelope();
    }
  }
}

void SPU::Voice::DecodeBlock(const ADPCMBlock& block)
{
  // The two ADPCM predictor tables only depend on the block's filter
  // index and never change at runtime. Marking them constexpr places
  // them in .rodata and eliminates the C++11 thread-safe-static-init
  // guard (one acquire-load plus branch) that the compiler would
  // otherwise emit on every entry to this function. DecodeBlock runs
  // once per ADPCM block per active voice, up to ~200 times/sec per
  // voice across 24 voices, so removing the guard is a small but
  // consistent saving in the SPU hot path.
  static constexpr int32_t filter_table_pos[5] = {0, 60, 115, 98, 122};
  static constexpr int32_t filter_table_neg[5] = {0, 0, -52, -55, -60};

  // store samples needed for interpolation
  current_block_samples[2] = current_block_samples[NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK + NUM_SAMPLES_PER_ADPCM_BLOCK - 1];
  current_block_samples[1] = current_block_samples[NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK + NUM_SAMPLES_PER_ADPCM_BLOCK - 2];
  current_block_samples[0] = current_block_samples[NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK + NUM_SAMPLES_PER_ADPCM_BLOCK - 3];

  // pre-lookup
  const uint8_t shift = block.GetShift();
  const uint8_t filter_index = block.GetFilter();
  const int32_t filter_pos = filter_table_pos[filter_index];
  const int32_t filter_neg = filter_table_neg[filter_index];
  int32_t last_sample_0 = adpcm_last_samples[0];
  int32_t last_sample_1 = adpcm_last_samples[1];
  int16_t* output = &current_block_samples[NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK];

  // Decode both nibbles of each packed byte in one pass. Keeping the two
  // predictor chains live in registers alongside each other exposes more
  // instruction-level parallelism than alternating through a single sample
  // slot per iteration, and it halves the packed-byte addressing overhead.
  for (uint32_t i = 0; i < static_cast<uint32_t>(std::size(block.data)); i++)
  {
    const uint8_t data = block.data[i];

    // extend 4-bit to 16-bit, apply shift from header and mix in previous samples
    int32_t sample_0 = static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(data & 0x0F) << 12) >> shift);
    int32_t sample_1 = static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(data >> 4) << 12) >> shift);
    sample_0 += (last_sample_0 * filter_pos) >> 6;
    sample_1 += (last_sample_0 * filter_neg) >> 6;
    sample_0 += (last_sample_1 * filter_neg) >> 6;
    sample_0 = Clamp16(sample_0);
    sample_1 += (sample_0 * filter_pos) >> 6;
    sample_1 = Clamp16(sample_1);

    last_sample_1 = sample_0;
    *(output++) = static_cast<int16_t>(sample_0);
    last_sample_0 = sample_1;
    *(output++) = static_cast<int16_t>(sample_1);
  }

  adpcm_last_samples[0] = static_cast<int16_t>(last_sample_0);
  adpcm_last_samples[1] = static_cast<int16_t>(last_sample_1);
  current_block_flags.bits = block.flags.bits;
}

// Raw Gaussian interpolation table from the SPU's design. Kept at namespace
// scope so the per-phase coefficient table below can be built at compile time.
static constexpr int16_t s_gauss_table[0x200] = {
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, //
    -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, -0x001, //
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0001, //
    0x0001, 0x0001, 0x0001, 0x0002, 0x0002, 0x0002, 0x0003, 0x0003, //
    0x0003, 0x0004, 0x0004, 0x0005, 0x0005, 0x0006, 0x0007, 0x0007, //
    0x0008, 0x0009, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, //
    0x000F, 0x0010, 0x0011, 0x0012, 0x0013, 0x0015, 0x0016, 0x0018, // entry
    0x0019, 0x001B, 0x001C, 0x001E, 0x0020, 0x0021, 0x0023, 0x0025, // 000..07F
    0x0027, 0x0029, 0x002C, 0x002E, 0x0030, 0x0033, 0x0035, 0x0038, //
    0x003A, 0x003D, 0x0040, 0x0043, 0x0046, 0x0049, 0x004D, 0x0050, //
    0x0054, 0x0057, 0x005B, 0x005F, 0x0063, 0x0067, 0x006B, 0x006F, //
    0x0074, 0x0078, 0x007D, 0x0082, 0x0087, 0x008C, 0x0091, 0x0096, //
    0x009C, 0x00A1, 0x00A7, 0x00AD, 0x00B3, 0x00BA, 0x00C0, 0x00C7, //
    0x00CD, 0x00D4, 0x00DB, 0x00E3, 0x00EA, 0x00F2, 0x00FA, 0x0101, //
    0x010A, 0x0112, 0x011B, 0x0123, 0x012C, 0x0135, 0x013F, 0x0148, //
    0x0152, 0x015C, 0x0166, 0x0171, 0x017B, 0x0186, 0x0191, 0x019C, //
    0x01A8, 0x01B4, 0x01C0, 0x01CC, 0x01D9, 0x01E5, 0x01F2, 0x0200, //
    0x020D, 0x021B, 0x0229, 0x0237, 0x0246, 0x0255, 0x0264, 0x0273, //
    0x0283, 0x0293, 0x02A3, 0x02B4, 0x02C4, 0x02D6, 0x02E7, 0x02F9, //
    0x030B, 0x031D, 0x0330, 0x0343, 0x0356, 0x036A, 0x037E, 0x0392, //
    0x03A7, 0x03BC, 0x03D1, 0x03E7, 0x03FC, 0x0413, 0x042A, 0x0441, //
    0x0458, 0x0470, 0x0488, 0x04A0, 0x04B9, 0x04D2, 0x04EC, 0x0506, //
    0x0520, 0x053B, 0x0556, 0x0572, 0x058E, 0x05AA, 0x05C7, 0x05E4, // entry
    0x0601, 0x061F, 0x063E, 0x065C, 0x067C, 0x069B, 0x06BB, 0x06DC, // 080..0FF
    0x06FD, 0x071E, 0x0740, 0x0762, 0x0784, 0x07A7, 0x07CB, 0x07EF, //
    0x0813, 0x0838, 0x085D, 0x0883, 0x08A9, 0x08D0, 0x08F7, 0x091E, //
    0x0946, 0x096F, 0x0998, 0x09C1, 0x09EB, 0x0A16, 0x0A40, 0x0A6C, //
    0x0A98, 0x0AC4, 0x0AF1, 0x0B1E, 0x0B4C, 0x0B7A, 0x0BA9, 0x0BD8, //
    0x0C07, 0x0C38, 0x0C68, 0x0C99, 0x0CCB, 0x0CFD, 0x0D30, 0x0D63, //
    0x0D97, 0x0DCB, 0x0E00, 0x0E35, 0x0E6B, 0x0EA1, 0x0ED7, 0x0F0F, //
    0x0F46, 0x0F7F, 0x0FB7, 0x0FF1, 0x102A, 0x1065, 0x109F, 0x10DB, //
    0x1116, 0x1153, 0x118F, 0x11CD, 0x120B, 0x1249, 0x1288, 0x12C7, //
    0x1307, 0x1347, 0x1388, 0x13C9, 0x140B, 0x144D, 0x1490, 0x14D4, //
    0x1517, 0x155C, 0x15A0, 0x15E6, 0x162C, 0x1672, 0x16B9, 0x1700, //
    0x1747, 0x1790, 0x17D8, 0x1821, 0x186B, 0x18B5, 0x1900, 0x194B, //
    0x1996, 0x19E2, 0x1A2E, 0x1A7B, 0x1AC8, 0x1B16, 0x1B64, 0x1BB3, //
    0x1C02, 0x1C51, 0x1CA1, 0x1CF1, 0x1D42, 0x1D93, 0x1DE5, 0x1E37, //
    0x1E89, 0x1EDC, 0x1F2F, 0x1F82, 0x1FD6, 0x202A, 0x207F, 0x20D4, //
    0x2129, 0x217F, 0x21D5, 0x222C, 0x2282, 0x22DA, 0x2331, 0x2389, // entry
    0x23E1, 0x2439, 0x2492, 0x24EB, 0x2545, 0x259E, 0x25F8, 0x2653, // 100..17F
    0x26AD, 0x2708, 0x2763, 0x27BE, 0x281A, 0x2876, 0x28D2, 0x292E, //
    0x298B, 0x29E7, 0x2A44, 0x2AA1, 0x2AFF, 0x2B5C, 0x2BBA, 0x2C18, //
    0x2C76, 0x2CD4, 0x2D33, 0x2D91, 0x2DF0, 0x2E4F, 0x2EAE, 0x2F0D, //
    0x2F6C, 0x2FCC, 0x302B, 0x308B, 0x30EA, 0x314A, 0x31AA, 0x3209, //
    0x3269, 0x32C9, 0x3329, 0x3389, 0x33E9, 0x3449, 0x34A9, 0x3509, //
    0x3569, 0x35C9, 0x3629, 0x3689, 0x36E8, 0x3748, 0x37A8, 0x3807, //
    0x3867, 0x38C6, 0x3926, 0x3985, 0x39E4, 0x3A43, 0x3AA2, 0x3B00, //
    0x3B5F, 0x3BBD, 0x3C1B, 0x3C79, 0x3CD7, 0x3D35, 0x3D92, 0x3DEF, //
    0x3E4C, 0x3EA9, 0x3F05, 0x3F62, 0x3FBD, 0x4019, 0x4074, 0x40D0, //
    0x412A, 0x4185, 0x41DF, 0x4239, 0x4292, 0x42EB, 0x4344, 0x439C, //
    0x43F4, 0x444C, 0x44A3, 0x44FA, 0x4550, 0x45A6, 0x45FC, 0x4651, //
    0x46A6, 0x46FA, 0x474E, 0x47A1, 0x47F4, 0x4846, 0x4898, 0x48E9, //
    0x493A, 0x498A, 0x49D9, 0x4A29, 0x4A77, 0x4AC5, 0x4B13, 0x4B5F, //
    0x4BAC, 0x4BF7, 0x4C42, 0x4C8D, 0x4CD7, 0x4D20, 0x4D68, 0x4DB0, //
    0x4DF7, 0x4E3E, 0x4E84, 0x4EC9, 0x4F0E, 0x4F52, 0x4F95, 0x4FD7, // entry
    0x5019, 0x505A, 0x509A, 0x50DA, 0x5118, 0x5156, 0x5194, 0x51D0, // 180..1FF
    0x520C, 0x5247, 0x5281, 0x52BA, 0x52F3, 0x532A, 0x5361, 0x5397, //
    0x53CC, 0x5401, 0x5434, 0x5467, 0x5499, 0x54CA, 0x54FA, 0x5529, //
    0x5558, 0x5585, 0x55B2, 0x55DE, 0x5609, 0x5632, 0x565B, 0x5684, //
    0x56AB, 0x56D1, 0x56F6, 0x571B, 0x573E, 0x5761, 0x5782, 0x57A3, //
    0x57C3, 0x57E2, 0x57FF, 0x581C, 0x5838, 0x5853, 0x586D, 0x5886, //
    0x589E, 0x58B5, 0x58CB, 0x58E0, 0x58F4, 0x5907, 0x5919, 0x592A, //
    0x593A, 0x5949, 0x5958, 0x5965, 0x5971, 0x597C, 0x5986, 0x598F, //
    0x5997, 0x599E, 0x59A4, 0x59A9, 0x59AD, 0x59B0, 0x59B2, 0x59B3  //
  };

// Flatten the four Gaussian taps used by each of the 256 interpolation phases
// into a contiguous entry. The hot path then needs one 64-bit load for the
// sample window and one for the weights, with no computed table indexing.
static constexpr std::array<std::array<int16_t, 4>, 0x100> ComputeInterpolationCoefficients()
{
  std::array<std::array<int16_t, 4>, 0x100> coefficients = {};
  for (uint32_t phase = 0; phase < coefficients.size(); phase++)
  {
    coefficients[phase] = {s_gauss_table[0x0FF - phase], s_gauss_table[0x1FF - phase], s_gauss_table[0x100 + phase],
                           s_gauss_table[phase]};
  }
  return coefficients;
}

static constexpr std::array<std::array<int16_t, 4>, 0x100> s_interpolation_coefficients =
  ComputeInterpolationCoefficients();

int32_t SPU::Voice::Interpolate() const
{
  const uint8_t i  = counter.interpolation_index;
  const uint32_t s = NUM_SAMPLES_FROM_LAST_ADPCM_BLOCK + static_cast<uint32_t>(counter.sample_index.GetValue());

  // The output is a four-tap dot product between the sample window and the
  // phase coefficients. All intermediates fit in 32 bits and the sum of the
  // four products is bounded by the coefficient sum, so evaluating it as a
  // vector multiply-accumulate with a horizontal reduction is bit-exact.
  const int16x4_t samples = vld1_s16(&current_block_samples[s - 3]);
  const int16x4_t weights = vld1_s16(s_interpolation_coefficients[i].data());
  return vaddvq_s32(vmull_s16(samples, weights)) >> 15;
}

void SPU::ReadADPCMBlock(uint16_t address, ADPCMBlock* block)
{
  uint32_t ram_address = (static_cast<uint32_t>(address) * 8) & RAM_MASK;
  if (IsRAMIRQTriggerable() && (CheckRAMIRQ(ram_address) || CheckRAMIRQ((ram_address + 8) & RAM_MASK)))
  {
    SPU_TriggerRAMIRQ();
  }

  // fast path - no wrap-around
  if ((ram_address + sizeof(ADPCMBlock)) <= RAM_SIZE) [[likely]]
  {
    std::memcpy(block, &m_ram[ram_address], sizeof(ADPCMBlock));
    return;
  }

  block->shift_filter.bits = m_ram[ram_address];
  ram_address = (ram_address + 1) & RAM_MASK;
  block->flags.bits = m_ram[ram_address];
  ram_address = (ram_address + 1) & RAM_MASK;
  for (uint32_t i = 0; i < 14; i++)
  {
    block->data[i] = m_ram[ram_address];
    ram_address = (ram_address + 1) & RAM_MASK;
  }
}

ALWAYS_INLINE_RELEASE void SPU::StartBlock(Voice& voice)
{
  ADPCMBlock block;
  ReadADPCMBlock(voice.current_address, &block);
  voice.DecodeBlock(block);
  voice.has_samples = true;

  if (voice.current_block_flags.loop_start && !voice.ignore_loop_address)
    voice.regs.adpcm_repeat_address = voice.current_address;
}

ALWAYS_INLINE_RELEASE void SPU::FinishBlock(Voice& voice, uint32_t voice_index, bool noise_enabled)
{
  voice.counter.sample_index -= NUM_SAMPLES_PER_ADPCM_BLOCK;
  voice.has_samples = false;
  voice.is_first_block = false;
  voice.current_address += 2;

  if (voice.current_block_flags.loop_end)
  {
    m_endx_register |= (uint32_t(1) << voice_index);
    voice.current_address = voice.regs.adpcm_repeat_address & ~uint16_t(1);

    // Noise goes on after a block that ends the voice.
    if (!voice.current_block_flags.loop_repeat && !noise_enabled)
      voice.ForceOff();
  }
}

ALWAYS_INLINE_RELEASE uint32_t SPU::Voice::TickADSRFrames(uint32_t num_frames, int32_t* levels)
{
  if (IsAtSustainLimit())
  {
    // The steps still come, without an effect.
    std::fill_n(levels, num_frames, regs.adsr_volume);
    const uint32_t until_step = static_cast<uint32_t>(std::max(adsr_envelope.counter, 1));
    if (num_frames < until_step)
    {
      adsr_envelope.counter -= static_cast<int32_t>(num_frames);
    }
    else
    {
      const uint32_t period = static_cast<uint32_t>(adsr_envelope.GetFramesUntilStep(regs.adsr_volume));
      adsr_envelope.counter = static_cast<int32_t>(period - (num_frames - until_step) % period);
    }
    return num_frames;
  }

  uint32_t frame = 0;
  while (frame < num_frames && IsOn())
  {
    const bool phase_ends =
      adsr_phase != ADSRPhase::Sustain &&
      (adsr_envelope.decreasing ? (regs.adsr_volume <= adsr_target) : (regs.adsr_volume >= adsr_target));
    if (phase_ends || adsr_envelope.counter <= 1)
    {
      levels[frame++] = regs.adsr_volume;
      TickADSR();
      continue;
    }

    const uint32_t same = std::min(num_frames - frame, static_cast<uint32_t>(adsr_envelope.counter - 1));
    std::fill_n(&levels[frame], same, regs.adsr_volume);
    adsr_envelope.counter -= static_cast<int32_t>(same);
    frame += same;
  }
  return frame;
}

ALWAYS_INLINE_RELEASE std::tuple<int32_t, int32_t> SPU::SampleVoice(Voice& voice, uint32_t voice_index, bool noise_enabled,
                                                                   bool pitch_modulation_enabled, bool irq9_enabled,
                                                                   int32_t previous_voice_last_volume,
                                                                   int16_t noise_level)
{
  if (!voice.IsOn() && !irq9_enabled)
  {
    voice.last_volume = 0;
    return {};
  }

  if (!voice.has_samples)
    StartBlock(voice);

  // skip interpolation when the volume is muted anyway
  int32_t volume;
  if (voice.regs.adsr_volume != 0)
  {
    // interpolate/sample and apply ADSR volume
    int32_t sample;
    if (noise_enabled)
      sample = noise_level;
    else
      sample = voice.Interpolate();

    volume = ApplyVolume(sample, voice.regs.adsr_volume);
  }
  else
    volume = 0;

  voice.last_volume = volume;

  if (voice.adsr_phase != ADSRPhase::Off)
    voice.TickADSR();

  // Pitch modulation. The caller hands us the previous voice's output so the
  // pitch-modulated chain keeps its ordering without a second array lookup.
  uint16_t step = voice.regs.adpcm_sample_rate;
  if (pitch_modulation_enabled)
  {
    const int32_t factor = std::clamp<int32_t>(previous_voice_last_volume, -0x8000, 0x7FFF) + 0x8000;
    step = static_cast<uint16_t>((static_cast<uint32_t>(static_cast<int16_t>(step)) * factor) >> 15);
  }
  step = std::min<uint16_t>(step, 0x3FFF);

  // Shouldn't ever overflow because if sample_index == 27, step == 0x4000 there won't be a carry out from the
  // interpolation index. If there is a carry out, bit 12 will never be 1, so it'll never add more than 4 to
  // sample_index, which should never be >27.
  voice.counter.bits += step;

  if (voice.counter.sample_index >= NUM_SAMPLES_PER_ADPCM_BLOCK)
    FinishBlock(voice, voice_index, noise_enabled);

  // apply per-channel volume
  const int32_t left = ApplyVolume(volume, voice.left_volume.current_level);
  const int32_t right = ApplyVolume(volume, voice.right_volume.current_level);
  voice.left_volume.Tick(voice.regs.volume_left);
  voice.right_volume.Tick(voice.regs.volume_right);
  return std::make_tuple(left, right);
}

std::pair<uint32_t, uint32_t> SPU::GetStableRAM() const
{
  static constexpr uint32_t CAPTURE_BUFFERS_SIZE = CAPTURE_BUFFER_SIZE_PER_CHANNEL * 4;
  if (!m_SPUCNT.reverb_master_enable)
    return {CAPTURE_BUFFERS_SIZE, RAM_SIZE};

  // An offset past the size of the work area comes back to its start only once, and then goes on from address zero.
  const uint32_t size = (RAM_SIZE / 2) - m_reverb_base_address;
  for (uint32_t i = 0; i < 2; i++)
  {
    const uint32_t offset = std::max({m_reverb_registers.IIR_DEST_A[i], m_reverb_registers.IIR_DEST_B[i],
                                      m_reverb_registers.MIX_DEST_A[i], m_reverb_registers.MIX_DEST_B[i]});
    if ((offset << 2) > size)
      return {0, 0};
  }
  return {CAPTURE_BUFFERS_SIZE, std::min(m_reverb_base_address, m_reverb_current_address) * 2};
}

bool SPU::MixVoices(uint32_t num_frames, VoiceMix& mix)
{
  const auto [stable_start, stable_end] = GetStableRAM();
  std::array<Voice, NUM_VOICES> saved_voices;
  uint32_t saved_mask = 0;
  const uint32_t saved_endx_register = m_endx_register;
  const uint32_t saved_noise_phase = m_noise_phase;
  const uint32_t saved_noise_level = m_noise_level;

  std::array<int16_t, VoiceMix::MAX_FRAMES> noise_levels;
  for (uint32_t i = 0; i < num_frames; i++)
  {
    noise_levels[i] = GetVoiceNoiseLevel();
    UpdateNoise();
  }

  std::fill_n(mix.left.begin(), num_frames, 0);
  std::fill_n(mix.right.begin(), num_frames, 0);
  std::fill_n(mix.reverb_left.begin(), num_frames, 0);
  std::fill_n(mix.reverb_right.begin(), num_frames, 0);

  for (uint32_t voice_index = 0; voice_index < NUM_VOICES; voice_index++)
  {
    Voice& voice = m_voices[voice_index];
    int32_t* const volumes = mix.volumes[VoiceMix::GetVolumeIndex(voice_index)].data();
    if (!voice.IsOn())
    {
      voice.last_volume = 0;
      std::fill_n(volumes, num_frames, 0);
      continue;
    }

    saved_voices[voice_index] = voice;
    saved_mask |= uint32_t(1) << voice_index;

    const bool noise_enabled = ((m_noise_mode_register >> voice_index) & 1u) != 0;
    const bool pitch_modulation_enabled = IsPitchModulationEnabled(voice_index);
    const bool reverb_enabled = ((m_reverb_on_register >> voice_index) & 1u) != 0;
    const int32_t* const previous_volumes =
      (voice_index > 0) ? mix.volumes[VoiceMix::GetVolumeIndex(voice_index - 1)].data() : nullptr;

    uint32_t frame = 0;
    while (frame < num_frames)
    {
      if (!voice.IsOn())
      {
        voice.last_volume = 0;
        std::fill_n(&volumes[frame], num_frames - frame, 0);
        break;
      }

      const uint32_t block_address = (static_cast<uint32_t>(voice.current_address) * 8) & RAM_MASK;
      if (!voice.has_samples && (block_address < stable_start || (block_address + sizeof(ADPCMBlock)) > stable_end))
      {
        for (uint32_t i = 0; i < NUM_VOICES; i++)
        {
          if ((saved_mask >> i) & 1u)
            m_voices[i] = saved_voices[i];
        }
        m_endx_register = saved_endx_register;
        m_noise_phase = saved_noise_phase;
        m_noise_level = saved_noise_level;
        return false;
      }

      static constexpr uint32_t BLOCK_END = NUM_SAMPLES_PER_ADPCM_BLOCK << 12;
      if (noise_enabled || pitch_modulation_enabled || voice.left_volume.envelope_active ||
          voice.right_volume.envelope_active || voice.counter.bits >= BLOCK_END)
      {
        const auto [left, right] =
          SampleVoice(voice, voice_index, noise_enabled, pitch_modulation_enabled, false,
                      pitch_modulation_enabled ? previous_volumes[frame] : 0, noise_levels[frame]);
        mix.left[frame] += left;
        mix.right[frame] += right;
        if (reverb_enabled)
        {
          mix.reverb_left[frame] += left;
          mix.reverb_right[frame] += right;
        }
        volumes[frame] = voice.last_volume;
        frame++;
        continue;
      }

      if (!voice.has_samples)
        StartBlock(voice);

      // All frames of this block, up to the one that goes past its end, or to the one that turns the voice off.
      const uint32_t step = std::min<uint32_t>(voice.regs.adpcm_sample_rate, 0x3FFF);
      uint32_t run = num_frames - frame;
      if (step != 0)
        run = std::min(run, (BLOCK_END - 1 - voice.counter.bits) / step + 1);
      const bool silent = voice.regs.adsr_volume == 0 && voice.IsAtSustainLimit();
      alignas(16) std::array<int32_t, VoiceMix::MAX_FRAMES> levels;
      run = voice.TickADSRFrames(run, levels.data());
      if (silent)
      {
        std::fill_n(&volumes[frame], run, 0);
        frame += run;
        voice.last_volume = 0;
        voice.counter.bits += run * step;
        if (voice.counter.bits >= BLOCK_END)
          FinishBlock(voice, voice_index, false);
        continue;
      }

      const int32_t left_volume = voice.left_volume.current_level;
      const int32_t right_volume = voice.right_volume.current_level;
      const int16_t* const samples = voice.current_block_samples.data();
      uint32_t position = voice.counter.bits;
      const auto taps = [&]() {
        // As in Interpolate(). The window starts three samples before the current one, which the array does as well.
        const int16x4_t window = vld1_s16(&samples[position >> 12]);
        const int16x4_t weights = vld1_s16(s_interpolation_coefficients[(position >> 4) & 0xFFu].data());
        position += step;
        return vmull_s16(window, weights);
      };
      const auto add = [](int32_t* sum, int32x4_t value) { vst1q_s32(sum, vaddq_s32(vld1q_s32(sum), value)); };

      uint32_t i = 0;
      for (; i + 4 <= run; i += 4, frame += 4)
      {
        const int32x4_t taps_0 = taps();
        const int32x4_t taps_1 = taps();
        const int32x4_t taps_2 = taps();
        const int32x4_t taps_3 = taps();
        const int32x4_t sample =
          vshrq_n_s32(vpaddq_s32(vpaddq_s32(taps_0, taps_1), vpaddq_s32(taps_2, taps_3)), 15);
        const int32x4_t volume = vshrq_n_s32(vmulq_s32(sample, vld1q_s32(&levels[i])), 15);
        const int32x4_t left = vshrq_n_s32(vmulq_n_s32(volume, left_volume), 15);
        const int32x4_t right = vshrq_n_s32(vmulq_n_s32(volume, right_volume), 15);
        vst1q_s32(&volumes[frame], volume);
        add(&mix.left[frame], left);
        add(&mix.right[frame], right);
        if (reverb_enabled)
        {
          add(&mix.reverb_left[frame], left);
          add(&mix.reverb_right[frame], right);
        }
      }
      for (; i < run; i++, frame++)
      {
        const int32_t volume = ApplyVolume(vaddvq_s32(taps()) >> 15, static_cast<int16_t>(levels[i]));
        const int32_t left = ApplyVolume(volume, voice.left_volume.current_level);
        const int32_t right = ApplyVolume(volume, voice.right_volume.current_level);
        volumes[frame] = volume;
        mix.left[frame] += left;
        mix.right[frame] += right;
        if (reverb_enabled)
        {
          mix.reverb_left[frame] += left;
          mix.reverb_right[frame] += right;
        }
      }

      voice.last_volume = volumes[frame - 1];
      voice.counter.bits = position;
      if (position >= BLOCK_END)
        FinishBlock(voice, voice_index, false);
    }
  }

  return true;
}

void SPU::UpdateNoise()
{
  // A new level comes after (20000h >> shift) / (4 + step) frames. This counts in parts that don't depend on the rate,
  // so that another rate has its effect at once and not when the time of the last one is over.
  static constexpr uint32_t PERIOD = 0x20000;
  m_noise_phase += (4u + (m_SPUCNT.noise_clock & 3u)) << (m_SPUCNT.noise_clock >> 2);
  if (m_noise_phase < PERIOD)
    return;

  m_noise_phase %= PERIOD;
  const uint32_t parity = ~((m_noise_level >> 15) ^ (m_noise_level >> 12) ^ (m_noise_level >> 11) ^ (m_noise_level >> 10));
  m_noise_level = (m_noise_level << 1) | (parity & 1u);
}

/************************************************************************/
/* Reverb algorithm from Mednafen-PSX                                   */
/************************************************************************/

uint32_t SPU::ReverbMemoryAddress(uint32_t address) const
{
  // Ensures address does not leave the reverb work area.
  static constexpr uint32_t MASK = (RAM_SIZE - 1) / 2;
  uint32_t offset = m_reverb_current_address + (address & MASK);
  offset += m_reverb_base_address & ((int32_t)(offset << 13) >> 31);

  // We address RAM in bytes. TODO: Change this to words.
  return (offset & MASK) * 2u;
}

const SPU::ReverbPlaces& SPU::GetReverbPlaces()
{
  using P = ReverbPlaces;
  P& places = m_reverb_places;
  if (places.known)
    return places;

  static constexpr uint32_t SAMPLES = RAM_SIZE / 2;
  const ReverbRegisters& r = m_reverb_registers;
  const auto offset = [](uint32_t address, uint32_t add = 0) { return ((address << 2) + add) & (SAMPLES - 1); };
  for (uint32_t side = 0; side < 2; side++)
  {
    uint32_t* const read = &places.offsets[P::Read(side, 0)];
    read[P::ACC_A] = offset(r.ACC_SRC_A[side]);
    read[P::ACC_B] = offset(r.ACC_SRC_B[side]);
    read[P::ACC_C] = offset(r.ACC_SRC_C[side]);
    read[P::ACC_D] = offset(r.ACC_SRC_D[side]);
    read[P::FB_A] = offset(uint32_t(r.MIX_DEST_A[side]) - r.FB_SRC_A);
    read[P::FB_B] = offset(uint32_t(r.MIX_DEST_B[side]) - r.FB_SRC_B);
    uint32_t* const write = &places.offsets[P::Write(side, 0)];
    write[P::SRC_A] = offset(r.IIR_SRC_A[side]);
    write[P::SRC_B] = offset(r.IIR_SRC_B[side ^ 1]);
    write[P::LAST_A] = offset(r.IIR_DEST_A[side], ~0u);
    write[P::LAST_B] = offset(r.IIR_DEST_B[side], ~0u);
    write[P::DEST_A] = offset(r.IIR_DEST_A[side]);
    write[P::DEST_B] = offset(r.IIR_DEST_B[side]);
    write[P::MIX_A] = offset(r.MIX_DEST_A[side]);
    write[P::MIX_B] = offset(r.MIX_DEST_B[side]);
  }

  // The work area goes from its start to the end of the memory. The capture buffers are at the start of the memory.
  const int32_t size = static_cast<int32_t>(SAMPLES - m_reverb_base_address);
  const bool clear = m_reverb_base_address >= (CAPTURE_BUFFER_SIZE_PER_CHANNEL * 4) / 2;
  const auto inside = [&](uint32_t begin, uint32_t end) {
    return clear && std::all_of(&places.offsets[begin], places.offsets.data() + end,
                                [&](uint32_t value) { return value <= static_cast<uint32_t>(size); });
  };
  places.reads_inside = inside(0, P::SRC_A);
  places.all_inside = places.reads_inside && inside(P::SRC_A, P::COUNT);

  // Four steps at once read and write in another order. That is the same as long as nothing else comes to a place
  // within three steps of a write. Only the step before is known to: ReverbFourSteps() hands it on by itself.
  places.independent = true;
  for (uint32_t side = 0; side < 2; side++)
  {
    for (const uint32_t place : {P::DEST_A, P::DEST_B, P::MIX_A, P::MIX_B})
    {
      const uint32_t write = P::Write(side, place);
      for (uint32_t other = 0; other < P::COUNT; other++)
      {
        if (other == write || (place <= P::DEST_B && other == write - (P::DEST_A - P::LAST_A)))
          continue;
        const int32_t distance = static_cast<int32_t>(places.offsets[write]) - static_cast<int32_t>(places.offsets[other]);
        for (const int32_t round : {-size, 0, size})
          places.independent &= std::abs(distance + round) > 3;
      }
    }
  }

  places.known = true;
  return places;
}

// Zeroes optimized out; middle removed too(it's 16384)
static constexpr int16_t s_reverb_resample_coefficients[20] = {
  -1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246, 10246, -2960, 1332, -616, 266, -103, 35, -10, 2, -1,
};

ALWAYS_INLINE static int32_t Reverb4422(const int16_t* src)
{
  // 32-bits is adequate(it won't overflow)
  int32x4_t sum = vdupq_n_s32(0);
  for (uint32_t i = 0; i < 16; i += 8)
  {
    const int16x8_t coefficients = vld1q_s16(&s_reverb_resample_coefficients[i]);
    const int16x8_t samples = vld2q_s16(&src[i * 2]).val[0];
    sum = vmlal_high_s16(vmlal_s16(sum, vget_low_s16(coefficients), vget_low_s16(samples)), coefficients, samples);
  }
  sum = vmlal_s16(sum, vld1_s16(&s_reverb_resample_coefficients[16]), vld2_s16(&src[32]).val[0]);

  // Middle non-zero
  int32_t out = vaddvq_s32(sum) + 0x4000 * src[19];
  out >>= 15;
  return std::clamp<int32_t>(out, -32768, 32767);
}

template<bool phase>
ALWAYS_INLINE static int32_t Reverb2244(const int16_t* src)
{
  // Middle non-zero
  if (phase)
    return src[9];
  // 32-bits is adequate(it won't overflow)
  int32x4_t sum = vdupq_n_s32(0);
  for (uint32_t i = 0; i < 16; i += 8)
  {
    const int16x8_t coefficients = vld1q_s16(&s_reverb_resample_coefficients[i]);
    const int16x8_t samples = vld1q_s16(&src[i]);
    sum = vmlal_high_s16(vmlal_s16(sum, vget_low_s16(coefficients), vget_low_s16(samples)), coefficients, samples);
  }
  sum = vmlal_s16(sum, vld1_s16(&s_reverb_resample_coefficients[16]), vld1_s16(&src[16]));
  int32_t out = vaddvq_s32(sum) >> 14;
  out = std::clamp<int32_t>(out, -32768, 32767);
  return out;
}

ALWAYS_INLINE static int16_t ReverbSat(int32_t val)
{
  return static_cast<int16_t>(std::clamp<int32_t>(val, -0x8000, 0x7FFF));
}

ALWAYS_INLINE static int16_t ReverbNeg(int16_t samp)
{
  if (samp == -32768)
    return 0x7FFF;
  return -samp;
}

ALWAYS_INLINE static int32_t IIASM(const int16_t IIR_ALPHA, const int16_t insamp)
{
  if (IIR_ALPHA == -32768)
  {
    if (insamp == -32768)
      return 0;
    return insamp * -65536;
  }
  return insamp * (32768 - IIR_ALPHA);
}

ALWAYS_INLINE void SPU::ReverbStep(const ReverbPointers& places, uint32_t step, const int16_t (&in)[2], int16_t (&out)[2]) const
{
  using P = ReverbPlaces;
  const ReverbRegisters& r = m_reverb_registers;
  // TODO: This should check interrupts.
  const auto read = [&](uint32_t place) -> int32_t { return places[place][step]; };
  const auto write = [&](uint32_t place, int16_t value) { places[place][step] = value; };

  for (uint32_t side = 0; side < 2; side++)
  {
    if (m_SPUCNT.reverb_master_enable)
    {
      const int32_t input = (in[side] * r.IN_COEF[side]) >> 14;
      const int16_t IIR_INPUT_A = ReverbSat((((read(P::Write(side, P::SRC_A)) * r.IIR_COEF) >> 14) + input) >> 1);
      const int16_t IIR_INPUT_B = ReverbSat((((read(P::Write(side, P::SRC_B)) * r.IIR_COEF) >> 14) + input) >> 1);
      const int16_t LAST_A = static_cast<int16_t>(read(P::Write(side, P::LAST_A)));
      const int16_t LAST_B = static_cast<int16_t>(read(P::Write(side, P::LAST_B)));
      const int16_t IIR_A =
        ReverbSat((((IIR_INPUT_A * r.IIR_ALPHA) >> 14) + (IIASM(r.IIR_ALPHA, LAST_A) >> 14)) >> 1);
      const int16_t IIR_B =
        ReverbSat((((IIR_INPUT_B * r.IIR_ALPHA) >> 14) + (IIASM(r.IIR_ALPHA, LAST_B) >> 14)) >> 1);
      write(P::Write(side, P::DEST_A), IIR_A);
      write(P::Write(side, P::DEST_B), IIR_B);
    }

    const int32_t ACC = ((read(P::Read(side, P::ACC_A)) * r.ACC_COEF_A) >> 14) +
                        ((read(P::Read(side, P::ACC_B)) * r.ACC_COEF_B) >> 14) +
                        ((read(P::Read(side, P::ACC_C)) * r.ACC_COEF_C) >> 14) +
                        ((read(P::Read(side, P::ACC_D)) * r.ACC_COEF_D) >> 14);

    const int32_t FB_A = read(P::Read(side, P::FB_A));
    const int32_t FB_B = read(P::Read(side, P::FB_B));
    const int16_t MDA = ReverbSat((ACC + ((FB_A * ReverbNeg(r.FB_ALPHA)) >> 14)) >> 1);
    const int16_t MDB =
      ReverbSat(FB_A + ((((MDA * r.FB_ALPHA) >> 14) + ((FB_B * ReverbNeg(r.FB_X)) >> 14)) >> 1));
    out[side] = ReverbSat(FB_B + ((MDB * r.FB_X) >> 15));

    if (m_SPUCNT.reverb_master_enable)
    {
      write(P::Write(side, P::MIX_A), MDA);
      write(P::Write(side, P::MIX_B), MDB);
    }
  }
}

ALWAYS_INLINE void SPU::ReverbFourSteps(const ReverbPointers& places, uint32_t step, const int16_t* const (&in)[2],
                                        int16_t* const (&out)[2]) const
{
  // ReverbStep() for four samples that follow each other.
  using P = ReverbPlaces;
  const ReverbRegisters& r = m_reverb_registers;
  const auto read = [&](uint32_t place) { return vld1_s16(&places[place][step]); };
  const auto write = [&](uint32_t place, int16x4_t value) { vst1_s16(&places[place][step], value); };
  const auto multiply = [](int16x4_t value, int16_t coefficient) {
    return vshrq_n_s32(vmull_n_s16(value, coefficient), 14);
  };

  if (m_SPUCNT.reverb_master_enable)
  {
    int32x4_t filters[4];
    for (uint32_t side = 0; side < 2; side++)
    {
      const int32x4_t input = multiply(vld1_s16(&in[side][step]), r.IN_COEF[side]);
      for (uint32_t i = 0; i < 2; i++)
      {
        const int32x4_t source = multiply(read(P::Write(side, P::SRC_A + i)), r.IIR_COEF);
        filters[side * 2 + i] = multiply(vqmovn_s32(vhaddq_s32(source, input)), r.IIR_ALPHA);
      }
    }

    // Each step of these filters needs the one before, so here the four filters go side by side.
    const int32x4x2_t low = vtrnq_s32(filters[0], filters[1]);
    const int32x4x2_t high = vtrnq_s32(filters[2], filters[3]);
    const int32x4_t steps[4] = {
      vcombine_s32(vget_low_s32(low.val[0]), vget_low_s32(high.val[0])),
      vcombine_s32(vget_low_s32(low.val[1]), vget_low_s32(high.val[1])),
      vcombine_s32(vget_high_s32(low.val[0]), vget_high_s32(high.val[0])),
      vcombine_s32(vget_high_s32(low.val[1]), vget_high_s32(high.val[1])),
    };
    int16x4_t last = vld1_dup_s16(&places[P::Write(0, P::LAST_A)][step]);
    last = vld1_lane_s16(&places[P::Write(0, P::LAST_B)][step], last, 1);
    last = vld1_lane_s16(&places[P::Write(1, P::LAST_A)][step], last, 2);
    last = vld1_lane_s16(&places[P::Write(1, P::LAST_B)][step], last, 3);
    int16x4_t results[4];
    const int32_t rest = 32768 - r.IIR_ALPHA;
    for (uint32_t i = 0; i < 4; i++)
    {
      last = vqmovn_s32(vhaddq_s32(steps[i], vshrq_n_s32(vmulq_n_s32(vmovl_s16(last), rest), 14)));
      results[i] = last;
    }
    const int16x4x2_t first = vtrn_s16(results[0], results[1]);
    const int16x4x2_t second = vtrn_s16(results[2], results[3]);
    const int32x2x2_t filters_a = vtrn_s32(vreinterpret_s32_s16(first.val[0]), vreinterpret_s32_s16(second.val[0]));
    const int32x2x2_t filters_b = vtrn_s32(vreinterpret_s32_s16(first.val[1]), vreinterpret_s32_s16(second.val[1]));
    write(P::Write(0, P::DEST_A), vreinterpret_s16_s32(filters_a.val[0]));
    write(P::Write(0, P::DEST_B), vreinterpret_s16_s32(filters_b.val[0]));
    write(P::Write(1, P::DEST_A), vreinterpret_s16_s32(filters_a.val[1]));
    write(P::Write(1, P::DEST_B), vreinterpret_s16_s32(filters_b.val[1]));
  }

  for (uint32_t side = 0; side < 2; side++)
  {
    const int32x4_t ACC = vaddq_s32(vaddq_s32(multiply(read(P::Read(side, P::ACC_A)), r.ACC_COEF_A),
                                              multiply(read(P::Read(side, P::ACC_B)), r.ACC_COEF_B)),
                                    vaddq_s32(multiply(read(P::Read(side, P::ACC_C)), r.ACC_COEF_C),
                                              multiply(read(P::Read(side, P::ACC_D)), r.ACC_COEF_D)));
    const int16x4_t FB_A = read(P::Read(side, P::FB_A));
    const int16x4_t FB_B = read(P::Read(side, P::FB_B));
    const int16x4_t MDA = vqmovn_s32(vhaddq_s32(ACC, multiply(FB_A, ReverbNeg(r.FB_ALPHA))));
    const int16x4_t MDB = vqmovn_s32(
      vaddw_s16(vhaddq_s32(multiply(MDA, r.FB_ALPHA), multiply(FB_B, ReverbNeg(r.FB_X))), FB_A));
    vst1_s16(&out[side][step], vqmovn_s32(vaddw_s16(vshrq_n_s32(vmull_n_s16(MDB, r.FB_X), 15), FB_B)));

    if (m_SPUCNT.reverb_master_enable)
    {
      write(P::Write(side, P::MIX_A), MDA);
      write(P::Write(side, P::MIX_B), MDB);
    }
  }
}

ALWAYS_INLINE void SPU::AdvanceReverb(uint32_t num_steps)
{
  m_reverb_current_address = (m_reverb_current_address + num_steps) & 0x3FFFFu;
  if (m_reverb_current_address == 0)
    m_reverb_current_address = m_reverb_base_address;
}

void SPU::ReverbSteps(uint32_t num_steps, const int16_t* const (&in)[2], int16_t* const (&out)[2])
{
  // Only while nothing leaves the work area.
  static constexpr uint32_t SAMPLES = RAM_SIZE / 2;
  const ReverbPlaces& places = GetReverbPlaces();
  const uint32_t num_places = m_SPUCNT.reverb_master_enable ? ReverbPlaces::COUNT : ReverbPlaces::SRC_A;
  // With this factor alone the product of the filter could be too large.
  const bool four_steps =
    !m_SPUCNT.reverb_master_enable || (places.independent && m_reverb_registers.IIR_ALPHA != -32768);

  int16_t* const ram = reinterpret_cast<int16_t*>(m_ram.data());
  for (uint32_t done = 0; done < num_steps;)
  {
    // Up to the first place that comes to the end of the work area and goes back to its start.
    ReverbPointers pointers;
    uint32_t run = std::min(num_steps - done, SAMPLES - m_reverb_current_address);
    for (uint32_t i = 0; i < num_places; i++)
    {
      uint32_t position = m_reverb_current_address + places.offsets[i];
      position -= (position >= SAMPLES) ? (SAMPLES - m_reverb_base_address) : 0;
      run = std::min(run, SAMPLES - position);
      pointers[i] = &ram[position];
    }

    const int16_t* const run_in[2] = {in[0] + done, in[1] + done};
    int16_t* const run_out[2] = {out[0] + done, out[1] + done};
    uint32_t step = 0;
    if (four_steps)
    {
      for (; step + 4 <= run; step += 4)
        ReverbFourSteps(pointers, step, run_in, run_out);
    }
    for (; step < run; step++)
    {
      int16_t step_out[2];
      ReverbStep(pointers, step, {run_in[0][step], run_in[1][step]}, step_out);
      run_out[0][step] = step_out[0];
      run_out[1][step] = step_out[1];
    }

    AdvanceReverb(run);
    done += run;
  }
}

void SPU::ProcessReverb(int16_t left_in, int16_t right_in, int32_t* left_out, int32_t* right_out)
{
  m_reverb_downsample_buffer[0][m_reverb_resample_buffer_position | 0x00] = left_in;
  m_reverb_downsample_buffer[0][m_reverb_resample_buffer_position | 0x40] = left_in;
  m_reverb_downsample_buffer[1][m_reverb_resample_buffer_position | 0x00] = right_in;
  m_reverb_downsample_buffer[1][m_reverb_resample_buffer_position | 0x40] = right_in;

  int32_t out[2];
  if (m_reverb_resample_buffer_position & 1u)
  {
    int16_t downsampled[2];
    for (unsigned lr = 0; lr < 2; lr++)
    {
      downsampled[lr] = static_cast<int16_t>(
        Reverb4422(&m_reverb_downsample_buffer[lr][(m_reverb_resample_buffer_position - 38) & 0x3F]));
    }

    const ReverbPlaces& places = GetReverbPlaces();
    ReverbPointers pointers;
    for (uint32_t i = 0; i < ReverbPlaces::COUNT; i++)
      pointers[i] = reinterpret_cast<int16_t*>(&m_ram[ReverbMemoryAddress(places.offsets[i])]);
    int16_t step_out[2];
    ReverbStep(pointers, 0, downsampled, step_out);
    AdvanceReverb(1);

    for (unsigned lr = 0; lr < 2; lr++)
    {
      m_reverb_upsample_buffer[lr][(m_reverb_resample_buffer_position >> 1) | 0x20] =
        m_reverb_upsample_buffer[lr][m_reverb_resample_buffer_position >> 1] = step_out[lr];
      out[lr] =
        Reverb2244<false>(&m_reverb_upsample_buffer[lr][((m_reverb_resample_buffer_position >> 1) - 19) & 0x1F]);
    }
  }
  else
  {
    for (unsigned lr = 0; lr < 2; lr++)
      out[lr] = Reverb2244<true>(&m_reverb_upsample_buffer[lr][((m_reverb_resample_buffer_position >> 1) - 19) & 0x1F]);
  }

  m_reverb_resample_buffer_position = (m_reverb_resample_buffer_position + 1) & 0x3F;

  *left_out = ApplyVolume(out[0], m_reverb_registers.vLOUT);
  *right_out = ApplyVolume(out[1], m_reverb_registers.vROUT);
}

void SPU::ProcessReverb(uint32_t num_frames, const int16_t* const (&in)[2], int16_t* const (&out)[2])
{
  // The same for many frames: first all of the input goes to 22050 Hz, then the reverb runs, then all of it goes back.
  // The buffers of both filters are rings; here they are laid out in a line with what was in them in front.
  static constexpr uint32_t MAX_FRAMES = VoiceMix::MAX_FRAMES;
  static constexpr uint32_t MAX_STEPS = MAX_FRAMES / 2;
  const uint32_t position = static_cast<uint32_t>(m_reverb_resample_buffer_position);
  const uint32_t first_step_frame = (position & 1u) ^ 1u;
  const uint32_t num_steps = (num_frames + (position & 1u)) / 2;

  int16_t downsampled[2][MAX_STEPS + 1];
  int16_t upsampled[2][19 + MAX_STEPS + 8];
  for (uint32_t side = 0; side < 2; side++)
  {
    int16_t line[38 + MAX_FRAMES + 2]; // the filter loads a sample more than it uses
    for (uint32_t i = 0; i < 38; i++)
      line[i] = m_reverb_downsample_buffer[side][(position + i - 38) & 0x3F];
    std::memcpy(&line[38], in[side], num_frames * sizeof(int16_t));
    for (uint32_t i = 0; i < num_steps; i++)
      downsampled[side][i] = static_cast<int16_t>(Reverb4422(&line[first_step_frame + i * 2]));
    for (uint32_t i = 0; i < num_frames; i++)
    {
      const uint32_t index = (position + i) & 0x3F;
      m_reverb_downsample_buffer[side][index] = m_reverb_downsample_buffer[side][index | 0x40] = in[side][i];
    }
    std::memcpy(upsampled[side], &m_reverb_upsample_buffer[side][((position >> 1) - 19) & 0x1F], 19 * sizeof(int16_t));
  }

  if (num_steps > 0)
    ReverbSteps(num_steps, {downsampled[0], downsampled[1]}, {&upsampled[0][19], &upsampled[1][19]});

  for (uint32_t side = 0; side < 2; side++)
  {
    for (uint32_t i = 0; i < num_steps; i++)
    {
      const uint32_t index = ((position >> 1) + i) & 0x1F;
      m_reverb_upsample_buffer[side][index] = m_reverb_upsample_buffer[side][index | 0x20] = upsampled[side][19 + i];
    }
    for (uint32_t i = first_step_frame, step = 0; i < num_frames; i += 2, step++)
      out[side][i] = static_cast<int16_t>(Reverb2244<false>(&upsampled[side][step]));
    for (uint32_t i = first_step_frame ^ 1u, step = first_step_frame ^ 1u; i < num_frames; i += 2, step++)
      out[side][i] = static_cast<int16_t>(Reverb2244<true>(&upsampled[side][step]));
  }

  m_reverb_resample_buffer_position = static_cast<int32_t>((position + num_frames) & 0x3F);
}

bool SPU::FinishMix(const VoiceMix& mix, uint32_t num_frames, int16_t* output)
{
  const ReverbPlaces& places = GetReverbPlaces();
  if (!(m_SPUCNT.reverb_master_enable ? places.all_inside : places.reads_inside))
    return false;

  // A vector may write a few samples past the last frame.
  static constexpr uint32_t MAX_FRAMES = VoiceMix::MAX_FRAMES;
  int16_t cd[2][MAX_FRAMES];
  for (uint32_t i = 0; i < num_frames; i++)
    std::tie(cd[0][i], cd[1][i]) = GetCDFrame();

  alignas(16) int32_t sums[2][MAX_FRAMES];
  int16_t reverb_in[2][MAX_FRAMES];
  const int32_t* const voices[2] = {mix.left.data(), mix.right.data()};
  const int32_t* const reverb_voices[2] = {mix.reverb_left.data(), mix.reverb_right.data()};
  const int16_t cd_volumes[2] = {m_cd_audio_volume_left, m_cd_audio_volume_right};
  const int32x4_t voice_mask = vdupq_n_s32(m_SPUCNT.mute_n ? -1 : 0);
  const int32x4_t cd_mask = vdupq_n_s32(m_SPUCNT.cd_audio_enable ? -1 : 0);
  const int32x4_t cd_reverb_mask = vdupq_n_s32((m_SPUCNT.cd_audio_enable && m_SPUCNT.cd_audio_reverb) ? -1 : 0);
  for (uint32_t side = 0; side < 2; side++)
  {
    for (uint32_t i = 0; i < num_frames; i += 4)
    {
      const int32x4_t cd_audio = vshrq_n_s32(vmull_n_s16(vld1_s16(&cd[side][i]), cd_volumes[side]), 15);
      vst1q_s32(&sums[side][i],
                vaddq_s32(vandq_s32(vld1q_s32(&voices[side][i]), voice_mask), vandq_s32(cd_audio, cd_mask)));
      vst1_s16(&reverb_in[side][i],
               vqmovn_s32(vaddq_s32(vld1q_s32(&reverb_voices[side][i]), vandq_s32(cd_audio, cd_reverb_mask))));
    }
  }

  int16_t reverb_out[2][MAX_FRAMES];
  ProcessReverb(num_frames, {reverb_in[0], reverb_in[1]}, {reverb_out[0], reverb_out[1]});

  int16_t sounds[2][MAX_FRAMES];
  const int16_t reverb_volumes[2] = {m_reverb_registers.vLOUT, m_reverb_registers.vROUT};
  for (uint32_t side = 0; side < 2; side++)
  {
    for (uint32_t i = 0; i < num_frames; i += 4)
    {
      const int32x4_t reverb = vshrq_n_s32(vmull_n_s16(vld1_s16(&reverb_out[side][i]), reverb_volumes[side]), 15);
      vst1_s16(&sounds[side][i], vqmovn_s32(vaddq_s32(vld1q_s32(&sums[side][i]), reverb)));
    }
  }

  // A maximum volume should not overflow here because both are 16-bit values.
  if (!m_main_volume_left.envelope_active && !m_main_volume_right.envelope_active)
  {
    const int16_t left_volume = m_main_volume_left.current_level;
    const int16_t right_volume = m_main_volume_right.current_level;
    uint32_t i = 0;
    for (; i + 4 <= num_frames; i += 4)
    {
      const int16x4x2_t frames = {vshrn_n_s32(vmull_n_s16(vld1_s16(&sounds[0][i]), left_volume), 15),
                                  vshrn_n_s32(vmull_n_s16(vld1_s16(&sounds[1][i]), right_volume), 15)};
      vst2_s16(&output[i * 2], frames);
    }
    for (; i < num_frames; i++)
    {
      output[i * 2 + 0] = static_cast<int16_t>(ApplyVolume(sounds[0][i], left_volume));
      output[i * 2 + 1] = static_cast<int16_t>(ApplyVolume(sounds[1][i], right_volume));
    }
  }
  else
  {
    for (uint32_t i = 0; i < num_frames; i++)
    {
      output[i * 2 + 0] = static_cast<int16_t>(ApplyVolume(sounds[0][i], m_main_volume_left.current_level));
      output[i * 2 + 1] = static_cast<int16_t>(ApplyVolume(sounds[1][i], m_main_volume_right.current_level));
      m_main_volume_left.Tick(m_main_volume_left_reg);
      m_main_volume_right.Tick(m_main_volume_right_reg);
    }
  }

  for (uint32_t i = 0; i < num_frames; i++)
  {
    WriteToCaptureBuffers(cd[0][i], cd[1][i], static_cast<int16_t>(Clamp16(mix.volumes[1][i])),
                          static_cast<int16_t>(Clamp16(mix.volumes[3][i])));
  }
  return true;
}

void SPU::Execute(TickCount ticks)
{
  uint32_t remaining_frames;
  if (g_settings.cpu_overclock_active)
  {
    // (X * D) / N / 768 -> (X * D) / (N * 768)
    const uint64_t num = (static_cast<uint64_t>(ticks) * g_settings.cpu_overclock_denominator) + static_cast<uint32_t>(m_ticks_carry);
    remaining_frames = static_cast<uint32_t>(num / m_cpu_tick_divider);
    m_ticks_carry = static_cast<TickCount>(num % m_cpu_tick_divider);
  }
  else
  {
    remaining_frames = static_cast<uint32_t>((ticks + m_ticks_carry) / SYSCLK_TICKS_PER_SPU_TICK);
    m_ticks_carry = (ticks + m_ticks_carry) % SYSCLK_TICKS_PER_SPU_TICK;
  }

  if (!m_audio_stream->IsSilent())
    m_frames_to_upload += remaining_frames;
  m_capture_frames += remaining_frames;
  m_SPUSTAT.second_half_capture_buffer =
    (m_capture_frames * sizeof(int16_t)) % CAPTURE_BUFFER_SIZE_PER_CHANNEL >= (CAPTURE_BUFFER_SIZE_PER_CHANNEL / 2);

  while (remaining_frames > 0)
  {
    const uint32_t num_frames = std::min(remaining_frames, CD_QUEUE_SIZE / 2);
    const uint32_t num_cd_frames = std::min(num_frames, g_cdrom.GetNumAudioFrames());
    remaining_frames -= num_frames;

    // The place for them is free once the frames before are done.
    if (num_cd_frames > 0)
    {
      m_cd_waiting = (IsBusy() ? m_cd_waiting : 0) + num_cd_frames;
      if (m_cd_waiting > CD_QUEUE_SIZE)
      {
        FinishWork();
        m_cd_waiting = num_cd_frames;
      }
      for (uint32_t i = 0; i < num_cd_frames; i++)
      {
        const auto [left, right] = g_cdrom.GetAudioFrame();
        m_cd_frames[m_cd_written++ % CD_QUEUE_SIZE] =
          static_cast<uint32_t>(static_cast<uint16_t>(left)) | (static_cast<uint32_t>(static_cast<uint16_t>(right)) << 16);
      }
    }

    if (IsBusy() || (num_frames >= MIN_FRAMES_FOR_THREAD && CanUseThread()))
      GiveWork({Work::Type::Frames, static_cast<uint16_t>(num_cd_frames), num_frames});
    else
      RunFrames(num_frames, num_cd_frames);
  }
}

bool SPU::CanUseThread() const
{
  // An interrupt has to come in the frame that raises it.
  return IsUsingThread() && !m_SPUCNT.irq9_enable && g_settings.spu_thread && g_settings.audio_fast_hook;
}

void SPU::DoWork(const Work& work)
{
  switch (work.type)
  {
    case Work::Type::Frames:
      RunFrames(work.value, work.offset);
      break;

    case Work::Type::Register:
      WriteFrameRegister(work.offset, static_cast<uint16_t>(work.value));
      break;

    case Work::Type::Upload:
      m_audio_stream->UploadToFrontend(work.value != 0);
      m_uploads_done.store(m_uploads_done.load(std::memory_order_relaxed) + 1, std::memory_order_release);
      break;
  }
}

void SPU::UploadToFrontend(bool wanted)
{
  if (!m_audio_stream)
    return;

  m_frames_in_upload = wanted ? m_frames_to_upload : 0;
  m_frames_to_upload = 0;
  m_uploads_given++;

  if (TakeWaited())
    m_mix_ahead_frames = FRAMES_AFTER_WAIT;
  else if (m_mix_ahead_frames > 0)
    m_mix_ahead_frames--;

  // The frontend resamples it, so this is worth it too, but not to wake the thread.
  const Work work = {Work::Type::Upload, 0, wanted};
  if (IsBusy() || (CanUseThread() && IsThreadAwake()))
    GiveWork(work);
  else
    DoWork(work);
}

std::tuple<int16_t, int16_t> SPU::GetCDFrame()
{
  if (m_cd_frames_left == 0)
    return {int16_t(0), int16_t(0)};

  m_cd_frames_left--;
  const uint32_t frame = m_cd_frames[m_cd_read++ % CD_QUEUE_SIZE];
  return {static_cast<int16_t>(static_cast<uint16_t>(frame)), static_cast<int16_t>(static_cast<uint16_t>(frame >> 16))};
}

void SPU::RunFrames(uint32_t remaining_frames, uint32_t num_cd_frames)
{
  m_cd_frames_left = num_cd_frames;

#ifndef NDEBUG
  uint32_t frames_before_irq = IsRAMIRQTimed() ? m_irq_frames : 0;
#endif
  if (IsRAMIRQTimed())
    m_irq_frames -= std::min(m_irq_frames, remaining_frames);

  while (remaining_frames > 0)
  {
    /* With the output buffer full the SPU still has to run; those frames are dropped. */
    int16_t discard_frames[64 * 2];
    int16_t* output_frame_start;
    uint32_t output_frame_space = remaining_frames;
    m_audio_stream->BeginWrite(&output_frame_start, &output_frame_space);
    const bool discard = (output_frame_space == 0);
    if (discard)
    {
      output_frame_start = discard_frames;
      output_frame_space = 64;
    }

    int16_t* output_frame = output_frame_start;
    const uint32_t frames_in_this_batch = std::min(remaining_frames, output_frame_space);
    // With the RAM interrupt on, all reads and writes have to come in their order.
    const bool can_mix = !m_SPUCNT.irq9_enable && !g_settings.spu_mix_every_frame;
    VoiceMix mix;
    uint32_t mix_start = 0, mix_end = 0;
    bool mixed = false;
    for (uint32_t i = 0; i < frames_in_this_batch; i++)
    {
      if (i == mix_end)
      {
        mix_start = i;
        // The keys take effect after the first frame.
        const bool keys_pending = i == 0 && (m_key_off_register != 0 || m_key_on_register != 0);
        const uint32_t num_frames = std::min(frames_in_this_batch - i, VoiceMix::MAX_FRAMES);
        mixed = can_mix && !keys_pending && num_frames >= VoiceMix::MIN_FRAMES && MixVoices(num_frames, mix);
        mix_end = i + (keys_pending ? 1 : num_frames);
        if (mixed && FinishMix(mix, num_frames, output_frame))
        {
          output_frame += num_frames * 2;
          i = mix_end - 1;
          continue;
        }
      }

#ifndef NDEBUG
      const bool irq_possible = IsRAMIRQTriggerable();
#endif
      int32_t left_sum = 0;
      int32_t right_sum = 0;
      int32_t reverb_in_left = 0;
      int32_t reverb_in_right = 0;

      // Cache the per-frame voice flags once and shift them down as we walk
      // the voice array, instead of re-deriving them from each voice index.
      uint32_t noise_mode = m_noise_mode_register;
      uint32_t pitch_modulation_enable = m_pitch_modulation_enable_register & ~1u;
      uint32_t reverb_on_register = m_reverb_on_register;
      const bool irq9_enabled = m_SPUCNT.irq9_enable;
      int32_t voice_1_volume, voice_3_volume;

      if (mixed)
      {
        const uint32_t frame = i - mix_start;
        left_sum = mix.left[frame];
        right_sum = mix.right[frame];
        reverb_in_left = mix.reverb_left[frame];
        reverb_in_right = mix.reverb_right[frame];
        voice_1_volume = mix.volumes[1][frame];
        voice_3_volume = mix.volumes[3][frame];
      }
      else
      {
        const int16_t noise_level = GetVoiceNoiseLevel();
        int32_t previous_voice_last_volume = 0;
        uint32_t voice_index = 0;
        for (Voice& voice : m_voices)
        {
          const auto [left, right] =
            SampleVoice(voice, voice_index, (noise_mode & 1u) != 0, (pitch_modulation_enable & 1u) != 0, irq9_enabled,
                        previous_voice_last_volume, noise_level);
          left_sum += left;
          right_sum += right;

          if (reverb_on_register & 1u)
          {
            reverb_in_left += left;
            reverb_in_right += right;
          }

          previous_voice_last_volume = voice.last_volume;
          noise_mode >>= 1;
          pitch_modulation_enable >>= 1;
          reverb_on_register >>= 1;
          voice_index++;
        }

        // Update noise once per frame.
        UpdateNoise();
        voice_1_volume = m_voices[1].last_volume;
        voice_3_volume = m_voices[3].last_volume;
      }

      if (!m_SPUCNT.mute_n)
      {
        left_sum = 0;
        right_sum = 0;
      }

      // Mix in CD audio.
      const auto [cd_audio_left, cd_audio_right] = GetCDFrame();
      if (m_SPUCNT.cd_audio_enable)
      {
        const int32_t cd_audio_volume_left = ApplyVolume(int32_t(cd_audio_left), m_cd_audio_volume_left);
        const int32_t cd_audio_volume_right = ApplyVolume(int32_t(cd_audio_right), m_cd_audio_volume_right);

        left_sum += cd_audio_volume_left;
        right_sum += cd_audio_volume_right;

        if (m_SPUCNT.cd_audio_reverb)
        {
          reverb_in_left += cd_audio_volume_left;
          reverb_in_right += cd_audio_volume_right;
        }
      }

      // Compute reverb.
      int32_t reverb_out_left, reverb_out_right;
      ProcessReverb(static_cast<int16_t>(Clamp16(reverb_in_left)), static_cast<int16_t>(Clamp16(reverb_in_right)),
                    &reverb_out_left, &reverb_out_right);

      // Mix in reverb.
      left_sum += reverb_out_left;
      right_sum += reverb_out_right;

      // Apply main volume after clamping. A maximum volume should not overflow here because both are 16-bit values.
      *(output_frame++) = static_cast<int16_t>(ApplyVolume(Clamp16(left_sum), m_main_volume_left.current_level));
      *(output_frame++) = static_cast<int16_t>(ApplyVolume(Clamp16(right_sum), m_main_volume_right.current_level));
      m_main_volume_left.Tick(m_main_volume_left_reg);
      m_main_volume_right.Tick(m_main_volume_right_reg);

      // Write to capture buffers.
      WriteToCaptureBuffers(cd_audio_left, cd_audio_right, static_cast<int16_t>(Clamp16(voice_1_volume)),
                            static_cast<int16_t>(Clamp16(voice_3_volume)));
#ifndef NDEBUG
      if (frames_before_irq > 0)
        frames_before_irq--;
      if (irq_possible && !IsRAMIRQTriggerable() && frames_before_irq > 0)
        Log_ErrorPrintf("RAM interrupt at 0x%05X is %u frames too early", m_irq_address * 8u, frames_before_irq);
#endif

      // Key off/on voices after the first frame.
      if (i == 0 && (m_key_off_register != 0 || m_key_on_register != 0))
      {
        uint32_t key_off_register = m_key_off_register;
        m_key_off_register = 0;

        uint32_t key_on_register = m_key_on_register;
        m_key_on_register = 0;

        for (uint32_t voice = 0; voice < NUM_VOICES; voice++)
        {
          if (key_off_register & 1u)
            m_voices[voice].KeyOff();
          key_off_register >>= 1;

          if (key_on_register & 1u)
          {
            m_endx_register &= ~(1u << voice);
            m_voices[voice].KeyOn();
          }
          key_on_register >>= 1;
        }
      }
    }

    if (!discard)
      m_audio_stream->EndWrite(frames_in_this_batch);
    remaining_frames -= frames_in_this_batch;
  }
}

uint32_t SPU::PredictRAMIRQ()
{
  // Follows each voice from block to block, up to the one that reaches the address, or that nobody can tell yet. It
  // may be too early, which only costs time, but never too late.
  uint32_t frames = g_host_interface->GetAudioStream()->GetBufferSize();
  m_irq_pages.fill(0);
  if (!IsRAMIRQTriggerable())
    return frames;
  if (m_key_on_register != 0 || g_settings.spu_irq_every_frame)
    return 1;

  static constexpr uint32_t CAPTURE_BUFFERS_SIZE = CAPTURE_BUFFER_SIZE_PER_CHANNEL * 4;
  const uint32_t irq_ram_address = static_cast<uint32_t>(m_irq_address) * 8;
  if (irq_ram_address < CAPTURE_BUFFERS_SIZE)
  {
    const uint32_t distance = (irq_ram_address - m_capture_buffer_position) & (CAPTURE_BUFFER_SIZE_PER_CHANNEL - 1);
    frames = std::min<uint32_t>(frames, distance / sizeof(int16_t) + 1);
  }

  // Blocks in memory that changes all the time could contain anything by then.
  const uint32_t reverb_ram_address = m_SPUCNT.reverb_master_enable ? (m_reverb_base_address * 2) : RAM_SIZE;

  for (uint32_t i = 0; i < NUM_VOICES; i++)
  {
    static constexpr uint32_t MAX_STEP = 0x3FFF;
    static constexpr uint32_t BLOCK_END = NUM_SAMPLES_PER_ADPCM_BLOCK << 12;

    const Voice& voice = m_voices[i];
    const uint32_t step =
      IsPitchModulationEnabled(i) ? MAX_STEP : std::min<uint32_t>(voice.regs.adpcm_sample_rate, MAX_STEP);
    uint32_t counter = std::min<uint32_t>(voice.counter.bits, BLOCK_END - 1);
    const auto frames_to_block_end = [step, &counter]() {
      const uint32_t count = (BLOCK_END - counter + step - 1) / step;
      counter += count * step - BLOCK_END;
      return count;
    };

    uint16_t address = voice.current_address;
    uint16_t repeat_address = voice.regs.adpcm_repeat_address;
    const auto next_block = [&address, &repeat_address](ADPCMFlags flags) {
      address = flags.loop_end ? static_cast<uint16_t>(repeat_address & ~1u) : static_cast<uint16_t>(address + 2);
    };

    uint32_t frame = 1; // the one that reads the block
    if (voice.has_samples)
    {
      if (step == 0)
        continue;
      frame += frames_to_block_end();
      next_block(voice.current_block_flags);
    }

    while (frame < frames)
    {
      if (address == m_irq_address || static_cast<uint16_t>(address + 1) == m_irq_address)
      {
        frames = frame;
        break;
      }
      if (step == 0)
        break;

      const uint32_t flags_address = static_cast<uint32_t>(address) * 8 + 1;
      frame += frames_to_block_end();
      if (flags_address < CAPTURE_BUFFERS_SIZE || flags_address >= reverb_ram_address)
      {
        frames = std::min(frames, frame);
        break;
      }

      const uint32_t page = flags_address / IRQ_PAGE_SIZE;
      m_irq_pages[page / 64] |= uint64_t(1) << (page % 64);

      const ADPCMFlags flags{m_ram[flags_address]};
      if (flags.loop_start && !voice.ignore_loop_address)
        repeat_address = address;
      next_block(flags);
    }
  }

  return frames;
}

void SPU::ScheduleRAMIRQ()
{
  if (m_irq_frames == 0)
    m_irq_frames = PredictRAMIRQ();

  // The first tick at which Execute() gets to that frame.
  TickCount ticks;
  if (g_settings.cpu_overclock_active)
  {
    const uint64_t num = static_cast<uint64_t>(m_irq_frames) * static_cast<uint32_t>(m_cpu_tick_divider) -
                         static_cast<uint32_t>(m_ticks_carry);
    ticks = static_cast<TickCount>((num + g_settings.cpu_overclock_denominator - 1) /
                                   g_settings.cpu_overclock_denominator);
  }
  else
  {
    ticks = static_cast<TickCount>(m_irq_frames) * SYSCLK_TICKS_PER_SPU_TICK - m_ticks_carry;
  }

  m_tick_event->Schedule(std::max<TickCount>(ticks - m_tick_event->GetTicksSinceLastExecution(), 1));
}

void SPU::InvalidateRAMIRQPrediction()
{
  // Otherwise there is none, and this may be the other thread.
  if (IsRAMIRQTimed())
  {
    m_irq_frames = 0;
    ScheduleRAMIRQ();
  }
}

void SPU::UpdateEventInterval()
{
  // Don't generate more than the audio buffer since in a single slice, otherwise we'll both overflow the buffers when
  // we do write it, and the audio thread will underflow since it won't have enough data it the game isn't messing with
  // the SPU state.
  const uint32_t max_slice_frames = g_host_interface->GetAudioStream()->GetBufferSize();

  // With the RAM interrupt on, each run of the event schedules the next one, and this is only a mark for that.
  const bool irq_timed = IsRAMIRQTimed();
  const uint32_t interval = irq_timed ? 1 : max_slice_frames;
  const TickCount interval_ticks = static_cast<TickCount>(interval) * m_cpu_ticks_per_spu_tick;
  m_irq_frames = 0;
  if (!m_tick_event->IsActive() || m_tick_event->GetInterval() != interval_ticks)
  {
    // Ensure all pending ticks have been executed, since we won't get them back after rescheduling.
    m_tick_event->InvokeEarly(true);
    m_tick_event->SetInterval(interval_ticks);

    TickCount downcount = interval_ticks;
    if (!g_settings.cpu_overclock_active)
      downcount -= m_ticks_carry;

    m_tick_event->Schedule(downcount);
  }

  if (irq_timed)
    ScheduleRAMIRQ();
}
