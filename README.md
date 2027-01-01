# <img src="https://sk-data.special-k.info/artwork/strangorth/24.png" width="24" alt="Animated eclipse icon for Special K Image Viewer (SKIV)"> SKIV Enhanced
![Screenshot of the app](https://sk-data.special-k.info/artwork/screens/skiv_initial.png)

A fast HDR image viewer and screenshot tool for Windows: a fork of [Special K Image Viewer](https://github.com/SpecialKO/SKIV) (SKIV), the companion image viewer of the [Special K Injection Frontend](https://github.com/SpecialKO/SKIF) (SKIF). It also works on its own.

It adds drawing, cropping and rotating, a magnifier, a choice of the formats images are saved and copied in, and faster loading and browsing. See the [changelog](CHANGELOG.txt) for what each version brought.

## Download

Get `SKIV.exe` from the [latest release](https://github.com/kaiser0419/SKIV-Enhanced/releases/latest).

- Needs 64-bit Windows, and a CPU with AVX2 (most since 2013-2015). Without AVX2, use [1.0.0](https://github.com/kaiser0419/SKIV-Enhanced/releases/tag/v1.0.0-drawing).
- Showing images in HDR needs an HDR display, and Windows 10 version 1709 or newer.
- AVIF, JPEG XL and Ultra HDR support is downloaded the first time it is needed.
- It does not update itself: look for new versions on the [releases page](https://github.com/kaiser0419/SKIV-Enhanced/releases).

## Features

Click a title to open it.

<details>
<summary><b>Viewing</b></summary>

- HDR images shown in HDR, or tone mapped on SDR displays (Default, SKIV Piecewise, SKIV Auto Tone)
- HDR visualization: luminance heatmap, gamut coverage and SDR grayscale
- Color management of ICC profiles and cICP, including wide gamut images
- Animated image playback (APNG, GIF, WebP, AVIF, JPEG XL), in HDR for HDR APNG, AVIF and JPEG XL animations
- Position and color of the pixel under the mouse, with its brightness in nits for HDR images (can be turned off in the settings)
- Zoom up to 1000%
- Thumbnails of the folder's images along the bottom of the window, and an option to loop through the folder
- Image details: resolution, bit depth, color format, light levels and more
- Images too large for the graphics card are scaled down to fit (copies and saves use the smaller size)
- Opens local images and internet image links, by drag-n-drop too

</details>

<details>
<summary><b>Magnifier</b></summary>

Press `Ctrl+M`, or pick Magnifier in the right-click menu, to magnify what is around the mouse without zooming the whole image.

- Mouse wheel: how much it magnifies, from 1.25x to 32x. `Ctrl`+wheel still zooms the image.
- `Up` / `Down`: makes it larger / smaller.
- `Ctrl+M` or `Esc`: puts it away.
- HDR images are magnified as they are shown, in HDR or tone mapped, with what was drawn on them.
- Pixels are shown as sharp squares once they are large enough.

</details>

<details>
<summary><b>Drawing</b></summary>

- Pen, arrows, rectangles, ellipses, text and an eraser, from the toolbar at the top of the viewer or the keyboard
- 6 colors, 3 thicknesses and 3 text sizes
- Included when the image is copied, saved or exported

</details>

<details>
<summary><b>Crop, rotate and flip</b></summary>

- From the toolbar, the right-click menu or the keyboard
- Without quality loss: pixels are only moved, and what was drawn moves along
- Undo and redo, for drawing too
- The file itself is left alone until you save. Each image keeps its edits until the app closes, and SKIV asks before closing if some were neither saved nor copied.
- Animated images cannot be edited

</details>

<details>
<summary><b>Saving and copying</b></summary>

- Choose the formats images and screenshots are saved and copied in, for HDR and SDR images each (Settings > Images):

| | HDR images | SDR images |
| --- | --- | --- |
| **Save as** | PNG, JPEG XR, JPEG XL, AVIF, JPEG (8-bit), Radiance HDR | PNG, JPEG, AVIF, JPEG XR, BMP, TIFF |
| **Copy as** | The same formats | The same formats, or a bitmap (the default, which most programs can paste) |

- If a program won't paste an SDR image copied from SKIV, set the SDR copy format to Bitmap. The other formats are copied as a file, such as `photo.avif`, for programs like Discord and File Explorer.
- Export HDR images to SDR
- Encoder settings for AVIF, JPEG XL and PNG (`Ctrl+B`)
- Discord compatibility option for HDR PNGs, so that Discord shows their thumbnails in HDR
- Paste images from the clipboard: each gets a file of its own, so pasting another one does not replace it

</details>

<details>
<summary><b>Screenshots</b></summary>

- Capture a region (across all displays), a window or a whole display, in HDR or tone mapped to SDR
- A snipping toolbar to keep HDR, tone map to SDR or decide automatically, and to choose whether to save to disk (remembered)
- Copied to the clipboard, and saved to a folder with a naming pattern of your choice (Settings > Screenshots)

</details>

## Performance

- **Instant browsing:** the 4 nearest images each way are loaded ahead, up to 3 at once, and recently viewed images are kept loaded, up to 2 GB. Images already loaded are shown right away, without a blank frame. This can use more graphics memory than the original SKIV.
- **Faster PNGs:** HDR PNGs are loaded and saved on all of the CPU's threads, with [libdeflate](https://github.com/ebiggers/libdeflate), and SDR PNGs are decoded only once. The pixels are the same.
- **Faster large JPEGs:** large progressive JPEGs load faster, with a preview while they load.
- **Faster JPEG XL saving:** no more freezing at the default settings. A lossless 2560x1440 HDR image went from over 50 seconds to about 0.3.

## Format support

<details>
<summary><b>Supported image formats</b></summary>

* Ultra HDR (.jpg)
* AVIF* (.avif)
* HEIC (.heic, decoded by Windows: may need the HEIF and HEVC Video Extensions from the Microsoft Store)
* JPEG XL (.jxl)
* JPEG XR (.jxr)
* Radiance HDR (.hdr)
* PNG* (+ HDR support)
* JPEG (.jpg)
* WebP*
* PSD
* GIF*
* BMP
* TIFF
* TGA
* DDS

*\* Animations supported.*

OpenEXR (.exr) is not supported in the current builds.

</details>

## Command line arguments

<details>
<summary><b>All arguments</b></summary>

| Argument&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------------: | -------------- |
| `<empty>`                       | Launches the app.                         |
| `"<path-to-local-image-file>"`  | Opens the provided image path in the app. |
| `"<link-to-online-image-file>"` | Opens the provided image link in the app. |
| `/OpenFileDialog`               | Open the file dialog of the app.          |
| `/CaptureRegion`                | Captures a region of the displays.        |
| `/CaptureWindow`                | Captures the active window.               |
| `/CaptureScreen`                | Captures the display under the mouse.     |
| `/Exit`                         | Closes all running instances of the app.  |

</details>

## Shortcuts

<details>
<summary><b>Files</b></summary>

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `Ctrl+A` *or* `Ctrl+O`    | Open a new image. |
| `Ctrl+W`                  | Close the currently opened image. |
| `Ctrl+E`                  | Browse folder / Open in File Explorer. |
| `Left` / `Right`          | Previous / next image in the folder. |
| `Home` / `End`            | First / last image in the folder. |
| `Delete` *or* `Backspace` | Delete the opened image (to the Recycle Bin). Also while drawing: to take back a stroke, use `Ctrl+Z` instead. |
| `Ctrl+C`                  | Copy the opened image to the clipboard. |
| `Ctrl+V`                  | Paste an image from the clipboard. |
| `Ctrl+S`                  | Save the opened image (in the same dynamic range). |
| `Ctrl+X`                  | Export the opened HDR image to SDR. |
| `Ctrl+B`                  | Configure the image encoders. |

</details>

<details>
<summary><b>Viewing</b></summary>

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `Ctrl+1`                  | Image Scaling: View actual size (None / 1:1). Again: back to Automatic, as with the two below. |
| `Ctrl+2` *or* `Ctrl+0`    | Image Scaling: Zoom to fit (Fit). |
| `Ctrl+3`                  | Image Scaling: Fill the window (Fill). |
| `Ctrl+D`                  | Toggle image details. |
| `Ctrl+M`                  | Show / hide the magnifier around the mouse. The mouse wheel changes how much it magnifies. |
| `Up` / `Down`             | Magnifier: Larger / smaller. |
| `Space`                   | Animated images: Pause / resume. |
| `,` / `.`                 | Animated images: Step one frame back / ahead. |

</details>

<details>
<summary><b>Drawing and editing</b></summary>

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `P`                       | Pick up / put down the pen. |
| `A` / `R` / `O`           | Pick up / put down the arrow, rectangle or ellipse (`Shift`: 45° steps, a square or a circle). |
| `T`                       | Pick up / put down the text tool (click, type; `Esc` or a click elsewhere ends the text). |
| `E`                       | Pick up / put down the eraser. |
| `C`                       | Crop: Drag out an area (`Shift`: a square), then `Enter` or a double-click applies it, and `Esc` cancels it. |
| `Ctrl+R` / `Ctrl+Shift+R` | Rotate the image right / left. |
| `H` / `V`                 | Flip the image horizontally / vertically. |
| `Ctrl+Z`                  | Undo drawing, cropping, rotating and flipping. |
| `Ctrl+Y` *or* `Ctrl+Shift+Z` | Redo. |

</details>

<details>
<summary><b>Screenshots and HDR</b></summary>

The `Ctrl+Windows+Shift` shortcuts work in any program while SKIV is running, and can be changed in the settings.

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `Ctrl+Windows+Shift+O`    | Capture a region: drag one out, or click a window. `Esc` or a right click cancels. |
| `Ctrl+Windows+Shift+I`    | Capture the active window. |
| `Ctrl+Windows+Shift+P`    | Capture the display under the mouse. |
| `Ctrl+Windows+Shift+H`    | Toggle HDR for the display (HDR displays only). |
| `Ctrl+S`                  | While capturing a region: Toggle saving it to disk. |
| `Ctrl+E`                  | While capturing a region: Toggle opening the folder afterwards. |

</details>

<details>
<summary><b>App</b></summary>

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `F1` / `F2`               | Switch to the Viewer / Settings tab. |
| `F6`                      | Appearance: Toggles DPI scaling. |
| `F7`                      | Appearance: Cycles between available color themes. |
| `F8`                      | Appearance: Toggles borders. |
| `F9`                      | Appearance: Toggles color depth. |
| `F11` *or* `Ctrl+F`       | Toggle fullscreen mode. |
| `Ctrl+N`                  | Minimizes the app. |
| `Esc`                     | Puts down a drawing tool, then the magnifier, then leaves fullscreen, then closes the app. |
| `Ctrl+Q`                  | Closes the app. |

</details>

<details>
<summary><b>Mouse</b></summary>

| Mouse&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| Wheel                     | Zoom the image. With the magnifier: change how much it magnifies. |
| `Ctrl`+wheel              | Zoom the image, with the magnifier too. |
| Drag                      | Move the image, once it has been clicked or zoomed. Before that, move the window. |
| Double-click the image    | Switch between Automatic and actual size (images smaller than the window: zoom to fit). |
| Double-click around it    | Maximize / restore the window. |
| Right click               | Open the menu. |

</details>

## Credits

* [Special K Image Viewer](https://github.com/SpecialKO/SKIV), by the Special K project, which this is a fork of.
* The faster browsing is based on ideas by [ZefroseKingOfSpace](https://github.com/ZefroseKingOfSpace).
* The faster PNGs were inspired by [Deneb](https://github.com/embistel/Deneb), by [embistel](https://github.com/embistel).

## Third-party code

<details>
<summary><b>Libraries and licenses</b></summary>

* Uses [Dear ImGui](https://github.com/ocornut/imgui), licensed under [MIT](https://github.com/ocornut/imgui/blob/master/LICENSE.txt).
* Uses [ImGuiNotify](https://github.com/TyomaVader/ImGuiNotify), licensed under [MIT](https://github.com/TyomaVader/ImGuiNotify/blob/Dev/LICENSE).
* Uses [DirectX Texture Library](http://go.microsoft.com/fwlink/?LinkId=248926), licensed under [MIT](https://github.com/microsoft/DirectXTex/blob/main/LICENSE).
* Uses [Font Awesome Free v6.2.1](https://fontawesome.com/v6/download), licensed under [SIL OFL 1.1 License](https://scripts.sil.org/OFL).
* Uses [Plog](https://github.com/SergiusTheBest/plog), licensed under [MIT](https://github.com/SergiusTheBest/plog/blob/master/LICENSE).
* Uses [HybridDetect](https://github.com/GameTechDev/HybridDetect/), licensed under [MIT](https://github.com/GameTechDev/HybridDetect/blob/main/LICENSE.md).
* Uses [zlib](https://github.com/madler/zlib), licensed under [the zlib license](https://raw.githubusercontent.com/madler/zlib/develop/LICENSE).
* Uses [OpenEXR](https://github.com/AcademySoftwareFoundation/openexr), licensed under [BSD](https://raw.githubusercontent.com/AcademySoftwareFoundation/openexr/main/LICENSE.md).
* Uses code from [win32-darkmode](https://github.com/ysc3839/win32-darkmode/), licensed under [MIT](https://github.com/ysc3839/win32-darkmode/blob/master/LICENSE).
* Uses [Little CMS](https://github.com/mm2/Little-CMS), licensed under [MIT](https://github.com/mm2/Little-CMS/blob/master/LICENSE).
* Uses [libdeflate](https://github.com/ebiggers/libdeflate), licensed under [MIT](https://github.com/ebiggers/libdeflate/blob/master/COPYING).
* Uses [libwebp](https://chromium.googlesource.com/webm/libwebp), licensed under [BSD](https://chromium.googlesource.com/webm/libwebp/+/refs/heads/main/COPYING).
* Uses [stb_image](https://github.com/nothings/stb), licensed under [MIT or public domain](https://github.com/nothings/stb/blob/master/LICENSE).
* Uses SDR tone curves adapted from [JXRConverter](https://github.com/zmz125000/JXRConverter), licensed under [MIT](https://github.com/zmz125000/JXRConverter/blob/master/LICENSE).
* Optionally uses [libjxl](https://github.com/libjxl/), licensed under [BSD](https://raw.githubusercontent.com/libjxl/libjxl/main/LICENSE).
* Includes various snippets of code from [Stack Overflow](https://stackoverflow.com/), licensed under [Creative Commons Attribution-ShareAlike](https://stackoverflow.com/help/licensing).

</details>
