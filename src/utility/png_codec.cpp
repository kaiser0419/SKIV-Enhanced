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
  const int priority = GetThreadPriority (GetCurrentThread ( ));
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

#pragma region Read

// A pixel (6 or 8 bytes) from or to memory, without touching what is next to it
template <size_t Bpp> static __m128i
_LoadPixel (const uint8_t* p)
{
  uint64_t v = 0;
  memcpy (&v, p, Bpp);
  return _mm_loadl_epi64 (reinterpret_cast <const __m128i*> (&v));
}

template <size_t Bpp> static void
_StorePixel (uint8_t* p, __m128i pixel)
{
  uint64_t v;
  _mm_storel_epi64 (reinterpret_cast <__m128i*> (&v), pixel);
  memcpy (p, &v, Bpp);
}

// Undoes a row's filter, in place. above: the row above it, its filter undone (zeros for the first row)
template <size_t Bpp> static void
_Unfilter (uint8_t filter, uint8_t* row, const uint8_t* above, size_t size)
{
  const __m128i zero = _mm_setzero_si128 ( );

  switch (filter)
  {
    case PNG_Sub:
    {
      __m128i left = zero;

      for (size_t i = 0; i < size; i += Bpp)
        _StorePixel <Bpp> (row + i, left = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), left));
    } break;

    case PNG_Up:
    {
      size_t i = 0;

      for (; i + 16 <= size; i += 16)
        _mm_storeu_si128 (reinterpret_cast <__m128i*> (row + i),
          _mm_add_epi8 (_mm_loadu_si128 (reinterpret_cast <const __m128i*> (row   + i)),
                        _mm_loadu_si128 (reinterpret_cast <const __m128i*> (above + i))));

      for (; i < size; i++)
        row [i] = static_cast <uint8_t> (row [i] + above [i]);
    } break;

    case PNG_Average:
    {
      __m128i left = zero;

      for (size_t i = 0; i < size; i += Bpp)
      {
        const __m128i up = _LoadPixel <Bpp> (above + i);

        // Rounded down (_mm_avg_epu8 rounds up)
        const __m128i avg = _mm_sub_epi8 (_mm_avg_epu8 (left, up), _mm_and_si128 (_mm_xor_si128 (left, up), _mm_set1_epi8 (1)));

        _StorePixel <Bpp> (row + i, left = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), avg));
      }
    } break;

    case PNG_Paeth:
    {
      __m128i a = zero, // Left, above, and above left, as 16 bits
              c = zero;

      for (size_t i = 0; i < size; i += Bpp)
      {
        const __m128i b  = _mm_unpacklo_epi8 (_LoadPixel <Bpp> (above + i), zero);

        const __m128i dA = _mm_sub_epi16 (b, c),
                      dB = _mm_sub_epi16 (a, c),
                      dC = _mm_add_epi16 (dA, dB);

        const __m128i pa = _mm_max_epi16 (dA, _mm_sub_epi16 (zero, dA)),
                      pb = _mm_max_epi16 (dB, _mm_sub_epi16 (zero, dB)),
                      pc = _mm_max_epi16 (dC, _mm_sub_epi16 (zero, dC));

        const __m128i smallest = _mm_min_epi16  (pc, _mm_min_epi16 (pa, pb)),
                      isA      = _mm_cmpeq_epi16 (smallest, pa),
                      isB      = _mm_cmpeq_epi16 (smallest, pb);

        const __m128i bc      = _mm_or_si128 (_mm_and_si128 (isB, b), _mm_andnot_si128 (isB, c)),
                      nearest = _mm_or_si128 (_mm_and_si128 (isA, a), _mm_andnot_si128 (isA, bc));

        const __m128i pixel = _mm_add_epi8 (_LoadPixel <Bpp> (row + i), _mm_packus_epi16 (nearest, nearest));

        _StorePixel <Bpp> (row + i, pixel);

        a = _mm_unpacklo_epi8 (pixel, zero);
        c = b;
      }
    } break;
  }
}

bool
SKIV_PNG16_Read (const uint8_t* file, size_t size,
                 const std::function <bool (uint32_t, uint32_t, uint32_t)>& begin,
                 const std::function <void (uint32_t, const uint8_t*)>&     row)
{
  // The signature, then IHDR
  if (file == nullptr || size < 8 + 25 || memcmp (file, PNG_SIGNATURE, 8) != 0 ||
      _ReadBE32 (file + 8) != 13       || memcmp (file + 12, "IHDR",   4) != 0)
    return false;

  const uint32_t width    = _ReadBE32 (file + 16),
                 height   = _ReadBE32 (file + 20),
                 channels = (file [25] == 2) ? 3 :
                            (file [25] == 6) ? 4 : 0;

  // 16 bpc RGB or RGBA; the only compression and filter methods there are, not interlaced
  if (file [24] != 16 || channels == 0 || file [26] != 0 || file [27] != 0 || file [28] != 0 ||
      width == 0 || height == 0 || width > 0x7FFFFFFF || height > 0x7FFFFFFF)
    return false;

  // The image data: that of all the IDAT chunks
  std::vector <std::pair <const uint8_t*, size_t>> idat;
  uint64_t                                         idatSize = 0;
  bool                                             ended    = false;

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

  const size_t   bpp      = channels * 2;
  const uint64_t rowSize  = static_cast <uint64_t> (width) * bpp,
                 dataSize = (rowSize + 1) * height; // Each row has its filter before it

  // DEFLATE makes data at most 1032 times smaller: do not allocate for sizes the data cannot be of
  if (dataSize / 1032 > idatSize || dataSize > PTRDIFF_MAX / 2)
    return false;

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

  const size_t stride = static_cast <size_t> (rowSize) + 1;

  auto _Filter = [&](uint32_t y) -> uint8_t { return data [y * stride]; };

  for (uint32_t y = 0; y < height; y++)
    if (_Filter (y) > PNG_Paeth)
      return false;

  if (! begin (width, height, channels))
    return false;

  const std::vector <uint8_t> zeros (static_cast <size_t> (rowSize));

  auto _UnfilterRow = [&](uint32_t y)
  {
    uint8_t*       pixels = data.get ( ) + y * stride + 1;
    const uint8_t* above  = (y > 0) ? pixels - stride : zeros.data ( );

    (bpp == 6) ? _Unfilter <6> (_Filter (y), pixels, above, static_cast <size_t> (rowSize))
               : _Unfilter <8> (_Filter (y), pixels, above, static_cast <size_t> (rowSize));
  };

  // A row whose filter does not use the row above it can be started from: if there are enough of those, each thread
  //   undoes the filters of its own rows. Otherwise they are undone on this one first.
  const uint32_t         threads = _ThreadsFor (height, 64);
  std::vector <uint32_t> starts (threads + 1, height);
  uint32_t               longest = 0;

  starts [0] = 0;

  for (uint32_t t = 1; t < threads; t++)
  {
    uint32_t y = std::max (starts [t - 1], static_cast <uint32_t> (static_cast <uint64_t> (height) * t / threads));

    while (y < height && _Filter (y) > PNG_Sub)
      y++;

    starts [t] = y;
  }

  for (uint32_t t = 0; t < threads; t++)
    longest = std::max (longest, starts [t + 1] - starts [t]);

  if (longest <= height / threads * 2 + 1)
  {
    _OnThreads (threads, [&](uint32_t t)
    {
      for (uint32_t y = starts [t]; y < starts [t + 1]; y++)
      {
        _UnfilterRow (y);
        row          (y, data.get ( ) + y * stride + 1);
      }
    });
  }

  else
  {
    for (uint32_t y = 0; y < height; y++)
      _UnfilterRow (y);

    SKIV_ForRows (height, 64, [&](uint32_t first, uint32_t last)
    {
      for (uint32_t y = first; y < last; y++)
        row (y, data.get ( ) + y * stride + 1);
    });
  }

  return true;
}

#pragma endregion

#pragma region Write

// libdeflate's compression level (1 to 12): higher ones take a lot longer, for files hardly smaller
#ifndef SKIV_PNG16_LEVEL
#define SKIV_PNG16_LEVEL 4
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
      case PNG_Paeth:
      {
        auto _Half = [zero](__m128i a16, __m128i b16, __m128i c16) -> __m128i
        {
          const __m128i dA = _mm_sub_epi16 (b16, c16),
                        dB = _mm_sub_epi16 (a16, c16),
                        dC = _mm_add_epi16 (dA, dB);
          const __m128i pa = _mm_max_epi16 (dA, _mm_sub_epi16 (zero, dA)),
                        pb = _mm_max_epi16 (dB, _mm_sub_epi16 (zero, dB)),
                        pc = _mm_max_epi16 (dC, _mm_sub_epi16 (zero, dC));
          const __m128i smallest = _mm_min_epi16  (pc, _mm_min_epi16 (pa, pb)),
                        isA      = _mm_cmpeq_epi16 (smallest, pa),
                        isB      = _mm_cmpeq_epi16 (smallest, pb),
                        bc       = _mm_or_si128 (_mm_and_si128 (isB, b16), _mm_andnot_si128 (isB, c16));
          return _mm_or_si128 (_mm_and_si128 (isA, a16), _mm_andnot_si128 (isA, bc));
        };

        return _mm_packus_epi16 (_Half (_mm_unpacklo_epi8 (a, zero), _mm_unpacklo_epi8 (b, zero), _mm_unpacklo_epi8 (c, zero)),
                                 _Half (_mm_unpackhi_epi8 (a, zero), _mm_unpackhi_epi8 (b, zero), _mm_unpackhi_epi8 (c, zero)));
      }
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

bool
SKIV_PNG16_Write (uint32_t width, uint32_t height, uint32_t channels, const std::vector <uint8_t>& chunks,
                  const std::function <bool (uint32_t, uint32_t, std::vector <uint16_t>&)>& pixels,
                  std::vector <std::vector <uint8_t>>& parts)
{
  if (width == 0 || height == 0 || width > 0xFFFFFF || height > 0x7FFFFFFF || (channels != 3 && channels != 4))
    return false;

  const size_t bpp     = channels * 2,
               rowSize = width    * bpp,
               stride  = rowSize  + 1;

  // Strips of about a megabyte each, compressed on their own (that costs next to nothing: DEFLATE only looks back 32 KB) into
  //   an IDAT chunk each. Their first rows do not use the row above: reading the PNG can then start from any of them as well.
  constexpr uint32_t STRIP_SIZE = 1024 * 1024;

  const uint32_t stripRows = static_cast <uint32_t> (std::max <size_t> (8, STRIP_SIZE / stride)),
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
        compressor (libdeflate_alloc_compressor (SKIV_PNG16_LEVEL), &libdeflate_free_compressor);

      if (compressor == nullptr)
      {
        failed = true;
        return;
      }

      std::vector <uint16_t> rgba;
      std::vector <uint8_t>  filtered,
                             row   (rowSize),
                             above (rowSize),
                             trial (rowSize),
                             best  (rowSize);

      for (uint32_t s; ! failed && (s = next++) < strips; )
      {
        const uint32_t first = s * stripRows,
                       last  = std::min (height, first + stripRows);

        if (! pixels (first, last, rgba) || rgba.size ( ) < static_cast <size_t> (last - first) * width * 4)
        {
          failed = true;
          return;
        }

        filtered.resize ((last - first) * stride);

        for (uint32_t y = first; y < last; y++)
        {
          // Big-endian, without the alpha channel if there is none
          const uint16_t* in  = &rgba [static_cast <size_t> (y - first) * width * 4];
          uint8_t*        out = row.data ( );

          for (uint32_t x = 0; x < width; x++, in += 4)
            for (uint32_t i = 0; i < channels; i++, out += 2)
            {
              const uint16_t v = _byteswap_ushort (in [i]);
              memcpy (out, &v, 2);
            }

          uint64_t least  = UINT64_MAX;
          uint8_t  filter = PNG_None;

          for (uint8_t f = PNG_None; f <= ((y == first) ? PNG_Sub : PNG_Paeth); f++)
          {
            const uint64_t sum =
              (bpp == 6) ? _Filter <6> (f, row.data ( ), above.data ( ), trial.data ( ), rowSize)
                         : _Filter <8> (f, row.data ( ), above.data ( ), trial.data ( ), rowSize);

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

          std::swap (row, above);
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

  // 16 bpc RGB(A), not interlaced
  uint8_t ihdr [13] = { 0,0,0,0, 0,0,0,0, 16, static_cast <uint8_t> ((channels == 4) ? 6 : 2), 0, 0, 0 };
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

#pragma endregion
