#include "core/gpu/texture_replacements.h"
#include "common/io/file_system.h"
#include "common/io/state_wrapper.h"
#include "common/thread/thread_priority.h"
#include "common/util/log.h"
#include "common/util/string_util.h"
#include "core/gpu/gpu.h"
#include "core/system/host_interface.h"
#include "core/system/settings.h"
#include "xxhash.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <file/file_path.h>
#include <iterator>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <utility>
Log_SetChannel(TextureReplacements);

// The pictures of the pages are kept in the size they are shown in, and the uploads to VRAM as they are in the file.
static constexpr size_t TEXTURE_CACHE_BUDGET_BYTES = 256u * 1024u * 1024u;

// VRAM page layout.
static constexpr uint32_t VRAM_PAGE_WIDTH = 64;
static constexpr uint32_t VRAM_PAGE_HEIGHT = 256;
static constexpr uint32_t TEXPAGE_NATIVE_WIDTH = 256;  // expanded texels, all modes
static constexpr uint32_t TEXPAGE_NATIVE_HEIGHT = 256;

static constexpr const char* s_texture_replacement_mode_names[] = {"P4",   "P8",   "C16",   "C16",
                                                                   "STP4", "STP8", "STC16", "STC16"};


TextureReplacements g_texture_replacements;

// EmuCoreR Android frontend hook: when set, replacement textures are read from
// this base directory instead of the core's shader-cache location.
namespace {
std::mutex s_texture_path_override_mutex;
std::string s_texture_path_override;
}  // namespace

void SetTextureReplacementsPathOverride(std::string path)
{
  std::lock_guard<std::mutex> lock(s_texture_path_override_mutex);
  s_texture_path_override = std::move(path);
}

static std::string GetTextureReplacementsPathOverride()
{
  std::lock_guard<std::mutex> lock(s_texture_path_override_mutex);
  return s_texture_path_override;
}

bool TextureReplacementHash::ParseString(const std::string_view& sv)
{
  if (sv.length() != 32)
    return false;

  std::optional<uint64_t> high_value = StringUtil::FromChars<uint64_t>(sv.substr(0, 16), 16);
  std::optional<uint64_t> low_value = StringUtil::FromChars<uint64_t>(sv.substr(16), 16);
  if (!high_value.has_value() || !low_value.has_value())
    return false;

  low = low_value.value();
  high = high_value.value();
  return true;
}

TextureReplacements::TextureReplacements() = default;

TextureReplacements::~TextureReplacements()
{
  StopTextureLoader();
}

void TextureReplacements::SetGameID(std::string game_id)
{
  if (m_game_id == game_id)
    return;

  // While a game runs it is another disc of it, or none in the drive. A pack is mostly there for one of the discs only.
  if (!m_game_id.empty() && (HasTexturePageReplacements() || !m_vram_write_replacements.empty()))
  {
    FileSystem::FindResultsArray files;
    if (game_id.empty() || !FileSystem::FindFiles(GetSourceDirectory(game_id).c_str(), "*",
                                                  FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_RECURSIVE | FILESYSTEM_FIND_NO_SIZES,
                                                  &files))
      return;
  }

  m_game_id = std::move(game_id);
  Reload();
}

const TextureReplacementTexture* TextureReplacements::GetVRAMWriteReplacement(uint32_t x, uint32_t y, uint32_t width,
                                                                              uint32_t height, const void* pixels)
{
  InvalidatePendingVRAMWriteReplacements(x, y, width, height);
  if (m_vram_write_replacements.empty())
    return nullptr;

  const TextureReplacementHash hash = GetVRAMWriteHash(width, height, pixels);

  const auto it = m_vram_write_replacements.find(hash);
  if (it == m_vram_write_replacements.end())
  {
    return nullptr;
  }

  const TextureReplacementTexture* texture = LoadTexture(it->second);
  if (!texture)
  {
    // Still decoding on the worker: the renderer re-applies the replacement at
    // the frame boundary once it lands.
    QueuePendingVRAMWriteReplacement(hash, x, y, width, height);
    return nullptr;
  }

  return texture;
}

void TextureReplacements::QueuePendingVRAMWriteReplacement(const TextureReplacementHash& hash, uint32_t x, uint32_t y,
                                                            uint32_t width, uint32_t height)
{
  if (m_pending_vram_write_replacements.size() >= MAX_PENDING_VRAM_WRITE_REPLACEMENTS)
    m_pending_vram_write_replacements.erase(m_pending_vram_write_replacements.begin());

  m_pending_vram_write_replacements.push_back({hash, x % VRAM_WIDTH, y % VRAM_HEIGHT, width, height});
}

void TextureReplacements::InvalidatePendingVRAMWriteReplacements(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  if (m_pending_vram_write_replacements.empty() || width == 0 || height == 0)
    return;

  const auto overlaps_axis = [](uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size, uint32_t extent) {
    if (a_size == 0 || b_size == 0)
      return false;
    if (a_size >= extent || b_size >= extent)
      return true;
    a %= extent;
    b %= extent;
    return ((b + extent - a) % extent) < a_size || ((a + extent - b) % extent) < b_size;
  };
  m_pending_vram_write_replacements.erase(
    std::remove_if(m_pending_vram_write_replacements.begin(), m_pending_vram_write_replacements.end(),
                   [&](const PendingVRAMWriteReplacement& pending) {
                     return overlaps_axis(x, width, pending.x, pending.width, VRAM_WIDTH) &&
                            overlaps_axis(y, height, pending.y, pending.height, VRAM_HEIGHT);
                   }),
    m_pending_vram_write_replacements.end());
}

bool TextureReplacements::DoMemoryState(StateWrapper& sw)
{
  uint32_t count = static_cast<uint32_t>(m_pending_vram_write_replacements.size());
  sw.Do(&count);
  if (count > MAX_PENDING_VRAM_WRITE_REPLACEMENTS)
    return false;
  if (sw.HasError())
    return false;

  std::vector<PendingVRAMWriteReplacement> restored;
  if (sw.IsReading())
    restored.resize(count);
  auto& pending = sw.IsReading() ? restored : m_pending_vram_write_replacements;
  for (PendingVRAMWriteReplacement& entry : pending)
  {
    sw.Do(&entry.hash.low);
    sw.Do(&entry.hash.high);
    sw.Do(&entry.x);
    sw.Do(&entry.y);
    sw.Do(&entry.width);
    sw.Do(&entry.height);
    if (sw.IsReading() && (entry.x >= VRAM_WIDTH || entry.y >= VRAM_HEIGHT || entry.width == 0 ||
                           entry.width > VRAM_WIDTH || entry.height == 0 || entry.height > VRAM_HEIGHT))
      return false;
  }
  if (sw.HasError())
    return false;
  if (sw.IsReading())
    m_pending_vram_write_replacements.swap(restored);
  return true;
}

void TextureReplacements::CollectReadyVRAMWriteReplacements(std::vector<VRAMWriteReplacementResult>* out)
{
  if (m_pending_vram_write_replacements.empty())
    return;

  // Install anything the decode worker finished since the last boundary.
  DrainLoadedTextures();

  for (auto it = m_pending_vram_write_replacements.begin(); it != m_pending_vram_write_replacements.end();)
  {
    const auto replacement_it = m_vram_write_replacements.find(it->hash);
    if (replacement_it == m_vram_write_replacements.end())
    {
      it = m_pending_vram_write_replacements.erase(it);
      continue;
    }

    const std::string& filename = replacement_it->second;
    const auto cache_it = m_texture_cache.find(filename);
    if (cache_it == m_texture_cache.end())
    {
      // The original request may have been dropped by the queue cap; asking
      // again is cheap and deduplicated internally.
      QueueTextureLoad({filename, 0, 0, false});
      ++it;
      continue;
    }

    if (cache_it->second && cache_it->second->GetWidth() > 0 && cache_it->second->GetHeight() > 0)
    {
      TouchTextureCacheEntry(filename);
      VRAMWriteReplacementResult result;
      result.texture = cache_it->second;
      result.x = it->x;
      result.y = it->y;
      result.width = it->width;
      result.height = it->height;
      out->push_back(std::move(result));
    }

    // A decoded-but-empty image means the file failed to decode; stop retrying.
    it = m_pending_vram_write_replacements.erase(it);
  }
}

void TextureReplacements::Shutdown()
{
  StopTextureLoader();
  ClearTextureCache();
  m_pending_vram_write_replacements.clear();
  m_vram_write_replacements.clear();
  for (auto& entries : m_texpage_replacements)
    entries.clear();
  for (auto& entries : m_texupload_replacements)
    entries.clear();
  m_texupload_replacement_count = 0;
  ClearVRAMWriteRecords();
  ClearHashes();
  m_pack_scale = 0;
  m_pack_number++;
  m_vram = nullptr;
  m_game_id.clear();
}

std::string TextureReplacements::GetSourceDirectory(const std::string& game_id) const
{
  // EmuCoreR: the Android frontend supplies its own texture root so the
  // installed packs and the core share one directory.
  const std::string override_path = GetTextureReplacementsPathOverride();
  if (!override_path.empty())
    return override_path + FS_OSPATH_SEPARATOR_STR + game_id;

  // Use the shader cache path as base for the textures folder
  std::string cache_folder = g_host_interface_storage.GetShaderCacheBasePath();
  return g_host_interface->GetUserDirectoryRelativePath("%s" "textures" FS_OSPATH_SEPARATOR_STR "%s", cache_folder.c_str(), game_id.c_str());
}

TextureReplacementHash TextureReplacements::GetVRAMWriteHash(uint32_t width, uint32_t height, const void* pixels) const
{
  XXH128_hash_t hash = XXH3_128bits(pixels, width * height * sizeof(uint16_t));
  return {hash.low64, hash.high64};
}

void TextureReplacements::Reload()
{
  // A pack may have been replaced in place, including files which failed to
  // decode previously. Filenames alone cannot identify the current images.
  ClearTextureCache();
  m_pending_vram_write_replacements.clear();
  m_vram_write_replacements.clear();
  for (auto& entries : m_texpage_replacements)
    entries.clear();
  for (auto& entries : m_texupload_replacements)
    entries.clear();
  m_texupload_replacement_count = 0;
  ClearVRAMWriteRecords();
  ClearHashes();
  m_pack_scale = 0;
  m_pack_number++;

  if (g_settings.texture_replacements.AnyReplacementsEnabled())
    FindTextures(GetSourceDirectory(m_game_id));

  if (g_settings.texture_replacements.preload_textures)
    PreloadTextures();
}

void TextureReplacements::ClearTextureCache()
{
  m_texture_cache.clear();
  m_texture_lru.clear();
  m_texture_lru_positions.clear();
  m_texture_cache_bytes = 0;
  m_texture_load_pending.clear();

  std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
  m_texture_loader_generation++;
  m_texture_loader_queue.clear();
  m_texture_preload_queue.clear();
  m_texture_loader_completed.clear();
}

void TextureReplacements::ClearHashes()
{
  m_page_hash_cache.clear();
  m_palette_hash_cache.clear();
  m_rect_hash_cache.clear();
}

void TextureReplacements::ClearVRAMWriteRecords()
{
  m_vram_writes.clear();
  m_vram_write_positions.clear();
  m_num_changes++;
}

void TextureReplacements::RecordVRAMWrite(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  // Nothing to match against if the pack has no texupload entries; skip the
  // bookkeeping entirely so packs that don't use them cost nothing.
  if (m_texupload_replacement_count == 0 || !m_vram || width == 0 || height == 0)
    return;

  x %= VRAM_WIDTH;
  y %= VRAM_HEIGHT;
  if (x + width <= VRAM_WIDTH && y + height <= VRAM_HEIGHT)
  {
    AddVRAMWriteRecord(x, y, width, height);
    return;
  }

  // Wrapped uploads are split into per-row/per-column chunks so every record
  // describes a contiguous VRAM rectangle (the same shape the pack hashes).
  const uint32_t first_width = std::min(width, VRAM_WIDTH - x);
  const uint32_t first_height = std::min(height, VRAM_HEIGHT - y);
  const auto add = [this](uint32_t left, uint32_t top, uint32_t w, uint32_t h) {
    if (w > 0 && h > 0)
      AddVRAMWriteRecord(left, top, w, h);
  };
  add(x, y, first_width, first_height);
  add(0, y, width - first_width, first_height);
  add(x, 0, first_width, height - first_height);
  add(0, 0, width - first_width, height - first_height);
}

void TextureReplacements::CopyVRAMWriteRecords(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y,
                                              uint32_t width, uint32_t height)
{
  std::vector<VRAMWriteRecord> copied;
  for (const VRAMWriteRecord& write : m_vram_writes)
  {
    if (write.x >= src_x && write.x + write.width <= src_x + width && write.y >= src_y &&
        write.y + write.height <= src_y + height)
    {
      copied.push_back(write);
    }
  }
  for (const VRAMWriteRecord& write : copied)
    AddVRAMWriteRecord(write.x - src_x + dst_x, write.y - src_y + dst_y, write.width, write.height);
}

void TextureReplacements::AddVRAMWriteRecord(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  const uint64_t key = (static_cast<uint64_t>(x) << 40) | (static_cast<uint64_t>(y) << 30) |
                       (static_cast<uint64_t>(width) << 15) | static_cast<uint64_t>(height);
  const auto known = m_vram_write_positions.find(key);
  if (known != m_vram_write_positions.end())
  {
    m_vram_writes.splice(m_vram_writes.end(), m_vram_writes, known->second);
    return;
  }

  if (m_vram_writes.size() >= MAX_VRAM_WRITE_RECORDS)
  {
    m_vram_write_positions.erase(m_vram_writes.front().key);
    m_vram_writes.pop_front();
  }

  m_vram_writes.push_back(VRAMWriteRecord{key, x, y, width, height});
  m_vram_write_positions.emplace(key, std::prev(m_vram_writes.end()));

  // The write may have left the same words as before, so the content of a page does not tell that there is another
  // rectangle to match in it.
  m_num_changes++;
}

bool TextureReplacements::DoVRAMWriteRecords(StateWrapper& sw)
{
  uint32_t count = static_cast<uint32_t>(m_vram_writes.size());
  sw.DoEx(&count, 62, 0u);
  if (sw.HasError() || count > MAX_VRAM_WRITE_RECORDS)
    return false;

  if (sw.IsWriting())
  {
    for (VRAMWriteRecord& record : m_vram_writes)
    {
      sw.Do(&record.x);
      sw.Do(&record.y);
      sw.Do(&record.width);
      sw.Do(&record.height);
    }
    return !sw.HasError();
  }

  ClearVRAMWriteRecords();
  for (uint32_t i = 0; i < count; i++)
  {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    sw.Do(&x);
    sw.Do(&y);
    sw.Do(&width);
    sw.Do(&height);
    if (sw.HasError() || x >= VRAM_WIDTH || y >= VRAM_HEIGHT || width == 0 || width > VRAM_WIDTH - x || height == 0 ||
        height > VRAM_HEIGHT - y)
    {
      return false;
    }
    if (m_texupload_replacement_count != 0)
      AddVRAMWriteRecord(x, y, width, height);
  }
  return true;
}

void TextureReplacements::TouchTextureCacheEntry(const std::string& filename)
{
  const auto pos = m_texture_lru_positions.find(filename);
  if (pos == m_texture_lru_positions.end())
    return;

  m_texture_lru.splice(m_texture_lru.end(), m_texture_lru, pos->second);
}

void TextureReplacements::EvictTexturesForBudget(size_t incoming_bytes, const std::string& keep_filename)
{
  while ((m_texture_cache_bytes + incoming_bytes) > TEXTURE_CACHE_BUDGET_BYTES && !m_texture_lru.empty())
  {
    const std::string victim = m_texture_lru.front();
    if (victim == keep_filename && m_texture_lru.size() == 1)
      break;

    m_texture_lru.pop_front();
    m_texture_lru_positions.erase(victim);

    const auto it = m_texture_cache.find(victim);
    if (it != m_texture_cache.end())
    {
      m_texture_cache_bytes -= static_cast<size_t>(it->second->GetWidth()) * it->second->GetHeight() * 4;
      m_texture_cache.erase(it);
    }
  }
}

bool TextureReplacements::ParseReplacementFilename(const std::string& filename,
                                                   TextureReplacementHash* replacement_hash,
                                                   ReplacmentType* replacement_type)
{
  const char* extension = std::strrchr(filename.c_str(), '.');
  const char* title = std::strrchr(filename.c_str(), '/');

  if (!title || !extension)
    return false;

  title++;

  const char* hashpart;

  if (StringUtil::Strncasecmp(title, "vram-write-", 11) == 0)
  {
    hashpart = title + 11;
    *replacement_type = ReplacmentType::VRAMWrite;
  }
  else
  {
    return false;
  }

  if (!replacement_hash->ParseString(std::string_view(hashpart, static_cast<size_t>(extension - hashpart))))
    return false;

  extension++;

  bool valid_extension = false;
  for (const char* test_extension : {"png", "jpg", "tga", "bmp"})
  {
    if (StringUtil::Strcasecmp(extension, test_extension) == 0)
    {
      valid_extension = true;
      break;
    }
  }

  return valid_extension;
}

static std::string_view GetFileTitle(const std::string& filename)
{
  const char* file_name = filename.c_str();
  const char* slash = std::strrchr(file_name, '/');
  const char* backslash = std::strrchr(file_name, '\\');
  if (backslash && (!slash || backslash > slash))
    slash = backslash;
  if (slash)
    file_name = slash + 1;

  const char* dot = std::strrchr(file_name, '.');
  return (dot && dot != file_name) ? std::string_view(file_name, static_cast<size_t>(dot - file_name)) :
                                     std::string_view(file_name);
}

bool TextureReplacements::IsSupportedExtension(const std::string_view extension)
{
  for (const char* test_extension : {"png", "jpg", "tga", "bmp"})
  {
    const size_t test_length = std::strlen(test_extension);
    if (extension.size() == test_length &&
        StringUtil::Strncasecmp(extension.data(), test_extension, test_length) == 0)
    {
      return true;
    }
  }

  return false;
}

void TextureReplacements::FindTextures(const std::string& dir)
{
  FileSystem::FindResultsArray files;
  std::array<std::unordered_set<TexturePageReplacementName, TexturePageReplacementNameHash>, 2> known_names;
  // Without the code of a game this is the folder with the packs of all games, and only what lies right in it is for all.
  FileSystem::FindFiles(dir.c_str(), "*",
                        FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_NO_SIZES | (m_game_id.empty() ? 0u : FILESYSTEM_FIND_RECURSIVE),
                        &files);

  // Of pictures over each other the later one is seen, and a folder is listed in any order.
  std::sort(files.begin(), files.end(), [](const auto& lhs, const auto& rhs) { return lhs.FileName < rhs.FileName; });
  const std::string dumps = dir + FS_OSPATH_SEPARATOR_STR "dumps" FS_OSPATH_SEPARATOR_STR;

  for (FILESYSTEM_FIND_DATA& fd : files)
  {
    // What another emulator wrote there are the textures of the game itself.
    if (StringUtil::Strncasecmp(fd.FileName.c_str(), dumps.c_str(), dumps.size()) == 0)
      continue;

    const char* extension = std::strrchr(fd.FileName.c_str(), '.');
    if (!extension || !IsSupportedExtension(std::string_view(extension + 1)))
      continue;

    const std::string_view file_title = GetFileTitle(fd.FileName);

    if (file_title.size() >= 11 && StringUtil::Strncasecmp(file_title.data(), "vram-write-", 11) == 0)
    {
      TextureReplacementHash hash;
      ReplacmentType type;
      if (!ParseReplacementFilename(fd.FileName, &hash, &type))
        continue;

      switch (type)
      {
        case ReplacmentType::VRAMWrite:
        {
          auto it = m_vram_write_replacements.find(hash);
          if (it != m_vram_write_replacements.end())
          {
            Log_WarningPrintf("Duplicate VRAM write replacement: '%s' and '%s'", it->second.c_str(),
                              fd.FileName.c_str());
            continue;
          }

          m_vram_write_replacements.emplace(hash, std::move(fd.FileName));
        }
        break;
      }
      continue;
    }

    const bool is_texpage = (file_title.size() >= 8 && StringUtil::Strncasecmp(file_title.data(), "texpage-", 8) == 0);
    const bool is_texupload =
      (file_title.size() >= 10 && StringUtil::Strncasecmp(file_title.data(), "texupload-", 10) == 0);
    if (!is_texpage && !is_texupload)
      continue;

    TexturePageReplacementName name;
    if (!name.Parse(file_title))
    {
      Log_WarningPrintf("Invalid texture replacement filename: '%s'", fd.FileName.c_str());
      continue;
    }

    // ST* variants share the bucket with their base mode (matching ignores the
    // semitransparency bit; it only affects how the replacement is composited).
    uint32_t entry_mode = name.texture_mode & 3u;
    if (entry_mode == static_cast<uint32_t>(GPUTextureMode::Reserved_Direct16Bit))
      entry_mode = static_cast<uint32_t>(GPUTextureMode::Direct16Bit);

    // texpage entries anchor to the composited page; texupload entries anchor
    // to the VRAM write rect they were dumped from and are matched against the
    // recorded uploads at draw time.
    auto& entries = is_texupload ? m_texupload_replacements[entry_mode] : m_texpage_replacements[entry_mode];
    if (!known_names[is_texupload ? 1 : 0].insert(name).second)
    {
      Log_WarningPrintf("Duplicate texture page replacement: '%s'", fd.FileName.c_str());
      continue;
    }

    TexturePageReplacementEntry entry;
    entry.name = name;
    entry.filename = std::move(fd.FileName);
    entries.push_back(std::move(entry));
    if (is_texupload)
      m_texupload_replacement_count++;
  }

  IndexReplacements();
  m_pack_scale = FindPackScale();

  [[maybe_unused]] size_t texpage_count = 0; // in debug builds only
  for (const auto& entries : m_texpage_replacements)
    texpage_count += entries.size();

  Log_InfoPrintf("Found %zu replacement VRAM writes, %zu texture pages and %u texture uploads for '%s'",
                 m_vram_write_replacements.size(), texpage_count, m_texupload_replacement_count, m_game_id.c_str());
}

void TextureReplacements::IndexReplacements()
{
  for (uint32_t mode = 0; mode < m_texpage_replacements.size(); mode++)
  {
    TexturePageIndex& index = m_texpage_index[mode];
    index = {};
    const auto& pages = m_texpage_replacements[mode];
    for (uint32_t i = 0; i < pages.size(); i++)
    {
      const TexturePageReplacementName& name = pages[i].name;
      if (!TextureModeHasPalette(static_cast<GPUTextureMode>(mode)))
      {
        index.without_palette.push_back(i);
        continue;
      }
      if (name.pal_max < name.pal_min)
        continue;
      const auto it = std::find_if(index.palettes.begin(), index.palettes.end(), [&name](const PaletteRange& range) {
        return range.first == name.pal_min && range.last == name.pal_max;
      });
      PaletteRange& range =
        (it != index.palettes.end()) ? *it : index.palettes.emplace_back(PaletteRange{name.pal_min, name.pal_max, {}});
      range.by_hash[name.pal_hash].push_back(i);
      index.has_hash.set(name.pal_hash % index.has_hash.size());
    }

    m_texupload_index[mode].clear();
    const auto& uploads = m_texupload_replacements[mode];
    for (uint32_t i = 0; i < uploads.size(); i++)
      m_texupload_index[mode][uploads[i].name.src_hash].push_back(i);
  }
}

std::shared_ptr<const TextureReplacementTexture> TextureReplacements::AcquireTexture(const TextureRequest& request)
{
  const auto it = m_texture_cache.find(request.filename);
  if (it == m_texture_cache.end())
  {
    // Never decode here: this thread draws the frame.
    QueueTextureLoad(request);
    return nullptr;
  }

  TouchTextureCacheEntry(request.filename);
  return it->second;
}

const TextureReplacementTexture* TextureReplacements::LoadTexture(const std::string& filename)
{
  DrainLoadedTextures();
  const std::shared_ptr<const TextureReplacementTexture> texture = AcquireTexture(TextureRequest{filename, 0, 0, false});
  return texture ? texture.get() : nullptr;
}

void TextureReplacements::InsertDecodedTexture(std::string filename, TextureReplacementTexture image)
{
  const auto existing = m_texture_cache.find(filename);
  if (existing != m_texture_cache.end())
    return;

  const size_t image_bytes = static_cast<size_t>(image.GetWidth()) * image.GetHeight() * 4;
  EvictTexturesForBudget(image_bytes, filename);

  auto inserted =
    m_texture_cache.emplace(std::move(filename), std::make_shared<TextureReplacementTexture>(std::move(image))).first;
  m_texture_lru.push_back(inserted->first);
  m_texture_lru_positions[inserted->first] = std::prev(m_texture_lru.end());
  m_texture_cache_bytes += image_bytes;
}

void TextureReplacements::StartTextureLoader()
{
  if (m_texture_loader_threads[0].joinable())
    return;

  m_texture_loader_stop = false;
  for (std::thread& thread : m_texture_loader_threads)
    thread = std::thread(&TextureReplacements::TextureLoaderEntry, this);
}

void TextureReplacements::StopTextureLoader()
{
  {
    std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
    m_texture_loader_stop = true;
    m_texture_loader_queue.clear();
    m_texture_preload_queue.clear();
  }
  m_texture_loader_cv.notify_all();
  for (std::thread& thread : m_texture_loader_threads)
  {
    if (thread.joinable())
      thread.join();
  }

  std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
  m_texture_loader_completed.clear();
  m_texture_loader_stop = false;
  m_texture_load_pending.clear();
}

void TextureReplacements::QueueTextureLoad(const TextureRequest& request)
{
  if (m_texture_load_pending.size() >= MAX_TEXTURE_LOAD_REQUESTS)
    return;

  if (!m_texture_load_pending.insert(request.filename).second)
    return;

  StartTextureLoader();

  {
    std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
    m_texture_loader_queue.push_back(request);
  }
  m_texture_loader_cv.notify_one();
}

void TextureReplacements::TextureLoaderEntry(TextureReplacements* self)
{
  // Threads start with the priority of the one that made them, here the emulation.
  pthread_setname_np(pthread_self(), "EmuCoreR-Tex");
  ThreadPriority::LowerCurrentThreadPriority();

  for (;;)
  {
    TextureRequest request;
    DecodedTexture decoded;
    {
      std::unique_lock<std::mutex> lock(self->m_texture_loader_mutex);
      self->m_texture_loader_cv.wait(lock, [self] {
        return self->m_texture_loader_stop || !self->m_texture_loader_queue.empty() ||
               (!self->m_texture_preload_queue.empty() && !self->m_texture_preload_wait);
      });

      if (self->m_texture_loader_stop)
        return;

      // What the game shows now goes first.
      std::deque<TextureRequest>& queue =
        self->m_texture_loader_queue.empty() ? self->m_texture_preload_queue : self->m_texture_loader_queue;
      decoded.preloaded = (&queue == &self->m_texture_preload_queue);
      request = std::move(queue.front());
      queue.pop_front();
      decoded.generation = self->m_texture_loader_generation;
      self->m_texture_preload_wait = self->m_texture_loader_completed.size() >= MAX_COMPLETED_PRELOADS;
    }

    if (!Common::LoadImageFromFile(&decoded.image, request.filename.c_str()))
    {
      // Cache the failure as an empty image so the page lookup does not keep
      // waiting for a file that will never decode.
      Log_ErrorPrintf("Failed to load '%s'", request.filename.c_str());
      decoded.image = {};
    }
    else if (request.width != 0)
    {
      decoded.image = FitPageImage(decoded.image, request.width, request.height, request.semitransparent);
    }
    decoded.filename = std::move(request.filename);

    {
      std::lock_guard<std::mutex> lock(self->m_texture_loader_mutex);
      self->m_texture_loader_completed.push_back(std::move(decoded));
    }
  }
}

bool TextureReplacements::DrainLoadedTextures()
{
  std::deque<DecodedTexture> completed;
  uint64_t generation;
  bool preload_waits;
  {
    std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
    if (m_texture_loader_completed.empty())
      return false;
    completed.swap(m_texture_loader_completed);
    generation = m_texture_loader_generation;
    preload_waits = std::exchange(m_texture_preload_wait, false);
  }
  if (preload_waits)
    m_texture_loader_cv.notify_all();

  bool wanted = false;
  for (DecodedTexture& decoded : completed)
  {
    // An old decode may finish after Reload queued the same filename again.
    // It must not populate the new cache or remove the new pending request.
    if (decoded.generation != generation)
      continue;

    const bool requested = m_texture_load_pending.erase(decoded.filename) != 0;
    wanted |= requested;
    const size_t image_bytes = static_cast<size_t>(decoded.image.GetWidth()) * decoded.image.GetHeight() * 4;
    if (decoded.preloaded && !requested && m_texture_cache_bytes + image_bytes > TEXTURE_CACHE_BUDGET_BYTES)
    {
      // Another image would only push out one that was loaded before it.
      std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
      m_texture_preload_queue.clear();
      continue;
    }
    InsertDecodedTexture(std::move(decoded.filename), std::move(decoded.image));
  }
  return wanted;
}

void TextureReplacements::PreloadTextures()
{
  // In the background, so that the game starts at once however large the pack is.
  std::deque<TextureRequest> requests;
  for (const auto& it : m_vram_write_replacements)
    requests.push_back({it.second, 0, 0, false});
  for (const auto* replacements : {&m_texpage_replacements, &m_texupload_replacements})
  {
    for (const auto& entries : *replacements)
    {
      for (const TexturePageReplacementEntry& entry : entries)
        requests.push_back(GetRequest(entry));
    }
  }
  if (requests.empty())
    return;

  StartTextureLoader();
  {
    std::lock_guard<std::mutex> lock(m_texture_loader_mutex);
    m_texture_preload_queue = std::move(requests);
  }
  m_texture_loader_cv.notify_all();
}

//////////////////////////////////////////////////////////////////////////
// Texture page (texpage-*) replacements
//////////////////////////////////////////////////////////////////////////

bool TextureReplacements::TexturePageReplacementName::operator==(const TexturePageReplacementName& rhs) const
{
  return src_hash == rhs.src_hash && pal_hash == rhs.pal_hash && src_width == rhs.src_width &&
         src_height == rhs.src_height && texture_mode == rhs.texture_mode && offset_x == rhs.offset_x &&
         offset_y == rhs.offset_y && width == rhs.width && height == rhs.height && pal_min == rhs.pal_min &&
         pal_max == rhs.pal_max;
}

// Parser for the texpage-* filename grammar. The token order differs
// between paletted and direct16 modes: paletted entries carry a palette hash
// and a palette index range, direct16 entries do not.
bool TextureReplacements::TexturePageReplacementName::Parse(const std::string_view file_title)
{
  std::string_view::size_type start_pos = 0;
  std::string_view::size_type end_pos = file_title.find("-", start_pos);
  if (end_pos == std::string_view::npos)
    return false;

  // type
  const std::string_view type_token = file_title.substr(start_pos, end_pos - start_pos);
  if (type_token != "texpage" && type_token != "texupload")
    return false;
  start_pos = end_pos + 1;
  end_pos = file_title.find("-", start_pos + 1);
  if (end_pos == std::string_view::npos)
    return false;

  // mode
  const std::string_view mode_token = file_title.substr(start_pos, end_pos - start_pos);
  std::optional<uint8_t> mode_opt;
  for (uint8_t i = 0; i < 8; i++)
  {
    if (mode_token == s_texture_replacement_mode_names[i])
    {
      mode_opt = i;
      break; // first match wins: C16 -> 2, STC16 -> 6
    }
  }
  if (!mode_opt.has_value())
    return false;
  texture_mode = mode_opt.value();
  start_pos = end_pos + 1;
  end_pos = file_title.find("-", start_pos + 1);
  if (end_pos == std::string_view::npos)
    return false;

  // src_hash
  const std::string_view src_hash_token = file_title.substr(start_pos, end_pos - start_pos);
  std::optional<uint64_t> val64;
  if (src_hash_token.size() != 16 || !(val64 = StringUtil::FromChars<uint64_t>(src_hash_token, 16)).has_value())
    return false;
  src_hash = val64.value();

  std::optional<uint16_t> val16;
  std::optional<uint8_t> val8;

  if (GetTextureMode() < GPUTextureMode::Direct16Bit)
  {
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // pal_hash
    const std::string_view pal_hash_token = file_title.substr(start_pos, end_pos - start_pos);
    if (pal_hash_token.size() != 16 || !(val64 = StringUtil::FromChars<uint64_t>(pal_hash_token, 16)).has_value())
      return false;
    pal_hash = val64.value();
    start_pos = end_pos + 1;
    end_pos = file_title.find("x", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // src_width
    const std::string_view src_width_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(src_width_token)).has_value())
      return false;
    src_width = val16.value();
    if (src_width == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // src_height
    const std::string_view src_height_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(src_height_token)).has_value())
      return false;
    src_height = val16.value();
    if (src_height == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // offset_x
    const std::string_view offset_x_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(offset_x_token)).has_value())
      return false;
    offset_x = val16.value();
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // offset_y
    const std::string_view offset_y_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(offset_y_token)).has_value())
      return false;
    offset_y = val16.value();
    start_pos = end_pos + 1;
    end_pos = file_title.find("x", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // width
    const std::string_view width_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(width_token)).has_value())
      return false;
    width = val16.value();
    if (width == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // height
    const std::string_view height_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(height_token)).has_value())
      return false;
    height = val16.value();
    if (height == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos || file_title[start_pos] != 'P')
      return false;

    // pal_min
    const std::string_view pal_min_token = file_title.substr(start_pos + 1, end_pos - start_pos - 1);
    if (!(val8 = StringUtil::FromChars<uint8_t>(pal_min_token)).has_value())
      return false;
    pal_min = val8.value();
    start_pos = end_pos + 1;

    // pal_max
    const std::string_view pal_max_token = file_title.substr(start_pos);
    if (!(val8 = StringUtil::FromChars<uint8_t>(pal_max_token)).has_value())
      return false;
    pal_max = val8.value();
    if (pal_min > pal_max)
      return false;
  }
  else
  {
    start_pos = end_pos + 1;
    end_pos = file_title.find("x", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // src_width
    const std::string_view src_width_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(src_width_token)).has_value())
      return false;
    src_width = val16.value();
    if (src_width == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // src_height
    const std::string_view src_height_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(src_height_token)).has_value())
      return false;
    src_height = val16.value();
    if (src_height == 0)
      return false;
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // offset_x
    const std::string_view offset_x_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(offset_x_token)).has_value())
      return false;
    offset_x = val16.value();
    start_pos = end_pos + 1;
    end_pos = file_title.find("-", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // offset_y
    const std::string_view offset_y_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(offset_y_token)).has_value())
      return false;
    offset_y = val16.value();
    start_pos = end_pos + 1;
    end_pos = file_title.find("x", start_pos + 1);
    if (end_pos == std::string_view::npos)
      return false;

    // width
    const std::string_view width_token = file_title.substr(start_pos, end_pos - start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(width_token)).has_value())
      return false;
    width = val16.value();
    if (width == 0)
      return false;
    start_pos = end_pos + 1;

    // height
    const std::string_view height_token = file_title.substr(start_pos);
    if (!(val16 = StringUtil::FromChars<uint16_t>(height_token)).has_value())
      return false;
    height = val16.value();
    if (height == 0)
      return false;
  }

  return true;
}

size_t TextureReplacements::TexturePageReplacementNameHash::operator()(const TexturePageReplacementName& name) const
{
  size_t seed = std::hash<uint64_t>{}(name.src_hash);
  hash_combine(seed, name.pal_hash, name.offset_x, name.offset_y);
  return seed;
}

size_t TextureReplacements::RectHashKeyHash::operator()(const RectHashKey& k) const
{
  size_t seed = std::hash<uint32_t>{}(k.left);
  hash_combine(seed, k.top, k.width, k.height);
  return seed;
}

uint64_t TextureReplacements::GetCachedPageHash(uint32_t page, GPUTextureMode mode, uint64_t revision)
{
  const uint32_t key = (page << 3) | (static_cast<uint8_t>(mode) & 7u);
  const auto it = m_page_hash_cache.find(key);
  if (it != m_page_hash_cache.end() && it->second.revision == revision)
    return it->second.hash;

  const uint64_t hash = HashPage(page, mode);
  m_page_hash_cache.insert_or_assign(key, CachedHash{revision, hash});
  return hash;
}

uint64_t TextureReplacements::GetCachedPaletteHash(uint32_t palette_x, uint32_t palette_y, GPUTextureMode mode,
                                                   uint64_t revision)
{
  const uint32_t key = ((palette_y & 0x1FFu) << 13) | ((palette_x & 0x3FFu) << 3) |
                       static_cast<uint32_t>(static_cast<uint8_t>(mode) & 7u);
  const auto it = m_palette_hash_cache.find(key);
  if (it != m_palette_hash_cache.end() && it->second.revision == revision)
    return it->second.hash;

  const uint64_t hash = HashPalette(palette_x, palette_y, mode);
  m_palette_hash_cache.insert_or_assign(key, CachedHash{revision, hash});
  return hash;
}

uint64_t TextureReplacements::GetCachedRectHash(uint64_t page_revision, uint32_t left, uint32_t top, uint32_t width,
                                                 uint32_t height)
{
  const RectHashKey key = {left, top, width, height};
  const auto it = m_rect_hash_cache.find(key);
  if (it != m_rect_hash_cache.end() && it->second.revision == page_revision)
    return it->second.hash;

  if (m_rect_hash_cache.size() > 65536)
    m_rect_hash_cache.clear();

  const uint64_t hash = HashRect(left, top, width, height);
  m_rect_hash_cache.insert_or_assign(key, CachedHash{page_revision, hash});
  return hash;
}

void TextureReplacements::SetVRAM(const uint16_t* vram)
{
  if (m_vram == vram)
    return;

  m_vram = vram;
  ClearHashes();
  m_pack_number++;
}

void TextureReplacements::SetScaleLimit(uint32_t limit)
{
  limit = std::clamp(limit, 1u, MAX_PAGE_SCALE);
  if (m_scale_limit == limit)
    return;

  const uint32_t old_scale = GetPageScale();
  m_scale_limit = limit;
  if (GetPageScale() == old_scale)
    return;

  // The pictures are here in the size for the old one.
  ClearTextureCache();
  m_pack_number++;
  if (g_settings.texture_replacements.preload_textures)
    PreloadTextures();
}

uint32_t TextureReplacements::FindPackScale() const
{
  // The pictures of a pack mostly have one scale. The first bytes of a PNG have its size, so a few of them are enough.
  uint32_t scale = 0;
  for (const auto* replacements : {&m_texpage_replacements, &m_texupload_replacements})
  {
    for (const auto& entries : *replacements)
    {
      static constexpr size_t NUM_SAMPLES = 6;
      for (size_t i = 0; i < std::min(NUM_SAMPLES, entries.size()); i++)
      {
        const TexturePageReplacementEntry& entry = entries[i * entries.size() / std::min(NUM_SAMPLES, entries.size())];
        uint8_t header[24];
        RFILE* const file = FileSystem::OpenRFile(entry.filename.c_str(), "rb");
        if (!file)
          continue;
        const bool has_header = rfread(header, 1, sizeof(header), file) == static_cast<int64_t>(sizeof(header));
        rfclose(file);
        if (!has_header)
          continue;
        static constexpr uint8_t PNG_START[] = {0x89, 'P', 'N', 'G'};
        if (std::memcmp(header, PNG_START, sizeof(PNG_START)) != 0)
          return MAX_PAGE_SCALE; // nothing is known about the others
        const uint32_t width = (static_cast<uint32_t>(header[16]) << 24) | (static_cast<uint32_t>(header[17]) << 16) |
                               (static_cast<uint32_t>(header[18]) << 8) | header[19];
        const uint32_t native_width = std::max<uint32_t>(entry.name.width, 1u);
        scale = std::max(scale, (std::min(width, 65536u) + native_width - 1u) / native_width);
      }
    }
  }
  return HasTexturePageReplacements() ? std::clamp(scale, 1u, MAX_PAGE_SCALE) : 0u;
}

bool TextureReplacements::HasTexturePageReplacements() const
{
  for (const auto& entries : m_texpage_replacements)
  {
    if (!entries.empty())
      return true;
  }

  for (const auto& entries : m_texupload_replacements)
  {
    if (!entries.empty())
      return true;
  }

  return false;
}

const uint16_t* TextureReplacements::GetPagePointer(uint32_t page) const
{
  const uint32_t start_x = (page & 15u) * VRAM_PAGE_WIDTH;
  const uint32_t start_y = (page >> 4) * VRAM_PAGE_HEIGHT;
  return m_vram + (start_y * VRAM_WIDTH) + start_x;
}

const uint16_t* TextureReplacements::GetPalettePointer(uint32_t palette_x, uint32_t palette_y) const
{
  return m_vram + (palette_y * VRAM_WIDTH) + palette_x;
}

uint64_t TextureReplacements::HashPage(uint32_t page, GPUTextureMode mode) const
{
  XXH3_state_t state;
  XXH3_64bits_reset(&state);

  const uint16_t* page_ptr = GetPagePointer(page);

  switch (static_cast<uint8_t>(mode) & 3u)
  {
    case static_cast<uint8_t>(GPUTextureMode::Palette4Bit):
    {
      for (uint32_t y = 0; y < VRAM_PAGE_HEIGHT; y++)
      {
        XXH3_64bits_update(&state, page_ptr, VRAM_PAGE_WIDTH * sizeof(uint16_t));
        page_ptr += VRAM_WIDTH;
      }
    }
    break;

    case static_cast<uint8_t>(GPUTextureMode::Palette8Bit):
    {
      for (uint32_t y = 0; y < VRAM_PAGE_HEIGHT; y++)
      {
        XXH3_64bits_update(&state, page_ptr, VRAM_PAGE_WIDTH * 2 * sizeof(uint16_t));
        page_ptr += VRAM_WIDTH;
      }
    }
    break;

    default:
    {
      for (uint32_t y = 0; y < VRAM_PAGE_HEIGHT; y++)
      {
        XXH3_64bits_update(&state, page_ptr, VRAM_PAGE_WIDTH * 4 * sizeof(uint16_t));
        page_ptr += VRAM_WIDTH;
      }
    }
    break;
  }

  return XXH3_64bits_digest(&state);
}

uint64_t TextureReplacements::HashPalette(uint32_t palette_x, uint32_t palette_y, GPUTextureMode mode) const
{
  const uint16_t* base = GetPalettePointer(palette_x, palette_y);

  if ((static_cast<uint8_t>(mode) & 3u) == static_cast<uint8_t>(GPUTextureMode::Palette4Bit))
    return XXH3_64bits(base, sizeof(uint16_t) * 16);

  // 8-bit palettes can wrap around the right edge of VRAM; only hash what
  // actually exists there (games like Metal Gear Solid rely on this).
  if ((palette_x + 256) > VRAM_WIDTH)
    return XXH3_64bits(base, sizeof(uint16_t) * (VRAM_WIDTH - palette_x));

  return XXH3_64bits(base, sizeof(uint16_t) * 256);
}

uint64_t TextureReplacements::HashPartialPalette(uint32_t palette_x, uint32_t palette_y, uint32_t first,
                                                 uint32_t count) const
{
  return XXH3_64bits(GetPalettePointer(palette_x, palette_y) + first, sizeof(uint16_t) * count);
}

uint64_t TextureReplacements::HashRect(uint32_t left, uint32_t top, uint32_t width, uint32_t height) const
{
  XXH3_state_t state;
  XXH3_64bits_reset(&state);

  const uint16_t* ptr = m_vram + (top * VRAM_WIDTH) + left;
  for (uint32_t y = 0; y < height; y++)
  {
    XXH3_64bits_update(&state, ptr, width * sizeof(uint16_t));
    ptr += VRAM_WIDTH;
  }

  return XXH3_64bits_digest(&state);
}

bool TextureReplacements::IsMatchingReplacementPalette(uint64_t full_palette_hash, GPUTextureMode mode,
                                                       uint32_t palette_x, uint32_t palette_y,
                                                       const TexturePageReplacementName& name) const
{
  if (!TextureModeHasPalette(mode))
    return true;

  const uint32_t full_pal_max = GetPaletteWidth(mode) - 1u;
  if (name.pal_min == 0 && name.pal_max == full_pal_max)
    return (name.pal_hash == full_palette_hash);

  // If the range goes off the edge of VRAM, it's not a match.
  if ((palette_x + name.pal_max) >= VRAM_WIDTH)
    return false;

  if (name.pal_max < name.pal_min)
    return false;

  // Older packs have the hash of as many entries, but from the first one of the palette.
  const uint32_t count = name.pal_max - name.pal_min + 1u;
  return HashPartialPalette(palette_x, palette_y, name.pal_min, count) == name.pal_hash ||
         (name.pal_min != 0 && HashPartialPalette(palette_x, palette_y, 0, count) == name.pal_hash);
}

void TextureReplacements::FindTexturePageMatches(std::vector<PagePicture>& matches, uint32_t page,
                                                  GPUTextureMode mode, uint32_t palette_x, uint32_t palette_y,
                                                  uint64_t page_hash, uint64_t full_palette_hash,
                                                  uint64_t page_revision)
{
  const auto& entries = m_texpage_replacements[static_cast<uint8_t>(mode) & 3u];
  if (entries.empty())
    return;

  const bool has_palette = TextureModeHasPalette(mode);
  const uint32_t page_start_x = (page & 15u) * VRAM_PAGE_WIDTH;
  const uint32_t page_start_y = (page >> 4) * VRAM_PAGE_HEIGHT;
  const uint32_t shift = GetTextureModeShift(mode);

  const TexturePageIndex& index = m_texpage_index[static_cast<uint8_t>(mode) & 3u];
  std::vector<uint32_t> candidates;
  if (has_palette)
  {
    const auto add = [&candidates, &index](const PaletteRange& range, uint64_t hash) {
      if (!index.has_hash.test(hash % index.has_hash.size()))
        return;
      if (const auto it = range.by_hash.find(hash); it != range.by_hash.end())
        candidates.insert(candidates.end(), it->second.begin(), it->second.end());
    };
    for (const PaletteRange& range : index.palettes)
    {
      // Not past the edge of VRAM.
      if (palette_x + range.last >= VRAM_WIDTH)
        continue;

      const uint32_t count = range.last - range.first + 1u;
      const uint64_t hash = (count == GetPaletteWidth(mode)) ? full_palette_hash :
                                                               HashPartialPalette(palette_x, palette_y, range.first, count);
      add(range, hash);
      if (range.first == 0)
        continue;

      // Older packs have the hash of as many entries, but from the first one of the palette.
      if (const uint64_t old_hash = HashPartialPalette(palette_x, palette_y, 0, count); old_hash != hash)
        add(range, old_hash);
    }

    // In the order they were found: a later one is drawn over an earlier one.
    std::sort(candidates.begin(), candidates.end());
  }
  else
  {
    candidates = index.without_palette;
  }

  for (const uint32_t candidate : candidates)
  {
    const TexturePageReplacementEntry& entry = entries[candidate];
    const TexturePageReplacementName& name = entry.name;

    uint32_t dst_x, dst_y, dst_width, dst_height;
    if (name.width == TEXPAGE_NATIVE_WIDTH && name.height == TEXPAGE_NATIVE_HEIGHT)
    {
      // Entire page: the already-computed page hash is enough.
      if (name.src_hash != page_hash)
        continue;

      dst_x = 0;
      dst_y = 0;
      dst_width = TEXPAGE_NATIVE_WIDTH;
      dst_height = TEXPAGE_NATIVE_HEIGHT;
    }
    else
    {
      // Sub-rectangle: hash the rectangle the name describes, mapped into VRAM
      // coordinates as defined by the replacement matching rules.
      dst_x = name.offset_x;
      dst_y = name.offset_y;
      dst_width = name.width;
      dst_height = name.height;

      const uint32_t left = page_start_x + (dst_x >> shift);
      const uint32_t top = page_start_y + dst_y;
      const uint32_t right = page_start_x + ((dst_x + dst_width) >> shift);
      if (right <= left || right > VRAM_WIDTH || (top + dst_height) > VRAM_HEIGHT)
      {
        // Malformed/out-of-range rectangle; never hash out of bounds.
        continue;
      }

      const uint64_t hash = GetCachedRectHash(page_revision, left, top, right - left, dst_height);
      if (name.src_hash != hash)
        continue;
    }

    if (dst_x >= TEXPAGE_NATIVE_WIDTH || dst_y >= TEXPAGE_NATIVE_HEIGHT)
      continue;

    PagePicture match;
    match.entry = &entry;
    match.x = dst_x;
    match.y = dst_y;
    match.width = std::min(dst_width, TEXPAGE_NATIVE_WIDTH - dst_x);
    match.height = std::min(dst_height, TEXPAGE_NATIVE_HEIGHT - dst_y);
    matches.push_back(std::move(match));
  }
}

void TextureReplacements::FindTexuploadMatches(std::vector<PagePicture>& matches, uint32_t page, GPUTextureMode mode,
                                               uint32_t palette_x, uint32_t palette_y, uint64_t full_palette_hash)
{
  if (m_vram_writes.empty() || m_texupload_replacements[static_cast<uint8_t>(mode) & 3u].empty())
    return;

  const auto& entries = m_texupload_replacements[static_cast<uint8_t>(mode) & 3u];
  const bool has_palette = TextureModeHasPalette(mode);
  const uint32_t page_start_x = (page & 15u) * VRAM_PAGE_WIDTH;
  const uint32_t page_start_y = (page >> 4) * VRAM_PAGE_HEIGHT;
  const uint32_t page_word_width = VRAM_PAGE_WIDTH << (static_cast<uint8_t>(mode) & 3u);
  const uint32_t shift = GetTextureModeShift(mode);

  // From the oldest to the newest, which is drawn over the others.
  const auto& index = m_texupload_index[static_cast<uint8_t>(mode) & 3u];
  for (const VRAMWriteRecord& write : m_vram_writes)
  {
    // Only writes that overlap the page can contribute pixels to it. The hash
    // covers the whole write rect, exactly like the dumped filename does.
    if (write.x + write.width <= page_start_x || write.x >= page_start_x + page_word_width ||
        write.y + write.height <= page_start_y || write.y >= page_start_y + VRAM_PAGE_HEIGHT)
    {
      continue;
    }

    if ((write.x + write.width) > VRAM_WIDTH || (write.y + write.height) > VRAM_HEIGHT)
      continue;

    const uint64_t write_revision =
      g_gpu ? g_gpu->GetVRAMRegionRevision(write.x, write.x + write.width, write.y, write.y + write.height) : 0;
    const uint64_t write_hash =
      GetCachedRectHash(write_revision, write.x, write.y, write.width, write.height);

    const auto same_content = index.find(write_hash);
    if (same_content == index.end())
      continue;

    for (const uint32_t entry_index : same_content->second)
    {
      const TexturePageReplacementEntry& entry = entries[entry_index];
      const TexturePageReplacementName& name = entry.name;
      if (has_palette && !IsMatchingReplacementPalette(full_palette_hash, mode, palette_x, palette_y, name))
        continue;

      // Place the replacement in page texel space. The write rect's top-left
      // maps to the name's (0,0); X offsets are in words -> texels.
      const int64_t dst_x = static_cast<int64_t>(name.offset_x) +
                            ((static_cast<int64_t>(write.x) - static_cast<int64_t>(page_start_x)) * (int64_t(1) << shift));
      const int64_t dst_y = static_cast<int64_t>(name.offset_y) + static_cast<int64_t>(write.y) - static_cast<int64_t>(page_start_y);
      const int64_t dst_right = dst_x + name.width;
      const int64_t dst_bottom = dst_y + name.height;
      if (dst_right <= 0 || dst_bottom <= 0 || dst_x >= static_cast<int64_t>(TEXPAGE_NATIVE_WIDTH) ||
          dst_y >= static_cast<int64_t>(TEXPAGE_NATIVE_HEIGHT))
      {
        continue;
      }

      // Clip against the page and crop the source image to the same fraction,
      // so writes that start before the page (multi-page C16 uploads) still
      // line up correctly.
      const int64_t clamped_x = std::max<int64_t>(dst_x, 0);
      const int64_t clamped_y = std::max<int64_t>(dst_y, 0);
      const int64_t clamped_right = std::min<int64_t>(dst_right, TEXPAGE_NATIVE_WIDTH);
      const int64_t clamped_bottom = std::min<int64_t>(dst_bottom, TEXPAGE_NATIVE_HEIGHT);

      PagePicture match;
      match.entry = &entry;
      match.x = static_cast<uint32_t>(clamped_x);
      match.y = static_cast<uint32_t>(clamped_y);
      match.width = static_cast<uint32_t>(clamped_right - clamped_x);
      match.height = static_cast<uint32_t>(clamped_bottom - clamped_y);
      match.first_x = static_cast<uint32_t>(clamped_x - dst_x);
      match.first_y = static_cast<uint32_t>(clamped_y - dst_y);
      if (match.width == 0 || match.height == 0)
        continue;

      matches.push_back(std::move(match));
    }
  }
}

TextureReplacementTexture TextureReplacements::FitPageImage(const TextureReplacementTexture& image, uint32_t width,
                                                           uint32_t height, bool semitransparent)
{
  TextureReplacementTexture result;
  const uint32_t image_width = image.GetWidth();
  const uint32_t image_height = image.GetHeight();
  if (image_width == 0 || image_height == 0)
    return result;

  // The pixels of the image that each one of the result covers, or the one that it lies in when the image is smaller.
  const auto get_spans = [](uint32_t from, uint32_t to) {
    std::vector<std::pair<uint32_t, uint32_t>> spans(to);
    for (uint32_t i = 0; i < to; i++)
    {
      if (from <= to)
      {
        const uint32_t at = static_cast<uint32_t>((static_cast<uint64_t>(i) * 2u + 1u) * from / (static_cast<uint64_t>(to) * 2u));
        spans[i] = {at, at + 1u};
      }
      else
      {
        spans[i] = {static_cast<uint32_t>(static_cast<uint64_t>(i) * from / to),
                    static_cast<uint32_t>((static_cast<uint64_t>(i + 1u) * from + to - 1u) / to)};
      }
    }
    return spans;
  };
  const auto columns = get_spans(image_width, width);
  const auto rows = get_spans(image_height, height);

  // As in decoded pages: 0 is transparent, and a high alpha is the mask bit. The alpha of the other texels only makes them
  // differ from the transparent ones, as black would be the same.
  static constexpr uint32_t WITH_MASK_BIT = 0xFF000000u, WITHOUT_MASK_BIT = 0x02000000u;

  result.SetSize(width, height);
  uint32_t* out = result.GetPixels();
  for (const auto& [top, bottom] : rows)
  {
    for (const auto& [left, right] : columns)
    {
      uint32_t red = 0, green = 0, blue = 0, alpha = 0, weights = 0, visible = 0;
      for (uint32_t y = top; y < bottom; y++)
      {
        const uint32_t* const row = image.GetPixels() + static_cast<size_t>(y) * image_width;
        for (uint32_t x = left; x < right; x++)
        {
          const uint32_t pixel = row[x];
          const uint32_t pixel_alpha = pixel >> 24;
          // The colour of what isn't seen must not get into the edges.
          const uint32_t weight = semitransparent ? (pixel != 0 ? 1u : 0u) : pixel_alpha;
          red += (pixel & 0xFFu) * weight;
          green += ((pixel >> 8) & 0xFFu) * weight;
          blue += ((pixel >> 16) & 0xFFu) * weight;
          alpha += pixel_alpha;
          weights += weight;
          visible += semitransparent ? weight * 255u : weight;
        }
      }

      const uint32_t count = (bottom - top) * (right - left);
      if (visible == 0 || visible * 2u < count * 255u)
      {
        *(out++) = 0;
        continue;
      }

      const uint32_t color = ((red + weights / 2u) / weights) | (((green + weights / 2u) / weights) << 8) |
                             (((blue + weights / 2u) / weights) << 16);
      // The images of semitransparent textures have an alpha of 1 where the texel has no mask bit.
      static constexpr uint32_t OPAQUE_ALPHA = 243;
      *(out++) = color | ((semitransparent && alpha < OPAQUE_ALPHA * weights) ? WITH_MASK_BIT : WITHOUT_MASK_BIT);
    }
  }
  return result;
}

TextureReplacements::TextureRequest TextureReplacements::GetRequest(const TexturePageReplacementEntry& entry) const
{
  const uint32_t scale = GetPageScale();
  return {entry.filename, entry.name.width * scale, entry.name.height * scale, entry.name.IsSemitransparent()};
}

bool TextureReplacements::BeginFrame()
{
  return DrainLoadedTextures();
}

std::vector<TextureReplacements::PagePicture> TextureReplacements::FindPagePictures(GPUTextureMode mode, uint32_t page_x,
                                                                                    uint32_t page_y, uint32_t palette_x,
                                                                                    uint32_t palette_y)
{
  std::vector<PagePicture> pictures;
  const uint32_t mode_index = static_cast<uint8_t>(mode) & 3u;
  if (!m_vram || mode_index >= m_texpage_replacements.size() ||
      (m_texpage_replacements[mode_index].empty() && m_texupload_replacements[mode_index].empty()))
  {
    return pictures;
  }

  // The hashes of the packs are of whole rows, so there is none for a page that goes on at the left side of VRAM.
  const uint32_t page_words = VRAM_PAGE_WIDTH << mode_index;
  if (page_x + page_words > VRAM_WIDTH || page_y >= VRAM_HEIGHT || palette_x >= VRAM_WIDTH || palette_y >= VRAM_HEIGHT)
    return pictures;

  const uint32_t page = ((page_y / VRAM_PAGE_HEIGHT) * 16u) + (page_x / VRAM_PAGE_WIDTH);
  const uint64_t page_revision =
    g_gpu ? g_gpu->GetVRAMRegionRevision(page_x, page_x + page_words, page_y, page_y + VRAM_PAGE_HEIGHT) : 0;
  uint64_t palette_hash = 0;
  if (TextureModeHasPalette(mode))
  {
    const uint32_t palette_width = std::min(GetPaletteWidth(mode), VRAM_WIDTH - palette_x);
    palette_hash = GetCachedPaletteHash(
      palette_x, palette_y, mode,
      g_gpu ? g_gpu->GetVRAMRegionRevision(palette_x, palette_x + palette_width, palette_y, palette_y + 1u) : 0);
  }

  FindTexturePageMatches(pictures, page, mode, palette_x, palette_y, GetCachedPageHash(page, mode, page_revision),
                         palette_hash, page_revision);
  FindTexuploadMatches(pictures, page, mode, palette_x, palette_y, palette_hash);
  return pictures;
}

bool TextureReplacements::LoadPagePictures(std::vector<PagePicture>& pictures)
{
  bool all_here = true;
  for (PagePicture& picture : pictures)
  {
    if (!picture.image)
      picture.image = AcquireTexture(GetRequest(*picture.entry));
    all_here &= (picture.image != nullptr);
  }
  return all_here;
}

void TextureReplacements::ComposePage(const uint32_t* page, const std::vector<PagePicture>& pictures, uint32_t scale,
                                      uint32_t* out)
{
  const uint32_t out_width = TEXPAGE_NATIVE_WIDTH * scale;
  std::array<uint32_t, TEXPAGE_NATIVE_WIDTH * MAX_PAGE_SCALE> native_row = {};
  std::array<uint32_t, TEXPAGE_NATIVE_WIDTH * MAX_PAGE_SCALE> row;
  std::vector<const PagePicture*> in_row;
  in_row.reserve(pictures.size());
  for (uint32_t y = 0; y < TEXPAGE_NATIVE_HEIGHT; y++)
  {
    in_row.clear();
    for (const PagePicture& picture : pictures)
    {
      if (y < picture.y || y >= picture.y + picture.height || picture.IsDamaged())
        continue;
      // It hides the ones before it.
      if (picture.x == 0 && picture.width == TEXPAGE_NATIVE_WIDTH)
        in_row.clear();
      in_row.push_back(&picture);
    }

    if (in_row.empty() || in_row[0]->width != TEXPAGE_NATIVE_WIDTH)
    {
      const uint32_t* const native = page + static_cast<size_t>(y) * TEXPAGE_NATIVE_WIDTH;
      for (uint32_t x = 0; x < TEXPAGE_NATIVE_WIDTH; x++)
        std::fill_n(&native_row[static_cast<size_t>(x) * scale], scale, native[x]);
    }

    // The target is memory that is slow to read, so each row is put together here first.
    for (uint32_t i = 0; i < scale; i++, out += out_width)
    {
      if (in_row.empty())
      {
        std::memcpy(out, native_row.data(), out_width * sizeof(uint32_t));
        continue;
      }

      std::memcpy(row.data(), native_row.data(), out_width * sizeof(uint32_t));
      for (const PagePicture* picture : in_row)
      {
        const uint32_t* const image_row =
          picture->image->GetPixels() +
          static_cast<size_t>((y - picture->y + picture->first_y) * scale + i) * picture->image->GetWidth();
        std::memcpy(&row[static_cast<size_t>(picture->x) * scale], image_row + picture->first_x * scale,
                    static_cast<size_t>(picture->width) * scale * sizeof(uint32_t));
      }
      std::memcpy(out, row.data(), out_width * sizeof(uint32_t));
    }
  }
}
