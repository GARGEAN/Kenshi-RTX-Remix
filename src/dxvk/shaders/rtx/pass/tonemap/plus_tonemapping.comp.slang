#include "rtx/pass/tonemap/plus_tonemapping.slangh"
#include "rtx/utility/color.slangh"
#include "rtx/pass/tonemap/tonemapping_noise.slangh"

[[vk::binding(PLUS_TONEMAP_BLUE_NOISE)]] Texture2DArray BlueNoise;
[[vk::binding(PLUS_TONEMAP_COLOR_INPUT)]] RWTexture2D<float4> InColor;
[[vk::binding(PLUS_TONEMAP_EXPOSURE)]] RWTexture1D<float> Exposure;
[[vk::binding(PLUS_TONEMAP_COLOR_OUTPUT)]] RWTexture2D<float4> OutColor;

layout(push_constant) ConstantBuffer<PlusToneMappingArgs> cb;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
  uint width, height;
  OutColor.GetDimensions(width, height);
  if (pixel.x >= width || pixel.y >= height)
    return;

  // Reuse the existing exposure texture convention, without its tone curve.
  float exposure = cb.exposureFactor;
  if (cb.enableAutoExposure != 0)
    exposure *= Exposure[0];
  float3 color = applyPlusToneMapping(max(InColor[pixel].xyz * exposure, float3(0.0f)), cb);

  if (cb.colorGradingEnabled != 0)
  {
    color *= cb.colorBalance;
    color = saturate(cb.contrast * (color - 0.18f) + 0.18f);
    color = lerp(float3(calcBt709Luminance(color)), color, cb.saturation);
  }
  // Operators may produce out-of-gamut negative channels; encode display RGB only.
  color = saturate(color);
  if (cb.performSRGBConversion != 0)
    color = linearToGamma(color);
  color = ditherTo8Bit(color, pixel, cb.frameIndex,
    cb.performSRGBConversion != 0 && cb.ditherMode != ditherModeNone,
    cb.ditherMode == ditherModeSpatialTemporal);
  OutColor[pixel] = float4(saturate(color), 1.0f);
}
