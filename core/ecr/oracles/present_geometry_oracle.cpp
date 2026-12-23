// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks where the app puts the picture when it shows the texture of the core as it is (app/src/main/cpp/present_geometry.h):
// each pixel of the window has to look at the same place as when a frame is made from the texture first and then shown.
// Needs no core, no game and no Vulkan.
//
//   clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -static-libstdc++ -I../dep/libecr-common/include
//     present_geometry_oracle.cpp -o present_geometry_oracle
#include <cmath>
#include <cstdio>
#include <random>

#include "../../../app/src/main/cpp/present_geometry.h"

using namespace emucorer::vulkan;

namespace {

struct Texel {
  bool black;
  double x, y;
};

// What the presenter's pass looks at for the middle of a pixel of the window, in the texels of the image.
Texel Look(const PresentPart& part, double image_width, double image_height, int x, int y) {
  const double u = (x + 0.5 - part.target.x) / part.target.width;
  const double v = (y + 0.5 - part.target.y) / part.target.height;
  if (part.target.width <= 0 || part.target.height <= 0 || u < 0 || v < 0 || u >= 1 || v >= 1) return {true, 0, 0};
  return {false, (part.source.x + u * part.source.width) * image_width, (part.source.y + v * part.source.height) * image_height};
}

}  // namespace

int main() {
  std::mt19937 rng(20261223);
  const auto pick = [&rng](int from, int to) { return std::uniform_int_distribution<int>(from, to)(rng); };
  int failures = 0, pictures = 0, blacks = 0;
  double worst = 0;
  for (int run = 0; run < 20000; run++) {
    emucorer_display_texture t{};
    const int scale = pick(1, 8);
    t.texture_width = 1024 * scale;
    t.texture_height = 512 * scale;
    t.view_width = pick(8, 640) * scale;
    t.view_height = pick(8, 480) * scale;
    t.view_x = pick(0, static_cast<int>(t.texture_width) - t.view_width);
    t.view_y = pick(0, static_cast<int>(t.texture_height) - t.view_height);
    // As the core has it: the picture with black around it, made smaller when the screen has fewer pixels.
    const double smaller = pick(0, 1) ? 1.0 : pick(30, 99) / 100.0;
    t.width = std::max(static_cast<int>(t.view_width * smaller), 1);
    t.height = std::max(static_cast<int>(t.view_height * smaller), 1);
    t.left = pick(0, 1) ? pick(0, 40 * scale) : 0;
    t.top = pick(0, 1) ? pick(0, 20 * scale) : 0;
    t.frame_width = t.left + t.width + (pick(0, 1) ? pick(0, 40 * scale) : 0);
    t.frame_height = t.top + t.height + (pick(0, 1) ? pick(0, 20 * scale) : 0);

    CropRect crop{0, 0, 0, 0};
    if (pick(0, 2) == 0) crop = {pick(0, 60 * scale), pick(0, 40 * scale), pick(0, 60 * scale), pick(0, 40 * scale)};
    if (pick(0, 9) == 0) crop.left = static_cast<int>(t.frame_width);
    crop = ClampCrop(crop, t.frame_width, t.frame_height);
    const PresentRect dst{pick(0, 400), pick(0, 200), pick(100, 3000), pick(100, 2000)};

    const PresentPart frame = FramePart(t.frame_width, t.frame_height, dst, crop);
    const PresentPart direct = DisplayTexturePart(t, dst, crop);
    // A pixel on the edge may fall on either side of it. Coordinates are floats, some thousands of pixels large.
    const double edge_x = 0.6 * (t.frame_width - crop.left - crop.right) / dst.width + 0.01;
    const double edge_y = 0.6 * (t.frame_height - crop.top - crop.bottom) / dst.height + 0.01;
    for (int probe = 0; probe < 60; probe++) {
      const int x = dst.x + pick(-2, dst.width + 1), y = dst.y + pick(-2, dst.height + 1);
      Texel want = Look(frame, t.frame_width, t.frame_height, x, y);
      if (!want.black) {
        const double in_x = want.x - t.left, in_y = want.y - t.top;
        if (std::min(std::fabs(in_x), std::fabs(in_x - t.width)) < edge_x ||
            std::min(std::fabs(in_y), std::fabs(in_y - t.height)) < edge_y)
          continue;
        if (in_x < 0 || in_y < 0 || in_x > t.width || in_y > t.height)
          want.black = true;
        else
          want = {false, t.view_x + in_x * t.view_width / t.width, t.view_y + in_y * t.view_height / t.height};
      }
      const Texel got = Look(direct, t.texture_width, t.texture_height, x, y);
      (want.black ? blacks : pictures)++;
      const double off = want.black || got.black ? 0 : std::max(std::fabs(want.x - got.x), std::fabs(want.y - got.y));
      worst = std::max(worst, off);
      if (want.black != got.black || off > 0.05) {
        if (failures++ < 10)
          std::printf("run %d pixel %d,%d: wanted %s %.2f,%.2f, got %s %.2f,%.2f\n", run, x, y, want.black ? "black" : "texel",
                      want.x, want.y, got.black ? "black" : "texel", got.x, got.y);
      }
    }
  }
  std::printf("%s present_geometry: %d pixels of pictures, %d black, %d wrong, at most %.4f texels off\n",
              failures ? "FAIL" : "PASS", pictures, blacks, failures, worst);
  return failures ? 1 : 0;
}
