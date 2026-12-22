#include "common/vulkan/shader_cache.h"
#include "common/io/byte_stream.h"
#include "common/io/file_system.h"
#include "common/util/log.h"
#include "common/vulkan/builders.h"
#include "common/vulkan/context.h"
#include "common/vulkan/util.h"
#include "xxhash.h"

#include <cstring>
#include <optional>
#include <vector>
#include <file/file_path.h>
Log_SetChannel(Vulkan::ShaderCache);

std::unique_ptr<Vulkan::ShaderCache> g_vulkan_shader_cache;

namespace Vulkan {

#pragma pack(push, 4)
struct VK_PIPELINE_CACHE_HEADER
{
  uint32_t header_length;
  uint32_t header_version;
  uint32_t vendor_id;
  uint32_t device_id;
  uint8_t  uuid[VK_UUID_SIZE];
};
#pragma pack(pop)

static bool ValidatePipelineCacheHeader(const VK_PIPELINE_CACHE_HEADER& header)
{
  if (header.header_length < sizeof(VK_PIPELINE_CACHE_HEADER))
  {
    Log_ErrorPrintf("Pipeline cache failed validation: Invalid header length");
    return false;
  }
  if (header.header_version != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
  {
    Log_ErrorPrintf("Pipeline cache failed validation: Invalid header version");
    return false;
  }
  if (header.vendor_id != g_vulkan_context->GetDeviceProperties().vendorID)
  {
    Log_ErrorPrintf("Pipeline cache failed validation: Incorrect vendor ID (file: 0x%X, device: 0x%X)",
                    header.vendor_id, g_vulkan_context->GetDeviceProperties().vendorID);
    return false;
  }
  if (header.device_id != g_vulkan_context->GetDeviceProperties().deviceID)
  {
    Log_ErrorPrintf("Pipeline cache failed validation: Incorrect device ID (file: 0x%X, device: 0x%X)",
                    header.device_id, g_vulkan_context->GetDeviceProperties().deviceID);
    return false;
  }
  if (std::memcmp(header.uuid, g_vulkan_context->GetDeviceProperties().pipelineCacheUUID, VK_UUID_SIZE) != 0)
  {
    Log_ErrorPrintf("Pipeline cache failed validation: Incorrect UUID");
    return false;
  }
  return true;
}

ShaderCache::ShaderCache() = default;

ShaderCache::~ShaderCache()
{
  FlushPipelineCache();
  ClosePipelineCache();
}

void ShaderCache::Create(std::string_view base_path, bool debug)
{
  g_vulkan_shader_cache.reset(new ShaderCache());
  g_vulkan_shader_cache->Open(base_path, debug);
}

void ShaderCache::Destroy()
{
  g_vulkan_shader_cache.reset();
}

void ShaderCache::Open(std::string_view base_path, bool debug)
{
  if (!base_path.empty())
  {
    // Sweep any leftover SPIR-V cache files from earlier builds. The
    // runtime-glslang path is gone, so these are no longer touched -
    // delete them so users do not end up with a stale 0-byte
    // vulkan_shaders.bin sitting on disk forever.
    const std::string legacy = GetLegacyShaderCacheBaseFileName(base_path, debug);
    const std::string legacy_idx = legacy + ".idx";
    const std::string legacy_bin = legacy + ".bin";
    if (path_is_valid(legacy_idx.c_str()))
      filestream_delete(legacy_idx.c_str());
    if (path_is_valid(legacy_bin.c_str()))
      filestream_delete(legacy_bin.c_str());

    m_pipeline_cache_filename = GetPipelineCacheBaseFileName(base_path, debug);
    if (!ReadExistingPipelineCache())
      CreateNewPipelineCache();
  }
  else
  {
    CreateNewPipelineCache();
  }
}

VkPipeline ShaderCache::CreatePipeline(GraphicsPipelineBuilder& builder, bool clear)
{
  std::lock_guard<std::mutex> lock(m_pipeline_cache_mutex);
  m_pipeline_cache_dirty = true;
  return builder.Create(g_vulkan_context->GetDevice(), m_pipeline_cache, clear);
}

VkPipeline ShaderCache::CreatePipelineWithoutWaiting(GraphicsPipelineBuilder& builder, bool* in_cache)
{
  static constexpr uint32_t VENDOR_ID_IMGTEC = 0x1010;

  std::unique_lock<std::mutex> lock(m_pipeline_cache_mutex, std::try_to_lock);
  if (!lock.owns_lock() && g_vulkan_context->GetDeviceProperties().vendorID == VENDOR_ID_IMGTEC)
    lock.lock();

  *in_cache = lock.owns_lock();
  if (!*in_cache)
    return builder.Create(g_vulkan_context->GetDevice(), VK_NULL_HANDLE);

  m_pipeline_cache_dirty = true;
  return builder.Create(g_vulkan_context->GetDevice(), m_pipeline_cache);
}

std::string ShaderCache::GetPipelineCacheBaseFileName(const std::string_view& base_path, bool debug)
{
  std::string base_filename(base_path);
  base_filename += "vulkan_pipelines";
  if (debug)
    base_filename += "_debug";
  base_filename += ".bin";
  return base_filename;
}

std::string ShaderCache::GetLegacyShaderCacheBaseFileName(const std::string_view& base_path, bool debug)
{
  std::string base_filename(base_path);
  base_filename += "vulkan_shaders";
  if (debug)
    base_filename += "_debug";
  return base_filename;
}

bool ShaderCache::CreateNewPipelineCache()
{
  if (!m_pipeline_cache_filename.empty() && path_is_valid(m_pipeline_cache_filename.c_str()))
  {
    Log_WarningPrintf("Removing existing pipeline cache '%s'", m_pipeline_cache_filename.c_str());
    filestream_delete(m_pipeline_cache_filename.c_str());
  }

  const VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, 0, nullptr};
  VkResult res = vkCreatePipelineCache(g_vulkan_context->GetDevice(), &ci, nullptr, &m_pipeline_cache);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreatePipelineCache() failed: ");
    return false;
  }

  return true;
}

bool ShaderCache::ReadExistingPipelineCache()
{
  std::optional<std::vector<uint8_t>> data = FileSystem::ReadBinaryFile(m_pipeline_cache_filename.c_str());
  if (!data.has_value())
    return false;

  if (data->size() < sizeof(VK_PIPELINE_CACHE_HEADER))
  {
    Log_ErrorPrintf("Pipeline cache at '%s' is too small", m_pipeline_cache_filename.c_str());
    return false;
  }

  VK_PIPELINE_CACHE_HEADER header;
  std::memcpy(&header, data->data(), sizeof(header));
  if (!ValidatePipelineCacheHeader(header))
    return false;

  const VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, data->size(),
                                     data->data()};
  VkResult res = vkCreatePipelineCache(g_vulkan_context->GetDevice(), &ci, nullptr, &m_pipeline_cache);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreatePipelineCache() failed: ");
    return false;
  }

  m_saved_hash = XXH3_64bits(data->data(), data->size());
  return true;
}

bool ShaderCache::FlushPipelineCache()
{
  if (m_pipeline_cache_filename.empty())
    return false;

  std::vector<uint8_t> data;
  {
    std::lock_guard<std::mutex> lock(m_pipeline_cache_mutex);
    if (m_pipeline_cache == VK_NULL_HANDLE || !m_pipeline_cache_dirty)
      return false;

    size_t data_size;
    VkResult res = vkGetPipelineCacheData(g_vulkan_context->GetDevice(), m_pipeline_cache, &data_size, nullptr);
    if (res != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData() failed: ");
      return false;
    }

    data.resize(data_size);
    res = vkGetPipelineCacheData(g_vulkan_context->GetDevice(), m_pipeline_cache, &data_size, data.data());
    if (res != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData() (data) failed: ");
      return false;
    }
    data.resize(data_size);
    m_pipeline_cache_dirty = false;
  }

  const uint64_t hash = XXH3_64bits(data.data(), data.size());
  if (hash == m_saved_hash)
    return true;

  std::unique_ptr<ByteStream> stream =
    FileSystem::OpenFile(m_pipeline_cache_filename.c_str(), BYTESTREAM_OPEN_CREATE | BYTESTREAM_OPEN_TRUNCATE |
                                                              BYTESTREAM_OPEN_WRITE | BYTESTREAM_OPEN_ATOMIC_UPDATE |
                                                              BYTESTREAM_OPEN_STREAMED);
  if (!stream || !stream->Write2(data.data(), static_cast<uint32_t>(data.size())) || !stream->Commit())
  {
    if (stream)
      stream->Discard();
    Log_ErrorPrintf("Failed to write pipeline cache to '%s'", m_pipeline_cache_filename.c_str());

    std::lock_guard<std::mutex> lock(m_pipeline_cache_mutex);
    m_pipeline_cache_dirty = true;
    return false;
  }

  Log_InfoPrintf("Saved %zu bytes to '%s'", data.size(), m_pipeline_cache_filename.c_str());
  m_saved_hash = hash;
  return true;
}

void ShaderCache::ClosePipelineCache()
{
  if (m_pipeline_cache == VK_NULL_HANDLE)
    return;

  vkDestroyPipelineCache(g_vulkan_context->GetDevice(), m_pipeline_cache, nullptr);
  m_pipeline_cache = VK_NULL_HANDLE;
}

} // namespace Vulkan
