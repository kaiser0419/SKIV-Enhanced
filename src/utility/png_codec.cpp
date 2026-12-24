#include <utility/png_codec.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <emmintrin.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <libdeflate/libdeflate.h>

static constexpr uint8_t PNG_SIGNATURE [8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

enum png_filter_e : uint8_t { PNG_None, PNG_Sub, PNG_Up, PNG_Average, PNG_Paeth };

static uint32_t
_ReadBE32 (const uint8_t* p)
{
  return (uint32_t (p [0]) << 24) | (uint32_t (p [1]) << 16) | (uint32_t (p [2]) << 8) | p [3];
}

static void
_WriteBE32 (uint8_t* p, uint32_t v)
{
  p [0] = uint8_t (v >> 24); p [1] = uint8_t (v >> 16); p [2] = uint8_t (v >> 8); p [3] = uint8_t (v);
}

// Runs work on this many threads (this one too), at the priority of this one
static void
_OnThreads (uint32_t threads, const std::function <void (uint32_t)>& work)
{
  // (Of all threads only one may be time critical, as tone mapping is: on every core, they would hold up the whole system)
  const int priority = std::min (GetThreadPriority (GetCurrentThread ( )), THREAD_PRIORITY_HIGHEST);
  std::vector <std::thread> workers;

  for (uint32_t t = 1; t < threads; t++)
    workers.emplace_back ([&work, priority, t]
    {
      SetThreadPriority (GetCurrentThread ( ), priority);
      work (t);
    });

  work (0);

  for (auto& worker : workers)
    worker.join ( );
}

static uint32_t
_ThreadsFor (uint32_t height, uint32_t minRows)
{
  return std::clamp (std::thread::hardware_concurrency ( ), 1u, std::max (1u, height / minRows));
}

void
SKIV_ForRows (uint32_t height, uint32_t minRows, const std::function <void (uint32_t, uint32_t)>& rows)
{
  const uint64_t threads = _ThreadsFor (height, minRows);

  _OnThreads (static_cast <uint32_t> (threads), [&](uint32_t t)
  {
    rows (static_cast <uint32_t> (height *  t      / threads),
          static_cast <uint32_t> (height * (t + 1) / threads));
  });
}

// The image data is written in strips of about a megabyte each (of this many rows), compressed on their own (that costs next to
//   nothing: DEFLATE only looks back 32 KB) into an IDAT chunk each. Their first rows do not use the row above. PNGs written
//     so are read a strip on each thread as well (_ReadStrips): changing this makes those written before slower to read.
static uint32_t
_StripRows (size_t stride)
{
  constexpr size_t STRIP_SIZE = 1024 * 1024;

  return static_cast <uint32_t> (std::max <size_t> (8, STRIP_SIZE / stride));
}

// The Adler-32 checksum of two pieces of data one after the other, by those of each (second: of this size)
static uint32_t
_CombineAdler32 (uint32_t first, uint32_t second, uint64_t size)
{
  constexpr uint64_t BASE = 65521;

  const uint64_t a1 = first  & 0xFFFF, b1 = first  >> 16,
                 a2 = second & 0xFFFF, b2 = second >> 16;

  const uint64_t a = (a1 + a2 + BASE - 1)                              % BASE,
                 b = (b1 + b2 + (size % BASE) * ((a1 + BASE - 1) % BASE)) % BASE;

  return static_cast <uint32_t> ((b << 16) | a);
}

// Whichever of a (left), b (above) and c (above left) is nearest to a + b - c. Of 16 bits each (bytes, zero extended)
static __m128i
_Paeth (__m128i a, __m128i b, __m128i c)
{
  const __m128i zero = _mm_setzero_si128 ( );

  const __m128i dA = _mm_sub_epi16 (b, c),
                dB = _mm_sub_epi16 (a, c),
                dC = _mm_add_epi16 (dA, dB);

  const __m128i pa = _mm_max_epi16 (dA, _mm_sub_epi16 (zero, dA)),
                pb = _mm_max_epi16 (dB, _mm_sub_epi16 (zero, dB)),
                pc = _mm_max_epi16 (dC, _mm_sub_epi16 (zero, dC));

  const __m128i smallest = _mm_min_epi16  (pc, _mm_min_epi16 (pa, pb)),
                isA      = _mm_cmpeq_epi16 (smallest, pa),
                isB      = _mm_cmpeq_epi16 (smallest, pb);

  const __m128i bc = _mm_or_si128 (_mm_and_si128 (isB, b), _mm_andnot_si128 (isB, c));

  return _mm_or_si128 (_mm_and_si128 (isA, a), _mm_andnot_si128 (isA, bc));
}

#pragma region Read

// A pixel (3, 4, 6 or 8 bytes) from or to memory, without touching what is next to it
template <size_t Bpp> static __m128i
_LoadPixel (const uint8_t* p)
{
  uint64_t v = 0;
  memcpy (&v, p, Bpp);
  return _mm_loadl_epi64 (reinterpret_cast <const __m128i*> (&v));
}

// The same, of any pixel but a row's last one: quicker, as it also reads (some of) the next one, which is of no matter
template <size_t Bpp> static __m128i
_LoadPixelFast (const uint8_t* p)
{
  if constexpr (Bpp <= 4)
  {
    int v;
    memcpy (&v, p, 4);
    return _mm_cvtsi32_si128 (v);
  }

  else
    return _mm_loadl_epi64 (reinterpret_cast <const __m128i*> (p));
}

template <size_t Bpp> static void
_StorePixel (uint8_t* p, __m128i pixel)
{
  if constexpr (Bpp == 8)
    _mm_storel_epi64 (reinterpret_cast <__m128i*> (p), pixel);

  else
  {
    const int v = _mm_cvtsi128_si32 (pixel);
    memcpy (p, &v, std::min <size_t> (Bpp, 4));

    if constexpr (Bpp == 6)
    {
      const uint16_t last = static_cast <uint16_t> (_mm_extract_epi16 (pixel, 2));
      memcpy (p + 4, &last, 2);
    }
  }
}

// Undoes the filter of some of a row's bytes (begin to end: whole pixels, those before begin done already), in place.
//   above: the row above it, its filter undone (zeros for the first row)
template <size_t Bpp> static void
_Unfilter (uint8_t filter, uint8_t* row, const uint8_t* above, size_t begin, size_t end)
{
  const __m128i zero = _mm_setzero_si128 ( );

  switch (filter)
  {
    case PNG_Sub:
    {
      __m128i left = (begin > 0) ? _LoadPixel <Bpp> (row + begin - Bpp) : zero;

      for (size_t i = begin; i < end; i += Bpp)
        _StorePixel <Bpp> (row + i, left = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), left));
    } break;

    case PNG_Up:
    {
      size_t i = begin;

      for (; i + 16 <= end; i += 16)
        _mm_storeu_si128 (reinterpret_cast <__m128i*> (row + i),
          _mm_add_epi8 (_mm_loadu_si128 (reinterpret_cast <const __m128i*> (row   + i)),
                        _mm_loadu_si128 (reinterpret_cast <const __m128i*> (above + i))));

      for (; i < end; i++)
        row [i] = static_cast <uint8_t> (row [i] + above [i]);
    } break;

    case PNG_Average:
    {
      __m128i left = (begin > 0) ? _LoadPixel <Bpp> (row + begin - Bpp) : zero;

      for (size_t i = begin; i < end; i += Bpp)
      {
        const __m128i up = _LoadPixel <Bpp> (above + i);

        // Rounded down (_mm_avg_epu8 rounds up)
        const __m128i avg = _mm_sub_epi8 (_mm_avg_epu8 (left, up), _mm_and_si128 (_mm_xor_si128 (left, up), _mm_set1_epi8 (1)));

        _StorePixel <Bpp> (row + i, left = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), avg));
      }
    } break;

    case PNG_Paeth:
    {
      __m128i a = zero, // Left, and above left, as 16 bits
              c = zero;

      if (begin > 0)
      {
        a = _mm_unpacklo_epi8 (_LoadPixel <Bpp> (row   + begin - Bpp), zero);
        c = _mm_unpacklo_epi8 (_LoadPixel <Bpp> (above + begin - Bpp), zero);
      }

      for (size_t i = begin; i < end; i += Bpp)
      {
        const __m128i b       = _mm_unpacklo_epi8 (_LoadPixel <Bpp> (above + i), zero),
                      nearest = _Paeth (a, b, c),
                      pixel   = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), _mm_packus_epi16 (nearest, nearest));

        _StorePixel <Bpp> (row + i, pixel);

        a = _mm_unpacklo_epi8 (pixel, zero);
        c = b;
      }
    } break;
  }
}

// Waits until the row above is done up to a byte, and tells how far the (last) row is: see _UnfilterAll
struct png_no_wait_s
{
  void wait (size_t) const { }
  void done (size_t) const { }
};

// How much of a row is done before the threads tell each other so (in pixels)
constexpr size_t PNG_STEP = 256;

// Undoes the Paeth filter of 4 rows at once, each a pixel behind the one above it. A pixel needs the one before it, so the
//   CPU can only ever work on one of a row at a time, and mostly waits for it: 4 rows keep it busy.
template <size_t Bpp, typename Sync> static void
_UnfilterPaeth4 (uint8_t* first, size_t stride, const uint8_t* above, size_t pixels, const Sync& sync)
{
  const __m128i zero = _mm_setzero_si128 ( ),
                low  = _mm_set1_epi16 (0xFF);

  uint8_t* const row0 = first;
  uint8_t* const row1 = first + stride;
  uint8_t* const row2 = first + stride * 2;
  uint8_t* const row3 = first + stride * 3;

  // Left and above left of each row, as 16 bits. The left one of a row is the pixel above the next row's.
  __m128i a0 = zero, a1 = zero, a2 = zero, a3 = zero,
          c0 = zero, c1 = zero, c2 = zero, c3 = zero;

  auto _Pixel = [&](uint8_t* p, __m128i raw, __m128i& a, __m128i b, __m128i& c)
  {
    const __m128i pixel = _mm_and_si128 (_mm_add_epi8 (_mm_unpacklo_epi8 (raw, zero), _Paeth (a, b, c)), low);

    _StorePixel <Bpp> (p, _mm_packus_epi16 (pixel, pixel));

    a = pixel;
    c = b;
  };

  // x: the pixel of the first row; those of the others may be before their start, or past their end, near the ends
  auto _Careful = [&](size_t x)
  {
    if (x >= 3 && x - 3 < pixels) _Pixel (row3 + (x - 3) * Bpp, _LoadPixel <Bpp> (row3 + (x - 3) * Bpp), a3, a2, c3);
    if (x >= 2 && x - 2 < pixels) _Pixel (row2 + (x - 2) * Bpp, _LoadPixel <Bpp> (row2 + (x - 2) * Bpp), a2, a1, c2);
    if (x >= 1 && x - 1 < pixels) _Pixel (row1 + (x - 1) * Bpp, _LoadPixel <Bpp> (row1 + (x - 1) * Bpp), a1, a0, c1);
    if (          x     < pixels) _Pixel (row0 +  x      * Bpp, _LoadPixel <Bpp> (row0 +  x      * Bpp), a0,
                                                   _mm_unpacklo_epi8 (_LoadPixel <Bpp> (above + x * Bpp), zero), c0);
  };

  const size_t steps = pixels + 3;

  for (size_t x = 0; x < steps; )
  {
    const size_t end = std::min (steps, x + PNG_STEP);

    sync.wait (std::min (pixels, end + 1) * Bpp); // (One more: _LoadPixelFast)

    for (; x < end && x < 3; x++)
      _Careful (x);

    for (; x < end && x + 1 < pixels; x++)
    {
      uint8_t* const p3 = row3 + (x - 3) * Bpp;
      uint8_t* const p2 = row2 + (x - 2) * Bpp;
      uint8_t* const p1 = row1 + (x - 1) * Bpp;
      uint8_t* const p0 = row0 +  x      * Bpp;

      _Pixel (p3, _LoadPixelFast <Bpp> (p3), a3, a2, c3);
      _Pixel (p2, _LoadPixelFast <Bpp> (p2), a2, a1, c2);
      _Pixel (p1, _LoadPixelFast <Bpp> (p1), a1, a0, c1);
      _Pixel (p0, _LoadPixelFast <Bpp> (p0), a0, _mm_unpacklo_epi8 (_LoadPixelFast <Bpp> (above + x * Bpp), zero), c0);
    }

    for (; x < end; x++)
      _Careful (x);

    sync.done ((x > 3) ? (x - 3) * Bpp : 0);
  }
}

// How many rows are undone at once from this one on (4 of the Paeth filter, or 1). filters: each row's, stride apart
static uint32_t
_RowsAtOnce (const uint8_t* filters, size_t stride, uint32_t rowsLeft)
{
  if (rowsLeft < 4)
    return 1;

  for (uint32_t i = 0; i < 4; i++)
    if (filters [i * stride] != PNG_Paeth)
      return 1;

  return 4;
}

// Undoes the filters of that many rows (first: their filter, then their bytes)
template <typename Sync> static void
_UnfilterRows (uint8_t* first, uint32_t rows, size_t stride, const uint8_t* above, size_t bpp, const Sync& sync)
{
  uint8_t*     row  = first + 1;
  const size_t size = stride - 1;

  if (rows == 4)
  {
    switch (bpp)
    {
      case 3:  _UnfilterPaeth4 <3> (row, stride, above, size / 3, sync); break;
      case 4:  _UnfilterPaeth4 <4> (row, stride, above, size / 4, sync); break;
      case 6:  _UnfilterPaeth4 <6> (row, stride, above, size / 6, sync); break;
      default: _UnfilterPaeth4 <8> (row, stride, above, size / 8, sync); break;
    }

    return;
  }

  for (size_t begin = 0; begin < size; )
  {
    const size_t end = std::min (size, begin + PNG_STEP * bpp);

    if (first [0] > PNG_Sub)
      sync.wait (end);

    switch (bpp)
    {
      case 3:  _Unfilter <3> (first [0], row, above, begin, end); break;
      case 4:  _Unfilter <4> (first [0], row, above, begin, end); break;
      case 6:  _Unfilter <6> (first [0], row, above, begin, end); break;
      default: _Unfilter <8> (first [0], row, above, begin, end); break;
    }

    sync.done (begin = end);
  }
}

// Undoes the filters of all rows (data: each one's filter, then its bytes), and hands them over (row), on several threads:
//   each takes the next few rows, and follows the one doing those above, a bit behind it.
static void
_UnfilterAll (uint8_t* data, uint32_t height, size_t stride, size_t bpp, const std::function <void (uint32_t, const uint8_t*)>& row)
{
  struct group_s { uint32_t first = 0, rows = 0; };

  struct alignas (64) progress_s { std::atomic <size_t> bytes = 0; }; // Of a group's last row

  std::vector <group_s> groups;
  groups.reserve (height);

  for (uint32_t y = 0; y < height; y += groups.back ( ).rows)
    groups.push_back ({ y, _RowsAtOnce (data + y * stride, stride, height - y) });

  std::vector <progress_s>   progress (groups.size ( ));
  const std::vector <uint8_t> zeros   (stride);
  std::atomic <size_t>       next = 0;

  struct sync_s
  {
    const std::atomic <size_t>* above;
    std::atomic <size_t>*       own;

    void wait (size_t bytes) const
    {
      if (above == nullptr)
        return;

      // (Its thread may have been interrupted: not to spin for long then)
      for (uint32_t spins = 0; above->load (std::memory_order_acquire) < bytes; spins++)
      {
        if (spins < 1024) _mm_pause ( );
        else              std::this_thread::yield ( );
      }
    }

    void done (size_t bytes) const { own->store (bytes, std::memory_order_release); }
  };

  // No more threads than can follow each other along a row
  const size_t   steps   = (stride - 1) / bpp / PNG_STEP;
  const uint32_t threads = static_cast <uint32_t> (std::clamp <size_t> (steps, 1, _ThreadsFor (height, 64)));

  _OnThreads (threads, [&](uint32_t)
  {
    // (Taken in order: the rows above are always being done, or done)
    for (size_t g; (g = next++) < groups.size ( ); )
    {
      const group_s& group = groups [g];
      uint8_t*       first = data + group.first * stride;

      _UnfilterRows (first, group.rows, stride, (group.first > 0) ? first - stride + 1 : zeros.data ( ), bpp,
                     sync_s { (g > 0) ? &progress [g - 1].bytes : nullptr, &progress [g].bytes });

      for (uint32_t i = 0; i < group.rows; i++)
        row (group.first + i, first + i * stride + 1);
    }
  });
}

using png_idat_s = std::vector <std::pair <const uint8_t*, size_t>>;

// Reads a PNG written by SKIV (_Write), a strip on each thread. False if it is not one, or anything is wrong with it (some
//   rows may have been handed over then).
//     What wrote it is not known, only that it has as many IDAT chunks as SKIV would have made. Another program's fail here
//       at once: a chunk that does not start on its own, or is not exactly of its strip's size, does not decompress. The
//         checksum is that of the whole image, as always.
static bool
_ReadStrips (const png_idat_s& idat, uint32_t height, size_t stride, size_t bpp, const std::function <void (uint32_t, const uint8_t*)>& row)
{
  const uint32_t stripRows = _StripRows (stride),
                 strips    = (height - 1) / stripRows + 1;

  if (strips < 2 || idat.size ( ) != strips)
    return false;

  // The zlib header (of the first one), and what a strip ends with (an empty stored block; the last one: the checksum)
  const uint8_t* header = idat [0].first;

  if (idat [0].second < 2 || (header [0] & 0x0F) != 8 || ((header [0] << 8) | header [1]) % 31 != 0 || (header [1] & 0x20) != 0)
    return false;

  static constexpr uint8_t flushed [4] = { 0x00, 0x00, 0xFF, 0xFF };

  for (uint32_t s = 0; s < strips; s++)
    if (idat [s].second < 6 || (s < strips - 1 && memcmp (idat [s].first + idat [s].second - 4, flushed, 4) != 0))
      return false;

  std::vector <uint32_t> adlers (strips);
  std::atomic <uint32_t> next   = 0;
  std::atomic <bool>     failed = false;

  auto _StripSize = [&](uint32_t s) -> size_t { return std::min (height - s * stripRows, stripRows) * stride; };

  _OnThreads (std::clamp (std::thread::hardware_concurrency ( ), 1u, strips), [&](uint32_t)
  {
    try
    {
      std::unique_ptr <libdeflate_decompressor, decltype (&libdeflate_free_decompressor)>
        decompressor (libdeflate_alloc_decompressor ( ), &libdeflate_free_decompressor);

      if (decompressor == nullptr)
      {
        failed = true;
        return;
      }

      std::vector <uint8_t>       compressed,
                                  data  (stripRows * stride);
      const std::vector <uint8_t> zeros (stride);

      for (uint32_t s; ! failed && (s = next++) < strips; )
      {
        const uint8_t* begin = idat [s].first + ((s == 0) ? 2 : 0);
        const uint8_t* end   = idat [s].first + idat [s].second;
        const bool     last  = (s == strips - 1);
        const size_t   size  = _StripSize (s);

        if (last)
          end -= 4;

        compressed.assign (begin, end);

        // The strips before the last do not end the stream: ended here, with an empty block
        if (! last)
          compressed.insert (compressed.end ( ), { 0x03, 0x00 });

        // (It must be of exactly this size)
        if (libdeflate_deflate_decompress (decompressor.get ( ), compressed.data ( ), compressed.size ( ),
                                           data.data ( ), size, nullptr) != LIBDEFLATE_SUCCESS)
        {
          failed = true;
          return;
        }

        adlers [s] = libdeflate_adler32 (1, data.data ( ), size);

        const uint32_t rows = static_cast <uint32_t> (size / stride);

        for (uint32_t y = 0; y < rows; y++)
          if (data [y * stride] > ((y == 0) ? PNG_Sub : PNG_Paeth))
          {
            failed = true;
            return;
          }

        for (uint32_t y = 0, count; y < rows; y += count)
        {
          uint8_t* first = &data [y * stride];

          count = _RowsAtOnce (first, stride, rows - y);

          _UnfilterRows (first, count, stride, (y > 0) ? first - stride + 1 : zeros.data ( ), bpp, png_no_wait_s ( ));

          for (uint32_t i = 0; i < count; i++)
            row (s * stripRows + y + i, first + i * stride + 1);
        }
      }
    }

    catch (const std::bad_alloc&)
    {
      failed = true;
    }
  });

  if (failed)
    return false;

  uint32_t adler = 1;

  for (uint32_t s = 0; s < strips; s++)
    adler = _CombineAdler32 (adler, adlers [s], _StripSize (s));

  return (adler == _ReadBE32 (idat.back ( ).first + idat.back ( ).second - 4));
}

bool
SKIV_PNG_Read (const uint8_t* file, size_t size,
               const std::function <bool (uint32_t, uint32_t, uint32_t, uint32_t)>& begin,
               const std::function <void (uint32_t, const uint8_t*)>&               row)
{
  // The signature, then IHDR
  if (file == nullptr || size < 8 + 25 || memcmp (file, PNG_SIGNATURE, 8) != 0 ||
      _ReadBE32 (file + 8) != 13       || memcmp (file + 12, "IHDR",   4) != 0)
    return false;

  const uint32_t width    = _ReadBE32 (file + 16),
                 height   = _ReadBE32 (file + 20),
                 bits     = file [24],
                 channels = (file [25] == 2) ? 3 :
                            (file [25] == 6) ? 4 : 0;

  // 8 or 16 bpc RGB or RGBA; the only compression and filter methods there are, not interlaced
  if ((bits != 8 && bits != 16) || channels == 0 || file [26] != 0 || file [27] != 0 || file [28] != 0 ||
      width == 0 || height == 0 || width > 0x7FFFFFFF || height > 0x7FFFFFFF)
    return false;

  // The image data: that of all the IDAT chunks
  png_idat_s idat;
  uint64_t   idatSize = 0;
  bool       ended    = false;

  for (size_t pos = 8 + 25; size - pos >= 12; )
  {
    const uint32_t length = _ReadBE32 (file + pos);
    const uint8_t* name   = file + pos + 4;

    if (length > size - pos - 12)
      return false;

    if (memcmp (name, "IEND", 4) == 0)
    {
      ended = true;
      break;
    }

    // A color that is transparent
    if (memcmp (name, "tRNS", 4) == 0)
      return false;

    if (memcmp (name, "IDAT", 4) == 0 && length > 0)
    {
      idat.emplace_back (name + 4, length);
      idatSize += length;
    }

    pos += static_cast <size_t> (length) + 12;
  }

  if (! ended || idat.empty ( ))
    return false;

  const size_t   bpp      = channels * bits / 8;
  const uint64_t rowSize  = static_cast <uint64_t> (width) * bpp,
                 dataSize = (rowSize + 1) * height; // Each row has its filter before it

  // DEFLATE makes data at most 1032 times smaller: do not allocate for sizes the data cannot be of
  if (dataSize / 1032 > idatSize || dataSize > PTRDIFF_MAX / 2)
    return false;

  const size_t stride = static_cast <size_t> (rowSize) + 1;

  if (! begin (width, height, channels, bits))
    return false;

  if (_ReadStrips (idat, height, stride, bpp, row))
    return true;

  std::unique_ptr <uint8_t []> joined,
                               data (new (std::nothrow) uint8_t [static_cast <size_t> (dataSize)]);

  if (data == nullptr)
    return false;

  const uint8_t* compressed = idat [0].first;

  if (idat.size ( ) > 1)
  {
    joined.reset (new (std::nothrow) uint8_t [static_cast <size_t> (idatSize)]);

    if (joined == nullptr)
      return false;

    size_t at = 0;

    for (const auto& part : idat)
    {
      memcpy (joined.get ( ) + at, part.first, part.second);
      at += part.second;
    }

    compressed = joined.get ( );
  }

  {
    std::unique_ptr <libdeflate_decompressor, decltype (&libdeflate_free_decompressor)>
      decompressor (libdeflate_alloc_decompressor ( ), &libdeflate_free_decompressor);

    // It must be of exactly this size (and its checksum right)
    if (decompressor == nullptr ||
        libdeflate_zlib_decompress (decompressor.get ( ), compressed, static_cast <size_t> (idatSize),
                                    data.get ( ), static_cast <size_t> (dataSize), nullptr) != LIBDEFLATE_SUCCESS)
      return false;
  }

  joined.reset ( );

  for (uint32_t y = 0; y < height; y++)
    if (data [y * stride] > PNG_Paeth)
      return false;

  _UnfilterAll (data.get ( ), height, stride, bpp, row);

  return true;
}

#pragma endregion

#pragma region Write

// libdeflate's compression level (1 to 12). Photos are hardly smaller with a higher one, but flat images (of the desktop, or
//   text) are: with 4, they are 1.5 to 2 times as large as libpng's (its level 6), with 7 about the same. Above it, saving
//     takes a lot longer.
#ifndef SKIV_PNG_LEVEL
#define SKIV_PNG_LEVEL 7
#endif

// Applies a filter to a row, into out. Returns how large what is left is (the sum of its bytes, as signed ones): the filter
//   leaving the least usually compresses best (as libpng picks them).
template <size_t Bpp> static uint64_t
_Filter (uint8_t filter, const uint8_t* row, const uint8_t* above, uint8_t* out, size_t size)
{
  const __m128i zero = _mm_setzero_si128 ( );
  __m128i       sums = zero;
  uint64_t      sum  = 0;

  auto _Predict = [filter, zero](__m128i a, __m128i b, __m128i c) -> __m128i
  {
    switch (filter)
    {
      case PNG_Sub:     return a;
      case PNG_Up:      return b;
      case PNG_Average: return _mm_sub_epi8 (_mm_avg_epu8 (a, b), _mm_and_si128 (_mm_xor_si128 (a, b), _mm_set1_epi8 (1)));
      case PNG_Paeth:   return
        _mm_packus_epi16 (_Paeth (_mm_unpacklo_epi8 (a, zero), _mm_unpacklo_epi8 (b, zero), _mm_unpacklo_epi8 (c, zero)),
                          _Paeth (_mm_unpackhi_epi8 (a, zero), _mm_unpackhi_epi8 (b, zero), _mm_unpackhi_epi8 (c, zero)));
      default:          return zero;
    }
  };

  auto _Load = [](const uint8_t* p) -> __m128i { return _mm_loadu_si128 (reinterpret_cast <const __m128i*> (p)); };

  // 16 bytes (size of them kept), whose pixels to the left are at left and aboveLeft
  auto _Block = [&](__m128i x, __m128i a, __m128i b, __m128i c) -> __m128i
  {
    const __m128i d = _mm_sub_epi8 (x, _Predict (a, b, c));
    sums = _mm_add_epi64 (sums, _mm_sad_epu8 (_mm_min_epu8 (d, _mm_sub_epi8 (zero, d)), zero));
    return d;
  };

  // The first pixel has none to its left, and the last few bytes do not fill a block: both padded with zeros
  auto _Partial = [&](size_t at, size_t bytes)
  {
    uint8_t x [16] = { }, a [16] = { }, b [16] = { }, c [16] = { }, d [16];

    memcpy (x, row   + at, bytes);
    memcpy (b, above + at, bytes);

    if (at >= Bpp)
    {
      memcpy (a, row   + at - Bpp, bytes);
      memcpy (c, above + at - Bpp, bytes);
    }

    _mm_storeu_si128 (reinterpret_cast <__m128i*> (d), _Block (_Load (x), _Load (a), _Load (b), _Load (c)));
    memcpy (out + at, d, bytes);
  };

  _Partial (0, Bpp);

  size_t i = Bpp;

  for (; i + 16 <= size; i += 16)
    _mm_storeu_si128 (reinterpret_cast <__m128i*> (out + i),
      _Block (_Load (row + i), _Load (row + i - Bpp), _Load (above + i), _Load (above + i - Bpp)));

  if (i < size)
    _Partial (i, size - i);

  alignas (16) uint64_t both [2];
  _mm_store_si128 (reinterpret_cast <__m128i*> (both), sums);
  sum = both [0] + both [1];

  return sum;
}

void
SKIV_PNG_AppendChunk (std::vector <uint8_t>& out, const char name [5], const void* data, size_t size)
{
  const size_t at = out.size ( );

  out.resize (at + 12 + size);

  _WriteBE32 (&out [at],     static_cast <uint32_t> (size));
  memcpy     (&out [at + 4], name, 4);

  if (size > 0)
    memcpy   (&out [at + 8], data, size);

  _WriteBE32 (&out [at + 8 + size], libdeflate_crc32 (0, &out [at + 4], size + 4));
}

// Makes the samples of some of the rows (first, last), as they are in a PNG (big-endian), without gaps, into samples. scratch: the
//   thread's, for whatever it needs. Returns false if it could not.
using png_samples_fn = std::function <bool (uint32_t first, uint32_t last, std::vector <uint16_t>& scratch, uint8_t* samples)>;

static bool
_Write (uint32_t width, uint32_t height, uint32_t channels, uint32_t bits, const std::vector <uint8_t>& chunks,
        const png_samples_fn& makeSamples, std::vector <std::vector <uint8_t>>& parts)
{
  if (width == 0 || height == 0 || width > 0xFFFFFF || height > 0x7FFFFFFF || (channels != 3 && channels != 4))
    return false;

  const size_t bpp     = channels * bits / 8,
               rowSize = width    * bpp,
               stride  = rowSize  + 1;

  const uint32_t stripRows = _StripRows (stride),
                 strips    = (height - 1) / stripRows + 1;

  struct strip_s { std::vector <uint8_t> chunk; uint32_t adler = 1; uint64_t size = 0; };

  std::vector <strip_s>  done (strips);
  std::atomic <uint32_t> next   = 0;
  std::atomic <bool>     failed = false;

  _OnThreads (std::clamp (std::thread::hardware_concurrency ( ), 1u, strips), [&](uint32_t)
  {
    try
    {
      std::unique_ptr <libdeflate_compressor, decltype (&libdeflate_free_compressor)>
        compressor (libdeflate_alloc_compressor (SKIV_PNG_LEVEL), &libdeflate_free_compressor);

      if (compressor == nullptr)
      {
        failed = true;
        return;
      }

      std::vector <uint16_t> scratch;
      std::vector <uint8_t>  samples (stripRows * rowSize),
                             filtered,
                             trial (rowSize),
                             best  (rowSize);

      const std::vector <uint8_t> zeros (rowSize);

      for (uint32_t s; ! failed && (s = next++) < strips; )
      {
        const uint32_t first = s * stripRows,
                       last  = std::min (height, first + stripRows);

        if (! makeSamples (first, last, scratch, samples.data ( )))
        {
          failed = true;
          return;
        }

        filtered.resize ((last - first) * stride);

        for (uint32_t y = first; y < last; y++)
        {
          const uint8_t* row   = &samples [(y - first) * rowSize];
          const uint8_t* above = (y > first) ? row - rowSize : zeros.data ( );

          uint64_t least  = UINT64_MAX;
          uint8_t  filter = PNG_None;

          for (uint8_t f = PNG_None; f <= ((y == first) ? PNG_Sub : PNG_Paeth); f++)
          {
            const uint64_t sum =
              (bpp == 3) ? _Filter <3> (f, row, above, trial.data ( ), rowSize) :
              (bpp == 4) ? _Filter <4> (f, row, above, trial.data ( ), rowSize) :
              (bpp == 6) ? _Filter <6> (f, row, above, trial.data ( ), rowSize)
                         : _Filter <8> (f, row, above, trial.data ( ), rowSize);

            if (sum < least)
            {
              least  = sum;
              filter = f;
              std::swap (trial, best);
            }
          }

          uint8_t* to = &filtered [(y - first) * stride];

          to [0] = filter;
          memcpy (to + 1, best.data ( ), rowSize);
        }

        strip_s& strip = done [s];

        strip.size  = filtered.size ( );
        strip.adler = libdeflate_adler32 (1, filtered.data ( ), filtered.size ( ));

        // The chunk's length and name, the zlib header (the first one only), the data (ended by the last one, which has
        //   the checksum of all of it as well, added below), and the CRC
        const bool   isLast = (s == strips - 1);
        const size_t header = 8 + ((s == 0) ? 2 : 0),
                     bound  = libdeflate_deflate_compress_bound (compressor.get ( ), filtered.size ( )) + 6;

        strip.chunk.resize (header + bound + 8);

        const size_t compressed = (isLast) ?
          libdeflate_deflate_compress          (compressor.get ( ), filtered.data ( ), filtered.size ( ), &strip.chunk [header], bound) :
          libdeflate_deflate_compress_nonfinal (compressor.get ( ), filtered.data ( ), filtered.size ( ), &strip.chunk [header], bound);

        if (compressed == 0)
        {
          failed = true;
          return;
        }

        if (s == 0)
        {
          strip.chunk [8] = 0x78; // DEFLATE, looking back 32 KB
          strip.chunk [9] = 0x5E; // (and a check of these two)
        }

        strip.chunk.resize (header + compressed + ((isLast) ? 4 : 0));

        _WriteBE32 (&strip.chunk [0], static_cast <uint32_t> (strip.chunk.size ( ) - 8));
        memcpy     (&strip.chunk [4], "IDAT", 4);

        if (! isLast)
        {
          const uint32_t crc = libdeflate_crc32 (0, &strip.chunk [4], strip.chunk.size ( ) - 4);
          strip.chunk.resize (strip.chunk.size ( ) + 4);
          _WriteBE32 (&strip.chunk [strip.chunk.size ( ) - 4], crc);
        }
      }
    }

    catch (const std::bad_alloc&)
    {
      failed = true;
    }
  });

  if (failed)
    return false;

  uint32_t adler = 1;

  for (const strip_s& strip : done)
    adler = _CombineAdler32 (adler, strip.adler, strip.size);

  std::vector <uint8_t>& end = done.back ( ).chunk;

  _WriteBE32 (&end [end.size ( ) - 4], adler);

  const uint32_t crc = libdeflate_crc32 (0, &end [4], end.size ( ) - 4);
  end.resize (end.size ( ) + 4);
  _WriteBE32 (&end [end.size ( ) - 4], crc);

  SKIV_PNG_AppendChunk (end, "IEND", nullptr, 0);

  // RGB(A), not interlaced
  uint8_t ihdr [13] = { 0,0,0,0, 0,0,0,0, static_cast <uint8_t> (bits), static_cast <uint8_t> ((channels == 4) ? 6 : 2), 0, 0, 0 };
  _WriteBE32 (ihdr,     width);
  _WriteBE32 (ihdr + 4, height);

  std::vector <uint8_t> begin (PNG_SIGNATURE, PNG_SIGNATURE + 8);
  SKIV_PNG_AppendChunk (begin, "IHDR", ihdr, sizeof (ihdr));
  begin.insert (begin.end ( ), chunks.begin ( ), chunks.end ( ));

  parts.clear ( );
  parts.push_back (std::move (begin));

  for (strip_s& strip : done)
    parts.push_back (std::move (strip.chunk));

  return true;
}

bool
SKIV_PNG16_Write (uint32_t width, uint32_t height, uint32_t channels, const std::vector <uint8_t>& chunks,
                  const std::function <bool (uint32_t, uint32_t, std::vector <uint16_t>&)>& pixels,
                  std::vector <std::vector <uint8_t>>& parts)
{
  return _Write (width, height, channels, 16, chunks,
    [&](uint32_t first, uint32_t last, std::vector <uint16_t>& rgba, uint8_t* out) -> bool
    {
      const size_t count = static_cast <size_t> (last - first) * width;

      if (! pixels (first, last, rgba) || rgba.size ( ) < count * 4)
        return false;

      // Big-endian, without the alpha channel if there is none
      const uint16_t* in = rgba.data ( );

      for (size_t x = 0; x < count; x++, in += 4)
        for (uint32_t i = 0; i < channels; i++, out += 2)
        {
          const uint16_t v = _byteswap_ushort (in [i]);
          memcpy (out, &v, 2);
        }

      return true;
    }, parts);
}

bool
SKIV_PNG8_Write (uint32_t width, uint32_t height, uint32_t channels, const std::vector <uint8_t>& chunks,
                 const std::function <void (uint32_t, uint8_t*)>& row,
                 std::vector <std::vector <uint8_t>>& parts)
{
  return _Write (width, height, channels, 8, chunks,
    [&](uint32_t first, uint32_t last, std::vector <uint16_t>&, uint8_t* out) -> bool
    {
      for (uint32_t y = first; y < last; y++, out += static_cast <size_t> (width) * channels)
        row (y, out);

      return true;
    }, parts);
}

#pragma endregion
