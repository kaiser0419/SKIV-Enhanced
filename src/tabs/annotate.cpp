#include <SKIV.h>
#include <utility/utility.h>
#include <utility/skif_imgui.h>
#include <imgui/imgui_internal.h>
#include <fonts/fa_621.h>

#include <utility/image_decode.h>
#include <utility/strokes.h>
#include <tabs/annotate.h>

#include <unordered_map>

extern float SKIF_ImGui_GlobalDPIScale;

enum class Tool { None, Pen, Eraser };

// The strokes of an image. Each change makes a new list (of shared strokes), so undoing goes back to an older one.
struct drawing_s {
  std::wstring                 path;
  skiv_strokes_t               strokes;
  skiv_strokes_t               saved;   // As they were when last saved or copied
  std::vector <skiv_strokes_t> undo,
                               redo;

  void change (skiv_strokes_t&& to)
  {
    undo.push_back (std::exchange (strokes, std::move (to)));
    redo.clear ( );
  }

  bool step (std::vector <skiv_strokes_t>& from, std::vector <skiv_strokes_t>& to)
  {
    if (from.empty ( ))
      return false;

    to.push_back (std::exchange (strokes, std::move (from.back ( ))));
    from.pop_back ( );

    return true;
  }

  bool unsaved (void) const { return ! strokes.empty ( ) && strokes != saved; }
};

// By the file and its state (see _Key): a file that is written anew is another image
static std::unordered_map <std::wstring, drawing_s> s_drawings;

static std::wstring s_key;               // The image shown (empty: none, or one that cannot be drawn on)
static void*        s_image  = nullptr;  // ... its texture
static ImVec2       s_imageSize;         // ... its size

static Tool  s_tool  = Tool::None;
static int   s_color = 0;
static int   s_width = 1;

static std::shared_ptr <skiv_stroke_s> s_stroke; // Being drawn
static bool  s_erasing      = false;             // The eraser is held down
static bool  s_erasedAny    = false;             //   ... and has erased something (all it does is undone as one)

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
}

void
SKIV_Annotate_SetImage (const image_s& image)
{
  // Animated images cannot be drawn on
  void* shown = (image.anim == nullptr && image.width > 0.0f && image.height > 0.0f) ? image.pRawTexSRV.p : nullptr;

  // (By its path too: a new texture may have the address of one released)
  if (const drawing_s* current = _Current ( );
      shown == s_image && (shown == nullptr || (current != nullptr && current->path == image.file_info.path)))
    return;

  _EndHeld ( );

  // Nothing to keep of an image that was not drawn on
  if (drawing_s* previous = _Current ( ); previous != nullptr && previous->strokes.empty ( ) && previous->undo.empty ( ) && previous->redo.empty ( ))
    s_drawings.erase (s_key);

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
    _DrawStroke (dl, *stroke, imagePos, scale);

  if (s_stroke != nullptr)
    _DrawStroke (dl, *s_stroke, imagePos, scale);

  dl->PopClipRect ( );
}

static bool
_KeysAllowed (void)
{
  const ImGuiIO& io = ImGui::GetIO ( );

  return ! io.WantTextInput && ! io.KeyAlt && ! io.KeySuper && ! SKIF_ImGui_IsAnyPopupOpen ( );
}

bool
SKIV_Annotate_HandleInput (const ImVec2& imagePos, const ImVec2& imageSize)
{
  drawing_s* drawing = _Current ( );

  if (drawing == nullptr || imageSize.x <= 0.0f || imageSize.y <= 0.0f)
    return false;

  ImGuiIO& io = ImGui::GetIO ( );

  const bool held = (s_stroke != nullptr || s_erasing);

  if (! held && _KeysAllowed ( ))
  {
    if (io.KeyCtrl)
    {
      if      (ImGui::IsKeyPressed (ImGuiKey_Y) || (io.KeyShift && ImGui::IsKeyPressed (ImGuiKey_Z)))
        drawing->step (drawing->redo, drawing->undo);
      else if (ImGui::IsKeyPressed (ImGuiKey_Z))
        drawing->step (drawing->undo, drawing->redo);
    }

    else if (! io.KeyShift)
    {
      if      (ImGui::IsKeyPressed (ImGuiKey_P, false)) s_tool = (s_tool == Tool::Pen)    ? Tool::None : Tool::Pen;
      else if (ImGui::IsKeyPressed (ImGuiKey_E, false)) s_tool = (s_tool == Tool::Eraser) ? Tool::None : Tool::Eraser;
    }
  }

  if (s_tool == Tool::None)
  {
    _EndHeld ( );
    return false;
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
  const float  scale   = imageSize.x / s_imageSize.x;
  const ImVec2 at      = (io.MousePos - imagePos) / scale;
  const float  width   = s_widths [s_width] * SKIF_ImGui_GlobalDPIScale;

  if (pressed)
  {
    _EndHeld ( );

    if (s_tool == Tool::Pen)
    {
      s_stroke        = std::make_shared <skiv_stroke_s> ( );
      s_stroke->color = s_colors [s_color];
      s_stroke->width = width / scale;
    }

    else
      s_erasing = true;
  }

  if (down && ImGui::IsMousePosValid ( ))
  {
    if (s_stroke != nullptr)
    {
      auto& points = s_stroke->points;

      if (points.empty ( ) || std::hypot (at.x - points.back ( ).x, at.y - points.back ( ).y) * scale >= 1.0f)
      {
        points.push_back   (at);
        SKIV_Stroke_Smooth (*s_stroke, 2.0f / scale);
      }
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

  // The tool's size, in place of the mouse cursor
  if (hovered || down)
  {
    ImDrawList* dl     = window->DrawList;
    const float radius = (s_tool == Tool::Pen) ? width * 0.5f : s_eraserRadius * SKIF_ImGui_GlobalDPIScale;

    ImGui::SetMouseCursor (ImGuiMouseCursor_None);

    if (s_tool == Tool::Pen)
      dl->AddCircleFilled (io.MousePos, radius, s_colors [s_color]);

    dl->AddCircle (io.MousePos, radius + 1.0f, IM_COL32 (0,     0,   0, 200), 0, 1.0f);
    dl->AddCircle (io.MousePos, radius + 2.0f, IM_COL32 (255, 255, 255, 230), 0, 1.0f);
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

  // Fullscreen: only while drawing, or with the mouse near it
  if (s_tool == Tool::None && SKIF_ImGui_IsFullscreen (SKIF_ImGui_hWnd) &&
      (! ImGui::IsMousePosValid ( ) || ImGui::GetIO ( ).MousePos.y > inner.Min.y + (size + pad * 2.0f + edge) * 2.0f))
    return actions;

  const bool  pen      = (s_tool == Tool::Pen);
  const int   nColors  = IM_ARRAYSIZE (s_colors),
              nWidths  = IM_ARRAYSIZE (s_widths);

  auto _Group = [&](int buttons) { return buttons * size + (buttons - 1) * gap; };

  // The pen's colors and widths show while it is in use, at the end, so that the other buttons stay in place
  const float widthBase = pad * 2.0f + _Group (2) + space + _Group (2) + space + _Group (2),
              widthFull = widthBase + space + _Group (nColors) + space + _Group (nWidths),
              width     = (pen) ? widthFull : widthBase,
              height    = size + pad * 2.0f;

  // In the middle of the top; right of the details, and left of the window's own buttons, as far as there is room for that
  const float rightEdge = inner.Max.x - 80.0f * dpi;
  float       x         = inner.GetCenter ( ).x - widthFull * 0.5f;

  x = std::max (x, leftEdge + edge);
  x = std::min (x, rightEdge - widthFull);
  x = std::max (x, inner.Min.x + edge);

  const ImVec2 pos (ImFloor (x), inner.Min.y + edge);

  // A child window over the image, which is not part of the frame's content (as the thumbnails carousel)
  const ImVec2 parentPos  = ImGui::GetCursorPos ( );
  const ImVec2 savedMax   = frame->DC.CursorMaxPos;
  const ImVec2 savedIdeal = frame->DC.IdealMaxPos;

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

    float  next = pos.x + pad;

    // Any of the buttons: draws its background, and leaves its contents to the caller
    auto _Button = [&](const char* id, const char* tip, bool selected, bool enabled, ImRect& rect) -> bool
    {
      rect  = ImRect (ImVec2 (next, pos.y + pad), ImVec2 (next + size, pos.y + pad + size));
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

    if (_Icon ("###Pen",    ICON_FA_PEN,    "Pen (P)",    pen,                     true)) s_tool = (pen)                     ? Tool::None : Tool::Pen;
    if (_Icon ("###Eraser", ICON_FA_ERASER, "Eraser (E)", s_tool == Tool::Eraser, true)) s_tool = (s_tool == Tool::Eraser) ? Tool::None : Tool::Eraser;

    _Separate ( );

    if (_Icon ("###Undo", ICON_FA_ROTATE_LEFT,  "Undo (Ctrl+Z)", false, ! drawing->undo.empty ( ))) drawing->step (drawing->undo, drawing->redo);
    if (_Icon ("###Redo", ICON_FA_ROTATE_RIGHT, "Redo (Ctrl+Y)", false, ! drawing->redo.empty ( ))) drawing->step (drawing->redo, drawing->undo);

    _Separate ( );

    if (_Icon ("###Copy", ICON_FA_CLIPBOARD,   "Copy (Ctrl+C)",    false, true)) actions.copy = true;
    if (_Icon ("###Save", ICON_FA_FLOPPY_DISK, "Save As (Ctrl+S)", false, true)) actions.save = true;

    if (pen)
    {
      ImRect rect;

      _Separate ( );

      for (int i = 0; i < nColors; i++)
      {
        ImGui::PushID (i);

        if (_Button ("###Color", s_colorNames [i], s_color == i, true, rect))
          s_color = i;

        dl->AddCircleFilled (rect.GetCenter ( ), size * 0.29f, s_colors [i]);
        dl->AddCircle       (rect.GetCenter ( ), size * 0.29f, IM_COL32 (128, 128, 128, 255));

        ImGui::PopID ( );
      }

      _Separate ( );

      for (int i = 0; i < nWidths; i++)
      {
        ImGui::PushID (i);

        if (_Button ("###Width", s_widthNames [i], s_width == i, true, rect))
          s_width = i;

        dl->AddCircleFilled (rect.GetCenter ( ), s_widths [i] * dpi * 0.5f, ImGui::GetColorU32 (ImGuiCol_Text));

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
    drawing->saved = drawing->strokes;
}

void
SKIV_Annotate_Forget (const std::wstring& path)
{
  const drawing_s* current = _Current ( );

  if (current != nullptr && current->path == path)
  {
    s_stroke  = nullptr;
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

  _EndHeld ( );
  s_tool = Tool::None;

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

  // Not those of files that are gone, or have changed since: they could not be gone back to
  size_t unsaved = 0;

  for (const auto& [key, drawing] : s_drawings)
    if (drawing.unsaved ( ) && (key == s_key || key == _Key (drawing.path)))
      unsaved++;

  if (unsaved == 0)
    return true;

  const std::wstring text = ((unsaved == 1) ? std::wstring (L"You have a drawing that has not been saved or copied.")
                                            : L"You have drawings on " + std::to_wstring (unsaved) + L" images that have not been saved or copied.")
                          + L"\n\nClose SKIV and lose " + ((unsaved == 1) ? L"it?" : L"them?");

  const HWND hWndOwner = (SKIF_ImGui_hWnd != NULL && ::IsWindowVisible (SKIF_ImGui_hWnd)) ? SKIF_ImGui_hWnd : NULL;

  s_asking    = true;
  s_confirmed = (::MessageBoxW (hWndOwner, text.c_str ( ), L"Unsaved drawings", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES);
  s_asking    = false;

  return s_confirmed;
}
