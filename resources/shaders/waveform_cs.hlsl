// The waveform of an HDR image (see tabs/waveform.cpp): how many pixels of each part of its width there are of each
//   brightness. WAVEFORM_DRAW (waveform_draw_cs.hlsl): the picture made of those counts.

cbuffer constants : register (b0)
{
  uint2 image_size;
  uint2 plot_size;  // Columns (as many as the image has at most), and rows
  float pq_top;     // The brightness at the top, PQ encoded
  float3 unused;
};

#ifndef WAVEFORM_DRAW

Texture2D <float4> image  : register (t0); // scRGB (1.0 = 80 nits)
RWTexture2D <uint> counts : register (u0); // A row more than the plot has: the brightest and darkest pixels, in its first two

static const uint BITS_MAX = 0x7f800000;

// Of each group first, as every pixel would be waiting for the others otherwise
groupshared uint group_max;
groupshared uint group_min; // (BITS_MAX - bits: the counts are cleared to 0)

float EncodePQ (float nits)
{
  const float y = pow (saturate (nits / 10000.0f), 0.1593017578125f);

  return pow ((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
}

[numthreads (8, 8, 1)]
void main (uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
  if (index == 0)
  {
    group_max = 0;
    group_min = 0;
  }

  GroupMemoryBarrierWithGroupSync ();

  if (all (id.xy < image_size))
  {
    // (max: not a number becomes 0)
    const float luminance = dot (image.Load (int3 (id.xy, 0)).rgb, float3 (0.2126390040f, 0.7151686549f, 0.0721923187f));
    const float nits      = min (max (luminance * 80.0f, 0.0f), 1000000.0f);

    const uint  column = id.x * plot_size.x / image_size.x;
    const float level  = saturate (EncodePQ (nits) / pq_top);
    const uint  row    = plot_size.y - 1 - min ((uint) (level * plot_size.y), plot_size.y - 1);

    InterlockedAdd (counts [uint2 (column, row)], 1);

    // (Positive floats are in the order of their bits)
    InterlockedMax (group_max,            asuint (nits));
    InterlockedMax (group_min, BITS_MAX - asuint (nits));
  }

  GroupMemoryBarrierWithGroupSync ();

  if (index == 0)
  {
    InterlockedMax (counts [uint2 (0, plot_size.y)], group_max);
    InterlockedMax (counts [uint2 (1, plot_size.y)], group_min);
  }
}

#else

Texture2D <uint>     counts : register (t0);
RWTexture2D <float4> plot   : register (u0); // Linear

[numthreads (8, 8, 1)]
void main (uint3 id : SV_DispatchThreadID)
{
  if (any (id.xy >= plot_size))
    return;

  const float3 background = float3 (0.0030f, 0.0033f, 0.0040f),
               trace      = float3 (0.42f,   1.00f,   0.62f);

  const uint count = counts.Load (int3 (id.xy, 0));

  float3 color = background;

  if (count > 0)
  {
    // How many of the image's columns are in this one (they may differ by one), for all to be as bright
    const uint first   = ( id.x      * image_size.x + plot_size.x - 1) / plot_size.x,
               next    = ((id.x + 1) * image_size.x + plot_size.x - 1) / plot_size.x;

    // 1: as many as if its pixels were of all brightnesses alike
    const float density = (float) count * plot_size.y / ((float) max (next - first, 1) * image_size.y);

    // Even a single pixel can be told from none
    const float shown = lerp (0.2f, 1.0f, saturate (log2 (1.0f + 4.0f * density) / log2 (97.0f)));

    color = lerp (background, trace, pow (shown, 2.2f));
  }

  plot [id.xy] = float4 (color, 1.0f);
}

#endif
