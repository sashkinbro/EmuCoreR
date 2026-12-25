// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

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

  explicit GPUTexturePageLayers(uint32_t layers_per_array) : m_layers_per_array(layers_per_array) {}

  uint32_t GetLayersPerArray() const { return m_layers_per_array; }
  uint32_t GetNumArrays() const { return static_cast<uint32_t>(m_arrays.size()); }
  bool CanAddArray() const { return m_arrays.size() < MAX_ARRAYS; }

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
    if (m_arrays.empty())
      return false;

    const Array& array = m_arrays.back();
    return array.free.size() == m_layers_per_array && array.free.back().fence <= completed_fence &&
           array.last_release_frame + UNUSED_ARRAY_FRAMES <= frame;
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
};
