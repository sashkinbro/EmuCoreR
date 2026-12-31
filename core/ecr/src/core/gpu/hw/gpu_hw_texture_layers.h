// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <vector>

/// Hands out the layers of the texture arrays that hold decoded texture pages. The arrays themselves are with the
/// backend. A layer that was given back is only used again when the GPU is done with it: a fence is any number that
/// grows, and the backend says up to which one everything is finished.
class GPUTexturePageLayers
{
public:
  static constexpr uint32_t NO_ARRAY = UINT32_MAX;
  static constexpr uint32_t MAX_ARRAYS = 6;

  /// A batch reads one array, so the first one grows before there is a second one. Each device has at least as many layers.
  static constexpr uint32_t MAX_GROWN_LAYERS = 256;

  /// Frames for which nothing in an array is used before its memory is given back.
  static constexpr uint32_t UNUSED_ARRAY_FRAMES = 600;

  struct Page
  {
    uint32_t array = NO_ARRAY;
    uint32_t layer = 0;

    bool IsValid() const { return array != NO_ARRAY; }
  };

  /// The layers before the first one are never handed out.
  explicit GPUTexturePageLayers(uint32_t layers_per_array, uint32_t max_arrays = MAX_ARRAYS, uint32_t first_layer = 0)
    : m_layers_per_array(layers_per_array), m_max_arrays(max_arrays), m_first_layer(first_layer)
  {
  }

  uint32_t GetLayersPerArray() const { return m_layers_per_array; }
  uint32_t GetNumArrays() const { return static_cast<uint32_t>(m_arrays.size()); }
  uint32_t GetNumLayers() const
  {
    uint32_t num = 0;
    for (const Array& array : m_arrays)
      num += array.num_layers;
    return num;
  }
  bool CanAddArray() const { return GetNumLayers() + m_layers_per_array <= m_max_arrays * m_layers_per_array; }

  /// How many layers the only array can have instead of those it has now, or 0.
  uint32_t GetGrownArrayLayers() const
  {
    if (m_arrays.size() != 1)
      return 0;

    const uint32_t num_layers = m_arrays.front().num_layers * 2u;
    return (num_layers <= std::min(MAX_GROWN_LAYERS, m_max_arrays * m_layers_per_array)) ? num_layers : 0u;
  }

  /// The backend has put a larger array in place of the only one, with the layers that are taken. Nothing has read the
  /// others yet.
  void GrowArray(uint32_t num_layers)
  {
    Array& array = m_arrays.front();
    for (FreeLayer& layer : array.free)
      layer.fence = 0;
    for (uint32_t layer = array.num_layers; layer < num_layers; layer++)
      array.free.push_back({layer, 0});
    array.num_layers = num_layers;
  }

  /// The backend has made one more array, the last one.
  void AddArray(uint64_t frame)
  {
    Array& array = m_arrays.emplace_back();
    array.last_release_frame = frame;
    array.num_layers = m_layers_per_array;
    for (uint32_t layer = m_first_layer; layer < m_layers_per_array; layer++)
      array.free.push_back({layer, 0});
  }

  /// The first arrays go first, so that pages which are drawn together are in one.
  Page Take(uint64_t completed_fence)
  {
    for (uint32_t i = 0; i < m_arrays.size(); i++)
    {
      std::deque<FreeLayer>& free = m_arrays[i].free;
      if (free.empty() || free.front().fence > completed_fence)
        continue;

      const Page page = {i, free.front().layer};
      free.pop_front();
      return page;
    }
    return {};
  }

  /// The fence is that of the last commands that can read the page.
  void Release(const Page& page, uint64_t fence, uint64_t frame)
  {
    Array& array = m_arrays[page.array];
    array.free.push_back({page.layer, fence});
    array.last_release_frame = frame;
  }

  bool IsLastArrayUnused(uint64_t completed_fence, uint64_t frame) const
  {
    return IsLastArrayFree(completed_fence) && m_arrays.back().last_release_frame + UNUSED_ARRAY_FRAMES <= frame;
  }

  /// Nothing has a layer of the last array, and the GPU is done with it.
  bool IsLastArrayFree(uint64_t completed_fence) const
  {
    return !m_arrays.empty() && m_arrays.back().free.size() == m_arrays.back().num_layers - m_first_layer &&
           std::all_of(m_arrays.back().free.begin(), m_arrays.back().free.end(),
                       [completed_fence](const FreeLayer& layer) { return layer.fence <= completed_fence; });
  }

  /// Also those that the GPU isn't done with yet.
  uint32_t GetNumFreeLayers() const
  {
    size_t num = 0;
    for (const Array& array : m_arrays)
      num += array.free.size();
    return static_cast<uint32_t>(num);
  }

  void RemoveLastArray() { m_arrays.pop_back(); }

private:
  struct FreeLayer
  {
    uint32_t layer;
    uint64_t fence;
  };

  struct Array
  {
    std::deque<FreeLayer> free; // the one released first is at the front
    uint64_t last_release_frame;
    uint32_t num_layers;
  };

  std::vector<Array> m_arrays;
  uint32_t m_layers_per_array;
  uint32_t m_max_arrays;
  uint32_t m_first_layer;
};
