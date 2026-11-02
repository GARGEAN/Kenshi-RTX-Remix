#pragma once

#include <cstdint>

#include "rtx_option.h"

namespace dxvk {

  enum class PlusTonemapOperator : uint32_t {
    None          = 0, // Identity / passthrough.
    ACESHill      = 1, // Stephen Hill ACES fit.
    ACESNarkowicz = 2, // Krzysztof Narkowicz ACES approximation.
    HableFilmic   = 3,
    AgX           = 4,
    Lottes        = 5,
    Psycho17      = 6, // Renodx Psycho Test 17 (UI label: PsychoV17_Beta).
    GT7           = 7, // Gran Turismo 7 (Polyphony Digital / MIT). SDR, peak 1.0, ICtCp UCS.
    Neutwo        = 8, // Renodx Neutwo per-channel saturation curve (Carlos Lopez Jr. / MIT). Parameterless.
  };

  class RtxPlusGlobalTonemap {
    RTX_OPTION_ENV("rtx.plusTonemap", PlusTonemapOperator, tonemapOperator, PlusTonemapOperator::Psycho17, "DXVK_PLUS_TONEMAP_OPERATOR",
                   "Tonemapping operator applied to the post-exposure color buffer.\n"
                   "Supported values: 0 = None (saturate-only identity), 1 = Hill ACES, 2 = Narkowicz ACES, "
                   "3 = Hable Filmic, 4 = AgX, 5 = Lottes 2016, 6 = PsychoV17_Beta, "
                   "7 = Gran Turismo 7 (SDR), 8 = Neutwo (per-channel).");
  };

  class RtxPlusHableFilmic {
    RTX_OPTION("rtx.plusTonemap.hable", float, exposureBias,     2.00f, "Hable Filmic: pre-operator exposure multiplier.");
    RTX_OPTION("rtx.plusTonemap.hable", float, shoulderStrength, 0.15f, "Hable Filmic: A — shoulder strength.");
    RTX_OPTION("rtx.plusTonemap.hable", float, linearStrength,   0.50f, "Hable Filmic: B — linear strength.");
    RTX_OPTION("rtx.plusTonemap.hable", float, linearAngle,      0.10f, "Hable Filmic: C — linear angle.");
    RTX_OPTION("rtx.plusTonemap.hable", float, toeStrength,      0.20f, "Hable Filmic: D — toe strength.");
    RTX_OPTION("rtx.plusTonemap.hable", float, toeNumerator,     0.02f, "Hable Filmic: E — toe numerator.");
    RTX_OPTION("rtx.plusTonemap.hable", float, toeDenominator,   0.30f, "Hable Filmic: F — toe denominator.");
    RTX_OPTION("rtx.plusTonemap.hable", float, whitePoint,       4.00f, "Hable Filmic: W — linear-scene white point. Defaults to 4.0 (Half-Life: Alyx); Uncharted 2 reference is 11.2.");
  };

  class RtxPlusAgX {
    RTX_OPTION("rtx.plusTonemap.agx", float, saturation, 1.0f, "AgX saturation multiplier. Range [0.0, 2.0].");
    RTX_OPTION("rtx.plusTonemap.agx", int,   look,       0,    "AgX look preset: 0 = None, 1 = Golden, 2 = Punchy.");
  };

  class RtxPlusLottes {
    RTX_OPTION("rtx.plusTonemap.lottes", float, hdrMax,   16.0f, "Lottes: peak HDR white value. Higher values preserve more highlight detail. Range [1.0, 64.0].");
    RTX_OPTION("rtx.plusTonemap.lottes", float, contrast,  1.2f, "Lottes: contrast control (also drives saturation / crosstalk). Range [1.0, 3.0].");
    RTX_OPTION("rtx.plusTonemap.lottes", float, shoulder,  1.0f, "Lottes: shoulder strength (highlight compression). Range [0.5, 2.0].");
    RTX_OPTION("rtx.plusTonemap.lottes", float, midIn,    0.18f, "Lottes: mid-grey input (scene linear). Range [0.01, 1.0].");
    RTX_OPTION("rtx.plusTonemap.lottes", float, midOut,   0.18f, "Lottes: mid-grey output. Range [0.01, 1.0].");
  };

  class RtxPlusPsycho17 {
    RTX_OPTION("rtx.plusTonemap.psycho17", float, exposure,             1.0f,         "Psycho17: pre-operator exposure multiplier.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, highlights,           1.0f,         "Psycho17: highlight compression strength. Values > 1 compress highlights more aggressively.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, shadows,              1.0f,         "Psycho17: shadow lifting strength. Values > 1 lift shadows.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, contrast,             1.0f,         "Psycho17: contrast adjustment applied before tone mapping.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, purityScale,          1.0f,         "Psycho17: chromatic purity (saturation) scale factor.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, bleachingIntensity,   1.0f,         "Psycho17: Hunt-effect bleaching intensity. 0 = disabled, 1 = full bleach.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, hueRestore,           1.0f,         "Psycho17: source-hue restoration after adaptation (0 = none, 1 = full).");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, coneResponseExponent, 1.0f,         "Psycho17: cone response exponent for the Naka-Rushton stage.");
    RTX_OPTION("rtx.plusTonemap.psycho17", float, gamutCompression,     1.0f,         "Psycho17: output gamut compression strength. 0 = off, 1 = full.");
    RTX_OPTION("rtx.plusTonemap.psycho17", int,   gamutCompressionMode, 1,            "Psycho17: target gamut for output compression. 0 = BT.709, 1 = BT.2020.");
  };

  class RtxPlusTonemapSettings {
    RTX_OPTION("rtx.plusTonemap", float, exposureBias, 0.0f, "Exposure adjustment in photographic stops, on top of auto exposure when enabled.");
    RTX_OPTION("rtx.plusTonemap", int, ditherMode, 2, "Output dithering: 0 = Disabled, 1 = Spatial, 2 = Spatial + Temporal.");
    RTX_OPTION("rtx.plusTonemap", bool, colorGradingEnabled, false, "Apply color grading after the selected operator.");
    RTX_OPTION("rtx.plusTonemap", Vector3, colorBalance, Vector3(1.0f), "Color balance after tonemapping.");
    RTX_OPTION("rtx.plusTonemap", float, contrast, 1.0f, "Contrast around middle grey after tonemapping.");
    RTX_OPTION("rtx.plusTonemap", float, saturation, 1.0f, "Color saturation after tonemapping.");
  };

  // Kenshi: final curve choice for the Local tonemapper. Kept here, outside the
  // PCH, so these options do not change the DxvkLocalToneMapping class.
  class RtxLocalTonemapFinish {
    RTX_OPTION("rtx.localtonemap", int, finalCurve, 0,
               "Final tone curve applied by the Local tonemapper when rtx.localtonemap.finalizeWithACES is enabled.\n"
               "0 = ACES (per-channel), 1 = Lottes (hue-preserving). Lottes uses rtx.plusTonemap.lottes.* and, "
               "when rtx.plusTonemap.colorGradingEnabled is set, the Remix Plus color grading.");
    RTX_OPTION("rtx.localtonemap", float, lottesExposureBias, 0.0f,
               "Exposure adjustment in stops applied only before the Local tonemapper's Lottes final curve.");
  };
} // namespace dxvk
