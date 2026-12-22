#pragma once
#include "vulkan_loader.h"
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace Vulkan {

class GraphicsPipelineBuilder;

// VkPipelineCache wrapper. Historically this class also managed an on-
// disk SPIR-V blob cache populated by runtime glslang invocations on
// shadergen output (vulkan_shaders.bin / vulkan_shaders.idx). That
// SPIR-V cache is gone now that every shader in the Vulkan backend is
// pre-baked into the build at .inc-include time and instantiated via
// Vulkan::EmbeddedShaders::CreateShaderModule. What remains is the
// driver's own pipeline-binary cache (vulkan_pipelines.bin) which is
// still essential - VkPipelineCache feeds the driver's SPIR-V -> GPU
// ISA compiler, and saving it across runs avoids recompiling every
// pipeline on every cold boot.
//
// Open() will also opportunistically delete any leftover vulkan_-
// shaders.bin / vulkan_shaders.idx on disk so users with stale caches
// from earlier builds get them tidied up automatically.
class ShaderCache
{
public:
  ~ShaderCache();

  static void Create(std::string_view base_path, bool debug);
  static void Destroy();

  /// Creates a pipeline with the cache, one at a time: some drivers (PowerVR) fail when two threads do it at once.
  VkPipeline CreatePipeline(GraphicsPipelineBuilder& builder, bool clear = true);

  /// The same for a thread that must not stand still while another one is compiling. The pipeline is then created
  /// without the cache and *in_cache set to false; create it once more elsewhere to have it in the next session.
  VkPipeline CreatePipelineWithoutWaiting(GraphicsPipelineBuilder& builder, bool* in_cache);

  /// Writes the pipeline cache to its file if it has changed. The file is replaced in one step.
  bool FlushPipelineCache();

private:
  ShaderCache();

  static std::string GetPipelineCacheBaseFileName(const std::string_view& base_path, bool debug);
  static std::string GetLegacyShaderCacheBaseFileName(const std::string_view& base_path, bool debug);

  void Open(std::string_view base_path, bool debug);

  bool CreateNewPipelineCache();
  bool ReadExistingPipelineCache();
  void ClosePipelineCache();

  std::string m_pipeline_cache_filename;

  // Hash of what the file holds. Creating a pipeline that is in the cache already changes nothing.
  uint64_t m_saved_hash = 0;

  std::mutex m_pipeline_cache_mutex;
  VkPipelineCache m_pipeline_cache = VK_NULL_HANDLE;
  bool m_pipeline_cache_dirty = false;
};

} // namespace Vulkan

extern std::unique_ptr<Vulkan::ShaderCache> g_vulkan_shader_cache;
