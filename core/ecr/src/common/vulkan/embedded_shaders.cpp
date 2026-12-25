// Copyright 2026 LibretroAdmin
// Licensed under GPLv2+
// Refer to the LICENSE file included.

#include "common/vulkan/embedded_shaders.h"
#include "common/util/log.h"
#include "common/vulkan/context.h"
#include "common/vulkan/util.h"
Log_SetChannel(Vulkan::EmbeddedShaders);

// Storage for the embedded SPIR-V blobs. Each .inc supplies a definition of
// the array and the matching size constant declared in embedded_shaders.h.
// The .inc files MUST be included inside the namespace block below so the
// names resolve to the header's extern declarations.
namespace Vulkan::EmbeddedShaders {

#include "common/vulkan/embedded_spirv/vram_replacement_fs.inc"

#include "common/vulkan/embedded_spirv/adaptive_downsample_blur_fs.inc"
#include "common/vulkan/embedded_spirv/adaptive_downsample_composite_fs.inc"
#include "common/vulkan/embedded_spirv/adaptive_downsample_mip_fs.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_bilinear_fs_cached_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_jinc2_fs_cached_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_centroid_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_centroid_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_none_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_none_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_sample_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_cached_sample_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_centroid_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_centroid_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_none_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_none_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_sample_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_nearest_fs_sample_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_textured_xbr_fs_cached_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_centroid_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_centroid_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_centroid_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_centroid_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_none_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_none_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_none_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_none_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_sample_persp_dual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_sample_persp_dual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_sample_persp_nodual.inc"
#include "common/vulkan/embedded_spirv/batch_untextured_fs_sample_persp_nodual_nodepth.inc"
#include "common/vulkan/embedded_spirv/batch_vs_textured_centroid_persp.inc"
#include "common/vulkan/embedded_spirv/batch_vs_textured_none_persp.inc"
#include "common/vulkan/embedded_spirv/batch_vs_textured_sample_persp.inc"
#include "common/vulkan/embedded_spirv/batch_vs_untextured_centroid_persp.inc"
#include "common/vulkan/embedded_spirv/batch_vs_untextured_none_persp.inc"
#include "common/vulkan/embedded_spirv/batch_vs_untextured_sample_persp.inc"
#include "common/vulkan/embedded_spirv/box_sample_downsample_fs.inc"
#include "common/vulkan/embedded_spirv/display_fs.inc"
#include "common/vulkan/embedded_spirv/display_msaa_fs.inc"
#include "common/vulkan/embedded_spirv/present_cursor_fs.inc"
#include "common/vulkan/embedded_spirv/present_display_fs.inc"
#include "common/vulkan/embedded_spirv/present_fullscreen_vs.inc"
#include "common/vulkan/embedded_spirv/screen_quad_vs.inc"
#include "common/vulkan/embedded_spirv/uv_quad_vs.inc"
#include "common/vulkan/embedded_spirv/vram_copy_fs.inc"
#include "common/vulkan/embedded_spirv/vram_fill_fs.inc"
#include "common/vulkan/embedded_spirv/vram_readback_fs.inc"
#include "common/vulkan/embedded_spirv/vram_readback_msaa_fs.inc"
#include "common/vulkan/embedded_spirv/vram_update_depth_fs.inc"
#include "common/vulkan/embedded_spirv/vram_update_depth_msaa_fs.inc"
#include "common/vulkan/embedded_spirv/vram_write_ssbo_fs.inc"
#include "common/vulkan/embedded_spirv/vram_write_texbuf_fs.inc"

// Batch VS blob lookup table. Index encoding (must match
// GetBatchVertexShaderBlob below):
//
//   attr   = textured ? 1 : 0                          // 0..1
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)   // 0..2
//
//   index  = attr * 3 + interp                         // 0..5
//
// Macro keeps the table readable and ensures the symbol and size
// stay in lock-step.
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_vs_blobs[6] = {
  // attr = 0 (untextured)
  BLOB(batch_vs_untextured_none_persp),         // [0] interp=none
  BLOB(batch_vs_untextured_centroid_persp),     // [1] interp=centroid
  BLOB(batch_vs_untextured_sample_persp),       // [2] interp=sample
  // attr = 1 (textured, always with UV limits since the UV_LIMITS-
  // routing commit lifted the axis to the FS-side u_uv_limits
  // cbuffer scalar - the VS now unconditionally emits a_uv_limits +
  // v_uv_limits when textured, the FS decides at runtime whether to
  // consume it).
  BLOB(batch_vs_textured_none_persp),           // [3]
  BLOB(batch_vs_textured_centroid_persp),       // [4]
  BLOB(batch_vs_textured_sample_persp),         // [5]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchVertexShaderBlob(bool textured,
                                                   bool msaa,
                                                   bool per_sample_shading)
{
  const unsigned attr   = textured ? 1u : 0u;
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned index  = attr * 3u + interp;
  return k_batch_vs_blobs[index];
}

// Batch FS untextured blob table. Index encoding (must match
// GetBatchUntexturedFragmentShaderBlob below):
//
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)   (0..2)
//   dual   = dual_source ? 1 : 0                       (0..1)
//
//   index  = interp * 2 + dual + no_depth * 6          (0..11)
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_untextured_fs_blobs[12] = {
  BLOB(batch_untextured_fs_none_persp_nodual), // [0]
  BLOB(batch_untextured_fs_none_persp_dual), // [1]
  BLOB(batch_untextured_fs_centroid_persp_nodual), // [2]
  BLOB(batch_untextured_fs_centroid_persp_dual), // [3]
  BLOB(batch_untextured_fs_sample_persp_nodual), // [4]
  BLOB(batch_untextured_fs_sample_persp_dual), // [5]
  BLOB(batch_untextured_fs_none_persp_nodual_nodepth), // [6]
  BLOB(batch_untextured_fs_none_persp_dual_nodepth), // [7]
  BLOB(batch_untextured_fs_centroid_persp_nodual_nodepth), // [8]
  BLOB(batch_untextured_fs_centroid_persp_dual_nodepth), // [9]
  BLOB(batch_untextured_fs_sample_persp_nodual_nodepth), // [10]
  BLOB(batch_untextured_fs_sample_persp_dual_nodepth), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchUntexturedFragmentShaderBlob(bool msaa,
                                                               bool per_sample_shading,
                                                               bool dual_source,
                                                               bool no_depth)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_untextured_fs_blobs[index + (no_depth ? 6u : 0u)];
}


// Batch FS textured-Nearest blob table. Index encoding (must match
// GetBatchTexturedNearestFragmentShaderBlob below):
//
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)        (0..2)
//   dual   = dual_source ? 1 : 0                            (0..1)
//
//   index  = interp*2 + dual + no_depth*6               (0..11)
//
// UV_LIMITS was a fifth axis (24 blobs prior) - collapsed to the
// u_uv_limits cbuffer scalar so the Nearest FS source has a single
// shape and runtime-branches on the cbuffer value. Brings the Nearest
// cube into parity shape with the Bilinear / JINC2 / xBR families.
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_textured_nearest_fs_blobs[12] = {
  BLOB(batch_textured_nearest_fs_none_persp_nodual), // [0]
  BLOB(batch_textured_nearest_fs_none_persp_dual), // [1]
  BLOB(batch_textured_nearest_fs_centroid_persp_nodual), // [2]
  BLOB(batch_textured_nearest_fs_centroid_persp_dual), // [3]
  BLOB(batch_textured_nearest_fs_sample_persp_nodual), // [4]
  BLOB(batch_textured_nearest_fs_sample_persp_dual), // [5]
  BLOB(batch_textured_nearest_fs_none_persp_nodual_nodepth), // [6]
  BLOB(batch_textured_nearest_fs_none_persp_dual_nodepth), // [7]
  BLOB(batch_textured_nearest_fs_centroid_persp_nodual_nodepth), // [8]
  BLOB(batch_textured_nearest_fs_centroid_persp_dual_nodepth), // [9]
  BLOB(batch_textured_nearest_fs_sample_persp_nodual_nodepth), // [10]
  BLOB(batch_textured_nearest_fs_sample_persp_dual_nodepth), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchTexturedNearestFragmentShaderBlob(bool msaa,
                                                               bool per_sample_shading,
                                                               bool dual_source,
                                                               bool no_depth)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_textured_nearest_fs_blobs[index + (no_depth ? 6u : 0u)];
}

// Hardware texture page cache variant of the textured-Nearest slice. Same
// index encoding as the VRAM path.
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_textured_nearest_cached_fs_blobs[12] = {
  BLOB(batch_textured_nearest_fs_cached_none_persp_nodual), // [0]
  BLOB(batch_textured_nearest_fs_cached_none_persp_dual), // [1]
  BLOB(batch_textured_nearest_fs_cached_centroid_persp_nodual), // [2]
  BLOB(batch_textured_nearest_fs_cached_centroid_persp_dual), // [3]
  BLOB(batch_textured_nearest_fs_cached_sample_persp_nodual), // [4]
  BLOB(batch_textured_nearest_fs_cached_sample_persp_dual), // [5]
  BLOB(batch_textured_nearest_fs_cached_none_persp_nodual_nodepth), // [6]
  BLOB(batch_textured_nearest_fs_cached_none_persp_dual_nodepth), // [7]
  BLOB(batch_textured_nearest_fs_cached_centroid_persp_nodual_nodepth), // [8]
  BLOB(batch_textured_nearest_fs_cached_centroid_persp_dual_nodepth), // [9]
  BLOB(batch_textured_nearest_fs_cached_sample_persp_nodual_nodepth), // [10]
  BLOB(batch_textured_nearest_fs_cached_sample_persp_dual_nodepth), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchTexturedNearestCachedFragmentShaderBlob(bool msaa,
                                                                          bool per_sample_shading,
                                                                          bool dual_source,
                                                                          bool no_depth)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_textured_nearest_cached_fs_blobs[index + (no_depth ? 6u : 0u)];
}

// Batch FS textured-Bilinear / BilinearBinAlpha blob table. Index
// encoding (must match GetBatchTexturedBilinearFragmentShaderBlob
// below):
//
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)    (0..2)
//   dual   = dual_source ? 1 : 0                        (0..1)
//
//   index  = interp*2 + dual                            (0..5)
//
// Those for the decoded pages of the texture cache come after them. The other filters have the same table.
//
// BINALPHA (id=110) is a per-call spec constant, not a structural
// axis - it just toggles the final ialpha quantisation step.
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_textured_bilinear_fs_blobs[12] = {
  BLOB(batch_textured_bilinear_fs_none_persp_nodual), // [0]
  BLOB(batch_textured_bilinear_fs_none_persp_dual), // [1]
  BLOB(batch_textured_bilinear_fs_centroid_persp_nodual), // [2]
  BLOB(batch_textured_bilinear_fs_centroid_persp_dual), // [3]
  BLOB(batch_textured_bilinear_fs_sample_persp_nodual), // [4]
  BLOB(batch_textured_bilinear_fs_sample_persp_dual), // [5]
  BLOB(batch_textured_bilinear_fs_cached_none_persp_nodual), // [6]
  BLOB(batch_textured_bilinear_fs_cached_none_persp_dual), // [7]
  BLOB(batch_textured_bilinear_fs_cached_centroid_persp_nodual), // [8]
  BLOB(batch_textured_bilinear_fs_cached_centroid_persp_dual), // [9]
  BLOB(batch_textured_bilinear_fs_cached_sample_persp_nodual), // [10]
  BLOB(batch_textured_bilinear_fs_cached_sample_persp_dual), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchTexturedBilinearFragmentShaderBlob(bool msaa,
                                                               bool per_sample_shading,
                                                               bool dual_source,
                                                               bool cached_pages)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_textured_bilinear_fs_blobs[index + (cached_pages ? 6u : 0u)];
}

// Batch FS textured-JINC2 / JINC2BinAlpha blob table. Index encoding (same as
// Bilinear / matches GetJinc2... helper below):
//
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)    (0..2)
//   dual   = dual_source ? 1 : 0                        (0..1)
//
//   index  = interp*2 + dual                            (0..5)
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_textured_jinc2_fs_blobs[12] = {
  BLOB(batch_textured_jinc2_fs_none_persp_nodual), // [0]
  BLOB(batch_textured_jinc2_fs_none_persp_dual), // [1]
  BLOB(batch_textured_jinc2_fs_centroid_persp_nodual), // [2]
  BLOB(batch_textured_jinc2_fs_centroid_persp_dual), // [3]
  BLOB(batch_textured_jinc2_fs_sample_persp_nodual), // [4]
  BLOB(batch_textured_jinc2_fs_sample_persp_dual), // [5]
  BLOB(batch_textured_jinc2_fs_cached_none_persp_nodual), // [6]
  BLOB(batch_textured_jinc2_fs_cached_none_persp_dual), // [7]
  BLOB(batch_textured_jinc2_fs_cached_centroid_persp_nodual), // [8]
  BLOB(batch_textured_jinc2_fs_cached_centroid_persp_dual), // [9]
  BLOB(batch_textured_jinc2_fs_cached_sample_persp_nodual), // [10]
  BLOB(batch_textured_jinc2_fs_cached_sample_persp_dual), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchTexturedJINC2FragmentShaderBlob(bool msaa,
                                                               bool per_sample_shading,
                                                               bool dual_source,
                                                               bool cached_pages)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_textured_jinc2_fs_blobs[index + (cached_pages ? 6u : 0u)];
}

// Batch FS textured-xBR / xBRBinAlpha blob table. Index encoding (same as
// Bilinear / matches GetXbr... helper below):
//
//   interp = per_sample_shading ? 2 : (msaa ? 1 : 0)    (0..2)
//   dual   = dual_source ? 1 : 0                        (0..1)
//
//   index  = interp*2 + dual                            (0..5)
#define BLOB(name) { k_##name, k_##name##_size_bytes }
const EmbeddedShaderBlob k_batch_textured_xbr_fs_blobs[12] = {
  BLOB(batch_textured_xbr_fs_none_persp_nodual), // [0]
  BLOB(batch_textured_xbr_fs_none_persp_dual), // [1]
  BLOB(batch_textured_xbr_fs_centroid_persp_nodual), // [2]
  BLOB(batch_textured_xbr_fs_centroid_persp_dual), // [3]
  BLOB(batch_textured_xbr_fs_sample_persp_nodual), // [4]
  BLOB(batch_textured_xbr_fs_sample_persp_dual), // [5]
  BLOB(batch_textured_xbr_fs_cached_none_persp_nodual), // [6]
  BLOB(batch_textured_xbr_fs_cached_none_persp_dual), // [7]
  BLOB(batch_textured_xbr_fs_cached_centroid_persp_nodual), // [8]
  BLOB(batch_textured_xbr_fs_cached_centroid_persp_dual), // [9]
  BLOB(batch_textured_xbr_fs_cached_sample_persp_nodual), // [10]
  BLOB(batch_textured_xbr_fs_cached_sample_persp_dual), // [11]
};
#undef BLOB

const EmbeddedShaderBlob& GetBatchTexturedXBRFragmentShaderBlob(bool msaa,
                                                               bool per_sample_shading,
                                                               bool dual_source,
                                                               bool cached_pages)
{
  const unsigned interp = per_sample_shading ? 2u : (msaa ? 1u : 0u);
  const unsigned dual   = dual_source ? 1u : 0u;
  const unsigned index  = interp * 2u + dual;
  return k_batch_textured_xbr_fs_blobs[index + (cached_pages ? 6u : 0u)];
}

VkShaderModule CreateShaderModule(const uint32_t* spv, size_t spv_size_bytes)
{
  if (!spv || spv_size_bytes == 0)
  {
    Log_ErrorPrint("CreateShaderModule called with empty SPIR-V blob");
    return VK_NULL_HANDLE;
  }
  if ((spv_size_bytes % sizeof(uint32_t)) != 0)
  {
    Log_ErrorPrintf("CreateShaderModule SPIR-V size %zu is not a multiple of 4", spv_size_bytes);
    return VK_NULL_HANDLE;
  }

  const VkShaderModuleCreateInfo ci = {
    VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
    nullptr,
    0,
    spv_size_bytes,
    spv,
  };

  VkShaderModule mod = VK_NULL_HANDLE;
  VkResult res = vkCreateShaderModule(g_vulkan_context->GetDevice(), &ci, nullptr, &mod);
  if (res != VK_SUCCESS)
  {
    LOG_VULKAN_ERROR(res, "vkCreateShaderModule() failed for embedded SPIR-V: ");
    return VK_NULL_HANDLE;
  }
  return mod;
}

} // namespace Vulkan::EmbeddedShaders
