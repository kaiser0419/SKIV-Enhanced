#pragma once

// Drawing on the image shown: a pen, arrows, rectangles, ellipses, text and an eraser, with a toolbar along the top of the
//   viewer. What is drawn is kept apart from the image (for each image, until the app closes), and only drawn into the
//   copies of it that are saved or copied. Cropping, turning and mirroring the image, too: they are undone along with what
//   is drawn, and never touch the file.

#include <string>
#include <imgui/imgui.h>

struct image_s;
namespace DirectX { class ScratchImage; }

// Each frame, in this order (the viewer's content frame being the current window)
void SKIV_Annotate_SetImage     (const image_s& image);                                   // The image shown (its strokes)
void SKIV_Annotate_DrawStrokes  (const ImVec2& imagePos, const ImVec2& imageSize);        // Right after the image
bool SKIV_Annotate_HandleInput  (const ImVec2& imagePos, const ImVec2& imageSize);        // Returns whether a tool has the mouse (rather
                                                                                          //   than it dragging the image)
// Cropping and turning. Only what is wanted: ApplyEdit makes the image so (its texture and size), and returns whether it
//   changed. After SetImage, before the image is laid out, and again once the frame's input was handled.
enum class skiv_turn_e { Right, Left, FlipH, FlipV };

bool SKIV_Annotate_CanEdit      (void);                       // Whether the image shown can be (not animated ones)
void SKIV_Annotate_Turn         (skiv_turn_e turn);
void SKIV_Annotate_PickCrop     (void);                       // Picks up the crop tool
bool SKIV_Annotate_ApplyEdit    (image_s& image);

struct skiv_annotate_actions_s { bool copy = false; bool save = false; };

// The toolbar, over everything else. leftEdge: screen position it stays to the right of (the details panel), if it can
skiv_annotate_actions_s
     SKIV_Annotate_DrawToolbar  (float leftEdge);

// Draws the strokes into the pixels read back of the image (to be saved or copied)
HRESULT
     SKIV_Annotate_Burn         (DirectX::ScratchImage& pixels, const image_s& image);

void SKIV_Annotate_MarkSaved    (void);                       // The image shown was saved or copied, with its strokes
void SKIV_Annotate_Forget       (const std::wstring& path);   // The file was deleted
bool SKIV_Annotate_ConsumeEscape(void);                       // Escape puts the tool down (true), if one is in use
bool SKIV_Annotate_ConfirmClose (void);                       // Asks if there are strokes or crops neither saved nor copied; false: stay open

// Whether a texture is one of text drawn on an image: only its alpha is used, as with the font atlas (imgui_impl_dx11.cpp)
bool SKIV_Annotate_IsCoverageTexture (const void* srv);
