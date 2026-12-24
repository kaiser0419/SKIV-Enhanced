#pragma once

// Cropping an image, and turning it by quarters and mirroring it (see tabs/annotate.cpp): which pixels of the file's image
//   are shown, and which way up. Pixels are only moved, never resampled or converted, so nothing is lost. Only needs Dear
//     ImGui's ImVec2, so that it can be tested on its own.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

#include <imgui/imgui.h>

// Quarter turns and mirroring (y down): x' = xx * x + xy * y, y' = yx * x + yy * y
struct skiv_orient_s {
  int xx = 1, xy = 0,
      yx = 0, yy = 1;

  bool operator== (const skiv_orient_s&) const = default;

  bool   upright  (void) const { return *this == skiv_orient_s { }; }
  bool   mirrored (void) const { return xx * yy - xy * yx < 0; }
  bool   sideways (void) const { return xx == 0; } // The width and height trade places

  ImVec2 apply    (const ImVec2& p) const { return ImVec2 (static_cast <float> (xx) * p.x + static_cast <float> (xy) * p.y,
                                                           static_cast <float> (yx) * p.x + static_cast <float> (yy) * p.y); }

  skiv_orient_s inverse (void) const { return { xx, yx, xy, yy }; }

  // This one, after another
  skiv_orient_s after (const skiv_orient_s& first) const
  {
    return { xx * first.xx + xy * first.yx, xx * first.xy + xy * first.yy,
             yx * first.xx + yy * first.yx, yx * first.xy + yy * first.yy };
  }

  // What brings an area of width x height back to start at 0, 0 once turned
  ImVec2 offset (float width, float height) const
  {
    return ImVec2 ((xx + xy < 0) ? ((sideways ( )) ? height : width)  : 0.0f,
                   (yx + yy < 0) ? ((sideways ( )) ? width  : height) : 0.0f);
  }
};

static constexpr skiv_orient_s SKIV_Orient_Right { 0, -1,  1,  0 }, // Clockwise
                               SKIV_Orient_Left  { 0,  1, -1,  0 },
                               SKIV_Orient_FlipH {-1,  0,  0,  1 }, // Left and right trade places
                               SKIV_Orient_FlipV { 1,  0,  0, -1 };

// In whole pixels
struct skiv_area_s {
  uint32_t x = 0, y = 0, width = 0, height = 0;

  bool operator== (const skiv_area_s&) const = default;
};

struct skiv_edit_s {
  skiv_area_s   crop;   // What is kept of the file's image, in its own pixels (empty: all of it)
  skiv_orient_s orient; // ... then turned

  bool operator== (const skiv_edit_s&) const = default;

  bool cropped (void) const { return crop.width > 0 && crop.height > 0; }
  bool any     (void) const { return cropped ( ) || ! orient.upright ( ); }

  // What is kept of an image of this size
  skiv_area_s kept (uint32_t width, uint32_t height) const
  {
    return (cropped ( )) ? crop : skiv_area_s { 0, 0, width, height };
  }

  // The size an image of this size is shown at
  std::pair <uint32_t, uint32_t> size (uint32_t width, uint32_t height) const
  {
    const skiv_area_s area = kept (width, height);

    return (orient.sideways ( )) ? std::pair (area.height, area.width) : std::pair (area.width, area.height);
  }

  // Turned further, as it is shown
  skiv_edit_s turned (const skiv_orient_s& further) const { return { crop, further.after (orient) }; }

  // Cropped (further), to an area of what is shown of an image of this size
  skiv_edit_s croppedTo (const skiv_area_s& shown, uint32_t width, uint32_t height) const
  {
    const skiv_area_s   area = kept (width, height);
    const skiv_orient_s back = orient.inverse ( );
    const auto          size = this->size (width, height);

    // (In integers: floats would be exact only up to 2^24)
    const int64_t x0 = shown.x, x1 = x0 + shown.width,
                  y0 = shown.y, y1 = y0 + shown.height;

    auto _Back = [&](int64_t cx, int64_t cy, int64_t& x, int64_t& y)
    {
      x = back.xx * cx + back.xy * cy + ((back.xx + back.xy < 0) ? ((back.sideways ( )) ? size.second : size.first)  : 0);
      y = back.yx * cx + back.yy * cy + ((back.yx + back.yy < 0) ? ((back.sideways ( )) ? size.first  : size.second) : 0);
    };

    int64_t ax, ay, bx, by;
    _Back (x0, y0, ax, ay);
    _Back (x1, y1, bx, by);

    skiv_edit_s to = *this;
    to.crop.x      = area.x + static_cast <uint32_t> (std::min (ax, bx));
    to.crop.y      = area.y + static_cast <uint32_t> (std::min (ay, by));
    to.crop.width  = static_cast <uint32_t> (std::max (ax, bx) - std::min (ax, bx));
    to.crop.height = static_cast <uint32_t> (std::max (ay, by) - std::min (ay, by));

    // (All of it, again)
    if (to.crop == skiv_area_s { 0, 0, width, height })
      to.crop = { };

    return to;
  }
};

// Copies rows (first to last, of what is shown) of an image's pixels, as the edit has them. width, height: the size of the
//   image they are copied from; bytes: the size of a pixel, which can be anything.
inline void
SKIV_Edit_CopyRows (const skiv_edit_s& edit, const uint8_t* from, size_t fromPitch, uint32_t width, uint32_t height,
                    uint8_t* to, size_t toPitch, size_t bytes, uint32_t first, uint32_t last)
{
  const skiv_area_s    area = edit.kept (width, height);
  const skiv_orient_s& o    = edit.orient;
  const uint32_t       row  = edit.size (width, height).first;

  // From one pixel to the next one of a row, and where the first one of the first row is
  const ptrdiff_t alongX = o.xx, alongY = o.xy,
                  downX  = o.yx, downY  = o.yy;
  const ptrdiff_t startX = static_cast <ptrdiff_t> (area.x) + ((alongX + downX < 0) ? static_cast <ptrdiff_t> (area.width)  - 1 : 0),
                  startY = static_cast <ptrdiff_t> (area.y) + ((alongY + downY < 0) ? static_cast <ptrdiff_t> (area.height) - 1 : 0);
  const ptrdiff_t step   = alongX * static_cast <ptrdiff_t> (bytes) + alongY * static_cast <ptrdiff_t> (fromPitch);

  auto _Row = [&]<size_t N>(const uint8_t* source, uint8_t* target)
  {
    for (uint32_t x = 0; x < row; x++, source += step, target += N)
      memcpy (target, source, N);
  };

  for (uint32_t y = first; y < last; y++)
  {
    const uint8_t* source = from + (startY + downY * static_cast <ptrdiff_t> (y)) * static_cast <ptrdiff_t> (fromPitch)
                                 + (startX + downX * static_cast <ptrdiff_t> (y)) * static_cast <ptrdiff_t> (bytes);
          uint8_t* target = to + static_cast <size_t> (y) * toPitch;

    if (step == static_cast <ptrdiff_t> (bytes))
      memcpy (target, source, row * bytes);

    else switch (bytes)
    {
      case  4: _Row.template operator ( ) < 4> (source, target); break;
      case  8: _Row.template operator ( ) < 8> (source, target); break;
      case 16: _Row.template operator ( ) <16> (source, target); break;
      default:
        for (uint32_t x = 0; x < row; x++, source += step, target += bytes)
          memcpy (target, source, bytes);
        break;
    }
  }
}
