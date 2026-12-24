#pragma once
#include "common/util/heap_array.h"
#include "core/gpu/gpu.h"
#include "core/gpu/gpu_command_thread.h"

/// Stands between the emulation and a hardware renderer, which it runs on a thread of its own. Everything the game can see
/// is here: the registers, the video clock, the queue of commands and what they cost. The renderer gets the drawing with
/// the state it needs, and only has to be waited for when something is read back from VRAM.
class GPU_Threaded final : public GPU, private GPUCommandThread
{
public:
  explicit GPU_Threaded(std::unique_ptr<GPU> renderer);
  ~GPU_Threaded() override;

  bool Initialize(HostDisplay* host_display) override;
  void Reset(bool clear_vram) override;
  bool DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display) override;
  void SetSmallStates(bool enabled) override;
  void UpdateSettings() override;
  void Present(const HostDisplay::FrameInfo& info) override;

  /// For the texture replacements, which belong to the renderer. Only from its thread.
  uint64_t GetVRAMRegionRevision(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom) const override;

protected:
  void ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
  void FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) override;
  void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                  bool check_mask) override;
  void CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) override;
  void DispatchRenderCommand() override;
  void FlushRender() override;
  void ClearDisplay() override;
  void UpdateDisplay() override;

  void DeleteRendererTexture(HostDisplayTexture* texture) override;
  void StartRenderThread() override;
  void StopRenderThread() override;
  void SyncRenderThread() override;

  void HandleCommand(const GPUBackendCommand* cmd) override;

private:
  struct RendererState;
  struct StateCommand;
  struct FillCommand;
  struct UpdateCommand;
  struct CopyCommand;
  struct DrawCommand;
  struct UpdateDisplayCommand;
  struct PresentCommand;
  struct CallCommand;

  /// A new command with the state of the registers as it is now.
  template<typename T>
  T* NewCommand(GPUBackendCommandType type, uint32_t extra_size = 0);

  /// Calls the function where the renderer draws, after everything before it, and returns once it is done.
  template<typename F>
  void CallRenderer(F&& function);

  void ApplyState(const RendererState& state);

  /// What the words of a draw command cost.
  void AddDrawTicks(GPURenderCommand rc, const uint32_t* words, uint32_t num_words);

  /// Everything that a state has of the registers.
  static void CopyRegisters(GPU& to, const GPU& from);
  void SwapFIFOWithRenderer();

  std::unique_ptr<GPU> m_renderer;

  // What was read back. The renderer has its own copy, which it can change while the game still reads this one.
  HeapArray<uint16_t, VRAM_WIDTH * VRAM_HEIGHT> m_vram;

  bool m_flush_pending = false;
  bool m_resetting = false;

  // One frame may wait for its turn while another is drawn and shown.
  uint32_t m_frames_sent = 0;
  std::atomic<uint32_t> m_frames_shown{0};
  Common::Event m_frame_shown_event{true};
};
