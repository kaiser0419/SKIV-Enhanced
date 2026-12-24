#pragma once

// Reading and writing PNGs' pixels (8 bpc, or 16 bpc as HDR10 ones are; RGB or RGBA) with libdeflate (packages_misc\libdeflate),
//   on all of the CPU's threads: a lot faster than WIC, which does everything on one. Anything out of the ordinary is left to WIC.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// Calls rows (first, last) for all of height's rows, minRows each at least, spread over the CPU's threads, at the priority
//   of the thread calling it (but never as time critical ones)
void SKIV_ForRows     (uint32_t height, uint32_t minRows, const std::function <void (uint32_t, uint32_t)>& rows);

// Reads a PNG of 8 or 16 bpc RGB or RGBA that is not interlaced (file: all of it). False if it is another kind, or anything
//   is wrong with it: WIC may still read it.
//     begin: called once, before any row, with the width, height, channels (3 or 4) and bits (8 or 16). Returns false to stop.
//     row:   called for each row, in no order and from several threads (more than once for some, if reading it one way fails
//       and it is read another): its number, and samples (16 bits: big-endian, unaligned)
bool SKIV_PNG_Read    (const uint8_t* file, size_t size,
                       const std::function <bool (uint32_t, uint32_t, uint32_t, uint32_t)>& begin,
                       const std::function <void (uint32_t, const uint8_t*)>&               row);

// Makes a PNG of 16 bpc RGB (channels: 3) or RGBA (4), into parts, to be written one after the other.
//     chunks: whole chunks to have before the image data (SKIV_PNG_AppendChunk)
//     pixels: called from several threads for some of the rows (first, last): makes their pixels, always RGBA, 16 bits each
//       (of the CPU's endianness), without gaps. Returns false if it could not.
bool SKIV_PNG16_Write (uint32_t width, uint32_t height, uint32_t channels, const std::vector <uint8_t>& chunks,
                       const std::function <bool (uint32_t, uint32_t, std::vector <uint16_t>&)>& pixels,
                       std::vector <std::vector <uint8_t>>& parts);

// The same, of 8 bpc.
//     row: called from several threads, for each row: makes its samples (width * channels of them; RGB, or RGBA)
bool SKIV_PNG8_Write  (uint32_t width, uint32_t height, uint32_t channels, const std::vector <uint8_t>& chunks,
                       const std::function <void (uint32_t, uint8_t*)>& row,
                       std::vector <std::vector <uint8_t>>& parts);

// Appends a chunk (its length, name, data and CRC) to out
void SKIV_PNG_AppendChunk (std::vector <uint8_t>& out, const char name [5], const void* data, size_t size);
