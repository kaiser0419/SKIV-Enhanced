#include <SKIV.h>
#include <utility/utility.h>
#include <utility/skif_imgui.h>
#include <imgui/imgui_internal.h>
#include <fonts/fa_621.h>

#include <utility/image_decode.h>
#include <utility/strokes.h>
#include <tabs/annotate.h>

#include <concurrent_queue.h>
#include <memory>
#include <ppl.h>
#include <unordered_map>
#include <unordered_set>

extern float SKIF_ImGui_GlobalDPIScale;
extern CComPtr <ID3D11Device> SKIF_D3D11_GetDevice (bool bWait = true);
extern concurrency::concurrent_queue <IUnknown *> SKIF_ResourcesToFree;

enum class Tool { None, Pen, Arrow, Rectangle, Ellipse, Text, Eraser, Crop };

// Textures of text that are no longer drawn with: let go of in the next frame (this one's draw lists may have them)
static std::vector <CComPtr <ID3D11ShaderResourceView>> s_retired;

// The textures of text (alive or retired): drawn as the font atlas is (see SKIV_Annotate_IsCoverageTexture)
static std::unordered_set <const void*> s_coverage;

static void
_ReleaseRetired (void)
{
  for (const auto& srv : s_retired)
    s_coverage.erase (srv.p);

  s_retired.clear ( );
}

bool
SKIV_Annotate_IsCoverageTexture (const void* srv)
{
  return (srv != nullptr && ! s_coverage.empty ( ) && s_coverage.contains (srv));
}

// What a text is shown with (skiv_stroke_s::cache): its coverage at the image's size, as an alpha-only texture
struct text_cache_s {
  std::wstring                         text;
  float                                size = 0.0f;
  ImVec2                               at;
  ImVec2                               min, max; // Where the texture goes, in the image's pixels
  CComPtr <ID3D11ShaderResourceView>   srv;

  ~text_cache_s (void) { if (srv != nullptr) s_retired.push_back (std::move (srv)); }
};

// What was done to an image: the strokes (in the pixels of the image as it is shown), and how it is cropped and turned
struct state_s {
  skiv_strokes_t strokes;
  skiv_edit_s    edit;

  bool operator== (const state_s&) const = default;
};

// Each change makes a new list of strokes (of shared strokes), so undoing goes back to an older one.
struct drawing_s : state_s {
  std::wstring          path;
  state_s               saved;   // As it was when last saved or copied
  std::vector <state_s> undo,
                        redo;

  state_s& now (void) { return *this; }

  void change (skiv_strokes_t&& to, const skiv_edit_s& toEdit)
  {
    undo.push_back (std::exchange (now ( ), state_s { std::move (to), toEdit }));
    redo.clear ( );
  }

  void change (skiv_strokes_t&& to) { change (std::move (to), skiv_edit_s (edit)); }

  bool step (std::vector <state_s>& from, std::vector <state_s>& to)
  {
    if (from.empty ( ))
      return false;

    to.push_back (std::exchange (now ( ), std::move (from.back ( ))));
    from.pop_back ( );

    return true;
  }

  // (An image that was only turned, say to look at it, is not worth asking about)
  bool unsaved (void) const { return (! strokes.empty ( ) || edit.cropped ( )) && ! (static_cast <const state_s&> (*this) == saved); }
};

// By the file and its state (see _Key): a file that is written anew is another image
static std::unordered_map <std::wstring, drawing_s> s_drawings;

static std::wstring s_key;               // The image shown (empty: none, or one that cannot be drawn on)
static void*        s_image  = nullptr;  // ... its texture
static ImVec2       s_imageSize;         // ... its size (as it is shown)

// The image shown, as it is in its file, and how it was cropped and turned to make the texture shown
static struct {
  CComPtr <ID3D11ShaderResourceView> srv;    // (Only if it was: otherwise the image shown has it)
  uint32_t                           width  = 0,
                                     height = 0;
  ImVec2                             source; // image_s::source_size
  skiv_edit_s                        edit;
} s_file;

static Tool  s_tool     = Tool::None;
static int   s_color    = 0;
static int   s_width    = 1;
static int   s_textSize = 1;

static std::shared_ptr <skiv_stroke_s> s_stroke; // Being drawn (a freehand stroke, or a shape being dragged out)
static ImVec2 s_shapeFrom;                       //   ... a shape: where it was started
static bool  s_erasing      = false;             // The eraser is held down
static bool  s_erasedAny    = false;             //   ... and has erased something (all it does is undone as one)

static std::shared_ptr <skiv_stroke_s> s_text;   // Being typed
static size_t s_caret       = 0;                 //   ... where in it (an index of its characters)
static bool   s_clicked     = false;             // The image was clicked this frame (with a tool)
static float  s_scale       = 1.0f;              // Of the image on screen (its pixels per pixel of the image)

// Cropping: the area dragged out, in whole pixels of the image, until it is applied
enum CropGrab_ { CropGrab_None = 0, CropGrab_Left = 1, CropGrab_Top = 2, CropGrab_Right = 4, CropGrab_Bottom = 8, CropGrab_Move = 16, CropGrab_New = 32 };

static bool   s_cropSet     = false;             // There is one
static ImRect s_crop;
static int    s_cropGrab    = CropGrab_None;     // What of it the mouse holds
static ImVec2 s_cropFrom;                        //   ... since where
static ImRect s_cropWas;                         //   ... and what it was then

static constexpr ImU32 s_colors [] = {
  IM_COL32 (0xE8, 0x11, 0x23, 0xFF), // Red
  IM_COL32 (0xFF, 0xD4, 0x00, 0xFF), // Yellow
  IM_COL32 (0x16, 0xC6, 0x0C, 0xFF), // Green
  IM_COL32 (0x00, 0x78, 0xD7, 0xFF), // Blue
  IM_COL32 (0x00, 0x00, 0x00, 0xFF), // Black
  IM_COL32 (0xFF, 0xFF, 0xFF, 0xFF)  // White
};

static constexpr const char* s_colorNames [] = { "Red", "Yellow", "Green", "Blue", "Black", "White" };

// On screen (at 100% DPI scale): as thick on the image as it looks at the zoom it is drawn at
static constexpr float       s_widths     [] = { 3.0f, 6.0f, 12.0f };
static constexpr const char* s_widthNames [] = { "Thin", "Medium", "Thick" };

// Of text, likewise
static constexpr float       s_textSizes     [] = { 16.0f, 24.0f, 40.0f };
static constexpr const char* s_textSizeNames [] = { "Small text", "Medium text", "Large text" };

static constexpr float       s_eraserRadius  = 6.0f;

static std::wstring
_Key (const std::wstring& path)
{
  WIN32_FILE_ATTRIBUTE_DATA data = { };
  ::GetFileAttributesExW (path.c_str ( ), GetFileExInfoStandard, &data);

  return path + L"|" + std::to_wstring (data.ftLastWriteTime.dwHighDateTime) + L"." + std::to_wstring (data.ftLastWriteTime.dwLowDateTime)
              + L"|" + std::to_wstring (data.nFileSizeHigh)                  + L"." + std::to_wstring (data.nFileSizeLow);
}

static drawing_s*
_Current (void)
{
  if (s_key.empty ( ))
    return nullptr;

  auto it = s_drawings.find (s_key);
  return (it != s_drawings.end ( )) ? &it->second : nullptr;
}

// Ends what the mouse button held down does (a stroke is kept as far as it got)
static void
_EndHeld (void)
{
  // (Not a shape that was only clicked, rather than dragged out)
  if (s_stroke != nullptr && s_stroke->kind != skiv_stroke_kind_e::Freehand && s_stroke->points.size ( ) == 2 &&
      std::hypot (s_stroke->points [1].x - s_stroke->points [0].x, s_stroke->points [1].y - s_stroke->points [0].y) * s_scale < 4.0f * SKIF_ImGui_GlobalDPIScale)
    s_stroke = nullptr;

  if (s_stroke != nullptr)
  {
    if (drawing_s* drawing = _Current ( ))
    {
      skiv_strokes_t strokes = drawing->strokes;
      strokes.push_back (std::move (s_stroke));
      drawing->change   (std::move (strokes));
    }

    s_stroke = nullptr;
  }

  s_erasing   = false;
  s_erasedAny = false;
  s_cropGrab  = CropGrab_None;
}

// Ends the text being typed: it is kept, unless there is nothing (but spaces) in it
static void
_EndText (void)
{
  if (s_text == nullptr)
    return;

  drawing_s* drawing = _Current ( );

  if (drawing != nullptr && s_text->text.find_first_not_of (L" \t\n") != std::wstring::npos)
  {
    s_text->extent = SKIV_Text_Extent (s_text->text, s_text->size);

    skiv_strokes_t strokes = drawing->strokes;
    strokes.push_back (std::move (s_text));
    drawing->change   (std::move (strokes));
  }

  s_text  = nullptr;
  s_caret = 0;
}

static void
_SetTool (Tool tool)
{
  if (tool != s_tool)
  {
    _EndHeld ( );
    _EndText ( );
    s_cropSet = false;
  }

  s_tool = tool;
}

// Crops the image to the area dragged out, and puts the tool down
static void
_ApplyCrop (void)
{
  drawing_s* drawing = _Current ( );

  if (drawing != nullptr && s_cropSet)
  {
    const auto        size = drawing->edit.size (s_file.width, s_file.height);
    const skiv_area_s area = { static_cast <uint32_t> (s_crop.Min.x),        static_cast <uint32_t> (s_crop.Min.y),
                               static_cast <uint32_t> (s_crop.GetWidth ( )), static_cast <uint32_t> (s_crop.GetHeight ( )) };

    if (area.width > 0 && area.height > 0 && area.x + area.width <= size.first && area.y + area.height <= size.second &&
        ! (area == skiv_area_s { 0, 0, size.first, size.second }))
    {
      skiv_strokes_t strokes;

      for (const auto& stroke : drawing->strokes)
        strokes.push_back (SKIV_Stroke_Moved (*stroke, skiv_orient_s { }, ImVec2 (0.0f, 0.0f) - s_crop.Min));

      drawing->change (std::move (strokes), drawing->edit.croppedTo (area, s_file.width, s_file.height));
    }
  }

  _SetTool (Tool::None);
}

bool
SKIV_Annotate_CanEdit (void)
{
  return (_Current ( ) != nullptr);
}

void
SKIV_Annotate_PickCrop (void)
{
  if (_Current ( ) != nullptr)
    _SetTool (Tool::Crop);
}

void
SKIV_Annotate_Turn (skiv_turn_e turn)
{
  drawing_s* drawing = _Current ( );

  if (drawing == nullptr)
    return;

  _EndHeld ( );
  _EndText ( );
  s_cropSet = false;

  const skiv_orient_s& orient = (turn == skiv_turn_e::Right) ? SKIV_Orient_Right :
                                (turn == skiv_turn_e::Left)  ? SKIV_Orient_Left  :
                                (turn == skiv_turn_e::FlipH) ? SKIV_Orient_FlipH : SKIV_Orient_FlipV;

  // What was drawn turns with it
  const auto     size = drawing->edit.size (s_file.width, s_file.height);
  const ImVec2   by   = orient.offset (static_cast <float> (size.first), static_cast <float> (size.second));
  skiv_strokes_t strokes;

  for (const auto& stroke : drawing->strokes)
    strokes.push_back (SKIV_Stroke_Moved (*stroke, orient, by));

  drawing->change (std::move (strokes), drawing->edit.turned (orient));
}

// Makes the texture of an image cropped and turned: of the same format (one that is compressed is decompressed)
static bool
_MakeEdited (ID3D11ShaderResourceView* pFrom, const skiv_edit_s& edit, CComPtr <ID3D11ShaderResourceView>& to)
{
  CComPtr <ID3D11Device>        pDevice = SKIF_D3D11_GetDevice (false);
  CComPtr <ID3D11DeviceContext> pDevCtx;
  CComPtr <ID3D11Resource>      pResource;

  if (pDevice == nullptr || pFrom == nullptr)
    return false;

  pDevice->GetImmediateContext (&pDevCtx.p);
  pFrom  ->GetResource         (&pResource.p);

  D3D11_SHADER_RESOURCE_VIEW_DESC view = { };
  pFrom->GetDesc (&view);

  DirectX::ScratchImage pixels;

  if (pDevCtx == nullptr || pResource == nullptr || FAILED (DirectX::CaptureTexture (pDevice, pDevCtx, pResource, pixels)))
    return false;

  // As its view has it
  if (DirectX::IsTypeless (pixels.GetMetadata ( ).format) && ! pixels.OverrideFormat (view.Format))
    return false;

  if (const DXGI_FORMAT format = pixels.GetMetadata ( ).format; DirectX::IsCompressed (format))
  {
    // (BC6H: to half floats with an alpha channel, as 96-bit textures cannot always be drawn)
    const DXGI_FORMAT plainFormat = (format == DXGI_FORMAT_BC6H_UF16 || format == DXGI_FORMAT_BC6H_SF16) ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                                                                        : DXGI_FORMAT_UNKNOWN;
    DirectX::ScratchImage plain;

    if (FAILED (DirectX::Decompress (*pixels.GetImages ( ), plainFormat, plain)))
      return false;

    pixels = std::move (plain);
  }

  const DirectX::Image from = *pixels.GetImages ( );
  const size_t         bits = DirectX::BitsPerPixel (from.format);

  if (bits < 8 || bits % 8 != 0 || DirectX::IsPacked (from.format) || DirectX::IsPlanar (from.format))
    return false;

  const uint32_t    width  = static_cast <uint32_t> (from.width),
                    height = static_cast <uint32_t> (from.height);
  const skiv_area_s area   = edit.kept (width, height);

  if (static_cast <uint64_t> (area.x) + area.width > width || static_cast <uint64_t> (area.y) + area.height > height)
    return false;

  const auto   size  = edit.size (width, height);
  const size_t bytes = bits / 8,
               pitch = bytes * size.first;
  auto         data  = std::make_unique_for_overwrite <uint8_t []> (pitch * size.second);

  // In bands of rows, on several threads
  constexpr uint32_t rows = 64;

  concurrency::parallel_for (0u, (size.second + rows - 1) / rows, [&](uint32_t band)
  {
    SKIV_Edit_CopyRows (edit, from.pixels, from.rowPitch, width, height, data.get ( ), pitch, bytes,
                        band * rows, std::min ((band + 1) * rows, size.second));
  });

  D3D11_TEXTURE2D_DESC desc = { };
  desc.Width            = size.first;
  desc.Height           = size.second;
  desc.MipLevels        = 1;
  desc.ArraySize        = 1;
  desc.Format           = from.format;
  desc.SampleDesc.Count = 1;
  desc.Usage            = D3D11_USAGE_IMMUTABLE;
  desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

  const D3D11_SUBRESOURCE_DATA initial = { data.get ( ), static_cast <UINT> (pitch), 0 };

  CComPtr <ID3D11Texture2D> pTex;

  return SUCCEEDED (pDevice->CreateTexture2D          (&desc, &initial, &pTex.p)) &&
         SUCCEEDED (pDevice->CreateShaderResourceView (pTex.p, nullptr, &to.p));
}

bool
SKIV_Annotate_ApplyEdit (image_s& image)
{
  drawing_s* drawing = _Current ( );

  if (drawing == nullptr || image.pRawTexSRV.p == nullptr || image.pRawTexSRV.p != s_image || drawing->edit == s_file.edit)
    return false;

  // Always from the image as it is in its file
  CComPtr <ID3D11ShaderResourceView> pFile = (s_file.srv != nullptr) ? s_file.srv : image.pRawTexSRV,
                                     pShown;

  if (! drawing->edit.any ( ))
    pShown = pFile;

  else if (! _MakeEdited (pFile, drawing->edit, pShown))
  {
    PLOG_ERROR << "Failed to crop or turn the image!";

    ImGui::InsertNotification ({ ImGuiToastType::Error, 5000, "The image could not be edited", "It cannot be cropped or rotated." });

    // Back to what is shown
    while (! (drawing->edit == s_file.edit) && drawing->step (drawing->undo, drawing->redo));
    drawing->redo.clear ( );

    if (! (drawing->edit == s_file.edit))
      drawing->now ( ) = state_s { { }, s_file.edit };

    return false;
  }

  // (The textures no longer shown may be drawn in this frame still)
  SKIF_ResourcesToFree.push (image.pRawTexSRV.Detach ( ));
  image.pRawTexSRV = pShown;

  if (s_file.srv != nullptr)
    SKIF_ResourcesToFree.push (s_file.srv.Detach ( ));

  if (drawing->edit.any ( ))
    s_file.srv = pFile;

  s_file.edit = drawing->edit;

  const auto size = s_file.edit.size (s_file.width, s_file.height);

  s_image      = pShown.p;
  s_imageSize  = ImVec2 (static_cast <float> (size.first), static_cast <float> (size.second));
  s_cropSet    = false;

  image.width  = s_imageSize.x;
  image.height = s_imageSize.y;
  image.avail_size_cache = ImVec2 (0.0f, 0.0f); // (Laid out anew)

  // An image scaled down as it was too large: as much of the original's size
  const ImVec2 ratio (s_file.source.x / static_cast <float> (s_file.width), s_file.source.y / static_cast <float> (s_file.height));

  image.source_size = (s_file.edit.orient.sideways ( )) ? ImVec2 (std::round (image.width * ratio.y), std::round (image.height * ratio.x))
                                                        : ImVec2 (std::round (image.width * ratio.x), std::round (image.height * ratio.y));

  return true;
}

static bool
_DrawsShapes (Tool tool)
{
  return (tool == Tool::Pen || tool == Tool::Arrow || tool == Tool::Rectangle || tool == Tool::Ellipse);
}

void
SKIV_Annotate_SetImage (const image_s& image)
{
  // (The last frame was drawn: what it was drawn with can go)
  _ReleaseRetired ( );

  // Animated images cannot be drawn on
  void* shown = (image.anim == nullptr && image.width > 0.0f && image.height > 0.0f) ? image.pRawTexSRV.p : nullptr;

  // (By its path too: a new texture may have the address of one released)
  if (const drawing_s* current = _Current ( );
      shown == s_image && (shown == nullptr || (current != nullptr && current->path == image.file_info.path)))
    return;

  _EndHeld ( );
  _EndText ( );

  // Nothing to keep of an image that was not drawn on
  if (drawing_s* previous = _Current ( ); previous != nullptr && previous->strokes.empty ( ) && ! previous->edit.any ( ) && previous->undo.empty ( ) && previous->redo.empty ( ))
    s_drawings.erase (s_key);

  s_cropSet = false;

  if (s_file.srv != nullptr)
    SKIF_ResourcesToFree.push (s_file.srv.Detach ( ));

  // (It comes as it is in its file: ApplyEdit crops and turns it again, if it was before)
  s_file        = { };
  s_file.width  = static_cast <uint32_t> (image.width);
  s_file.height = static_cast <uint32_t> (image.height);
  s_file.source = image.source_size;

  s_image = shown;
  s_key.clear ( );

  if (shown != nullptr)
  {
    s_key       = _Key (image.file_info.path);
    s_imageSize = ImVec2 (image.width, image.height);
    s_drawings [s_key].path = image.file_info.path;
  }
}

static void
_DrawStroke (ImDrawList* dl, const skiv_stroke_s& stroke, const ImVec2& origin, float scale)
{
  const float radius = std::max (0.5f, stroke.width * scale * 0.5f);

  static std::vector <ImVec2> line;
  line.clear ( );

  auto _Flush = [&](void)
  {
    if (line.size ( ) > 1)
      dl->AddPolyline (line.data ( ), static_cast <int> (line.size ( )), stroke.color, radius * 2.0f);
  };

  auto _Dot = [&](const ImVec2& at)
  {
    dl->AddCircleFilled (at, radius, stroke.color);
  };

  ImVec2 direction;

  for (size_t i = 0; i < stroke.path.size ( ); i++)
  {
    const ImVec2 at   = origin + stroke.path [i] * scale;
    const bool   last = (i + 1 == stroke.path.size ( ));

    if (line.empty ( ))
    {
      line.push_back (at);
      _Dot           (at); // Round ends
      continue;
    }

    const ImVec2 delta  = at - line.back ( );
    const float  length = std::hypot (delta.x, delta.y);

    // (Points closer than this make no difference on screen)
    if (length < 0.75f && ! last)
      continue;

    if (length > 0.0f)
    {
      const ImVec2 towards = delta / length;

      // A round join at a sharp turn (or once the line is long: it is drawn in parts of 16-bit indices)
      if (line.size ( ) > 1 && (direction.x * towards.x + direction.y * towards.y < 0.9f || line.size ( ) > 2000))
      {
        const ImVec2 corner = line.back ( );

        _Flush         ( );
        _Dot           (corner);
        line.clear     ( );
        line.push_back (corner);
      }

      direction = towards;
      line.push_back (at);
    }

    if (last)
      _Dot (at);
  }

  _Flush ( );

  // The polygon filled in (an arrow's head)
  if (stroke.fill.size ( ) >= 3)
  {
    ImVec2 polygon [8];
    const int count = static_cast <int> (std::min <size_t> (stroke.fill.size ( ), IM_ARRAYSIZE (polygon)));

    for (int i = 0; i < count; i++)
      polygon [i] = origin + stroke.fill [i] * scale;

    dl->AddConvexPolyFilled (polygon, count, stroke.color);
  }
}

// Text: as it is drawn into the image (at the image's size), so that what is saved looks as it did
static void
_DrawText (ImDrawList* dl, const skiv_stroke_s& stroke, const ImVec2& origin, float scale)
{
  auto cache = std::static_pointer_cast <text_cache_s> (stroke.cache);

  if (cache == nullptr || cache->text != stroke.text || cache->size != stroke.size || cache->at.x != stroke.at.x || cache->at.y != stroke.at.y) // (Turned: a copy, without it)
  {
    cache       = std::make_shared <text_cache_s> ( );
    cache->text = stroke.text;
    cache->size = stroke.size;
    cache->at   = stroke.at;

    stroke.cache = cache;

    skiv_text_mask_s mask;
    CComPtr <ID3D11Device> pDevice = SKIF_D3D11_GetDevice (false);

    if (pDevice != nullptr && SKIV_Text_Render (stroke, 1.0f, mask))
    {
      D3D11_TEXTURE2D_DESC desc = { };
      desc.Width            = static_cast <UINT> (mask.width);
      desc.Height           = static_cast <UINT> (mask.height);
      desc.MipLevels        = 1;
      desc.ArraySize        = 1;
      desc.Format           = DXGI_FORMAT_A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.Usage            = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

      const D3D11_SUBRESOURCE_DATA data = { mask.alpha.data ( ), static_cast <UINT> (mask.width), 0 };

      CComPtr <ID3D11Texture2D> pTex;

      if (SUCCEEDED (pDevice->CreateTexture2D (&desc, &data, &pTex.p)) &&
          SUCCEEDED (pDevice->CreateShaderResourceView (pTex.p, nullptr, &cache->srv.p)))
      {
        s_coverage.insert (cache->srv.p);

        cache->min = ImVec2 (static_cast <float> (mask.x), static_cast <float> (mask.y));
        cache->max = cache->min + ImVec2 (static_cast <float> (mask.width), static_cast <float> (mask.height));
      }
    }
  }

  if (cache->srv != nullptr)
    dl->AddImage ((ImTextureID) cache->srv.p, origin + cache->min * scale, origin + cache->max * scale, ImVec2 (0, 0), ImVec2 (1, 1), stroke.color);
}

static void
_Draw (ImDrawList* dl, const skiv_stroke_s& stroke, const ImVec2& origin, float scale)
{
  if (stroke.kind == skiv_stroke_kind_e::Text)
    _DrawText   (dl, stroke, origin, scale);
  else
    _DrawStroke (dl, stroke, origin, scale);
}

// The area to crop to: the rest darkened, a frame with handles, and its size
static void
_DrawCrop (ImDrawList* dl, const ImVec2& imagePos, const ImVec2& imageSize, float scale)
{
  const float  dpi    = SKIF_ImGui_GlobalDPIScale,
               line   = std::max (1.0f, ImFloor (dpi));
  const ImVec2 imgMax = imagePos + imageSize,
               a      = ImFloor (imagePos + s_crop.Min * scale),
               b      = ImFloor (imagePos + s_crop.Max * scale);
  const ImU32  shade  = IM_COL32 (0, 0, 0, 150),
               dark   = IM_COL32 (0, 0, 0, 160),
               light  = IM_COL32 (255, 255, 255, 235);

  dl->AddRectFilled (imagePos,                   ImVec2 (imgMax.x, a.y), shade);
  dl->AddRectFilled (ImVec2 (imagePos.x, b.y),   imgMax,                 shade);
  dl->AddRectFilled (ImVec2 (imagePos.x, a.y),   ImVec2 (a.x, b.y),      shade);
  dl->AddRectFilled (ImVec2 (b.x, a.y),          ImVec2 (imgMax.x, b.y), shade);

  dl->AddRect (a - ImVec2 (line, line), b + ImVec2 (line, line), dark,  0.0f, line * 3.0f);
  dl->AddRect (a, b,                                             light, 0.0f, line);

  // The handles: its corners, and the middles of its sides (where there is room for them)
  const float  half   = ImFloor (4.0f * dpi);
  const ImVec2 middle = ImFloor ((a + b) * 0.5f);

  auto _Handle = [&](float x, float y)
  {
    dl->AddRectFilled (ImVec2 (x - half - line, y - half - line), ImVec2 (x + half + line, y + half + line), dark);
    dl->AddRectFilled (ImVec2 (x - half,        y - half),        ImVec2 (x + half,        y + half),        light);
  };

  _Handle (a.x, a.y); _Handle (b.x, a.y); _Handle (a.x, b.y); _Handle (b.x, b.y);

  if (b.x - a.x > half * 10.0f) { _Handle (middle.x, a.y); _Handle (middle.x, b.y); }
  if (b.y - a.y > half * 10.0f) { _Handle (a.x, middle.y); _Handle (b.x, middle.y); }

  char size [64] = { };
  sprintf_s (size, "%.0f x %.0f", s_crop.GetWidth ( ), s_crop.GetHeight ( ));

  // Below it, or inside of it if that is out of sight
  const ImRect clip   = ImGui::GetCurrentWindow ( )->InnerClipRect;
  const ImVec2 extent = ImGui::CalcTextSize (size),
               pad (ImFloor (6.0f * dpi), ImFloor (3.0f * dpi));
  ImVec2       at (middle.x - extent.x * 0.5f, b.y + half * 2.0f + pad.y);

  if (at.y + extent.y + pad.y > clip.Max.y)
    at.y = std::min (b.y, clip.Max.y) - extent.y - pad.y - half * 2.0f;

  at = ImFloor (at);

  dl->AddRectFilled (at - pad, at + extent + pad, IM_COL32 (0, 0, 0, 190), ImFloor (4.0f * dpi));
  dl->AddText       (at, IM_COL32 (255, 255, 255, 255), size);
}

void
SKIV_Annotate_DrawStrokes (const ImVec2& imagePos, const ImVec2& imageSize)
{
  const drawing_s* drawing = _Current ( );

  if (drawing == nullptr || imageSize.x <= 0.0f || imageSize.y <= 0.0f)
    return;

  ImDrawList* dl    = ImGui::GetWindowDrawList ( );
  const float scale = imageSize.x / s_imageSize.x;

  dl->PushClipRect (imagePos, imagePos + imageSize, true);

  for (const auto& stroke : drawing->strokes)
    _Draw (dl, *stroke, imagePos, scale);

  if (s_stroke != nullptr)
    _Draw (dl, *s_stroke, imagePos, scale);

  dl->PopClipRect ( );

  if (s_cropSet)
    _DrawCrop (dl, imagePos, imageSize, scale);

  // The text being typed, with a box around it and the caret
  if (s_text != nullptr)
  {
    _DrawText (dl, *s_text, imagePos, scale);

    float        height = 0.0f;
    const ImVec2 caret  = imagePos + (s_text->at + SKIV_Text_Caret (s_text->text, s_text->size, s_caret, height)) * scale;
    const ImVec2 extent = SKIV_Text_Extent (s_text->text, s_text->size);
    const float  dpi    = SKIF_ImGui_GlobalDPIScale,
                 pad    = 4.0f * dpi;
    const ImVec2 boxMin = imagePos + s_text->at * scale - ImVec2 (pad, pad),
                 boxMax = imagePos + (s_text->at + extent) * scale + ImVec2 (pad + 2.0f * dpi, pad);

    dl->AddRect       (boxMin, boxMax, IM_COL32 (0,     0,   0, 160), 0.0f, 3.0f * dpi);
    dl->AddRect       (boxMin, boxMax, IM_COL32 (255, 255, 255, 220), 0.0f, 1.0f * dpi);
    dl->AddRectFilled (caret - ImVec2 (std::max (1.0f, dpi), 0.0f), caret + ImVec2 (std::max (1.0f, dpi), height * scale), s_text->color);
  }
}

static bool
_KeysAllowed (void)
{
  const ImGuiIO& io = ImGui::GetIO ( );

  return ! io.WantTextInput && ! io.KeyAlt && ! io.KeySuper && ! SKIF_ImGui_IsAnyPopupOpen ( );
}

// The keys typing takes (from keyboard navigation, and the viewer's own uses of them)
static constexpr ImGuiKey s_typingKeys [] = {
  ImGuiKey_Backspace, ImGuiKey_Delete,    ImGuiKey_Enter,     ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_Tab,
  ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow,  ImGuiKey_DownArrow,   ImGuiKey_Home,  ImGuiKey_End
};

// Typing into the text: characters, line breaks, Backspace and Delete, the arrow keys, Home and End, and Ctrl+V to paste
//   text. Any other Ctrl+ shortcut ends it first (so that copying or saving the image includes it).
static void
_Type (void)
{
  ImGuiIO&      io = ImGui::GetIO ( );
  const ImGuiID id = ImGui::GetID ("###SKIV_AnnotateText");

  std::wstring& text  = s_text->text;
  size_t&       caret = s_caret;

  caret = std::min (caret, text.size ( ));

  for (ImGuiKey key : s_typingKeys)
    ImGui::SetKeyOwner (key, id);

  auto _Pressed = [&](ImGuiKey key) { return ImGui::IsKeyPressed (key, ImGuiInputFlags_Repeat, id); };

  // (Characters of more than one UTF-16 unit are kept whole)
  auto _Prev = [&](size_t i) { return (i >= 2 && IS_LOW_SURROGATE  (text [i - 1]) && IS_HIGH_SURROGATE (text [i - 2])) ? i - 2 : (i > 0) ? i - 1 : 0; };
  auto _Next = [&](size_t i) { return (i + 1 < text.size ( ) && IS_HIGH_SURROGATE (text [i]) && IS_LOW_SURROGATE (text [i + 1])) ? i + 2 : std::min (i + 1, text.size ( )); };

  if (io.KeyCtrl)
  {
    if (ImGui::IsKeyPressed (ImGuiKey_V, false))
    {
      if (const char* clipboard = ImGui::GetClipboardText ( ); clipboard != nullptr)
      {
        std::wstring pasted = SK_UTF8ToWideChar (clipboard);
        std::erase_if (pasted, [](wchar_t c) { return c == L'\r' || (c < L' ' && c != L'\n'); });

        text.insert (caret, pasted);
        caret += pasted.size ( );
      }
    }

    else
    {
      for (int key = ImGuiKey_A; key <= ImGuiKey_Z; key++)
      {
        if (ImGui::IsKeyPressed (static_cast <ImGuiKey> (key), false))
        {
          _EndText ( );
          return;
        }
      }
    }

    io.InputQueueCharacters.resize (0);
    return;
  }

  for (ImWchar c : io.InputQueueCharacters)
  {
    if (c >= L' ' && c != 0x7F)
      text.insert (caret++, 1, static_cast <wchar_t> (c));
  }

  io.InputQueueCharacters.resize (0);

  // The start and end of the line the caret is on
  const size_t lineStart = (caret > 0) ? text.rfind (L'\n', caret - 1) + 1 : 0, // (npos + 1: 0)
               lineEnd   = std::min (text.find (L'\n', caret), text.size ( ));

  if      (_Pressed (ImGuiKey_Enter) || _Pressed (ImGuiKey_KeypadEnter))
    text.insert (caret++, 1, L'\n');

  else if (_Pressed (ImGuiKey_Backspace) && caret > 0)
  {
    const size_t from = _Prev (caret);
    text.erase (from, caret - from);
    caret = from;
  }

  else if (_Pressed (ImGuiKey_Delete) && caret < text.size ( ))
    text.erase (caret, _Next (caret) - caret);

  else if (_Pressed (ImGuiKey_LeftArrow))  caret = _Prev (caret);
  else if (_Pressed (ImGuiKey_RightArrow)) caret = _Next (caret);
  else if (_Pressed (ImGuiKey_Home))       caret = lineStart;
  else if (_Pressed (ImGuiKey_End))        caret = lineEnd;

  else if (_Pressed (ImGuiKey_UpArrow) || _Pressed (ImGuiKey_DownArrow))
  {
    float        height = 0.0f;
    const ImVec2 at     = SKIV_Text_Caret (text, s_text->size, caret, height);
    const float  y      = (ImGui::IsKeyDown (ImGuiKey_UpArrow)) ? at.y - height * 0.5f : at.y + height * 1.5f;

    if (y >= 0.0f && y <= SKIV_Text_Extent (text, s_text->size).y)
      caret = SKIV_Text_HitTest (text, s_text->size, ImVec2 (at.x, y));
  }
}

// Dragging out the area to crop to, moving it, and moving its sides and corners. Enter (or a double-click on it) applies it.
static void
_HandleCrop (const ImVec2& imagePos, const ImVec2& imageSize)
{
  ImGuiIO&     io     = ImGui::GetIO ( );
  ImGuiWindow* window = ImGui::GetCurrentWindow ( );
  const float  dpi    = SKIF_ImGui_GlobalDPIScale,
               reach  = 9.0f * dpi;
  const ImVec2 grip (reach, reach);

  if (s_cropSet && s_cropGrab == CropGrab_None && _KeysAllowed ( ) && ! io.KeyCtrl && ! io.KeyShift &&
     (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false)))
  {
    _ApplyCrop ( );
    return;
  }

  // (Ctrl+drag stays the selection of a region of the image to copy)
  if (io.KeyCtrl && s_cropGrab == CropGrab_None)
    return;

  // A little more than the image, so that its edges are easy to get at
  const ImRect  area (ImMax (imagePos - grip,             window->InnerClipRect.Min),
                      ImMin (imagePos + imageSize + grip, window->InnerClipRect.Max));
  const ImGuiID id = window->GetID ("###SKIV_AnnotateCrop");

  if (area.GetWidth ( ) <= 0.0f || area.GetHeight ( ) <= 0.0f || ! ImGui::ItemAdd (area, id, nullptr, ImGuiItemFlags_NoNav))
  {
    s_cropGrab = CropGrab_None;
    return;
  }

  bool hovered = false,
       down    = false;

  const bool   pressed = ImGui::ButtonBehavior (area, id, &hovered, &down, ImGuiButtonFlags_PressedOnClick);
  const ImVec2 at      = ImClamp ((io.MousePos - imagePos) / s_scale, ImVec2 (0.0f, 0.0f), s_imageSize);

  // What of it is at the mouse
  int over = CropGrab_New;

  if (s_cropSet)
  {
    const ImRect box (imagePos + s_crop.Min * s_scale, imagePos + s_crop.Max * s_scale);

    if (ImRect (box.Min - grip, box.Max + grip).Contains (io.MousePos))
    {
      // (Of a small one, its middle stays free to move it)
      const float x = std::min (reach, box.GetWidth  ( ) / 3.0f),
                  y = std::min (reach, box.GetHeight ( ) / 3.0f);

      over  = (io.MousePos.x <= box.Min.x + x) ? CropGrab_Left : (io.MousePos.x >= box.Max.x - x) ? CropGrab_Right  : CropGrab_None;
      over |= (io.MousePos.y <= box.Min.y + y) ? CropGrab_Top  : (io.MousePos.y >= box.Max.y - y) ? CropGrab_Bottom : CropGrab_None;

      if (over == CropGrab_None)
        over = CropGrab_Move;
    }
  }

  if (pressed)
  {
    s_clicked = true;

    if (over == CropGrab_Move && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
    {
      _ApplyCrop ( );
      return;
    }

    s_cropGrab = over;
    s_cropFrom = at;
    s_cropWas  = s_crop;
  }

  if (down && s_cropGrab != CropGrab_None && ImGui::IsMousePosValid ( ))
  {
    if (s_cropGrab == CropGrab_New)
    {
      ImVec2 from = s_cropFrom,
             to   = at;

      // Shift: a square, as large as there is room for
      if (io.KeyShift)
      {
        from = ImVec2 (std::round (from.x), std::round (from.y));

        const ImVec2 delta = at - from;
        const float  side  = std::min ({ std::round (std::max (std::abs (delta.x), std::abs (delta.y))),
                                         (delta.x < 0.0f) ? from.x : s_imageSize.x - from.x,
                                         (delta.y < 0.0f) ? from.y : s_imageSize.y - from.y });

        to = from + ImVec2 ((delta.x < 0.0f) ? -side : side, (delta.y < 0.0f) ? -side : side);
      }

      const ImVec2 lo = ImMin (from, to),
                   hi = ImMax (from, to);

      // Every pixel touched
      s_crop    = ImRect (std::floor (lo.x), std::floor (lo.y), std::ceil (hi.x), std::ceil (hi.y));
      s_cropSet = (std::max (hi.x - lo.x, hi.y - lo.y) * s_scale >= 4.0f * dpi && s_crop.GetWidth ( ) >= 1.0f && s_crop.GetHeight ( ) >= 1.0f);
    }

    else
    {
      const ImVec2 by (std::round (at.x - s_cropFrom.x), std::round (at.y - s_cropFrom.y));

      s_crop = s_cropWas;

      if (s_cropGrab == CropGrab_Move)
        s_crop.Translate (ImClamp (by, ImVec2 (0.0f, 0.0f) - s_cropWas.Min, s_imageSize - s_cropWas.Max));

      if (s_cropGrab & CropGrab_Left)   s_crop.Min.x = std::clamp (s_cropWas.Min.x + by.x, 0.0f, s_cropWas.Max.x - 1.0f);
      if (s_cropGrab & CropGrab_Top)    s_crop.Min.y = std::clamp (s_cropWas.Min.y + by.y, 0.0f, s_cropWas.Max.y - 1.0f);
      if (s_cropGrab & CropGrab_Right)  s_crop.Max.x = std::clamp (s_cropWas.Max.x + by.x, s_cropWas.Min.x + 1.0f, s_imageSize.x);
      if (s_cropGrab & CropGrab_Bottom) s_crop.Max.y = std::clamp (s_cropWas.Max.y + by.y, s_cropWas.Min.y + 1.0f, s_imageSize.y);
    }
  }

  if (! down)
    s_cropGrab = CropGrab_None;

  if (! hovered && ! down)
    return;

  const int grab = (s_cropGrab != CropGrab_None) ? s_cropGrab : over;

  switch (grab)
  {
    case CropGrab_Move:                                                     ImGui::SetMouseCursor (ImGuiMouseCursor_ResizeAll);  break;
    case CropGrab_Left:                    case CropGrab_Right:             ImGui::SetMouseCursor (ImGuiMouseCursor_ResizeEW);   break;
    case CropGrab_Top:                     case CropGrab_Bottom:            ImGui::SetMouseCursor (ImGuiMouseCursor_ResizeNS);   break;
    case CropGrab_Left | CropGrab_Top:     case CropGrab_Right | CropGrab_Bottom: ImGui::SetMouseCursor (ImGuiMouseCursor_ResizeNWSE); break;
    case CropGrab_Left | CropGrab_Bottom:  case CropGrab_Right | CropGrab_Top:    ImGui::SetMouseCursor (ImGuiMouseCursor_ResizeNESW); break;

    default:
    {
      const float arm = 9.0f * dpi;

      ImGui::SetMouseCursor (ImGuiMouseCursor_None);

      for (const auto& [color, thickness] : { std::pair (IM_COL32 (0, 0, 0, 200), 3.0f), std::pair (IM_COL32 (255, 255, 255, 230), 1.0f) })
      {
        window->DrawList->AddLine (io.MousePos - ImVec2 (arm, 0.0f), io.MousePos + ImVec2 (arm, 0.0f), color, thickness);
        window->DrawList->AddLine (io.MousePos - ImVec2 (0.0f, arm), io.MousePos + ImVec2 (0.0f, arm), color, thickness);
      }
      break;
    }
  }
}

bool
SKIV_Annotate_HandleInput (const ImVec2& imagePos, const ImVec2& imageSize)
{
  drawing_s* drawing = _Current ( );

  s_clicked = false;

  if (drawing == nullptr || imageSize.x <= 0.0f || imageSize.y <= 0.0f)
    return false;

  ImGuiIO& io = ImGui::GetIO ( );

  s_scale = imageSize.x / s_imageSize.x;

  if (s_text != nullptr)
    _Type ( );

  // Typing: the keyboard is the text's (io.WantTextInput, from the next frame), and an IME's window goes by the caret
  if (s_text != nullptr)
  {
    float        height = 0.0f;
    const ImVec2 caret  = imagePos + (s_text->at + SKIV_Text_Caret (s_text->text, s_text->size, s_caret, height)) * s_scale;

    ImGuiPlatformImeData& ime = ImGui::GetCurrentContext ( )->PlatformImeData;
    ime.WantVisible     = true;
    ime.WantTextInput   = true;
    ime.InputPos        = caret;
    ime.InputLineHeight = height * s_scale;
    ime.ViewportId      = ImGui::GetWindowViewport ( )->ID;
  }

  const bool held = (s_stroke != nullptr || s_erasing || s_cropGrab != CropGrab_None);

  if (! held && s_text == nullptr && _KeysAllowed ( ))
  {
    if (io.KeyCtrl)
    {
      if      (ImGui::IsKeyPressed (ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed (ImGuiKey_Z)))
        drawing->step (drawing->redo, drawing->undo);
      else if (ImGui::IsKeyPressed (ImGuiKey_Z))
        drawing->step (drawing->undo, drawing->redo);
      else if (ImGui::IsKeyPressed (ImGuiKey_R, false))
        SKIV_Annotate_Turn ((io.KeyShift) ? skiv_turn_e::Left : skiv_turn_e::Right);
    }

    else if (! io.KeyShift)
    {
      static constexpr struct { ImGuiKey key; Tool tool; } shortcuts [] = {
        { ImGuiKey_P, Tool::Pen       }, { ImGuiKey_A, Tool::Arrow }, { ImGuiKey_R, Tool::Rectangle },
        { ImGuiKey_O, Tool::Ellipse   }, { ImGuiKey_T, Tool::Text  }, { ImGuiKey_E, Tool::Eraser    },
        { ImGuiKey_C, Tool::Crop      }
      };

      for (const auto& shortcut : shortcuts)
        if (ImGui::IsKeyPressed (shortcut.key, false))
          _SetTool ((s_tool == shortcut.tool) ? Tool::None : shortcut.tool);

      if (ImGui::IsKeyPressed (ImGuiKey_H, false)) SKIV_Annotate_Turn (skiv_turn_e::FlipH);
      if (ImGui::IsKeyPressed (ImGuiKey_V, false)) SKIV_Annotate_Turn (skiv_turn_e::FlipV);
    }
  }

  if (s_tool == Tool::None)
  {
    _EndHeld ( );
    _EndText ( );
    return false;
  }

  if (s_tool == Tool::Crop)
  {
    _HandleCrop (imagePos, imageSize);
    return true;
  }

  // (Ctrl+drag stays the selection of a region of the image)
  if (io.KeyCtrl && ! held)
    return true;

  ImGuiWindow* window = ImGui::GetCurrentWindow ( );
  const ImRect area (ImMax (imagePos,             window->InnerClipRect.Min),
                     ImMin (imagePos + imageSize, window->InnerClipRect.Max));
  const ImGuiID id  = window->GetID ("###SKIV_Annotate");

  // An item, so that the mouse does not move the window or the image
  if (area.GetWidth ( ) <= 0.0f || area.GetHeight ( ) <= 0.0f || ! ImGui::ItemAdd (area, id, nullptr, ImGuiItemFlags_NoNav))
  {
    _EndHeld ( );
    return true;
  }

  bool hovered = false,
       down    = false;

  const bool   pressed = ImGui::ButtonBehavior (area, id, &hovered, &down, ImGuiButtonFlags_PressedOnClick);
  const float  scale   = s_scale;
  const ImVec2 at      = (io.MousePos - imagePos) / scale;
  const float  width   = s_widths [s_width] * SKIF_ImGui_GlobalDPIScale;

  s_clicked = pressed;

  if (pressed)
  {
    _EndHeld ( );
    _EndText ( );

    switch (s_tool)
    {
      case Tool::Pen:
        s_stroke        = std::make_shared <skiv_stroke_s> ( );
        s_stroke->color = s_colors [s_color];
        s_stroke->width = width / scale;
        break;

      case Tool::Arrow:
      case Tool::Rectangle:
      case Tool::Ellipse:
        s_stroke        = std::make_shared <skiv_stroke_s> ( );
        s_stroke->kind  = (s_tool == Tool::Arrow)     ? skiv_stroke_kind_e::Arrow     :
                          (s_tool == Tool::Rectangle) ? skiv_stroke_kind_e::Rectangle : skiv_stroke_kind_e::Ellipse;
        s_stroke->color = s_colors [s_color];
        s_stroke->width = width / scale;
        s_shapeFrom     = at;
        SKIV_Stroke_Shape (*s_stroke, at, at);
        break;

      // A text, its first line in the middle of where it was clicked
      case Tool::Text:
      {
        s_text        = std::make_shared <skiv_stroke_s> ( );
        s_text->kind  = skiv_stroke_kind_e::Text;
        s_text->color = s_colors [s_color];
        s_text->size  = s_textSizes [s_textSize] * SKIF_ImGui_GlobalDPIScale / scale;

        float height = 0.0f;
        SKIV_Text_Caret (L"", s_text->size, 0, height);

        s_text->at = ImVec2 (at.x, at.y - height * 0.5f);
        s_caret    = 0;
        break;
      }

      default:
        s_erasing = true;
        break;
    }
  }

  if (down && ImGui::IsMousePosValid ( ))
  {
    if (s_stroke != nullptr && s_stroke->kind == skiv_stroke_kind_e::Freehand)
    {
      auto& points = s_stroke->points;

      if (points.empty ( ) || std::hypot (at.x - points.back ( ).x, at.y - points.back ( ).y) * scale >= 1.0f)
      {
        points.push_back   (at);
        SKIV_Stroke_Smooth (*s_stroke, 2.0f / scale);
      }
    }

    // Shift: a square, a circle, or an arrow at a multiple of 45 degrees
    else if (s_stroke != nullptr)
    {
      ImVec2 to = at;

      if (io.KeyShift)
      {
        const ImVec2 delta = at - s_shapeFrom;

        if (s_stroke->kind == skiv_stroke_kind_e::Arrow)
        {
          const float length = std::hypot (delta.x, delta.y),
                      angle  = std::round (std::atan2 (delta.y, delta.x) / 0.785398163f) * 0.785398163f;

          to = s_shapeFrom + ImVec2 (std::cos (angle), std::sin (angle)) * length;
        }

        else
        {
          const float side = std::max (std::abs (delta.x), std::abs (delta.y));

          to = s_shapeFrom + ImVec2 ((delta.x < 0.0f) ? -side : side, (delta.y < 0.0f) ? -side : side);
        }
      }

      SKIV_Stroke_Shape (*s_stroke, s_shapeFrom, to);
    }

    else if (s_erasing)
    {
      // Along the way the mouse moved since the last frame, so that a quick one does not skip strokes
      const ImVec2 from  = (pressed) ? at : (io.MousePos - io.MouseDelta - imagePos) / scale;
      const float  reach = s_eraserRadius * SKIF_ImGui_GlobalDPIScale / scale;
      const int    steps = std::clamp (static_cast <int> (std::hypot (at.x - from.x, at.y - from.y) / reach) + 1, 1, 200);

      skiv_strokes_t kept;

      for (const auto& stroke : drawing->strokes)
      {
        bool hit = false;

        for (int i = 0; i <= steps && ! hit; i++)
          hit = SKIV_Stroke_Hit (*stroke, from + (at - from) * (static_cast <float> (i) / static_cast <float> (steps)), reach);

        if (! hit)
          kept.push_back (stroke);
      }

      if (kept.size ( ) != drawing->strokes.size ( ))
      {
        if (s_erasedAny)
          drawing->strokes = std::move (kept);
        else
          drawing->change (std::move (kept));

        s_erasedAny = true;
      }
    }
  }

  if (! down)
    _EndHeld ( );

  // The tool's size, in place of the mouse cursor (text: the text cursor)
  if (hovered || down)
  {
    if (s_tool == Tool::Text)
      ImGui::SetMouseCursor (ImGuiMouseCursor_TextInput);

    else
    {
      ImDrawList* dl     = window->DrawList;
      const bool  draws  = _DrawsShapes (s_tool);
      const float radius = (draws) ? width * 0.5f : s_eraserRadius * SKIF_ImGui_GlobalDPIScale;

      ImGui::SetMouseCursor (ImGuiMouseCursor_None);

      // Shapes: a crosshair too
      if (draws && s_tool != Tool::Pen)
      {
        const float arm = radius + 7.0f * SKIF_ImGui_GlobalDPIScale;

        for (const auto& [color, thickness] : { std::pair (IM_COL32 (0, 0, 0, 200), 3.0f), std::pair (IM_COL32 (255, 255, 255, 230), 1.0f) })
        {
          dl->AddLine (io.MousePos - ImVec2 (arm, 0.0f), io.MousePos + ImVec2 (arm, 0.0f), color, thickness);
          dl->AddLine (io.MousePos - ImVec2 (0.0f, arm), io.MousePos + ImVec2 (0.0f, arm), color, thickness);
        }
      }

      if (draws)
        dl->AddCircleFilled (io.MousePos, radius, s_colors [s_color]);

      dl->AddCircle (io.MousePos, radius + 1.0f, IM_COL32 (0,     0,   0, 200), 0, 1.0f);
      dl->AddCircle (io.MousePos, radius + 2.0f, IM_COL32 (255, 255, 255, 230), 0, 1.0f);
    }
  }

  return true;
}

skiv_annotate_actions_s
SKIV_Annotate_DrawToolbar (float leftEdge)
{
  skiv_annotate_actions_s actions;

  drawing_s* drawing = _Current ( );

  if (drawing == nullptr)
    return actions;

  ImGuiWindow* frame = ImGui::GetCurrentWindow ( );
  const ImRect inner = frame->InnerRect;
  const float  dpi   = SKIF_ImGui_GlobalDPIScale;
  const float  size  = ImFloor (28.0f * dpi),
               gap   = ImFloor ( 2.0f * dpi),
               space = ImFloor (10.0f * dpi), // Between groups
               pad   = ImFloor ( 4.0f * dpi),
               edge  = ImFloor ( 6.0f * dpi);

  // A click anywhere but on the image (where it starts another) or the toolbar ends the text being typed
  const bool clicked = ImGui::IsMouseClicked (ImGuiMouseButton_Left) && ! s_clicked;

  // Fullscreen: only while drawing, or with the mouse near it
  if (s_tool == Tool::None && SKIF_ImGui_IsFullscreen (SKIF_ImGui_hWnd) &&
      (! ImGui::IsMousePosValid ( ) || ImGui::GetIO ( ).MousePos.y > inner.Min.y + (size + pad * 2.0f + edge) * 2.0f))
    return actions;

  const bool  cropping = (s_tool == Tool::Crop && s_cropSet),
              options  = _DrawsShapes (s_tool) || s_tool == Tool::Text || cropping;
  const int   nTools   = 6,
              nEdits   = 5,
              nColors  = IM_ARRAYSIZE (s_colors),
              nWidths  = IM_ARRAYSIZE (s_widths);

  static_assert (IM_ARRAYSIZE (s_widths) == IM_ARRAYSIZE (s_textSizes), "The widths and the text sizes take the same room");

  auto _Group = [&](int buttons) { return buttons * size + (buttons - 1) * gap; };

  // The tool's colors and widths (or text sizes) show while it is in use, at the end, so that the other buttons stay
  //   in place
  //   On a row of their own, if there is no room for them after the others
  const float rightEdge = inner.Max.x - 80.0f * dpi,
              optionsWidth = _Group (nColors) + space + _Group (nWidths),
              widthBase    = pad * 2.0f + _Group (nTools) + space + _Group (nEdits) + space + _Group (2) + space + _Group (2);
  const bool  wrap         = (rightEdge - std::max (leftEdge, inner.Min.x) - edge < widthBase + space + optionsWidth);
  const float widthFull    = (wrap) ? std::max (widthBase, pad * 2.0f + optionsWidth) : widthBase + space + optionsWidth,
              width        = (! options) ? widthBase : (wrap) ? widthFull :
                             (cropping)  ? widthBase + space + _Group (2) : widthFull,
              height       = (size + pad) * ((options && wrap) ? 2.0f : 1.0f) + pad;

  // In the middle of the top; right of the details, and left of the window's own buttons, as far as there is room for that
  float x = inner.GetCenter ( ).x - widthFull * 0.5f;

  x = std::max (x, leftEdge + edge);
  x = std::min (x, rightEdge - widthFull);
  x = std::max (x, inner.Min.x + edge);

  const ImVec2 pos (ImFloor (x), inner.Min.y + edge);

  // A child window over the image, which is not part of the frame's content (as the thumbnails carousel)
  const ImVec2 parentPos  = ImGui::GetCursorPos ( );
  const ImVec2 savedMax   = frame->DC.CursorMaxPos;
  const ImVec2 savedIdeal = frame->DC.IdealMaxPos;

  if (clicked && ! ImRect (pos, pos + ImVec2 (width, height)).Contains (ImGui::GetIO ( ).MousePos))
    _EndText ( );

  ImGui::SetCursorScreenPos (pos);
  ImGui::PushStyleVar       (ImGuiStyleVar_WindowPadding, ImVec2 (0.0f, 0.0f));

  if (ImGui::BeginChild ("###SKIV_AnnotateToolbar", ImVec2 (width, height), ImGuiChildFlags_None,
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoNav       | ImGuiWindowFlags_NoSavedSettings))
  {
    ImDrawList*  dl       = ImGui::GetWindowDrawList ( );
    const float  rounding = ImFloor (5.0f * dpi);
    const ImU32  accent   = ImGui::GetColorU32 (ImGuiCol_SKIF_Info);

    dl->AddRectFilled (pos, pos + ImVec2 (width, height), ImGui::GetColorU32 (ImGuiCol_WindowBg, 0.92f), rounding);
    dl->AddRect       (pos, pos + ImVec2 (width, height), ImGui::GetColorU32 (ImGuiCol_Border),          rounding);

    float  next = pos.x + pad,
           top  = pos.y + pad;

    // Any of the buttons: draws its background, and leaves its contents to the caller
    auto _Button = [&](const char* id, const char* tip, bool selected, bool enabled, ImRect& rect) -> bool
    {
      rect  = ImRect (ImVec2 (next, top), ImVec2 (next + size, top + size));
      next += size + gap;

      ImGui::SetCursorScreenPos (rect.Min);
      ImGui::BeginDisabled      (! enabled);

      const bool clicked = ImGui::InvisibleButton (id, rect.GetSize ( ));

      if (selected)
        dl->AddRectFilled (rect.Min, rect.Max, ImGui::GetColorU32 (ImGuiCol_SKIF_Info, 0.35f), rounding);
      else if (ImGui::IsItemHovered ( ))
        dl->AddRectFilled (rect.Min, rect.Max, ImGui::GetColorU32 (ImGui::IsItemActive ( ) ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered), rounding);

      ImGui::EndDisabled     ( );
      SKIF_ImGui_SetHoverTip (tip);

      return clicked;
    };

    auto _Icon = [&](const char* id, const char* icon, const char* tip, bool selected, bool enabled) -> bool
    {
      ImRect rect;
      const bool   clicked = _Button (id, tip, selected, enabled, rect);
      const ImVec2 extent  = ImGui::CalcTextSize (icon);

      dl->AddText (ImFloor (rect.GetCenter ( ) - extent * 0.5f),
                   (selected) ? accent : ImGui::GetColorU32 (enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), icon);

      return clicked;
    };

    auto _Separate = [&](void) { next += space - gap; };

    // A tool's button: picks it, or puts it down
    auto _Tool = [&](const char* id, const char* icon, const char* tip, Tool tool) -> ImRect
    {
      ImRect rect;
      const bool selected = (s_tool == tool);

      if (icon != nullptr)
      {
        if (_Icon (id, icon, tip, selected, true))
          _SetTool ((selected) ? Tool::None : tool);
      }

      else if (_Button (id, tip, selected, true, rect))
        _SetTool ((selected) ? Tool::None : tool);

      return rect;
    };

    // The shapes' icons, drawn
    const ImU32 iconColor = ImGui::GetColorU32 (ImGuiCol_Text);
    const float stroke    = std::max (1.0f, ImFloor (1.5f * dpi)),
                reach     = size * 0.25f;

    auto _Color = [&](Tool tool) { return (s_tool == tool) ? accent : iconColor; };

    _Tool ("###Pen", ICON_FA_PEN, "Pen (P)", Tool::Pen);

    {
      const ImVec2 c = _Tool ("###Arrow", nullptr, "Arrow (A)\nShift: at 45 degree steps", Tool::Arrow).GetCenter ( );
      const ImVec2 from (c.x - reach, c.y + reach),
                   tip  (c.x + reach, c.y - reach);
      const float  head = size * 0.2f;

      dl->AddLine            (from, tip - ImVec2 (head, -head) * 0.5f, _Color (Tool::Arrow), stroke);
      dl->AddTriangleFilled  (tip, tip - ImVec2 (head, 0.0f), tip + ImVec2 (0.0f, head), _Color (Tool::Arrow));
    }

    {
      const ImVec2 c = _Tool ("###Rectangle", nullptr, "Rectangle (R)\nShift: a square", Tool::Rectangle).GetCenter ( );

      dl->AddRect (ImFloor (c - ImVec2 (reach * 1.15f, reach * 0.85f)) + ImVec2 (0.5f, 0.5f),
                   ImFloor (c + ImVec2 (reach * 1.15f, reach * 0.85f)) + ImVec2 (0.5f, 0.5f), _Color (Tool::Rectangle), 0.0f, stroke);
    }

    {
      const ImVec2 c = _Tool ("###Ellipse", nullptr, "Ellipse (O)\nShift: a circle", Tool::Ellipse).GetCenter ( );

      dl->AddEllipse (c, ImVec2 (reach * 1.2f, reach * 0.9f), _Color (Tool::Ellipse), 0.0f, 0, stroke);
    }

    _Tool ("###Text",   ICON_FA_FONT,   "Text (T)\nClick where it goes, and type", Tool::Text);
    _Tool ("###Eraser", ICON_FA_ERASER, "Eraser (E)",                           Tool::Eraser);

    _Separate ( );

    _Tool ("###Crop", ICON_FA_CROP_SIMPLE, "Crop (C)\nDrag out an area, then press Enter or double-click it\nShift: a square", Tool::Crop);

    // Turning: a sheet, and an arrow the way it goes
    auto _Rotate = [&](const char* id, const char* tip, float side, skiv_turn_e turn)
    {
      ImRect rect;

      if (_Button (id, tip, false, true, rect))
        SKIV_Annotate_Turn (turn);

      const ImVec2 c      = rect.GetCenter ( );
      const float  radius = size * 0.24f,
                   head   = size * 0.13f;
      const ImVec2 sheet  = ImFloor (c + ImVec2 (0.0f, size * 0.13f));
      const ImVec2 half   = ImFloor (ImVec2 (size * 0.17f, size * 0.13f));
      const ImVec2 middle = sheet - ImVec2 (0.0f, size * 0.06f),
                   point  (middle.x + side * radius * 1.25f, middle.y);

      dl->AddRect (sheet - half + ImVec2 (0.5f, 0.5f), sheet + half + ImVec2 (0.5f, 0.5f), iconColor, 0.0f, stroke);

      for (int i = 0; i <= 12; i++)
      {
        const float angle = 3.14159265f * (1.0f - static_cast <float> (i) / 12.0f);

        dl->PathLineTo (middle + ImVec2 (side * std::cos (angle) * radius * 1.25f, -std::sin (angle) * radius * 1.25f));
      }

      dl->PathStroke        (iconColor, stroke);
      dl->AddTriangleFilled (point + ImVec2 (-head, 0.0f), point + ImVec2 (head, 0.0f), point + ImVec2 (0.0f, head * 1.3f), iconColor);
    };

    _Rotate ("###RotateLeft",  "Rotate left (Ctrl+Shift+R)", -1.0f, skiv_turn_e::Left);
    _Rotate ("###RotateRight", "Rotate right (Ctrl+R)",       1.0f, skiv_turn_e::Right);

    // Mirroring: a triangle on each side of a line, one of them filled
    auto _Flip = [&](const char* id, const char* tip, bool vertical, skiv_turn_e turn)
    {
      ImRect rect;

      if (_Button (id, tip, false, true, rect))
        SKIV_Annotate_Turn (turn);

      const ImVec2 c  = ImFloor (rect.GetCenter ( )) + ImVec2 (0.5f, 0.5f);
      const float  r  = size * 0.28f,
                   in = size * 0.09f;

      auto _At = [&](float across, float along) { return c + ((vertical) ? ImVec2 (along, across) : ImVec2 (across, along)); };

      dl->AddLine           (_At (0.0f, -r), _At (0.0f, r), iconColor, 1.0f);
      dl->AddTriangle       (_At (-in, -r * 0.8f), _At (-in, r * 0.8f), _At (-in - r * 0.9f, r * 0.8f), iconColor, 1.0f);
      dl->AddTriangleFilled (_At ( in, -r * 0.8f), _At ( in, r * 0.8f), _At ( in + r * 0.9f, r * 0.8f), iconColor);
    };

    _Flip ("###FlipH", "Flip horizontally (H)", false, skiv_turn_e::FlipH);
    _Flip ("###FlipV", "Flip vertically (V)",   true,  skiv_turn_e::FlipV);

    _Separate ( );

    if (_Icon ("###Undo", ICON_FA_ROTATE_LEFT,  "Undo (Ctrl+Z)", false, ! drawing->undo.empty ( ) || s_text != nullptr)) { _EndText ( ); drawing->step (drawing->undo, drawing->redo); }
    if (_Icon ("###Redo", ICON_FA_ROTATE_RIGHT, "Redo (Ctrl+Y)", false, ! drawing->redo.empty ( )))                      { _EndText ( ); drawing->step (drawing->redo, drawing->undo); }

    _Separate ( );

    if (_Icon ("###Copy", ICON_FA_CLIPBOARD,   "Copy (Ctrl+C)",    false, true)) { _EndText ( ); actions.copy = true; }
    if (_Icon ("###Save", ICON_FA_FLOPPY_DISK, "Save As (Ctrl+S)", false, true)) { _EndText ( ); actions.save = true; }

    if (options && wrap)
    {
      next = pos.x + pad;
      top += size + pad;
    }

    else if (options)
      _Separate ( );

    if (cropping)
    {
      if (_Icon ("###CropApply",  ICON_FA_CHECK, "Crop (Enter)", false, true)) _ApplyCrop ( );
      if (_Icon ("###CropCancel", ICON_FA_XMARK, "Cancel (Esc)", false, true)) _SetTool   (Tool::None);
    }

    else if (options)
    {
      ImRect rect;

      for (int i = 0; i < nColors; i++)
      {
        ImGui::PushID (i);

        if (_Button ("###Color", s_colorNames [i], s_color == i, true, rect))
        {
          s_color = i;

          if (s_text != nullptr)
            s_text->color = s_colors [i];
        }

        dl->AddCircleFilled (rect.GetCenter ( ), size * 0.29f, s_colors [i]);
        dl->AddCircle       (rect.GetCenter ( ), size * 0.29f, IM_COL32 (128, 128, 128, 255));

        ImGui::PopID ( );
      }

      _Separate ( );

      for (int i = 0; i < nWidths; i++)
      {
        ImGui::PushID (i);

        if (s_tool == Tool::Text)
        {
          if (_Button ("###TextSize", s_textSizeNames [i], s_textSize == i, true, rect))
          {
            s_textSize = i;

            // (The text being typed takes it, keeping the middle of its first line where it is)
            if (s_text != nullptr && s_scale > 0.0f)
            {
              float before = 0.0f, after = 0.0f;
              SKIV_Text_Caret (L"", s_text->size, 0, before);

              s_text->size  = s_textSizes [i] * dpi / s_scale;
              SKIV_Text_Caret (L"", s_text->size, 0, after);
              s_text->at.y += (before - after) * 0.5f;
            }
          }

          // An "A" as large as the text looks, about
          ImFont*      font   = ImGui::GetFont ( );
          const float  em     = std::min (size - 2.0f * dpi, (10.0f + 5.0f * static_cast <float> (i)) * dpi);
          const ImVec2 extent = font->CalcTextSizeA (em, FLT_MAX, 0.0f, "A");

          dl->AddText (font, em, ImFloor (rect.GetCenter ( ) - extent * 0.5f), ImGui::GetColorU32 (ImGuiCol_Text), "A");
        }

        else
        {
          if (_Button ("###Width", s_widthNames [i], s_width == i, true, rect))
            s_width = i;

          dl->AddCircleFilled (rect.GetCenter ( ), s_widths [i] * dpi * 0.5f, ImGui::GetColorU32 (ImGuiCol_Text));
        }

        ImGui::PopID ( );
      }
    }
  }

  ImGui::EndChild     ( );
  ImGui::PopStyleVar  ( );
  ImGui::SetCursorPos (parentPos);

  frame->DC.CursorMaxPos = savedMax;
  frame->DC.IdealMaxPos  = savedIdeal;

  return actions;
}

HRESULT
SKIV_Annotate_Burn (DirectX::ScratchImage& pixels, const image_s& image)
{
  const drawing_s* drawing = _Current ( );

  // (Only the image shown has its strokes at hand)
  if (drawing == nullptr || drawing->strokes.empty ( ) || image.pRawTexSRV.p != s_image)
    return S_OK;

  const DXGI_FORMAT format = pixels.GetMetadata ( ).format;

  // As the image is shown: DDS files' colors as sRGB (unless they are floats), otherwise as their format has it
  const bool encoded = DirectX::IsSRGB (format) ||
                      (image.is_dds && ! image.is_hdr && DirectX::FormatDataType (format) != DirectX::FORMAT_TYPE_FLOAT);

  // HDR images: white is as bright as that of SDR content (203 nits, where the display has no such level)
  float white = 1.0f;

  if (image.is_hdr)
  {
    const HMONITOR hMonitor = ::MonitorFromWindow (SKIF_ImGui_hWnd, MONITOR_DEFAULTTONEAREST);

    white = ((SKIF_Util_IsHDRActive (hMonitor)) ? SKIF_Util_GetSDRWhiteLevel (hMonitor) : 203.0f) / 80.0f;
  }

  const HRESULT hr =
    SKIV_Strokes_Burn (pixels, drawing->strokes, s_imageSize.x, encoded, white);

  if (FAILED (hr))
    PLOG_ERROR.printf ("Failed to draw the strokes into the image (HRESULT=%x)", hr);

  return hr;
}

void
SKIV_Annotate_MarkSaved (void)
{
  if (drawing_s* drawing = _Current ( ))
    drawing->saved = drawing->now ( );
}

void
SKIV_Annotate_Forget (const std::wstring& path)
{
  const drawing_s* current = _Current ( );

  if (current != nullptr && current->path == path)
  {
    s_stroke  = nullptr;
    s_text    = nullptr;
    s_erasing = false;
    s_image   = nullptr;
    s_key.clear ( );
  }

  std::erase_if (s_drawings, [&](const auto& entry) { return entry.second.path == path; });
}

bool
SKIV_Annotate_ConsumeEscape (void)
{
  // (The window's close button acts as Escape too: only the key itself puts the tool down)
  if (s_tool == Tool::None || _Current ( ) == nullptr || ImGui::GetKeyData (ImGuiKey_Escape)->DownDuration != 0.0f)
    return false;

  // Cropping: the area dragged out goes first
  if (s_cropSet)
  {
    _EndHeld ( );
    s_cropSet = false;
    return true;
  }

  // Typing: ends the text, and keeps the tool
  if (s_text != nullptr)
  {
    _EndText ( );
    return true;
  }

  _SetTool (Tool::None);

  return true;
}

bool
SKIV_Annotate_ConfirmClose (void)
{
  static bool s_asking    = false,
              s_confirmed = false;

  if (s_confirmed)
    return true;

  // (The message box runs the message loop, through which the app may be asked to close again)
  if (s_asking)
    return false;

  _EndHeld ( );
  _EndText ( );

  // Not those of files that are gone, or have changed since: they could not be gone back to
  size_t unsaved = 0;

  for (const auto& [key, drawing] : s_drawings)
    if (drawing.unsaved ( ) && (key == s_key || key == _Key (drawing.path)))
      unsaved++;

  if (unsaved == 0)
    return true;

  const std::wstring text = ((unsaved == 1) ? std::wstring (L"You have an edited image that has not been saved or copied.")
                                            : L"You have " + std::to_wstring (unsaved) + L" edited images that have not been saved or copied.")
                          + L"\n\nClose SKIV and lose " + ((unsaved == 1) ? L"the changes?" : L"all of the changes?");

  const HWND hWndOwner = (SKIF_ImGui_hWnd != NULL && ::IsWindowVisible (SKIF_ImGui_hWnd)) ? SKIF_ImGui_hWnd : NULL;

  s_asking    = true;
  s_confirmed = (::MessageBoxW (hWndOwner, text.c_str ( ), L"Unsaved changes", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES);
  s_asking    = false;

  return s_confirmed;
}
