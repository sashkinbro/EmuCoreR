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

  /// Frames for which nothing in an array is used before its memory is given back.
  static constexpr uint32_t UNUSED_ARRAY_FRAMES = 600;

  struct Page
  {
    uint32_t array = NO_ARRAY;
    uint32_t layer = 0;

    bool IsValid() const { return array != NO_ARRAY; }
  };

  explicit GPUTexturePageLayers(uint32_t layers_per_array, uint32_t max_arrays = MAX_ARRAYS)
    : m_layers_per_array(layers_per_array), m_max_arrays(max_arrays)
  {
  }

  uint32_t GetLayersPerArray() const { return m_layers_per_array; }
  uint32_t GetNumArrays() const { return static_cast<uint32_t>(m_arrays.size()); }
  bool CanAddArray() const { return m_arrays.size() < m_max_arrays; }

  /// The backend has made one more array, the last one.
  void AddArray(uint64_t frame)
  {
    Array& array = m_arrays.emplace_back();
    array.last_release_frame = frame;
    for (uint32_t layer = 0; layer < m_layers_per_array; layer++)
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
    return !m_arrays.empty() && m_arrays.back().free.size() == m_layers_per_array &&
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
  };

  std::vector<Array> m_arrays;
  uint32_t m_layers_per_array;
  uint32_t m_max_arrays;
};
