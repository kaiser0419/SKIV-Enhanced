# <img src="https://sk-data.special-k.info/artwork/strangorth/24.png" width="24" alt="Animated eclipse icon for Special K Image Viewer (SKIV)"> Special K Image Viewer (SKIV)
![Screenshot of the app](https://sk-data.special-k.info/artwork/screens/skiv_initial.png)

A companion image viewer for the [Special K Injection Frontend](https://github.com/SpecialKO/SKIF) (SKIF).
Is also intended to be able to function separately, although not all planned features may be available when used in such a form.

The intention is to build a simple yet advanced screenshot/image viewer tool that handles HDR images properly as well as function as a testbed for features and functionality for the main Special K project.

New versions may be distributed through their own packaged installer in the future.

## Features

- Quick and simple image viewer
- HDR support
- HDR visualization
- Drag-n-drop support of both local and internet image links
- HDR-to-SDR tone mapping for SDR displays and SDR saves/copies (Default, SKIV Piecewise, SKIV Auto Tone)
- Color management of ICC profiles and cICP, including wide gamut images
- Animated image playback (APNG, GIF, WebP, AVIF, JPEG XL), in HDR for HDR APNG, AVIF and JPEG XL animations
- Copy/paste support, with a Discord compatibility option for HDR PNGs
- Desktop/region screenshot capture, across all displays
- Drawing on images with a pen, arrows, rectangles, ellipses and text, included when they are copied or saved
- Cropping, rotating and flipping images, without quality loss until they are saved, and with undo (the file itself is left alone)
- Position and color of the pixel under the mouse, with its brightness in nits for HDR images (can be turned off in the settings)
- Magnifier around the mouse, for HDR images too
- Waveform of HDR images: how bright each part of the image is, in nits, with the pixel under the mouse marked. Colored by brightness, or plain white

## Format support

* Ultra HDR (.jpg)
* AVIF* (.avif)
* HEIC (.heic, decoded by Windows: may need the HEIF and HEVC Video Extensions from the Microsoft Store)
* JPEG XL (.jxl)
* JPEG XR (.jxr)
* OpenEXR (.exr)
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

## Command line arguments

| Argument&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------------: | -------------- |
| `<empty>`                       | Launches the app.                         |
| `"<path-to-local-image-file>"`  | Opens the provided image path in the app. |
| `"<link-to-online-image-file>"` | Opens the provided image link in the app. |
| `/OpenFileDialog`               | Open the file dialog of the app.          |
| `/Exit`                         | Closes all running instances of the app.  |

## Keyboard shortcuts

| Shortcut&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp;&ensp; | What it does |
| ------------------------: | -------------- |
| `Ctrl+A` *or* `Ctrl+O`    | Open a new image.                                       |
| `Ctrl+D`                  | Toggle image details.                                   |
| `Ctrl+1`                  | Image Scaling: View actual size (None / 1:1)            |
| `Ctrl+2`*or* `Ctrl+0`     | Image Scaling: Zoom to fit (Fit)                        |
| `Ctrl+3`                  | Image Scaling: Fill the window (Fill)                   |
| `Ctrl+M`                  | Show / hide the magnifier around the mouse. While it shows, the mouse wheel changes how much it magnifies (`Ctrl`+wheel still zooms the image). |
| `Up` / `Down`             | Magnifier: Larger / smaller.                            |
| `W`                       | HDR images: Show / hide the waveform.                   |
| `Ctrl+W`                  | Close the currently opened image                        |
| `Ctrl+E`                  | Browse folder / Open in File Explorer                   |
| `Left` / `Right`          | Previous / next image in the folder.                    |
| `Home` / `End`            | First / last image in the folder.                       |
| `Delete` *or* `Backspace` | Delete the opened image.                                |
| `Ctrl+C`                  | Copy the opened image to the clipboard.                 |
| `Ctrl+V`                  | Paste an image from the clipboard.                      |
| `Ctrl+S`                  | Save the opened image (in the same dynamic range).      |
| `Ctrl+X`                  | Export the opened image to SDR.                         |
| `Ctrl+B`                  | Configure the image encoders.                           |
| `P`                       | Drawing: Pick up / put down the pen.                    |
| `A` / `R` / `O`           | Drawing: Pick up / put down the arrow, rectangle or ellipse (`Shift`: 45° steps, a square or a circle). |
| `T`                       | Drawing: Pick up / put down the text tool (click, type; `Esc` or a click elsewhere ends the text). |
| `E`                       | Drawing: Pick up / put down the eraser.                 |
| `C`                       | Crop: Drag out an area (`Shift`: a square), then `Enter` or a double-click applies it, and `Esc` cancels it. |
| `Ctrl+R` / `Ctrl+Shift+R` | Rotate the image right / left.                          |
| `H` / `V`                 | Flip the image horizontally / vertically.               |
| `Ctrl+Z` / `Ctrl+Y`       | Undo / redo drawing, cropping, rotating and flipping.   |
| `Space`                   | Animated images: Pause / resume.                        |
| `,` / `.`                 | Animated images: Step one frame back / ahead.           |
| `Ctrl+Windows+Shift+P`    | Capture a screenshot of a region of the display.        |
| `Ctrl+Windows+Shift+O`    | Capture a screenshot of the display.                    |
| `F1`                      | Switch to the Viewer tab.                               |
| `F2`                      | Switch to the Settings tab.                             |
| `F6`                      | Appearance: Toggles DPI scaling.                        |
| `F7`                      | Appearance: Cycles between available color themes.      |
| `F8`                      | Appearance: Toggles borders.                            |
| `F9`                      | Appearance: Toggles color depth.                        |
| `F11` *or* `Ctrl+F`       | Toggle fullscreen mode.                                 |
| `Esc` *or* `Ctrl+Q`       | Closes the app (`Esc` first puts down a drawing tool, or the magnifier). |
| `Ctrl+N`                  | Minimizes the app.                                      |

## Third-party code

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
