#pragma once

// The waveform of the HDR image shown, in the bottom right corner of the viewer: its brightness (in nits, up) for each part
//   of its width (left to right as in the image). Made by the GPU, and only while it is shown.

#include <d3d11.h>
#include <imgui/imgui.h>

struct image_s;

struct skiv_waveform_s {
  bool   shown = false;
  ImVec2 min, max;       // Where it is on screen
};

// Over the image (the viewer's content frame being the current window).
//   image:   the one shown (nullptr: none, or not an HDR one), and the texture it is shown with (an animated one's frame)
//   loading: one is being loaded meanwhile; the waveform drawn last stays until it is
//   bottom:  how much of the frame's bottom to keep clear of (the thumbnails)
//   mouseX:  where the mouse is on the image (0 - 1, negative: not on it), and the brightness of the pixel there
skiv_waveform_s
     SKIV_Waveform_Draw    (const image_s* image, ID3D11ShaderResourceView* texture, bool loading, float bottom, float mouseX, float mouseNits);

void SKIV_Waveform_Release (void); // Lets go of what it holds, while it is not shown
