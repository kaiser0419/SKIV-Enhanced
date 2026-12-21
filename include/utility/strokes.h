#pragma once

// Freehand strokes drawn on an image (see tabs/annotate.cpp): their shape, and drawing them into an image's pixels.
//   Only needs Dear ImGui's ImVec2 and DirectXTex, so that it can be tested on its own.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include <imgui/imgui.h>
#include "DirectXTex/DirectXTex.h"

struct skiv_stroke_s {
  std::vector <ImVec2> points;                      // As drawn, in the image's pixels
  std::vector <ImVec2> path;                        // Smoothed (SKIV_Stroke_Smooth): what is shown and saved
  ImU32                color = IM_COL32_WHITE;      // sRGB, opaque
  float                width = 1.0f;                // In the image's pixels
};

using skiv_strokes_t = std::vector <std::shared_ptr <const skiv_stroke_s>>;

// Smooths the points into the path: a quadratic B-spline, which starts and ends where they do. step: the length of its
//   segments, about, in the image's pixels.
inline void
SKIV_Stroke_Smooth (skiv_stroke_s& stroke, float step)
{
  const auto& p    = stroke.points;
        auto& path = stroke.path;

  path.clear ( );

  if (p.size ( ) < 3)
  {
    path = p;
    return;
  }

  auto _Mid = [](const ImVec2& a, const ImVec2& b) { return ImVec2 ((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f); };

  path.push_back (p.front ( ));

  ImVec2 from = _Mid (p [0], p [1]);
  path.push_back (from);

  for (size_t i = 1; i + 1 < p.size ( ); i++)
  {
    const ImVec2 to     = _Mid (p [i], p [i + 1]);
    const float  length = std::hypot (p [i].x - from.x, p [i].y - from.y) + std::hypot (to.x - p [i].x, to.y - p [i].y);
    const int    count  = std::clamp (static_cast <int> (length / std::max (step, 0.01f)), 1, 32);

    for (int s = 1; s <= count; s++)
    {
      const float t = static_cast <float> (s) / static_cast <float> (count),
                  u = 1.0f - t;

      path.push_back (ImVec2 (u * u * from.x + 2.0f * u * t * p [i].x + t * t * to.x,
                              u * u * from.y + 2.0f * u * t * p [i].y + t * t * to.y));
    }

    from = to;
  }

  path.push_back (p.back ( ));
}

// How far a point is from a line segment
inline float
SKIV_Stroke_SegmentDistance (const ImVec2& p, const ImVec2& a, const ImVec2& b)
{
  const float dx = b.x - a.x, dy = b.y - a.y,
              l2 = dx * dx + dy * dy,
              t  = (l2 > 0.0f) ? std::clamp (((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0f, 1.0f) : 0.0f;

  return std::hypot (p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

// Whether the stroke is within radius of a point (in the image's pixels)
inline bool
SKIV_Stroke_Hit (const skiv_stroke_s& stroke, const ImVec2& p, float radius)
{
  const float reach = radius + stroke.width * 0.5f;

  if (stroke.path.size ( ) == 1)
    return SKIV_Stroke_SegmentDistance (p, stroke.path [0], stroke.path [0]) <= reach;

  for (size_t i = 1; i < stroke.path.size ( ); i++)
    if (SKIV_Stroke_SegmentDistance (p, stroke.path [i - 1], stroke.path [i]) <= reach)
      return true;

  return false;
}

// Draws the strokes over a transparent layer of width x height (RGBA of 8 bpc, sRGB, premultiplied), with round ends and
//   joins and antialiased edges. scale: the layer's pixels per pixel of the image the strokes were drawn on.
inline void
SKIV_Strokes_Rasterize (const skiv_strokes_t& strokes, float scale, size_t width, size_t height, std::vector <uint8_t>& layer)
{
  layer.assign (width * height * 4, 0);

  std::vector <uint8_t> mask;

  for (const auto& stroke : strokes)
  {
    if (stroke == nullptr || stroke->path.empty ( ))
      continue;

    const float radius = std::max (0.5f, stroke->width * scale * 0.5f),
                reach  = radius + 1.0f;

    // The part of the layer it covers
    ImVec2 lo ( FLT_MAX,  FLT_MAX),
           hi (-FLT_MAX, -FLT_MAX);

    for (const ImVec2& p : stroke->path)
    {
      lo.x = std::min (lo.x, p.x * scale); lo.y = std::min (lo.y, p.y * scale);
      hi.x = std::max (hi.x, p.x * scale); hi.y = std::max (hi.y, p.y * scale);
    }

    auto _Clamp = [](float v, size_t limit) {
      return static_cast <int64_t> (std::clamp (v, 0.0f, static_cast <float> (limit)));
    };

    const int64_t x0 = _Clamp (std::floor (lo.x - reach), width),  x1 = _Clamp (std::ceil (hi.x + reach), width),
                  y0 = _Clamp (std::floor (lo.y - reach), height), y1 = _Clamp (std::ceil (hi.y + reach), height);

    if (x0 >= x1 || y0 >= y1)
      continue;

    const size_t maskWidth = static_cast <size_t> (x1 - x0);

    // Its coverage: the most of any of its segments, so that they do not add up where they meet
    mask.assign (maskWidth * static_cast <size_t> (y1 - y0), 0);

    const size_t segments = std::max <size_t> (1, stroke->path.size ( ) - 1);

    for (size_t i = 0; i < segments; i++)
    {
      const ImVec2 pa = stroke->path [i],
                   pb = stroke->path [std::min (i + 1, stroke->path.size ( ) - 1)];
      const ImVec2 a (pa.x * scale, pa.y * scale),
                   b (pb.x * scale, pb.y * scale);

      const int64_t sx0 = std::max (x0, _Clamp (std::floor (std::min (a.x, b.x) - reach), width)),
                    sx1 = std::min (x1, _Clamp (std::ceil  (std::max (a.x, b.x) + reach), width)),
                    sy0 = std::max (y0, _Clamp (std::floor (std::min (a.y, b.y) - reach), height)),
                    sy1 = std::min (y1, _Clamp (std::ceil  (std::max (a.y, b.y) + reach), height));

      for (int64_t y = sy0; y < sy1; y++)
      {
        uint8_t* row = &mask [static_cast <size_t> (y - y0) * maskWidth];

        for (int64_t x = sx0; x < sx1; x++)
        {
          const float distance = SKIV_Stroke_SegmentDistance (ImVec2 (static_cast <float> (x) + 0.5f, static_cast <float> (y) + 0.5f), a, b);
          const float coverage = std::clamp (radius + 0.5f - distance, 0.0f, 1.0f);

          row [x - x0] = std::max (row [x - x0], static_cast <uint8_t> (coverage * 255.0f + 0.5f));
        }
      }
    }

    const uint32_t color [3] = { (stroke->color >> IM_COL32_R_SHIFT) & 0xFF,
                                 (stroke->color >> IM_COL32_G_SHIFT) & 0xFF,
                                 (stroke->color >> IM_COL32_B_SHIFT) & 0xFF };

    for (int64_t y = y0; y < y1; y++)
    {
      const uint8_t* from = &mask  [static_cast <size_t> (y - y0) * maskWidth];
            uint8_t* to   = &layer [(static_cast <size_t> (y) * width + static_cast <size_t> (x0)) * 4];

      for (size_t x = 0; x < maskWidth; x++, to += 4)
      {
        const uint32_t a = from [x];

        if (a == 0)
          continue;

        for (int c = 0; c < 3; c++)
          to [c] = static_cast <uint8_t> ((color [c] * a + to [c] * (255 - a) + 127) / 255);

        to [3] = static_cast <uint8_t> ((255 * a + to [3] * (255 - a) + 127) / 255);
      }
    }
  }
}

// Draws the strokes into an image, which keeps its format (a compressed one is decompressed). imageWidth: the width of the
//   image they were drawn on. encoded: whether its values are sRGB encoded; otherwise they are linear, white being the
//   value of the strokes' white (scRGB: 1.0 = 80 nits).
inline HRESULT
SKIV_Strokes_Burn (DirectX::ScratchImage& image, const skiv_strokes_t& strokes, float imageWidth, bool encoded, float white)
{
  using namespace DirectX;

  if (strokes.empty ( ))
    return S_OK;

  if (image.GetImages ( ) == nullptr || imageWidth <= 0.0f)
    return E_INVALIDARG;

  HRESULT hr = S_OK;

  if (IsCompressed (image.GetMetadata ( ).format))
  {
    ScratchImage plain;

    if (FAILED (hr = Decompress (*image.GetImages ( ), DXGI_FORMAT_UNKNOWN, plain)))
      return hr;

    image = std::move (plain);
  }

  const Image source = *image.GetImages ( );

  std::vector <uint8_t> layer;
  SKIV_Strokes_Rasterize (strokes, static_cast <float> (source.width) / imageWidth, source.width, source.height, layer);

  // The strokes' colors, as the image has them
  float values [256];

  for (int i = 0; i < 256; i++)
  {
    const float v = static_cast <float> (i) / 255.0f;

    values [i] = (encoded) ? v : white * ((v <= 0.04045f) ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f));
  }

  ScratchImage result;

  hr = TransformImage (source, [&](XMVECTOR* out, const XMVECTOR* in, size_t width, size_t y)
  {
    const uint8_t* over = &layer [y * source.width * 4];

    for (size_t x = 0; x < width; x++, over += 4)
    {
      // (Untouched where there are no strokes)
      if (over [3] == 0)
      {
        out [x] = in [x];
        continue;
      }

      XMFLOAT4A pixel;
      XMStoreFloat4A (&pixel, in [x]);

      const float a       = static_cast <float> (over [3]) / 255.0f,
                  below   = std::clamp (pixel.w, 0.0f, 1.0f) * (1.0f - a),
                  alpha   = a + below;

      // The stroke's color, without its coverage
      auto _Value = [&](int c) { return values [std::min (255, (over [c] * 255 + over [3] / 2) / over [3])]; };

      pixel.x = (_Value (0) * a + pixel.x * below) / alpha;
      pixel.y = (_Value (1) * a + pixel.y * below) / alpha;
      pixel.z = (_Value (2) * a + pixel.z * below) / alpha;
      pixel.w = alpha;

      out [x] = XMLoadFloat4A (&pixel);
    }
  }, result);

  if (SUCCEEDED (hr))
    image = std::move (result);

  return hr;
}
