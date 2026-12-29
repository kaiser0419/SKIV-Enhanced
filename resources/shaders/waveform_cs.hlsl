// The waveform of an HDR image (see tabs/waveform.cpp): how many pixels of each part of its width there are of each
//   brightness. WAVEFORM_DRAW (waveform_draw_cs.hlsl): the picture made of those counts.
//
// Its looks are after those of the waveform in Lilium's HDR analysis shader (the code is not):
//   https://github.com/EndlesslyFlowering/ReShade_HDR_shaders

cbuffer constants : register (b0)
{
  uint2 image_size;
  uint2 plot_size;  // Columns (as many as the image has at most), and rows
  float pq_top;     // The brightness at the top, PQ encoded
  uint  heatmap;    // Colored by brightness (otherwise white)
  uint  outline;    // How thick the outline is, in rows
  uint  unused;
};

// Three rows more than the plot has:
//   plot_size.y:     the brightest and darkest pixels (as bits), and the highest count (as SharedCount has it)
//   plot_size.y + 1: the brightest pixel of each column: how many rows up it is (from 1, 0: none)
//   plot_size.y + 2: the darkest one: how many rows down it is (likewise)
#ifndef WAVEFORM_DRAW
RWTexture2D <uint> counts : register (u0);
#else
Texture2D   <uint> counts : register (t0);
#endif

// A count, for the columns of the plot to be alike: they may be of one more or less of the image's columns
uint SharedCount (uint count, uint column)
{
  const uint first = ( column      * image_size.x + plot_size.x - 1) / plot_size.x,
             next  = ((column + 1) * image_size.x + plot_size.x - 1) / plot_size.x;

  return count * 256 / max (next - first, 1);
}

#ifndef WAVEFORM_DRAW

Texture2D <float4> image : register (t0); // scRGB (1.0 = 80 nits)

static const uint BITS_MAX = 0x7f800000;

// Of each group first, as every pixel would be waiting for the others otherwise
groupshared uint group_max;
groupshared uint group_min; // (BITS_MAX - bits: the counts are cleared to 0)
groupshared uint group_count;
groupshared uint group_up   [8];
groupshared uint group_down [8];

float EncodePQ (float nits)
{
  const float y = pow (saturate (nits / 10000.0f), 0.1593017578125f);

  return pow ((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
}

[numthreads (8, 8, 1)]
void main (uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex)
{
  if (index == 0)
  {
    group_max   = 0;
    group_min   = 0;
    group_count = 0;
  }

  if (local.y == 0)
  {
    group_up   [local.x] = 0;
    group_down [local.x] = 0;
  }

  GroupMemoryBarrierWithGroupSync ();

  const uint column = id.x * plot_size.x / image_size.x;

  if (all (id.xy < image_size))
  {
    // (max: not a number becomes 0)
    const float luminance = dot (image.Load (int3 (id.xy, 0)).rgb, float3 (0.2126390040f, 0.7151686549f, 0.0721923187f));
    const float nits      = min (max (luminance * 80.0f, 0.0f), 1000000.0f);

    const float level = saturate (EncodePQ (nits) / pq_top);
    const uint  row   = plot_size.y - 1 - min ((uint) (level * plot_size.y), plot_size.y - 1);

    uint before;
    InterlockedAdd (counts [uint2 (column, row)], 1, before);

    // (Positive floats are in the order of their bits)
    InterlockedMax (group_max,            asuint (nits));
    InterlockedMax (group_min, BITS_MAX - asuint (nits));
    InterlockedMax (group_count, SharedCount (before + 1, column));

    InterlockedMax (group_up   [local.x], plot_size.y - row);
    InterlockedMax (group_down [local.x], row + 1);
  }

  GroupMemoryBarrierWithGroupSync ();

  if (index == 0)
  {
    InterlockedMax (counts [uint2 (0, plot_size.y)], group_max);
    InterlockedMax (counts [uint2 (1, plot_size.y)], group_min);
    InterlockedMax (counts [uint2 (2, plot_size.y)], group_count);
  }

  if (local.y == 0 && id.x < image_size.x)
  {
    InterlockedMax (counts [uint2 (column, plot_size.y + 1)], group_up   [local.x]);
    InterlockedMax (counts [uint2 (column, plot_size.y + 2)], group_down [local.x]);
  }
}

#else

RWTexture2D <float4> plot : register (u0); // Linear

static const float3 LUMINANCE = float3 (0.2126390040f, 0.7151686549f, 0.0721923187f);

float DecodePQ (float pq)
{
  const float y = pow (saturate (pq), 1.0f / 78.84375f);

  return 10000.0f * pow (max (y - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * y), 1.0f / 0.1593017578125f);
}

// The color of a brightness: white up to 100 nits, then cyan, green (203), yellow (400), red (1000), magenta (4000), and
//   blue (10000). The same for every image, whatever the brightness at the top is.
float3 BrightnessColor (float nits)
{
  static const uint   STOPS         = 6;
  static const float  at    [STOPS] = { 100.0f, 203.0f, 400.0f, 1000.0f, 4000.0f, 10000.0f };
  static const float3 color [STOPS] = { float3 (0, 1, 1), float3 (0, 1, 0), float3 (1, 1, 0),
                                        float3 (1, 0, 0), float3 (1, 0, 1), float3 (0, 0, 1) };

  if (nits <= at [0])
    return float3 (1, 1, 1);

  float3 result = color [0];

  [unroll]
  for (uint i = 1; i < STOPS; i++)
    result = lerp (result, color [i], saturate ((nits - at [i - 1]) / (at [i] - at [i - 1])));

  return result;
}

// A color made as bright as white of that strength (0 - 1) is. What a channel has no room for goes to another one.
float3 WithLuminance (float3 color, float strength)
{
  color *= strength / dot (color, LUMINANCE);

  [unroll]
  for (uint i = 0; i < 3; i++)
  {
    const float3 excess = max (color - 1.0f, 0.0f) * LUMINANCE;

    color    = min (color, 1.0f);
    color.g += (excess.r + excess.b) / LUMINANCE.g;

    if (color.r < 1.0f)
      color.r += excess.g / LUMINANCE.r;
    else
      color.b += excess.g / LUMINANCE.b;
  }

  return saturate (color);
}

// The rows of the brightest (x) and darkest (y) pixel of a column
int2 Extent (int column)
{
  column = clamp (column, 0, (int) plot_size.x - 1);

  return int2 ((int) plot_size.y - (int) counts.Load (int3 (column, plot_size.y + 1, 0)),
                                   (int) counts.Load (int3 (column, plot_size.y + 2, 0)) - 1);
}

[numthreads (8, 8, 1)]
void main (uint3 id : SV_DispatchThreadID)
{
  if (any (id.xy >= plot_size))
    return;

  const int  row   = (int) id.y;
  const uint count = counts.Load (int3 (id.xy, 0));

  float3 color = float3 (0.0f, 0.0f, 0.0f);

  if (count > 0)
  {
    // Against the most there are anywhere, with the few brought out
    const float peak     = (float) max (counts.Load (int3 (2, plot_size.y, 0)), 1);
    const float strength = pow (saturate ((float) SharedCount (count, id.x) / peak), 2.0f / 3.0f);

    if (heatmap != 0)
      color = WithLuminance (BrightnessColor (DecodePQ (((float) plot_size.y - (float) id.y - 0.5f) / (float) plot_size.y * pq_top)), strength);
    else
      color = strength.xxx;
  }

  else
  {
    // Around the brightest and darkest pixels of the columns: a line, that reaches to those of the columns next to it
    const int2 here  = Extent ((int) id.x),
               left  = Extent ((int) id.x - 1),
               right = Extent ((int) id.x + 1);
    const int  own   = (int) outline,
               reach = (int) max (outline / 2, 1);

    if ((row < here.x && row >= min (here.x - own, min (left.x, right.x) - reach)) ||
        (row > here.y && row <= max (here.y + own, max (left.y, right.y) + reach)))
      color = float3 (0.5f, 0.5f, 0.5f);
  }

  plot [id.xy] = float4 (color, 1.0f);
}

#endif
