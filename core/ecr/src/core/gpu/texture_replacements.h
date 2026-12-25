#pragma once
#include "common/util/hash_combine.h"
#include "common/util/image.h"
#include "core/gpu/gpu_types.h"
#include "core/types.h"
#include <array>
#include <bitset>
#include <condition_variable>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct TextureReplacementHash
{
  uint64_t low;
  uint64_t high;

  bool ParseString(const std::string_view& sv);

  bool operator==(const TextureReplacementHash& rhs) const { return low == rhs.low && high == rhs.high; }
};

namespace std {
template<>
struct hash<TextureReplacementHash>
{
  size_t operator()(const TextureReplacementHash& h) const
  {
    size_t hash_hash = std::hash<uint64_t>{}(h.low);
    hash_combine(hash_hash, h.high);
    return hash_hash;
  }
};
} // namespace std

using TextureReplacementTexture = Common::RGBA8Image;

class StateWrapper;

class TextureReplacements
{
  struct TexturePageReplacementEntry;

public:
  enum class ReplacmentType
  {
    VRAMWrite,
    TextureFromVRAMWrite,
    TextureFromPage
  };

  TextureReplacements();
  ~TextureReplacements();

  void SetGameID(std::string game_id);

  void Reload();

  const TextureReplacementTexture* GetVRAMWriteReplacement(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                                           const void* pixels);

  // A replacement texture that was still decoding when its VRAM write was
  // processed. The renderer re-blits these at the frame boundary, so a static
  // upload that only happens once still gets its replacement.
  struct VRAMWriteReplacementResult
  {
    std::shared_ptr<TextureReplacementTexture> texture;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
  };
  void CollectReadyVRAMWriteReplacements(std::vector<VRAMWriteReplacementResult>* out);

  // A later write invalidates an upload match even when it only touches part
  // of that upload. Coordinates and extents may wrap around VRAM.
  void InvalidatePendingVRAMWriteReplacements(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

  // Internal runahead snapshots retain pending matches alongside their VRAM.
  bool DoMemoryState(StateWrapper& sw);

  /// Records a VRAM write (an upload from the CPU) so texupload-* replacements
  /// can be matched against it. Coordinates may wrap past the VRAM edges.
  void RecordVRAMWrite(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  /// The uploads that lie in a rectangle are now in another one too, which doesn't go past the edges of VRAM.
  void CopyVRAMWriteRecords(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                            uint32_t height);

  /// True if any texpage-* or texupload-* replacements were loaded for the
  /// current game.
  bool HasTexturePageReplacements() const;

  // The CPU-side VRAM shadow the manager hashes/composites from.
  void SetVRAM(const uint16_t* vram);

  static constexpr uint32_t MAX_PAGE_SCALE = 4;

  /// Pages are no larger than this many times their own size. More than the resolution shows is only work and memory.
  void SetScaleLimit(uint32_t limit);

  /// How many times larger than the page the pictures for it are, or 0 without any.
  uint32_t GetPageScale() const { return std::min(m_pack_scale, m_scale_limit); }

  /// Another one after everything that was found and loaded has become void: another pack, or another scale.
  uint32_t GetPackNumber() const { return m_pack_number; }

  /// Changes whenever a page can have other pictures than before, although its content is the same.
  uint32_t GetNumChanges() const { return m_num_changes; }

  void Shutdown();

  /// The rectangles of the uploads are not in the video memory itself, so they are a part of a save state.
  bool DoVRAMWriteRecords(StateWrapper& sw);

  /// At the end of a frame. Returns true if images have arrived that a page waits for.
  bool BeginFrame();

  /// A picture of the pack and where it belongs in a page, in texels of the page.
  struct PagePicture
  {
    const TexturePageReplacementEntry* entry = nullptr; // not after GetPackNumber() has changed
    std::shared_ptr<const TextureReplacementTexture> image; // GetPageScale() times larger than it is in the page
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t first_x = 0; // the part of the image that is in the page
    uint32_t first_y = 0;

    /// The page is shown without it. Only with an image.
    bool IsDamaged() const { return image->GetWidth() == 0; }

    bool IsSame(const PagePicture& other) const
    {
      return entry == other.entry && x == other.x && y == other.y && width == other.width && height == other.height &&
             first_x == other.first_x && first_y == other.first_y;
    }
  };

  /// What the pack has for a page as it is in VRAM now, without the images. A later one is drawn over the ones before it.
  std::vector<PagePicture> FindPagePictures(GPUTextureMode mode, uint32_t page_x, uint32_t page_y, uint32_t palette_x,
                                            uint32_t palette_y);

  /// Fills in the images that are loaded and asks for the others. True if none is missing.
  bool LoadPagePictures(std::vector<PagePicture>& pictures);

  /// Puts the pictures over a decoded page of 256x256 texels. Only writes to the output, row after row.
  static void ComposePage(const uint32_t* page, const std::vector<PagePicture>& pictures, uint32_t scale, uint32_t* out);

  /// Makes the picture of a file as large as it is shown. Its transparent and masked texels are marked as in decoded pages.
  static TextureReplacementTexture FitPageImage(const TextureReplacementTexture& image, uint32_t width, uint32_t height,
                                                bool semitransparent);

private:
  using VRAMWriteReplacementMap = std::unordered_map<TextureReplacementHash, std::string>;
  // A page that waits for more images keeps those that it has, even if the cache lets them go.
  using TextureCache = std::unordered_map<std::string, std::shared_ptr<TextureReplacementTexture>>;
  using TextureLruList = std::list<std::string>;
  using TextureLruPositions = std::unordered_map<std::string, TextureLruList::iterator>;

  // Parsed contents of a texpage-* filename.
  struct TexturePageReplacementName
  {
    uint64_t src_hash = 0;
    uint64_t pal_hash = 0;
    uint16_t src_width = 0;
    uint16_t src_height = 0;
    uint8_t texture_mode = 0; // 0..7: P4/P8/C16/C16/STP4/STP8/STC16/STC16
    uint16_t offset_x = 0;
    uint16_t offset_y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t pal_min = 0;
    uint8_t pal_max = 0;

    GPUTextureMode GetTextureMode() const { return static_cast<GPUTextureMode>(texture_mode & 3u); }
    bool IsSemitransparent() const { return (texture_mode >= 4); }
    bool Parse(const std::string_view file_title);
    bool operator==(const TexturePageReplacementName& rhs) const;
  };

  struct TexturePageReplacementEntry
  {
    TexturePageReplacementName name;
    std::string filename;
  };

  struct TexturePageReplacementNameHash
  {
    size_t operator()(const TexturePageReplacementName& name) const;
  };

  struct TextureRequest
  {
    std::string filename;
    uint32_t width; // to make it that large, or 0 to leave it as it is in the file
    uint32_t height;
    bool semitransparent;
  };

  uint64_t GetCachedPageHash(uint32_t page, GPUTextureMode mode, uint64_t revision);
  uint64_t GetCachedPaletteHash(uint32_t palette_x, uint32_t palette_y, GPUTextureMode mode, uint64_t revision);
  uint64_t GetCachedRectHash(uint64_t page_revision, uint32_t left, uint32_t top, uint32_t width, uint32_t height);

  static bool ParseReplacementFilename(const std::string& filename, TextureReplacementHash* replacement_hash,
                                       ReplacmentType* replacement_type);
  static bool IsSupportedExtension(const std::string_view extension);

  static bool TextureModeHasPalette(GPUTextureMode mode) { return (static_cast<uint8_t>(mode) & 3u) < 2u; }
  static uint32_t GetPaletteWidth(GPUTextureMode mode)
  {
    return ((static_cast<uint8_t>(mode) & 3u) == static_cast<uint8_t>(GPUTextureMode::Palette4Bit)) ? 16u : 256u;
  }
  static uint32_t GetTextureModeShift(GPUTextureMode mode)
  {
    // Number of texels packed into one VRAM word, as a log2 shift.
    const uint8_t base = static_cast<uint8_t>(mode) & 3u;
    return (base == static_cast<uint8_t>(GPUTextureMode::Palette4Bit)) ? 2u :
           (base == static_cast<uint8_t>(GPUTextureMode::Palette8Bit)) ? 1u :
                                                                          0u;
  }

  std::string GetSourceDirectory(const std::string& game_id) const;

  TextureReplacementHash GetVRAMWriteHash(uint32_t width, uint32_t height, const void* pixels) const;

  void FindTextures(const std::string& dir);
  void IndexReplacements();

  uint32_t FindPackScale() const;
  void ClearTextureCache();
  void ClearHashes();

  TextureRequest GetRequest(const TexturePageReplacementEntry& entry) const;
  std::shared_ptr<const TextureReplacementTexture> AcquireTexture(const TextureRequest& request);
  const TextureReplacementTexture* LoadTexture(const std::string& filename);
  void PreloadTextures();

  // Keeps the decoded texture cache inside a fixed memory budget by evicting
  // the least recently used entries when a new image is inserted.
  void EvictTexturesForBudget(size_t incoming_bytes, const std::string& keep_filename);
  void TouchTextureCacheEntry(const std::string& filename);

  // Images are decoded on threads of their own. The thread that draws never touches the filesystem: a cache miss queues a
  // request, and the page is shown without the pack until the image is there.
  void StartTextureLoader();
  void StopTextureLoader();
  void QueueTextureLoad(const TextureRequest& request);
  /// True if one of them was asked for by QueueTextureLoad().
  bool DrainLoadedTextures();
  void InsertDecodedTexture(std::string filename, TextureReplacementTexture image);
  static void TextureLoaderEntry(TextureReplacements* self);

  // VRAM writes whose replacement was still decoding when they were seen.
  struct PendingVRAMWriteReplacement
  {
    TextureReplacementHash hash;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
  };

  void QueuePendingVRAMWriteReplacement(const TextureReplacementHash& hash, uint32_t x, uint32_t y, uint32_t width,
                                        uint32_t height);

  static constexpr size_t MAX_PENDING_VRAM_WRITE_REPLACEMENTS = 256;
  std::vector<PendingVRAMWriteReplacement> m_pending_vram_write_replacements;

  struct DecodedTexture
  {
    std::string filename;
    uint64_t generation = 0;
    bool preloaded = false;
    TextureReplacementTexture image;
  };

  // Texture page replacement hashing/compositing.
  const uint16_t* GetPagePointer(uint32_t page) const;
  const uint16_t* GetPalettePointer(uint32_t palette_x, uint32_t palette_y) const;
  uint64_t HashPage(uint32_t page, GPUTextureMode mode) const;
  uint64_t HashPalette(uint32_t palette_x, uint32_t palette_y, GPUTextureMode mode) const;
  uint64_t HashPartialPalette(uint32_t palette_x, uint32_t palette_y, uint32_t first, uint32_t count) const;
  uint64_t HashRect(uint32_t left, uint32_t top, uint32_t width, uint32_t height) const;

  bool IsMatchingReplacementPalette(uint64_t full_palette_hash, GPUTextureMode mode, uint32_t palette_x,
                                    uint32_t palette_y, const TexturePageReplacementName& name) const;
  void FindTexturePageMatches(std::vector<PagePicture>& matches, uint32_t page, GPUTextureMode mode,
                              uint32_t palette_x, uint32_t palette_y, uint64_t page_hash,
                              uint64_t full_palette_hash, uint64_t page_revision);
  void FindTexuploadMatches(std::vector<PagePicture>& matches, uint32_t page, GPUTextureMode mode,
                            uint32_t palette_x, uint32_t palette_y, uint64_t full_palette_hash);

  std::string m_game_id;

  TextureCache m_texture_cache;
  TextureLruList m_texture_lru;
  TextureLruPositions m_texture_lru_positions;
  size_t m_texture_cache_bytes = 0;

  // Decode worker. Queue and completion list are guarded by the mutex; the
  // cache itself is only mutated on the emulation thread.
  std::array<std::thread, 2> m_texture_loader_threads;
  std::mutex m_texture_loader_mutex;
  std::condition_variable m_texture_loader_cv;
  bool m_texture_loader_stop = false;
  uint64_t m_texture_loader_generation = 0;
  std::deque<TextureRequest> m_texture_loader_queue;
  std::deque<TextureRequest> m_texture_preload_queue; // when nothing is in the other one
  bool m_texture_preload_wait = false; // for the images that are ready to be taken over into the cache
  std::deque<DecodedTexture> m_texture_loader_completed;
  std::unordered_set<std::string> m_texture_load_pending;

  static constexpr size_t MAX_TEXTURE_LOAD_REQUESTS = 192;
  static constexpr size_t MAX_COMPLETED_PRELOADS = 16;

  VRAMWriteReplacementMap m_vram_write_replacements;

  // [base mode 0..2] - the ST* (semi-transparent) variants share the
  // bucket with their base mode; the ST bit only affects compositing.
  std::array<std::vector<TexturePageReplacementEntry>, 3> m_texpage_replacements;
  // texupload-* entries, same bucket layout. These anchor to a VRAM write rect
  // instead of the page, so they are matched against the recorded uploads.
  std::array<std::vector<TexturePageReplacementEntry>, 3> m_texupload_replacements;
  uint32_t m_texupload_replacement_count = 0;

  // Where to look in the lists above, as positions in ascending order.
  // A pack has thousands of pictures, but the names have at most a few hundred different parts of a palette.
  struct PaletteRange
  {
    uint32_t first;
    uint32_t last;
    std::unordered_map<uint64_t, std::vector<uint32_t>> by_hash;
  };
  struct TexturePageIndex
  {
    std::bitset<65536> has_hash; // by the lowest bits, as nearly every search finds nothing
    std::vector<PaletteRange> palettes;
    std::vector<uint32_t> without_palette;
  };
  std::array<TexturePageIndex, 3> m_texpage_index;
  std::array<std::unordered_map<uint64_t, std::vector<uint32_t>>, 3> m_texupload_index; // by content

  // Uploads seen on the CPU side, one for each VRAM rect, from the oldest to the newest. Games re-upload
  // the same texture constantly, so identical rects fold into one record and
  // the content hash is recomputed from the VRAM shadow at match time.
  struct VRAMWriteRecord
  {
    uint64_t key;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
  };

  static constexpr size_t MAX_VRAM_WRITE_RECORDS = 1024;
  std::list<VRAMWriteRecord> m_vram_writes;
  std::unordered_map<uint64_t, std::list<VRAMWriteRecord>::iterator> m_vram_write_positions;
  void AddVRAMWriteRecord(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  void ClearVRAMWriteRecords();

  const uint16_t* m_vram = nullptr;
  uint32_t m_pack_scale = 0;
  uint32_t m_scale_limit = 1;
  uint32_t m_pack_number = 1;
  uint32_t m_num_changes = 1;

  struct CachedHash
  {
    uint64_t revision;
    uint64_t hash;
  };

  // One entry per logical source. The revision signature covers every physical
  // 64x256 page in that source, including wrapped P8/C16 pages and CLUTs.
  std::unordered_map<uint32_t, CachedHash> m_page_hash_cache;
  std::unordered_map<uint32_t, CachedHash> m_palette_hash_cache;

  // Partial-rectangle hashes for texpage matching, memoized by the page
  // content revision so unchanged pages never re-hash their sub-rectangles.
  struct RectHashKey
  {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;

    bool operator==(const RectHashKey& rhs) const
    {
      return left == rhs.left && top == rhs.top && width == rhs.width && height == rhs.height;
    }
  };

  struct RectHashKeyHash
  {
    size_t operator()(const RectHashKey& k) const;
  };

  std::unordered_map<RectHashKey, CachedHash, RectHashKeyHash> m_rect_hash_cache;
};

extern TextureReplacements g_texture_replacements;

// EmuCoreR Android frontend hook: overrides the base directory replacement
// textures are loaded from. An empty path restores the default location.
void SetTextureReplacementsPathOverride(std::string path);
