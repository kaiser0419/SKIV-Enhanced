#include <SKIV.h>
#include <utility/utility.h>
#include <utility/skif_imgui.h>
#include <imgui/imgui_internal.h>

#include <utility/image_decode.h>
#include <utility/registry.h>
#include <tabs/waveform.h>

#include <algorithm>
#include <bit>
#include <cmath>

#include <shaders/waveform_cs.h>
#include <shaders/waveform_draw_cs.h>

extern float SKIF_ImGui_GlobalDPIScale;

// As the shaders have it (waveform_cs.hlsl)
struct waveform_constants_s {
  uint32_t image [2] = { };
  uint32_t plot  [2] = { };
  float    pqTop     = 1.0f;
  uint32_t heatmap   = 0;
  uint32_t outline   = 1;
  uint32_t unused    = 0;
};

static_assert (sizeof (waveform_constants_s) == 32);

static struct {
  CComPtr <ID3D11Device>              device;      // What the rest was made on (made again after a device reset)
  CComPtr <ID3D11ComputeShader>       count, draw;
  CComPtr <ID3D11Buffer>              constants;

  CComPtr <ID3D11Texture2D>           countsTex;
  CComPtr <ID3D11UnorderedAccessView> countsUAV;
  CComPtr <ID3D11ShaderResourceView>  countsSRV;
  CComPtr <ID3D11UnorderedAccessView> plotUAV;
  CComPtr <ID3D11ShaderResourceView>  plotSRV;
  CComPtr <ID3D11Texture2D>           range;       // Its brightest and darkest pixels, to be read back

  CComPtr <ID3D11ShaderResourceView>  texture;     // What it was made of. Held, so that no other texture can have its address.
  waveform_constants_s                made;        // ... and how
  bool                                valid        = false;
  bool                                rangePending = false,
                                      rangeKnown   = false;
  float                               maxNits      = 0.0f,
                                      minNits      = 0.0f;
  float                               topNits      = 10000.0f;
} s_waveform;

// SMPTE ST 2084: 0 - 10000 nits, as 0 - 1
static float
_EncodePQ (float nits)
{
  const float y = std::pow (std::clamp (nits / 10000.0f, 0.0f, 1.0f), 0.1593017578125f);

  return std::pow ((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
}

void
SKIV_Waveform_Release (void)
{
  if (s_waveform.device != nullptr || s_waveform.texture != nullptr)
    s_waveform = { };
}

// The shaders, and their constants
static bool
_Prepare (ID3D11Device* pDevice)
{
  if (s_waveform.device.p != pDevice)
  {
    s_waveform        = { };
    s_waveform.device = pDevice;

    D3D11_BUFFER_DESC desc = { };
    desc.ByteWidth = sizeof (waveform_constants_s);
    desc.Usage     = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

    if (FAILED (pDevice->CreateComputeShader (waveform_cs_bytecode,      sizeof (waveform_cs_bytecode),      nullptr, &s_waveform.count.p)) ||
        FAILED (pDevice->CreateComputeShader (waveform_draw_cs_bytecode, sizeof (waveform_draw_cs_bytecode), nullptr, &s_waveform.draw.p))  ||
        FAILED (pDevice->CreateBuffer        (&desc, nullptr, &s_waveform.constants.p)))
    {
      PLOG_ERROR << "Could not create the shaders of the waveform";

      s_waveform.constants = nullptr;
    }
  }

  return (s_waveform.constants != nullptr);
}

// The textures: the counts (three rows more, see waveform_cs.hlsl), and the picture made of them
static bool
_PrepareTextures (ID3D11Device* pDevice, UINT columns, UINT rows)
{
  if (s_waveform.plotSRV != nullptr && s_waveform.made.plot [0] == columns && s_waveform.made.plot [1] == rows)
    return true;

  s_waveform.valid        = false;
  s_waveform.rangePending = false;
  s_waveform.countsTex    = nullptr;
  s_waveform.countsUAV    = nullptr;
  s_waveform.countsSRV    = nullptr;
  s_waveform.plotUAV      = nullptr;
  s_waveform.plotSRV      = nullptr;
  s_waveform.range        = nullptr;

  D3D11_TEXTURE2D_DESC desc = { };
  desc.Width            = std::max (columns, 3u);
  desc.Height           = rows + 3;
  desc.MipLevels        = 1;
  desc.ArraySize        = 1;
  desc.Format           = DXGI_FORMAT_R32_UINT;
  desc.SampleDesc.Count = 1;
  desc.Usage            = D3D11_USAGE_DEFAULT;
  desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

  if (FAILED (pDevice->CreateTexture2D           (&desc, nullptr, &s_waveform.countsTex.p))                       ||
      FAILED (pDevice->CreateUnorderedAccessView (s_waveform.countsTex.p, nullptr, &s_waveform.countsUAV.p))      ||
      FAILED (pDevice->CreateShaderResourceView  (s_waveform.countsTex.p, nullptr, &s_waveform.countsSRV.p)))
    return false;

  CComPtr <ID3D11Texture2D> pPlot;

  desc.Width  = columns;
  desc.Height = rows;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

  if (FAILED (pDevice->CreateTexture2D           (&desc, nullptr, &pPlot.p))                    ||
      FAILED (pDevice->CreateUnorderedAccessView (pPlot.p, nullptr, &s_waveform.plotUAV.p)))
    return false;

  D3D11_TEXTURE2D_DESC staging = { };
  staging.Width            = 2;
  staging.Height           = 1;
  staging.MipLevels        = 1;
  staging.ArraySize        = 1;
  staging.Format           = DXGI_FORMAT_R32_UINT;
  staging.SampleDesc.Count = 1;
  staging.Usage            = D3D11_USAGE_STAGING;
  staging.CPUAccessFlags   = D3D11_CPU_ACCESS_READ;

  return SUCCEEDED (pDevice->CreateTexture2D          (&staging, nullptr, &s_waveform.range.p)) &&
         SUCCEEDED (pDevice->CreateShaderResourceView (pPlot.p, nullptr, &s_waveform.plotSRV.p));
}

// The brightest and darkest pixels, once the GPU has them. Waited for, unless the image is animated (there will be a next frame)
static void
_ReadRange (ID3D11DeviceContext* pDevCtx, bool wait)
{
  if (! s_waveform.rangePending)
    return;

  D3D11_MAPPED_SUBRESOURCE mapped = { };

  const HRESULT hr = pDevCtx->Map (s_waveform.range, 0, D3D11_MAP_READ, (wait) ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);

  if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
    return;

  s_waveform.rangePending = false;

  if (FAILED (hr))
    return;

  const uint32_t* bits = static_cast <const uint32_t*> (mapped.pData);

  s_waveform.maxNits    = std::bit_cast <float> (bits [0]);
  s_waveform.minNits    = std::bit_cast <float> (0x7f800000u - bits [1]);
  s_waveform.rangeKnown = true;

  pDevCtx->Unmap (s_waveform.range, 0);
}

// Makes the waveform of the texture, unless it is the one made last. On the immediate context: main thread only. It is drawn
//   after (in the frame being made).
static bool
_Make (const image_s& image, ID3D11ShaderResourceView* pTexture, UINT columns, UINT rows)
{
  static SKIF_RegistrySettings& _registry = SKIF_RegistrySettings::GetInstance ( );

  CComPtr <ID3D11Device>        pDevice;
  CComPtr <ID3D11DeviceContext> pDevCtx;
  CComPtr <ID3D11Resource>      pResource;
  CComPtr <ID3D11Texture2D>     pTex;

  pTexture->GetDevice   (&pDevice.p);
  pTexture->GetResource (&pResource.p);

  if (pDevice == nullptr || ! _Prepare (pDevice) || pResource == nullptr || FAILED (pResource->QueryInterface (IID_PPV_ARGS (&pTex.p))))
    return false;

  D3D11_SHADER_RESOURCE_VIEW_DESC view = { };
  D3D11_TEXTURE2D_DESC            desc = { };

  pTexture->GetDesc (&view);
  pTex    ->GetDesc (&desc);

  // (Not e.g. the texture arrays and cube maps DDS files can have)
  if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
    return false;

  pDevice->GetImmediateContext (&pDevCtx.p);

  if (pDevCtx == nullptr)
    return false;

  const bool animated = (image.anim != nullptr);

  // (Of what was made last)
  _ReadRange (pDevCtx, false);

  waveform_constants_s constants;

  constants.image [0] = std::max (1u, desc.Width  >> view.Texture2D.MostDetailedMip);
  constants.image [1] = std::max (1u, desc.Height >> view.Texture2D.MostDetailedMip);
  constants.plot  [0] = std::min (columns, constants.image [0]);
  constants.plot  [1] = rows;

  // As high as the image needs. (What is known of an animated one is only of its first frame)
  const float topNits = (animated || image.light_info.max_nits > 4000.0f) ? 10000.0f :
                                    (image.light_info.max_nits > 1000.0f) ?  4000.0f : 1000.0f;

  constants.pqTop   = _EncodePQ (topNits);
  constants.heatmap = _registry.bWaveformHeatmap ? 1 : 0;
  constants.outline = std::max (1u, static_cast <uint32_t> (std::lround (1.5f * SKIF_ImGui_GlobalDPIScale)));

  if (s_waveform.valid && s_waveform.texture.p == pTexture && memcmp (&constants, &s_waveform.made, sizeof (constants)) == 0)
    return true;

  if (! _PrepareTextures (pDevice, constants.plot [0], constants.plot [1]))
  {
    PLOG_ERROR << "Could not create the textures of the waveform";

    s_waveform.plotSRV = nullptr;
    return false;
  }

  // (Another image's are not shown for this one)
  if (! animated || s_waveform.texture == nullptr)
    s_waveform.rangeKnown = false;

  s_waveform.made    = constants;
  s_waveform.topNits = topNits;
  s_waveform.texture = pTexture;

  static constexpr UINT zeros [4] = { };

  ID3D11ShaderResourceView*  noView   = nullptr;
  ID3D11UnorderedAccessView* noUAV    = nullptr;
  ID3D11Buffer*              noBuffer = nullptr;

  pDevCtx->UpdateSubresource            (s_waveform.constants, 0, nullptr, &constants, 0, 0);
  pDevCtx->ClearUnorderedAccessViewUint (s_waveform.countsUAV, zeros);
  pDevCtx->CSSetConstantBuffers         (0, 1, &s_waveform.constants.p);

  // Counting
  pDevCtx->CSSetShader                  (s_waveform.count, nullptr, 0);
  pDevCtx->CSSetShaderResources         (0, 1, &pTexture);
  pDevCtx->CSSetUnorderedAccessViews    (0, 1, &s_waveform.countsUAV.p, nullptr);
  pDevCtx->Dispatch                     ((constants.image [0] + 7) / 8, (constants.image [1] + 7) / 8, 1);

  // The picture (the counts written are read next)
  pDevCtx->CSSetUnorderedAccessViews    (0, 1, &s_waveform.plotUAV.p, nullptr);
  pDevCtx->CSSetShader                  (s_waveform.draw, nullptr, 0);
  pDevCtx->CSSetShaderResources         (0, 1, &s_waveform.countsSRV.p);
  pDevCtx->Dispatch                     ((constants.plot [0] + 7) / 8, (constants.plot [1] + 7) / 8, 1);

  // Unbound again: it is drawn next
  pDevCtx->CSSetShaderResources         (0, 1, &noView);
  pDevCtx->CSSetUnorderedAccessViews    (0, 1, &noUAV, nullptr);
  pDevCtx->CSSetConstantBuffers         (0, 1, &noBuffer);
  pDevCtx->CSSetShader                  (nullptr, nullptr, 0);

  const D3D11_BOX box = { 0, constants.plot [1], 0, 2, constants.plot [1] + 1, 1 };

  pDevCtx->CopySubresourceRegion        (s_waveform.range, 0, 0, 0, 0, s_waveform.countsTex, 0, &box);

  s_waveform.rangePending = true;
  s_waveform.valid        = true;

  _ReadRange (pDevCtx, ! animated);

  return true;
}

// The gray of the frame and the lines of the scale: a bit lighter at the top (0) than at the bottom (1)
static ImU32
_ScaleColor (float at)
{
  const int gray = static_cast <int> (std::lround (132.0f - 31.0f * std::clamp (at, 0.0f, 1.0f)));

  return IM_COL32 (gray, gray, gray, 255);
}

static void
_PrintNits (char (&text) [32], float nits)
{
  sprintf_s (text, (nits >= 100.0f) ? "%.0f" : (nits >= 1.0f || nits == 0.0f) ? "%.1f" : "%.3f", nits);
}

skiv_waveform_s
SKIV_Waveform_Draw (const image_s* image, ID3D11ShaderResourceView* texture, bool loading, float bottom, float mouseX, float mouseNits)
{
  skiv_waveform_s result;

  if (image == nullptr || texture == nullptr)
  {
    // (The textures it was made of are let go of: only the picture is needed)
    s_waveform.texture = nullptr;

    if (! loading || ! s_waveform.valid)
    {
      s_waveform.valid = false;
      return result;
    }

    mouseX = -1.0f;
  }

  ImGuiWindow* frame = ImGui::GetCurrentWindow ( );
  const ImRect inner = frame->InnerRect;
  const float  dpi   = SKIF_ImGui_GlobalDPIScale,
               edge  = ImFloor (6.0f * dpi),
               pad   = ImFloor (6.0f * dpi);

  ImGui::PushFont (fontConsolas, SKIF_ImGui_GetFontConsolasSize ( ));

  const float  text  = ImGui::GetTextLineHeight ( ),
               scale = ImFloor (ImGui::CalcTextSize ("10000.00").x + pad); // The brightnesses, left of it

  // Its size follows the frame's (in steps, for it not to be made again at every pixel the window is resized by)
  const float  step  = 16.0f,
               plotW = ImFloor (std::clamp (inner.GetWidth ( ) * 0.3f, 300.0f * dpi, 720.0f * dpi) / step) * step,
               plotH = ImFloor (plotW * 0.57f);
  const float  head  = pad + text + ImFloor (pad * 1.5f);
  const ImVec2 size (pad * 2.0f + scale + plotW, head + plotH + ImFloor (text * 0.5f) + pad);

  // No room for it
  if (size.x + edge * 2.0f > inner.GetWidth ( ) || size.y + edge * 2.0f + bottom > inner.GetHeight ( ) ||
     (image != nullptr && ! _Make (*image, texture, static_cast <UINT> (plotW), static_cast <UINT> (plotH))))
  {
    ImGui::PopFont ( );
    return result;
  }

  const ImVec2 pos = ImFloor (ImVec2 (inner.Max.x - edge - size.x, inner.Max.y - edge - bottom - size.y));

  result.shown = true;
  result.min   = pos;
  result.max   = pos + size;

  // A child window over the image, which is not part of the frame's content (as the toolbar)
  const ImVec2 parentPos  = ImGui::GetCursorPos ( );
  const ImVec2 savedMax   = frame->DC.CursorMaxPos;
  const ImVec2 savedIdeal = frame->DC.IdealMaxPos;

  ImGui::SetCursorScreenPos (pos);
  ImGui::PushStyleVar       (ImGuiStyleVar_WindowPadding, ImVec2 (0.0f, 0.0f));

  if (ImGui::BeginChild ("###SKIV_Waveform", size, ImGuiChildFlags_None,
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoNav       | ImGuiWindowFlags_NoSavedSettings))
  {
    ImDrawList*  dl       = ImGui::GetWindowDrawList ( );
    const float  rounding = ImFloor (5.0f * dpi),
                 line     = std::max (1.0f, ImFloor (dpi));
    const ImVec2 plotMin  = pos + ImVec2 (pad + scale, head),
                 plotMax  = plotMin + ImVec2 (plotW, plotH);
    const float  pqTop    = _EncodePQ (s_waveform.topNits);
    // (Not the colors of the style: it is dark with the light one, too)
    const ImU32  colText  = IM_COL32 (235, 235, 235, 255),
                 colDim   = IM_COL32 (188, 188, 188, 255),
                 colLine  = IM_COL32 (255, 255, 255, 255);

    auto _Y = [&](float nits) { return ImFloor (plotMax.y - std::min (_EncodePQ (nits) / pqTop, 1.0f) * plotH); };

    dl->AddRectFilled (pos, pos + size, IM_COL32_BLACK, rounding);
    dl->AddRect       (pos, pos + size, ImGui::GetColorU32 (ImGuiCol_Border), rounding);

    dl->AddImage      ((ImTextureID)(intptr_t)s_waveform.plotSRV.p, plotMin, plotMax);

    // The scale (PQ, about as the eye tells brightnesses apart: dark parts have room as well). Its lines are see-through, for
    //   the waveform not to be cut by them. In the order their labels are wanted: those there is no room left for are left out.
    ImVector <float> labels;

    for (const float nits : { s_waveform.topNits, 0.0f, 1000.0f, 100.0f, 10.0f, 1.0f, 4000.0f, 400.0f, 203.0f, 25.0f, 2.5f, 0.25f, 2000.0f, 50.0f, 5.0f, 0.05f })
    {
      const float y     = _Y (nits);
      const ImU32 color = _ScaleColor ((y - plotMin.y) / plotH);

      if (nits > s_waveform.topNits || (nits == s_waveform.topNits && ! labels.empty ( )))
        continue;

      if (nits != s_waveform.topNits && nits != 0.0f) // (Those are the frame's)
        dl->AddRectFilled (ImVec2 (plotMin.x, y), ImVec2 (plotMax.x, y + line), (color & ~IM_COL32_A_MASK) | IM_COL32 (0, 0, 0, 150));

      dl->AddRectFilled   (ImVec2 (plotMin.x - pad * 0.5f, y), ImVec2 (plotMin.x, y + line), color);

      if (std::any_of (labels.begin ( ), labels.end ( ), [&](float other) { return std::abs (other - y) < text; }))
        continue;

      char label [32] = { };
      sprintf_s (label, "%.2f", nits);

      const ImVec2 extent = ImGui::CalcTextSize (label);

      dl->AddText (ImFloor (ImVec2 (plotMin.x - pad - extent.x, y - extent.y * 0.5f)), colDim, label);
      labels.push_back (y);
    }

    // Its frame, around it
    dl->AddRectFilledMultiColor (plotMin - ImVec2 (line, line), ImVec2 (plotMin.x, plotMax.y + line), _ScaleColor (0.0f), _ScaleColor (0.0f), _ScaleColor (1.0f), _ScaleColor (1.0f));
    dl->AddRectFilledMultiColor (ImVec2 (plotMax.x, plotMin.y - line), plotMax + ImVec2 (line, line), _ScaleColor (0.0f), _ScaleColor (0.0f), _ScaleColor (1.0f), _ScaleColor (1.0f));
    dl->AddRectFilled           (plotMin - ImVec2 (line, line), ImVec2 (plotMax.x + line, plotMin.y), _ScaleColor (0.0f));
    dl->AddRectFilled           (ImVec2 (plotMin.x - line, plotMax.y), plotMax + ImVec2 (line, line), _ScaleColor (1.0f));

    // What it measures, and the image's brightest and darkest pixels
    ImVec2 next = pos + ImVec2 (pad, pad);

    auto _Text = [&](const char* label, ImU32 color)
    {
      dl->AddText (next, color, label);
      next.x += ImGui::CalcTextSize (label).x;
    };

    _Text ("nits", colDim);

    char nits [32] = { };

    if (s_waveform.rangeKnown)
    {
      for (const auto& [name, value] : { std::pair ("  max ", s_waveform.maxNits), std::pair ("  min ", s_waveform.minNits) })
      {
        const float y = std::min (_Y (value), plotMax.y - line);

        dl->AddRectFilled (ImVec2 (plotMin.x, y), ImVec2 (plotMax.x, y + line), colLine);

        _PrintNits (nits, value);
        _Text      (name, colDim);
        _Text      (nits, colText);
      }
    }

    // The pixel under the mouse
    if (mouseX >= 0.0f)
    {
      const ImVec2 at (ImFloor (plotMin.x + std::min (mouseX, 1.0f) * plotW), _Y (mouseNits));

      dl->PushClipRect    (plotMin, plotMax, true);
      dl->AddRectFilled   (ImVec2 (at.x, plotMin.y), ImVec2 (at.x + line, plotMax.y), IM_COL32 (255, 255, 255, 60));
      dl->PopClipRect     ( );
      dl->AddCircleFilled (at, 5.0f * dpi, IM_COL32 (0,     0,   0, 200));
      dl->AddCircleFilled (at, 3.5f * dpi, IM_COL32 (255, 255, 255, 255));

      _PrintNits (nits, mouseNits);
      _Text      ("  mouse ", colDim);
      _Text      (nits,       colText);
    }
  }

  ImGui::EndChild     ( );
  ImGui::PopStyleVar  ( );
  ImGui::PopFont      ( );
  ImGui::SetCursorPos (parentPos);

  frame->DC.CursorMaxPos = savedMax;
  frame->DC.IdealMaxPos  = savedIdeal;

  return result;
}
