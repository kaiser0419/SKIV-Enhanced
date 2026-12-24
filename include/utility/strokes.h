#pragma once

// What is drawn on an image (see tabs/annotate.cpp): freehand strokes, shapes (arrows, rectangles, ellipses) and text,
//   their shape, and drawing them into an image's pixels. Only needs Dear ImGui's ImVec2, DirectXTex, and DirectWrite and
//     Direct2D (for text), so that it can be tested on its own.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <imgui/imgui.h>
#include <utility/image_edit.h>
#include "DirectXTex/DirectXTex.h"

#include <atlbase.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>

#pragma comment (lib, "d2d1.lib")
#pragma comment (lib, "dwrite.lib")

enum class skiv_stroke_kind_e { Freehand, Arrow, Rectangle, Ellipse, Text };

struct skiv_stroke_s {
  skiv_stroke_kind_e   kind  = skiv_stroke_kind_e::Freehand;
  std::vector <ImVec2> points;                      // As drawn, in the image's pixels (shapes: from where to where)
  std::vector <ImVec2> path;                        // Smoothed (SKIV_Stroke_Smooth), or the outline of a shape: what is
                                                    //   shown and saved
  std::vector <ImVec2> fill;                        // A convex polygon filled in, as well (an arrow's head)
  ImU32                color = IM_COL32_WHITE;      // sRGB, opaque
  float                width = 1.0f;                // In the image's pixels

  // Text
  std::wstring         text;
  ImVec2               at;                          // Its top left, in the image's pixels
  float                size   = 0.0f;               // Of its font, in the image's pixels
  ImVec2               extent;                      // Of its lines (SKIV_Text_Extent), before it is turned
  skiv_orient_s        orient;                      // Which way up it is (turned around at, along with the image)

  mutable std::shared_ptr <void>
                       cache;                       // What it is shown with (tabs/annotate.cpp)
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

// Makes the outline of a shape (or the shaft and head of an arrow) from one corner (or the tail) to the other (the tip)
inline void
SKIV_Stroke_Shape (skiv_stroke_s& stroke, const ImVec2& a, const ImVec2& b)
{
  stroke.points = { a, b };
  stroke.path.clear ( );
  stroke.fill.clear ( );

  switch (stroke.kind)
  {
    case skiv_stroke_kind_e::Rectangle:
      stroke.path = { a, ImVec2 (b.x, a.y), b, ImVec2 (a.x, b.y), a };
      break;

    case skiv_stroke_kind_e::Ellipse:
    {
      const ImVec2 center ((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f),
                   radius (std::abs (b.x - a.x) * 0.5f, std::abs (b.y - a.y) * 0.5f);

      // Segments of about a pixel and a half (Ramanujan's approximation of its perimeter)
      const float perimeter = 3.14159265f * (3.0f * (radius.x + radius.y) -
                                std::sqrt ((3.0f * radius.x + radius.y) * (radius.x + 3.0f * radius.y)));
      const int   count     = std::clamp (static_cast <int> (perimeter / 1.5f), 32, 2048);

      for (int i = 0; i <= count; i++)
      {
        const float angle = 6.28318531f * static_cast <float> (i % count) / static_cast <float> (count);

        stroke.path.push_back (ImVec2 (center.x + radius.x * std::cos (angle), center.y + radius.y * std::sin (angle)));
      }
      break;
    }

    case skiv_stroke_kind_e::Arrow:
    {
      const float dx = b.x - a.x, dy = b.y - a.y,
                  length = std::hypot (dx, dy);

      if (length <= 0.0f)
      {
        stroke.path = { a };
        break;
      }

      // Its head: as long as four and a half times the shaft is thick, and half as wide as it is long (a shorter one
      //   on a short arrow)
      const ImVec2 along  (dx / length, dy / length),
                   across (-along.y, along.x);
      const float  head = std::min (stroke.width * 4.5f, length * 0.6f),
                   half = head * 0.5f;
      const ImVec2 base (b.x - along.x * head, b.y - along.y * head);

      stroke.path = { a, base };
      stroke.fill = { b, ImVec2 (base.x + across.x * half, base.y + across.y * half),
                         ImVec2 (base.x - across.x * half, base.y - across.y * half) };
      break;
    }

    default:
      stroke.path = stroke.points;
      break;
  }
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

// How far a point is from a polygon's edges: negative inside of it
inline float
SKIV_Polygon_Distance (const std::vector <ImVec2>& polygon, const ImVec2& p)
{
  bool  inside   = false;
  float distance = FLT_MAX;

  for (size_t i = 0, j = polygon.size ( ) - 1; i < polygon.size ( ); j = i++)
  {
    const ImVec2& a = polygon [i];
    const ImVec2& b = polygon [j];

    if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
      inside = ! inside;

    distance = std::min (distance, SKIV_Stroke_SegmentDistance (p, a, b));
  }

  return (inside) ? -distance : distance;
}

#pragma region Text

// Text is laid out by DirectWrite, in one font, without wrapping (only at line breaks)
static constexpr const wchar_t* SKIV_Text_FontFamily = L"Segoe UI";

inline IDWriteFactory*
SKIV_Text_DWrite (void)
{
  static CComPtr <IDWriteFactory> factory = [](void) {
    CComPtr <IDWriteFactory> created;
    DWriteCreateFactory (DWRITE_FACTORY_TYPE_SHARED, __uuidof (IDWriteFactory), reinterpret_cast <IUnknown**> (&created.p));
    return created;
  } ( );

  return factory.p;
}

inline CComPtr <IDWriteTextLayout>
SKIV_Text_Layout (const std::wstring& text, float size)
{
  CComPtr <IDWriteTextFormat> format;
  CComPtr <IDWriteTextLayout> layout;

  IDWriteFactory* factory = SKIV_Text_DWrite ( );

  if (factory == nullptr || ! (size > 0.0f) ||
      FAILED (factory->CreateTextFormat (SKIV_Text_FontFamily, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, size, L"", &format.p)))
    return layout;

  format->SetWordWrapping (DWRITE_WORD_WRAPPING_NO_WRAP);

  factory->CreateTextLayout (text.c_str ( ), static_cast <UINT32> (text.size ( )), format, 0.0f, 0.0f, &layout.p);

  return layout;
}

// The size of its lines (in the units of size)
inline ImVec2
SKIV_Text_Extent (const std::wstring& text, float size)
{
  DWRITE_TEXT_METRICS metrics = { };

  if (auto layout = SKIV_Text_Layout (text, size); layout == nullptr || FAILED (layout->GetMetrics (&metrics)))
    return ImVec2 (0.0f, size);

  return ImVec2 (metrics.widthIncludingTrailingWhitespace, metrics.height);
}

// Where the caret is before a character (of index; text.size ( ): the end): its top, and the height of its line
inline ImVec2
SKIV_Text_Caret (const std::wstring& text, float size, size_t index, float& height)
{
  DWRITE_HIT_TEST_METRICS hit = { };
  FLOAT                   x   = 0.0f,
                          y   = 0.0f;

  height = size * 1.33f;

  auto layout = SKIV_Text_Layout (text, size);

  if (layout == nullptr || FAILED (layout->HitTestTextPosition (static_cast <UINT32> (std::min (index, text.size ( ))), FALSE, &x, &y, &hit)))
    return ImVec2 (0.0f, 0.0f);

  height = hit.height;

  return ImVec2 (x, hit.top);
}

// The index of the character the caret goes before, for a point (relative to the text's top left)
inline size_t
SKIV_Text_HitTest (const std::wstring& text, float size, const ImVec2& p)
{
  DWRITE_HIT_TEST_METRICS hit      = { };
  BOOL                    trailing = FALSE,
                          inside   = FALSE;

  auto layout = SKIV_Text_Layout (text, size);

  if (layout == nullptr || FAILED (layout->HitTestPoint (p.x, p.y, &trailing, &inside, &hit)))
    return text.size ( );

  return std::min (text.size ( ), static_cast <size_t> (hit.textPosition) + ((trailing) ? hit.length : 0));
}

// Its coverage of the pixels of a layer, antialiased: where it is in the layer (x, y; it may be partly outside of it)
struct skiv_text_mask_s {
  int64_t               x      = 0,
                        y      = 0;
  size_t                width  = 0,
                        height = 0;
  std::vector <uint8_t> alpha;
};

// scale: the layer's pixels per pixel of the image the text was put on
inline bool
SKIV_Text_Render (const skiv_stroke_s& stroke, float scale, skiv_text_mask_s& mask)
{
  mask = skiv_text_mask_s { };

  if (stroke.text.empty ( ))
    return false;

  static CComPtr <ID2D1Factory> s_d2d = [](void) {
    CComPtr <ID2D1Factory> created;
    D2D1CreateFactory (D2D1_FACTORY_TYPE_MULTI_THREADED, &created.p);
    return created;
  } ( );

  static CComPtr <IWICImagingFactory> s_wic = [](void) {
    CComPtr <IWICImagingFactory> created;
    CoCreateInstance (CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS (&created.p));
    return created;
  } ( );

  auto layout = SKIV_Text_Layout (stroke.text, stroke.size * scale);

  DWRITE_OVERHANG_METRICS overhang = { };

  if (s_d2d == nullptr || s_wic == nullptr || layout == nullptr || FAILED (layout->GetOverhangMetrics (&overhang)))
    return false;

  // Drawn upright, and turned after (below): from where it would be if it were not turned
  const ImVec2  at = stroke.orient.inverse ( ).apply (stroke.at);

  // Where its glyphs reach (the layout box being empty: its top left), and a pixel more for their antialiased edges
  const ImVec2  origin (at.x * scale, at.y * scale);
  const int64_t x0 = static_cast <int64_t> (std::floor (origin.x - overhang.left))   - 2,
                y0 = static_cast <int64_t> (std::floor (origin.y - overhang.top))    - 2,
                x1 = static_cast <int64_t> (std::ceil  (origin.x + overhang.right))  + 2,
                y1 = static_cast <int64_t> (std::ceil  (origin.y + overhang.bottom)) + 2;

  if (x1 <= x0 || y1 <= y0 || x1 - x0 > 16384 || y1 - y0 > 16384)
    return false;

  const UINT width  = static_cast <UINT> (x1 - x0),
             height = static_cast <UINT> (y1 - y0);

  CComPtr <IWICBitmap>         bitmap;
  CComPtr <ID2D1RenderTarget>  target;
  CComPtr <ID2D1SolidColorBrush> brush;

  const D2D1_RENDER_TARGET_PROPERTIES properties =
    D2D1::RenderTargetProperties (D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                  D2D1::PixelFormat (DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);

  if (FAILED (s_wic->CreateBitmap (width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap.p)) ||
      FAILED (s_d2d->CreateWicBitmapRenderTarget (bitmap, properties, &target.p))                                    ||
      FAILED (target->CreateSolidColorBrush (D2D1::ColorF (1.0f, 1.0f, 1.0f, 1.0f), &brush.p)))
    return false;

  target->SetTextAntialiasMode (D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  target->BeginDraw            ( );
  target->Clear                (D2D1::ColorF (0.0f, 0.0f, 0.0f, 0.0f));
  target->DrawTextLayout       (D2D1::Point2F (origin.x - static_cast <float> (x0), origin.y - static_cast <float> (y0)), layout, brush);

  if (FAILED (target->EndDraw ( )))
    return false;

  CComPtr <IWICBitmapLock> lock;
  const WICRect            rect = { 0, 0, static_cast <INT> (width), static_cast <INT> (height) };
  UINT                     stride = 0, size = 0;
  BYTE*                    pixels = nullptr;

  if (FAILED (bitmap->Lock (&rect, WICBitmapLockRead, &lock.p)) || FAILED (lock->GetStride (&stride)) ||
      FAILED (lock->GetDataPointer (&size, &pixels)) || pixels == nullptr)
    return false;

  mask.x      = x0;
  mask.y      = y0;
  mask.width  = width;
  mask.height = height;
  mask.alpha.resize (static_cast <size_t> (width) * height);

  for (UINT y = 0; y < height; y++)
    for (UINT x = 0; x < width; x++)
      mask.alpha [static_cast <size_t> (y) * width + x] = pixels [static_cast <size_t> (y) * stride + x * 4 + 3];

  // Turned along with the image (by whole pixels: it stays as sharp)
  if (! stroke.orient.upright ( ))
  {
    const skiv_orient_s& o      = stroke.orient;
    const skiv_edit_s    turn   = { { }, o };
    const auto           sides  = turn.size (width, height);
    const int64_t        ax     = o.xx * x0 + o.xy * y0, bx = o.xx * x1 + o.xy * y1,
                         ay     = o.yx * x0 + o.yy * y0, by = o.yx * x1 + o.yy * y1;
    std::vector <uint8_t> turned (mask.alpha.size ( ));

    SKIV_Edit_CopyRows (turn, mask.alpha.data ( ), width, width, height, turned.data ( ), sides.first, 1, 0, sides.second);

    mask.alpha  = std::move (turned);
    mask.x      = std::min (ax, bx);
    mask.y      = std::min (ay, by);
    mask.width  = sides.first;
    mask.height = sides.second;
  }

  return true;
}

#pragma endregion

// The stroke turned, and then moved, as the image it is on is
inline std::shared_ptr <const skiv_stroke_s>
SKIV_Stroke_Moved (const skiv_stroke_s& stroke, const skiv_orient_s& turn, const ImVec2& by)
{
  auto moved = std::make_shared <skiv_stroke_s> (stroke);

  auto _Move = [&](ImVec2& p) { p = turn.apply (p); p.x += by.x; p.y += by.y; };

  for (auto* points : { &moved->points, &moved->path, &moved->fill })
    for (ImVec2& p : *points)
      _Move (p);

  // (Dear ImGui fills polygons that go around one way: mirrored, it would go around the other)
  if (turn.mirrored ( ))
    std::reverse (moved->fill.begin ( ), moved->fill.end ( ));

  _Move (moved->at);
  moved->orient = turn.after (moved->orient);
  moved->cache  = nullptr;

  return moved;
}

// Whether the stroke is within radius of a point (in the image's pixels)
inline bool
SKIV_Stroke_Hit (const skiv_stroke_s& stroke, const ImVec2& p, float radius)
{
  if (stroke.kind == skiv_stroke_kind_e::Text)
  {
    const ImVec2 q = stroke.orient.inverse ( ).apply (ImVec2 (p.x - stroke.at.x, p.y - stroke.at.y));

    return q.x >= -radius && q.x <= stroke.extent.x + radius &&
           q.y >= -radius && q.y <= stroke.extent.y + radius;
  }

  if (stroke.fill.size ( ) >= 3 && SKIV_Polygon_Distance (stroke.fill, p) <= radius)
    return true;

  const float reach = radius + stroke.width * 0.5f;

  if (stroke.path.empty ( ))
    return false;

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
  skiv_text_mask_s      text;

  auto _Clamp = [](float v, size_t limit) {
    return static_cast <int64_t> (std::clamp (v, 0.0f, static_cast <float> (limit)));
  };

  // Puts the color over the layer, as much as a mask covers each pixel (of the part from x0, y0 to x1, y1; the mask's
  //   first pixel being at mx, my)
  auto _Composite = [&](ImU32 color, int64_t x0, int64_t y0, int64_t x1, int64_t y1,
                        const uint8_t* source, size_t sourceWidth, int64_t mx, int64_t my)
  {
    const uint32_t rgb [3] = { (color >> IM_COL32_R_SHIFT) & 0xFF,
                               (color >> IM_COL32_G_SHIFT) & 0xFF,
                               (color >> IM_COL32_B_SHIFT) & 0xFF };

    for (int64_t y = y0; y < y1; y++)
    {
      const uint8_t* from = &source [static_cast <size_t> (y - my) * sourceWidth + static_cast <size_t> (x0 - mx)];
            uint8_t* to   = &layer  [(static_cast <size_t> (y) * width + static_cast <size_t> (x0)) * 4];

      for (int64_t x = x0; x < x1; x++, from++, to += 4)
      {
        const uint32_t a = *from;

        if (a == 0)
          continue;

        for (int c = 0; c < 3; c++)
          to [c] = static_cast <uint8_t> ((rgb [c] * a + to [c] * (255 - a) + 127) / 255);

        to [3] = static_cast <uint8_t> ((255 * a + to [3] * (255 - a) + 127) / 255);
      }
    }
  };

  for (const auto& stroke : strokes)
  {
    if (stroke == nullptr)
      continue;

    // Text: laid out at the layer's size
    if (stroke->kind == skiv_stroke_kind_e::Text)
    {
      if (! SKIV_Text_Render (*stroke, scale, text))
        continue;

      const int64_t x0 = std::max <int64_t> (text.x, 0), x1 = std::min <int64_t> (text.x + static_cast <int64_t> (text.width),  static_cast <int64_t> (width)),
                    y0 = std::max <int64_t> (text.y, 0), y1 = std::min <int64_t> (text.y + static_cast <int64_t> (text.height), static_cast <int64_t> (height));

      if (x0 < x1 && y0 < y1)
        _Composite (stroke->color, x0, y0, x1, y1, text.alpha.data ( ), text.width, text.x, text.y);

      continue;
    }

    if (stroke->path.empty ( ))
      continue;

    const float radius = std::max (0.5f, stroke->width * scale * 0.5f),
                reach  = radius + 1.0f;

    // The part of the layer it covers
    ImVec2 lo ( FLT_MAX,  FLT_MAX),
           hi (-FLT_MAX, -FLT_MAX);

    for (const auto* points : { &stroke->path, &stroke->fill })
    {
      for (const ImVec2& p : *points)
      {
        lo.x = std::min (lo.x, p.x * scale); lo.y = std::min (lo.y, p.y * scale);
        hi.x = std::max (hi.x, p.x * scale); hi.y = std::max (hi.y, p.y * scale);
      }
    }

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

    // The polygon filled in (an arrow's head)
    if (stroke->fill.size ( ) >= 3)
    {
      std::vector <ImVec2> polygon;
      ImVec2               plo ( FLT_MAX,  FLT_MAX),
                           phi (-FLT_MAX, -FLT_MAX);

      for (const ImVec2& p : stroke->fill)
      {
        polygon.push_back (ImVec2 (p.x * scale, p.y * scale));

        plo = ImVec2 (std::min (plo.x, polygon.back ( ).x), std::min (plo.y, polygon.back ( ).y));
        phi = ImVec2 (std::max (phi.x, polygon.back ( ).x), std::max (phi.y, polygon.back ( ).y));
      }

      const int64_t px0 = std::max (x0, _Clamp (std::floor (plo.x - 1.0f), width)),  px1 = std::min (x1, _Clamp (std::ceil (phi.x + 1.0f), width)),
                    py0 = std::max (y0, _Clamp (std::floor (plo.y - 1.0f), height)), py1 = std::min (y1, _Clamp (std::ceil (phi.y + 1.0f), height));

      for (int64_t y = py0; y < py1; y++)
      {
        uint8_t* row = &mask [static_cast <size_t> (y - y0) * maskWidth];

        for (int64_t x = px0; x < px1; x++)
        {
          const float distance = SKIV_Polygon_Distance (polygon, ImVec2 (static_cast <float> (x) + 0.5f, static_cast <float> (y) + 0.5f));
          const float coverage = std::clamp (0.5f - distance, 0.0f, 1.0f);

          row [x - x0] = std::max (row [x - x0], static_cast <uint8_t> (coverage * 255.0f + 0.5f));
        }
      }
    }

    _Composite (stroke->color, x0, y0, x1, y1, mask.data ( ), maskWidth, x0, y0);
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
