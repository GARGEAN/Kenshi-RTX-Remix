#include "../../util/util_kenshi_weather.h"
#include "../../util/util_kenshi_exposure.h"
#include "rtx/dx11/dx11_material_fog_state.h"
/*
* Copyright (c) 2021-2026, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/

#include <cassert>
#include <tuple>
#include <string>
#include <sstream>
#include <iomanip>
#include <optional>
#include <nvapi.h>
#include <NVIDIASansMd.ttf.h>
#include <NVIDIASansBd.ttf.h>
#include <RobotoMonoRg.ttf.h>

#include "imgui.h"
#include "../rtx_render/rtx_plus_tonemap.h"
#include "imgui_internal.h"
#include "imgui_impl_dxvk.hpp"
#include "imgui_impl_win32.h"
#include "implot.h"
#include "dxvk_imgui.h"
#include "../../util/util_kenshi_terrain_profile.h"
#include "../../util/util_kenshi_terrain_bounds.h"
#include "../../util/util_kenshi_prepared_terrain.h"
#include "rtx_render/rtx_imgui.h"
#include "dxvk_device.h"
#include "rtx_render/graph/rtx_graph_gui.h"
#include "rtx_render/rtx_utils.h"
#include "rtx_render/rtx_shader_manager.h"
#include "rtx_render/rtx_camera.h"
#include "rtx_render/rtx_context.h"
#include "rtx_render/rtx_hash_collision_detection.h"
#include "rtx_render/rtx_options.h"
#include "rtx_render/rtx_kenshi_terrain_options.h"
#include "rtx_render/rtx_kenshi_options.h"
#include "rtx_render/rtx_kenshi_cpu.h"
#include "rtx_render/rtx_kenshi_residency.h"
#include "rtx_render/rtx_sharc.h"
#include "rtx_render/rtx_kenshi_scene.h"
#include "kenshi_view_distance.h"
#include "rtx_render/rtx_kenshi_light_profiles.h"
#include "rtx_render/rtx_kenshi_light_list.h"
#include "rtx_render/rtx_light_manager.h"
#include "rtx_render/rtx_terrain_baker.h"
#include "rtx_render/rtx_neural_radiance_cache.h"
#include "rtx_render/rtx_ray_reconstruction.h"
#include "rtx_render/rtx_xess.h"
#include "rtx_render/rtx_rtxdi_rayquery.h"
#include "rtx_render/rtx_restir_gi_rayquery.h"
#include "rtx_render/rtx_debug_view.h"
#include "rtx_render/rtx_composite.h"
#include "dxvk_image.h"
#include "../util/rc/util_rc_ptr.h"
#include "../util/util_math.h"
#include "../util/util_global_time.h"
#include "rtx_render/rtx_opacity_micromap_manager.h"
#include "rtx_render/rtx_bridge_message_channel.h"
#include "dxvk_imgui_about.h"
#include "dxvk_imgui_splash.h"
#include "dxvk_imgui_capture.h"
#include "rtx_render/rtx_option_layer_gui.h"
#include "rtx_render/rtx_option_manager.h"
#include "rtx_render/rtx_shader_precompiler.h"
#include "dxvk_scoped_annotation.h"
#include "../../d3d11/d3d11_rtx.h"
#include "dxvk_memory_tracker.h"
#include "rtx_render/rtx_particle_system.h"
#include "rtx_render/rtx_point_instancer_system.h"
#include "rtx_render/rtx_overlay_window.h"


namespace dxvk {
  extern size_t g_streamedTextures_budgetBytes;
  extern size_t g_streamedTextures_usedBytes;
}


extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
extern ImGuiKey ImGui_ImplWin32_VirtualKeyToImGuiKey(WPARAM wParam);

namespace ImGui {
  // Note: Implementation of text separators adapted from:
  // https://github.com/ocornut/imgui/issues/1643

  void CenteredSeparator(float width = 0) {
    ImGuiWindow* window = GetCurrentWindow();
    if (window->SkipItems)
      return;
    ImGuiContext& g = *GImGui;

    // Horizontal Separator
    float x1, x2;
    if (window->DC.CurrentColumns == NULL && (width == 0)) {
      // Span whole window
      x1 = window->DC.CursorPos.x;
      // Note: Account for padding on the Window
      x2 = window->Pos.x + window->Size.x - window->WindowPadding.x;
    } else {
      // Start at the cursor
      x1 = window->DC.CursorPos.x;
      if (width != 0) {
        x2 = x1 + width;
      } else {
        x2 = window->ClipRect.Max.x;
        // Pad right side of columns (except the last one)
        if (window->DC.CurrentColumns && (window->DC.CurrentColumns->Current < window->DC.CurrentColumns->Count - 1))
          x2 -= g.Style.ItemSpacing.x;
      }
    }
    float y1 = window->DC.CursorPos.y + int(window->DC.CurrLineSize.y / 2.0f);
    float y2 = y1 + 1.0f;

    window->DC.CursorPos.x += width; //+ g.Style.ItemSpacing.x;

    const ImRect bb(ImVec2(x1, y1), ImVec2(x2, y2));
    ItemSize(ImVec2(0.0f, 0.0f)); // NB: we don't provide our width so that it doesn't get feed back into AutoFit, we don't provide height to not alter layout.
    if (!ItemAdd(bb, NULL)) {
      return;
    }

    window->DrawList->AddLine(bb.Min, ImVec2(bb.Max.x, bb.Min.y), GetColorU32(ImGuiCol_Border));
  }

  // Create a centered separator right after the current item.
  // Eg.: 
  // ImGui::PreSeparator(10);
  // ImGui::Text("Section VI");
  // ImGui::SameLineSeparator();
  void SameLineSeparator(float width = 0) {
    ImGui::SameLine();
    CenteredSeparator(width);
  }

  // Create a centered separator which can be immediately followed by a item
  void PreSeparator(float width) {
    ImGuiWindow* window = GetCurrentWindow();
    if (window->DC.CurrLineSize.y == 0)
      window->DC.CurrLineSize.y = ImGui::GetTextLineHeight();
    CenteredSeparator(width);
    ImGui::SameLine();
  }

  // The value for width is arbitrary. But it looks nice.
  void TextSeparator(const char* text, float pre_width = 10.0f) {
    ImGui::PreSeparator(pre_width);
    ImGui::Text(text);
    ImGui::SameLineSeparator();
  }
}

namespace dxvk {
  struct ImGuiTexture {
    Rc<DxvkImageView> imageView = VK_NULL_HANDLE;
    ImTextureID texID = VK_NULL_HANDLE;
    uint32_t textureFeatureFlags = 0;
  };
  std::unordered_map<XXH64_hash_t, ImGuiTexture> g_imguiTextureMap;
  fast_unordered_cache<FogState> g_imguiFogMap;
  XXH64_hash_t g_usedFogStateHash;
  std::mutex g_imguiFogMapMutex; // protects g_imguiFogMap

  struct RtxTextureOption {
    const char* uniqueId;
    const char* displayName;
    RtxOption<fast_unordered_set>* textureSetOption;
    uint32_t featureFlagMask = ImGUI::kTextureFlagsDefault;
    bool bufferToggle;
  };

  std::vector<RtxTextureOption> rtxTextureOptions = {
    {"uitextures", "UI Texture", &RtxOptions::uiTexturesObject()},
    {"deferreduitextures", "Deferred UI Texture (overlay)", &RtxOptions::deferredUiTexturesObject()},
    {"worldspaceuitextures", "World Space UI Texture", &RtxOptions::worldSpaceUiTexturesObject()},
    {"worldspaceuibackgroundtextures", "World Space UI Background Texture", &RtxOptions::worldSpaceUiBackgroundTexturesObject()},
    {"skytextures", "Sky Texture", &RtxOptions::skyBoxTexturesObject()},
    {"ignoretextures", "Ignore Texture (optional)", &RtxOptions::ignoreTexturesObject()},
    {"hidetextures", "Hide Texture Instance (optional)", &RtxOptions::hideInstanceTexturesObject()},
    {"lightmaptextures","Lightmap Textures (optional)", &RtxOptions::lightmapTexturesObject()},
    {"ignorelights", "Ignore Lights (optional)", &RtxOptions::ignoreLightsObject()},
    {"particletextures", "Particle Texture (optional)", &RtxOptions::particleTexturesObject()},
    {"beamtextures", "Beam Texture (optional)", &RtxOptions::beamTexturesObject()},
    {"ignoretransparencytextures", "Ignore Transparency Layer Texture (optional)", &RtxOptions::ignoreTransparencyLayerTexturesObject()},
    {"lightconvertertextures", "Add Light to Textures (optional)", &RtxOptions::lightConverterObject()},
    {"decaltextures", "Decal Texture (optional)", &RtxOptions::decalTexturesObject()},
    {"terraintextures", "Terrain Texture", &RtxOptions::terrainTexturesObject()},
    {"watertextures", "Water Texture (optional)", &RtxOptions::animatedWaterTexturesObject()},
    {"antiCullingTextures", "Anti-Culling Texture (optional)", &RtxOptions::antiCullingTexturesObject()},
    {"motionBlurMaskOutTextures", "Motion Blur Mask-Out Textures (optional)", &RtxOptions::motionBlurMaskOutTexturesObject()},
    {"playermodeltextures", "Player Model Texture (optional)", &RtxOptions::playerModelTexturesObject()},
    {"playermodelbodytextures", "Player Model Body Texture (optional)", &RtxOptions::playerModelBodyTexturesObject()},
    {"opacitymicromapignoretextures", "Opacity Micromap Ignore Texture (optional)", &RtxOptions::opacityMicromapIgnoreTexturesObject()},
    {"ignorebakedlightingtextures","Ignore Baked Lighting Textures (optional)", &RtxOptions::ignoreBakedLightingTexturesObject()},
    {"ignorealphaontextures","Ignore Alpha Channel of Textures (optional)", &RtxOptions::ignoreAlphaOnTexturesObject()},
    {"raytracedRenderTargetTextures","Raytraced Render Target Textures (optional)", &RtxOptions::raytracedRenderTargetTexturesObject(), ImGUI::kTextureFlagsRenderTarget},
    {"particleemittertextures","Particle Emitters (optional)", &RtxOptions::particleEmitterTexturesObject()},
    {"smoothnormalstextures","Smooth Normals (optional)", &RtxOptions::smoothNormalsTexturesObject()},
    {"preferredalbedotextures","Prefer As Albedo (optional)", &RtxOptions::preferredAlbedoTexturesObject()},
    {"neveralbedotextures","Never Albedo (optional)", &RtxOptions::neverAlbedoTexturesObject()}
  };

  RemixGui::ComboWithKey<RenderPassGBufferRaytraceMode> renderPassGBufferRaytraceModeCombo {
    "GBuffer Raytracing Mode",
    RemixGui::ComboWithKey<RenderPassGBufferRaytraceMode>::ComboEntries { {
        {RenderPassGBufferRaytraceMode::RayQuery, "RayQuery (CS)"},
        {RenderPassGBufferRaytraceMode::RayQueryRayGen, "RayQuery (RGS)"},
        {RenderPassGBufferRaytraceMode::TraceRay, "TraceRay (RGS)"}
    } }
  };

  RemixGui::ComboWithKey<RenderPassIntegrateDirectRaytraceMode> renderPassIntegrateDirectRaytraceModeCombo {
    "Integrate Direct Raytracing Mode",
    RemixGui::ComboWithKey<RenderPassIntegrateDirectRaytraceMode>::ComboEntries { {
        {RenderPassIntegrateDirectRaytraceMode::RayQuery, "RayQuery (CS)"},
        {RenderPassIntegrateDirectRaytraceMode::RayQueryRayGen, "RayQuery (RGS)"}
    } }
  };

  RemixGui::ComboWithKey<RenderPassIntegrateIndirectRaytraceMode> renderPassIntegrateIndirectRaytraceModeCombo {
    "Integrate Indirect Raytracing Mode",
    RemixGui::ComboWithKey<RenderPassIntegrateIndirectRaytraceMode>::ComboEntries { {
        {RenderPassIntegrateIndirectRaytraceMode::RayQuery, "RayQuery (CS)"},
        {RenderPassIntegrateIndirectRaytraceMode::RayQueryRayGen, "RayQuery (RGS)"},
        {RenderPassIntegrateIndirectRaytraceMode::TraceRay, "TraceRay (RGS)"}
    } }
  };

  RemixGui::ComboWithKey<CameraAnimationMode> cameraAnimationModeCombo {
    "Camera Animation Mode",
    RemixGui::ComboWithKey<CameraAnimationMode>::ComboEntries { {
        {CameraAnimationMode::CameraShake_LeftRight, "CameraShake Left-Right"},
        {CameraAnimationMode::CameraShake_FrontBack, "CameraShake Front-Back"},
        {CameraAnimationMode::CameraShake_Yaw, "CameraShake Yaw"},
        {CameraAnimationMode::CameraShake_Pitch, "CameraShake Pitch"},
        {CameraAnimationMode::YawRotation, "Camera Yaw Rotation"}
    } }
  };

  RemixGui::ComboWithKey<SkyMode> skyModeCombo {
    "Sky Mode",
    RemixGui::ComboWithKey<SkyMode>::ComboEntries { {
        {SkyMode::SkyboxRasterization, "Skybox Rasterization"},
        {SkyMode::PhysicalAtmosphere, "Physical Atmosphere"}
    } }
  };

  RemixGui::ComboWithKey<int> textureQualityCombo {
    "Texture Quality",
    RemixGui::ComboWithKey<int>::ComboEntries { {
        {0, "High"},
        {1, "Low"},
    } }
  };

  RemixGui::ComboWithKey<ViewDistanceMode> viewDistanceModeCombo {
    "View Distance Mode",
    RemixGui::ComboWithKey<ViewDistanceMode>::ComboEntries { {
        {ViewDistanceMode::None, "None"},
        {ViewDistanceMode::HardCutoff, "Hard Cutoff"},
        {ViewDistanceMode::CoherentNoise, "Coherent Noise"},
    } }
  };

  RemixGui::ComboWithKey<ViewDistanceFunction> viewDistanceFunctionCombo {
    "View Distance Function",
    RemixGui::ComboWithKey<ViewDistanceFunction>::ComboEntries { {
        {ViewDistanceFunction::Euclidean, "Euclidean"},
        {ViewDistanceFunction::PlanarEuclidean, "Planar Euclidean"},
    } }
  };

  static auto fusedWorldViewModeCombo = RemixGui::ComboWithKey<FusedWorldViewMode>(
  "Fused World-View Mode",
  RemixGui::ComboWithKey<FusedWorldViewMode>::ComboEntries { {
      {FusedWorldViewMode::None, "None"},
      {FusedWorldViewMode::View, "In View Transform"},
      {FusedWorldViewMode::World, "In World Transform"},
  } });

  static auto skyAutoDetectCombo = RemixGui::ComboWithKey<SkyAutoDetectMode>(
    "Sky Auto-Detect",
    RemixGui::ComboWithKey<SkyAutoDetectMode>::ComboEntries{ {
      {SkyAutoDetectMode::None, "Off"},
      {SkyAutoDetectMode::CameraPosition, "By Camera Position"},
      {SkyAutoDetectMode::CameraPositionAndDepthFlags, "By Camera Position and Depth Flags"}
  } });

  static auto upscalerNoDLSSCombo = RemixGui::ComboWithKey<UpscalerType>(
    "Upscaler Type",
    { {
      {UpscalerType::None, "None"},
      {UpscalerType::NIS, "NIS"},
      {UpscalerType::TAAU, "TAA-U"},
      {UpscalerType::XeSS, "XeSS"},
  } });

  static auto upscalerDLSSCombo = RemixGui::ComboWithKey<UpscalerType>(
    "Upscaler Type",
    { {
      {UpscalerType::None, "None"},
      {UpscalerType::DLSS, "DLSS"},
      {UpscalerType::NIS, "NIS"},
      {UpscalerType::TAAU, "TAA-U"},
      {UpscalerType::XeSS, "XeSS"},
  } });

  RemixGui::ComboWithKey<DLSSProfile> dlssProfileCombo{
    "DLSS Mode",
    RemixGui::ComboWithKey<DLSSProfile>::ComboEntries{ {
        {DLSSProfile::UltraPerf, "Ultra Performance"},
        {DLSSProfile::MaxPerf, "Performance"},
        {DLSSProfile::Balanced, "Balanced"},
        {DLSSProfile::MaxQuality, "Quality"},
        {DLSSProfile::FullResolution, "Full Resolution"},
        {DLSSProfile::Auto, "Auto"},
    } }
  };

  RemixGui::ComboWithKey<XeSSPreset> xessPresetCombo{
    "XeSS Preset",
    RemixGui::ComboWithKey<XeSSPreset>::ComboEntries{ {
        {XeSSPreset::UltraPerf, "Ultra Performance"},
        {XeSSPreset::Performance, "Performance"},
        {XeSSPreset::Balanced, "Balanced"},
        {XeSSPreset::Quality, "Quality"},
        {XeSSPreset::UltraQuality, "Ultra Quality"},
        {XeSSPreset::UltraQualityPlus, "Ultra Quality Plus"},
        {XeSSPreset::NativeAA, "Native Anti-Aliasing"},
        {XeSSPreset::Custom, "Custom"},
    } }
  };

  RemixGui::ComboWithKey<RussianRouletteMode> secondPlusBounceRussianRouletteModeCombo {
    "2nd+ Bounce Russian Roulette Mode",
    RemixGui::ComboWithKey<RussianRouletteMode>::ComboEntries { {
        {RussianRouletteMode::ThroughputBased, "Throughput Based"},
        {RussianRouletteMode::SpecularBased, "Specular Based"}
    } }
  };

  RemixGui::ComboWithKey<IntegrateIndirectMode> integrateIndirectModeCombo {
    "Integrate Indirect Illumination Mode",
    RemixGui::ComboWithKey<IntegrateIndirectMode>::ComboEntries { {
        {IntegrateIndirectMode::ImportanceSampled, "Importance Sampled",  
          "Importance Sampled. Importance sampled mode uses typical GI sampling and it is not recommended for general use as it provides the noisiest output.\n"
          "It serves as a reference integration mode for validation of other indirect integration modes." },
        {IntegrateIndirectMode::ReSTIRGI, "ReSTIR GI", 
          "ReSTIR GI provides improved indirect path sampling over \"Importance Sampled\" mode with better indirect diffuse and specular GI quality at increased performance cost."},
        {IntegrateIndirectMode::NeuralRadianceCache, "RTX Neural Radiance Cache", 
          "RTX Neural Radiance Cache (NRC). NRC is an AI based world space radiance cache. It is live trained by the path tracer\n"
          "and allows paths to terminate early by looking up the cached value and saving performance.\n"
          "NRC supports infinite bounces and often provides results closer to that of reference than ReSTIR GI\n"
          "while increasing performance in scenarios where ray paths have 2 or more bounces on average."},
        {IntegrateIndirectMode::Sharc, "SHaRC",
          "SHaRC (Spatially Hashed Radiance Cache). Reflected light is kept in a grid of world space cells, so most paths\n"
          "end after one bounce while still carrying light from many. Replaces ReSTIR GI."}
    } }
  };

  RemixGui::ComboWithKey<DxvkRayReconstruction::RayReconstructionPreset> rayReconstructionPresetCombo(
    "Ray Reconstruction Preset",
    { {
      {DxvkRayReconstruction::RayReconstructionPreset::F, "F (RR 4.5)", "DLSS Ray Reconstruction 4.5."},
      {DxvkRayReconstruction::RayReconstructionPreset::E, "E", "Previous transformer preset."},
      {DxvkRayReconstruction::RayReconstructionPreset::D, "D", "Earlier transformer preset."},
      {DxvkRayReconstruction::RayReconstructionPreset::Default, "Default", "Let DLSS select the preset."},
  } });

  RemixGui::ComboWithKey<int> dlfgMfgModeCombo {
    "DLSS Frame Generation Mode",
    RemixGui::ComboWithKey<int>::ComboEntries { {
        {1, "2x"},
        {2, "3x"},
        {3, "4x"},
    } }
  };

  RemixGui::ComboWithKey<ReflexMode> reflexModeCombo{
    "Reflex",
    RemixGui::ComboWithKey<ReflexMode>::ComboEntries{ {
        {ReflexMode::None, "Disabled"},
        {ReflexMode::LowLatency, "Enabled"},
        {ReflexMode::LowLatencyBoost, "Enabled + Boost"},
    } }
  };

#ifdef REMIX_DEVELOPMENT
  RemixGui::ComboWithKey<dxvk::RtxFramePassStage>::ComboEntries aliasingPassComboEntries = { {
      { RtxFramePassStage::FrameBegin, "FrameBegin" },
      { RtxFramePassStage::Volumetrics, "Volumetrics" },
      { RtxFramePassStage::VolumeIntegrateRestirInitial, "VolumeIntegrateRestirInitial" },
      { RtxFramePassStage::VolumeIntegrateRestirVisible, "VolumeIntegrateRestirVisible" },
      { RtxFramePassStage::VolumeIntegrateRestirTemporal, "VolumeIntegrateRestirTemporal" },
      { RtxFramePassStage::VolumeIntegrateRestirSpatialResampling, "VolumeIntegrateRestirSpatialResampling" },
      { RtxFramePassStage::VolumeIntegrateRaytracing, "VolumeIntegrateRaytracing" },
      { RtxFramePassStage::GBufferPrimaryRays, "GBufferPrimaryRays" },
      { RtxFramePassStage::ReflectionPSR, "ReflectionPSR" },
      { RtxFramePassStage::TransmissionPSR, "TransmissionPSR" },
      { RtxFramePassStage::RTXDI_InitialTemporalReuse, "RTXDI_InitialTemporalReuse" },
      { RtxFramePassStage::RTXDI_SpatialReuse, "RTXDI_SpatialReuse" },
      { RtxFramePassStage::NEE_Cache, "NEE_Cache" },
      { RtxFramePassStage::DirectIntegration, "DirectIntegration" },
      { RtxFramePassStage::RTXDI_ComputeGradients, "RTXDI_ComputeGradients" },
      { RtxFramePassStage::IndirectIntegration, "IndirectIntegration" },
      { RtxFramePassStage::NEE_Integration, "NEE_Integration" },
      { RtxFramePassStage::NRC, "NRC" },
      { RtxFramePassStage::RTXDI_FilterGradients, "RTXDI_FilterGradients" },
      { RtxFramePassStage::RTXDI_ComputeConfidence, "RTXDI_ComputeConfidence" },
      { RtxFramePassStage::ReSTIR_GI_TemporalReuse, "ReSTIR_GI_TemporalReuse" },
      { RtxFramePassStage::ReSTIR_GI_SpatialReuse, "ReSTIR_GI_SpatialReuse" },
      { RtxFramePassStage::ReSTIR_GI_FinalShading, "ReSTIR_GI_FinalShading" },
      { RtxFramePassStage::Demodulate, "Demodulate" },
      { RtxFramePassStage::NRD, "NRD" },
      { RtxFramePassStage::CompositionAlphaBlend, "CompositionAlphaBlend" },
      { RtxFramePassStage::Composition, "Composition" },
      { RtxFramePassStage::DLSS, "DLSS" },
      { RtxFramePassStage::DLSSRR, "DLSSRR" },
      { RtxFramePassStage::NIS, "NIS" },
      { RtxFramePassStage::XeSS, "XeSS" },
      { RtxFramePassStage::TAA, "TAA" },
      { RtxFramePassStage::DustParticles, "DustParticles" },
      { RtxFramePassStage::Bloom, "Bloom" },
      { RtxFramePassStage::PostFX, "PostFX" },
      { RtxFramePassStage::AutoExposure_Histogram, "AutoExposure_Histogram" },
      { RtxFramePassStage::AutoExposure_Exposure, "AutoExposure_Exposure" },
      { RtxFramePassStage::ToneMapping, "ToneMapping" },
      { RtxFramePassStage::FrameEnd, "FrameEnd" },
  } };

  static auto aliasingBeginPassCombo = RemixGui::ComboWithKey<dxvk::RtxFramePassStage>(
    "Aliasing Begin Pass", RemixGui::ComboWithKey<dxvk::RtxFramePassStage>::ComboEntries{ aliasingPassComboEntries });

  static auto aliasingEndPassCombo = RemixGui::ComboWithKey<dxvk::RtxFramePassStage>(
    "Aliasing End Pass", RemixGui::ComboWithKey<dxvk::RtxFramePassStage>::ComboEntries { aliasingPassComboEntries });

  static auto aliasingExtentCombo = RemixGui::ComboWithKey<RtxTextureExtentType>(
    "Aliasing Extent Type",
    { {
      { RtxTextureExtentType::DownScaledExtent, "DownScaledExtent" },
      { RtxTextureExtentType::TargetExtent, "TargetExtent" },
      { RtxTextureExtentType::Custom, "Custom" },
  } } );

  static auto aliasingFormatCombo = RemixGui::ComboWithKey<RtxTextureFormatCompatibilityCategory>(
     "Aliasing Format",
     { {
      { RtxTextureFormatCompatibilityCategory::Color_Format_8_Bits, "8 Bits Color Texture" },
      { RtxTextureFormatCompatibilityCategory::Color_Format_16_Bits, "16 Bits Color Texture" },
      { RtxTextureFormatCompatibilityCategory::Color_Format_32_Bits, "32 Bits Color Texture" },
      { RtxTextureFormatCompatibilityCategory::Color_Format_64_Bits, "64 Bits Color Texture" },
      { RtxTextureFormatCompatibilityCategory::Color_Format_128_Bits, "128 Bits Color Texture" },
      { RtxTextureFormatCompatibilityCategory::Color_Format_256_Bits, "256 Bits Color Texture" },
      // All other formats
      { RtxTextureFormatCompatibilityCategory::InvalidFormatCompatibilityCategory, "Not Listed Format" },
     } }
  );

  static auto aliasingImageTypeCombo = RemixGui::ComboWithKey<VkImageType>(
     "Aliasing Image Type",
     { {
      { VK_IMAGE_TYPE_1D, "VK_IMAGE_TYPE_1D" },
      { VK_IMAGE_TYPE_2D, "VK_IMAGE_TYPE_2D" },
      { VK_IMAGE_TYPE_3D, "VK_IMAGE_TYPE_3D" },
     } }
  );

  static auto aliasingImageViewTypeCombo = RemixGui::ComboWithKey<VkImageViewType>(
     "Aliasing Image View Type",
     { {
      { VK_IMAGE_VIEW_TYPE_1D, "VK_IMAGE_VIEW_TYPE_1D" },
      { VK_IMAGE_VIEW_TYPE_1D_ARRAY, "VK_IMAGE_VIEW_TYPE_1D_ARRAY" },
      { VK_IMAGE_VIEW_TYPE_2D, "VK_IMAGE_VIEW_TYPE_2D" },
      { VK_IMAGE_VIEW_TYPE_2D_ARRAY, "VK_IMAGE_VIEW_TYPE_2D_ARRAY" },
      { VK_IMAGE_VIEW_TYPE_3D, "VK_IMAGE_VIEW_TYPE_3D" },
      { VK_IMAGE_VIEW_TYPE_CUBE, "VK_IMAGE_VIEW_TYPE_CUBE" },
      { VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, "VK_IMAGE_VIEW_TYPE_CUBE_ARRAY" },
     } }
  );
#endif

  enum class TerrainMode {
    None,
    TerrainBaker,
    AsDecals,
  };
  static auto terrainModeCombo = RemixGui::ComboWithKey<TerrainMode>(
    "Mode##terrain",
    {
      {        TerrainMode::None,              "None"},
      {TerrainMode::TerrainBaker,     "Terrain Baker"},
      {    TerrainMode::AsDecals, "Terrain-as-Decals"},
  });

  static auto themeCombo = RemixGui::ComboWithKey<ImGUI::Theme>(
    "Mode##theme",
    {
      {ImGUI::Theme::Toolkit,  "Default Theme"},
      {ImGUI::Theme::Legacy,   "Legacy Theme"},
      {ImGUI::Theme::Nvidia,   "NVIDIA Theme"},
  });

  // Styles 
  constexpr ImGuiSliderFlags sliderFlags = ImGuiSliderFlags_AlwaysClamp;
  constexpr ImGuiTreeNodeFlags collapsingHeaderClosedFlags = ImGuiTreeNodeFlags_CollapsingHeader;
  constexpr ImGuiTreeNodeFlags collapsingHeaderFlags = collapsingHeaderClosedFlags | ImGuiTreeNodeFlags_DefaultOpen;
  constexpr ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_AlwaysVerticalScrollbar;
  constexpr ImGuiWindowFlags popupWindowFlags = ImGuiWindowFlags_NoSavedSettings;

  RemixGui::ComboWithKey<UpscalerType>& getUpscalerCombo(DxvkDLSS& dlss, DxvkRayReconstruction& rayReconstruction) {
    if (dlss.supportsDLSS()) {
      return upscalerDLSSCombo;
    } else {
      // Drop DLSS item if unsupported.
      return upscalerNoDLSSCombo;
    }
  }

  bool ImGUI::showRayReconstructionEnable(bool supportsRR) {
    // Only show DLSS-RR option if "showRayReconstructionOption" is set to true.
    bool changed = false;
    bool rayReconstruction = RtxOptions::enableRayReconstruction();
    if (RtxOptions::showRayReconstructionOption()) {
      ImGui::BeginDisabled(!supportsRR);
      changed = RemixGui::Checkbox("Ray Reconstruction", &RtxOptions::enableRayReconstructionObject());

      if (RtxOptions::enableRayReconstruction()) {
        rayReconstructionPresetCombo.getKey(&DxvkRayReconstruction::presetObject());
      }
      ImGui::EndDisabled();
    }

    // Disable DLSS-RR if it's unsupported.
    if (!supportsRR && RtxOptions::enableRayReconstruction()) {
      RtxOptions::enableRayReconstruction.setDeferred(false);
      changed = true;
    }
    return changed;
  }

  ImGUI::ImGUI(DxvkDevice* device)
  : m_device (device)
  , m_gameHwnd   (nullptr)
  , m_about  (new ImGuiAbout)
  , m_splash  (new ImGuiSplash)
  , m_graphGUI  (new RtxGraphGUI) {
    // Set up constant state
    m_rsState.polygonMode       = VK_POLYGON_MODE_FILL;
    m_rsState.cullMode          = VK_CULL_MODE_BACK_BIT;
    m_rsState.frontFace         = VK_FRONT_FACE_CLOCKWISE;
    m_rsState.depthClipEnable   = VK_FALSE;
    m_rsState.depthBiasEnable   = VK_FALSE;
    m_rsState.conservativeMode  = VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT;
    m_rsState.sampleCount       = VK_SAMPLE_COUNT_1_BIT;

    m_blendMode.enableBlending  = VK_TRUE;
    m_blendMode.colorSrcFactor  = VK_BLEND_FACTOR_ONE;
    m_blendMode.colorDstFactor  = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    m_blendMode.colorBlendOp    = VK_BLEND_OP_ADD;
    m_blendMode.alphaSrcFactor  = VK_BLEND_FACTOR_ONE;
    m_blendMode.alphaDstFactor  = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    m_blendMode.alphaBlendOp    = VK_BLEND_OP_ADD;
    m_blendMode.writeMask       = VK_COLOR_COMPONENT_R_BIT
                                | VK_COLOR_COMPONENT_G_BIT
                                | VK_COLOR_COMPONENT_B_BIT
                                | VK_COLOR_COMPONENT_A_BIT;
    
    // the size of the pool is oversized, but it's copied from imgui demo itself.
    VkDescriptorPoolSize pool_sizes[] =
    {
      { VK_DESCRIPTOR_TYPE_SAMPLER, 1000 },
      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1000 },
      { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1000 },
      { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1000 },
      { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1000 },
      { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1000 },
      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1000 },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1000 },
      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1000 },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1000 },
      { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1000 }
    };

    VkDescriptorPoolCreateInfo pool_info = {};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    // ImGUI is currently using a single set per texture, and so we want this to be a big number 
    //  to support displaying texture lists in games that use a lot of textures.
    // See: 'ImGui_ImplDxvk::AddTexture(...)' for more details about how this system works.
    pool_info.maxSets = 10000;
    pool_info.poolSizeCount = std::size(pool_sizes);
    pool_info.pPoolSizes = pool_sizes;

    if (!RtxSharc::checkIsSupported(device)) {
      integrateIndirectModeCombo.removeComboEntry(IntegrateIndirectMode::Sharc);
    }
    if (!NeuralRadianceCache::checkIsSupported(device)) {
      // Remove unsupported option
      integrateIndirectModeCombo.removeComboEntry(IntegrateIndirectMode::NeuralRadianceCache);
    }

    m_device->vkd()->vkCreateDescriptorPool(m_device->handle(), &pool_info, nullptr, &m_imguiPool);

    // Initialize the core structures of ImGui and ImPlot
    m_context = ImGui::CreateContext();
    m_plotContext = ImPlot::CreateContext();

    ImGui::SetCurrentContext(m_context);
    ImPlot::SetCurrentContext(m_plotContext);

    // Setup custom style
    setupStyle();

    // Enable keyboard nav
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    m_capture = new ImGuiCapture(this);

    if (RtxOptions::useNewGuiInputMethod()) {
      m_overlayWin = new GameOverlay("RemixGuiInputSink", this);
    }
  }

  ImGUI::~ImGUI() {
    g_imguiTextureMap.clear();

    ImGui::SetCurrentContext(m_context);
    ImPlot::SetCurrentContext(m_plotContext);

    if(m_init) {
      ImGui_ImplWin32_Shutdown();
    }

    //add the destroy the imgui created structures
    if(m_imguiPool != VK_NULL_HANDLE)
      m_device->vkd()->vkDestroyDescriptorPool(m_device->handle(), m_imguiPool, nullptr);

    if (m_init) {
      // FontView and FontImage will be released by m_fontTextureView and m_fontTexture later
      ImGuiIO& io = ImGui::GetIO();
      ImGui_ImplDxvk::Data* bd = (ImGui_ImplDxvk::Data*) io.BackendRendererUserData;
      bd->FontView = VK_NULL_HANDLE;
      bd->FontImage = VK_NULL_HANDLE;

      ImGui_ImplDxvk::Shutdown();
      m_init = false;
    }

    // Destroy the ImGui and ImPlot context
    ImPlot::DestroyContext(m_plotContext);
    ImGui::DestroyContext(m_context);
  }
  
  void ImGUI::AddTexture(const XXH64_hash_t hash, const Rc<DxvkImageView>& imageView, uint32_t textureFeatureFlags) {
    if (g_imguiTextureMap.find(hash) == g_imguiTextureMap.end()) {
      ImGuiTexture texture;
      texture.imageView = imageView; // Hold a refcount
      texture.texID = VK_NULL_HANDLE;
      texture.textureFeatureFlags = textureFeatureFlags;
      g_imguiTextureMap[hash] = texture;
    }
  }

  void ImGUI::ReleaseTexture(const XXH64_hash_t hash) {
    if (RtxOptions::keepTexturesForTagging()) {
      return;
    }

    // Note: Erase will do nothing if the hash does not exist in the map, and erase it if it is.
    g_imguiTextureMap.erase(hash);
  }

  // DX11_V297_TEXTURE_RELEASE_QUEUE: see dxvk_imgui.h. The queue is the only
  // cross-thread surface; the map itself stays single-threaded.
  static dxvk::mutex g_imguiPendingReleaseMutex;
  static std::vector<XXH64_hash_t> g_imguiPendingTextureReleases;

  void ImGUI::QueueReleaseTexture(const XXH64_hash_t hash) {
    if (hash == 0) {
      return;
    }
    std::lock_guard<dxvk::mutex> lock(g_imguiPendingReleaseMutex);
    g_imguiPendingTextureReleases.push_back(hash);
  }

  static void drainPendingTextureReleases() {
    std::vector<XXH64_hash_t> pending;
    {
      std::lock_guard<dxvk::mutex> lock(g_imguiPendingReleaseMutex);
      if (g_imguiPendingTextureReleases.empty()) {
        return;
      }
      pending.swap(g_imguiPendingTextureReleases);
    }
    // A hash that is still in use (identity inherited by a streaming upgrade
    // of the same asset) is re-added by the next draw's texture promotion, so
    // releasing here is safe even for shared identities.
    for (const XXH64_hash_t hash : pending) {
      ImGUI::ReleaseTexture(hash);
    }
  }

  void ImGUI::SetFogStates(const fast_unordered_cache<FogState>& fogStates, XXH64_hash_t usedFogHash) {
    const std::lock_guard<std::mutex> lock(g_imguiFogMapMutex);
    g_imguiFogMap = fogStates;
    g_usedFogStateHash = usedFogHash;
  }

  bool ImGUI::wndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (m_overlayWin.ptr() != nullptr) {
      m_overlayWin->gameWndProcHandler(hWnd, msg, wParam, lParam);
      return false;
    } else {
      // Note this is the old method for grabbing keyboard/mouse inputs which relies on hooking
      //  the wndproc from the original game, and sending that data across the x86 -> x64 bridge.
      //  We see compatibilities in older applications with this approach that are tricky to resolve.
      //  Favour the new approach `useNewGuiInputMethod` when possible.
      // DX11_V225: return whether ImGui consumed the message so the DX11 in-process
      // swapchain can block it from reaching the game's WndProc.
      return ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam) != 0;
    }
  }

  void ImGUI::showMemoryStats() const {
    if (RtxOptions::Automation::disableDisplayMemoryStatistics()) {
      return;
    }

    // Gather runtime vidmem stats
    VkDeviceSize vidmemSize = 0;
    VkDeviceSize vidmemUsedSize = 0;

    DxvkAdapterMemoryInfo memHeapInfo = m_device->adapter()->getMemoryHeapInfo();
    DxvkMemoryAllocator& memoryManager = m_device->getCommon()->memoryManager();
    const VkPhysicalDeviceMemoryProperties& memoryProperties = memoryManager.getMemoryProperties();

    for (uint32_t i = 0; i < memoryProperties.memoryHeapCount; i++) {
      if (memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
        vidmemSize += memHeapInfo.heaps[i].memoryBudget;
        vidmemUsedSize += memHeapInfo.heaps[i].memoryAllocated;
      }
    }

    // Calculate video memory information

    constexpr float bytesPerMebibyte = 1024.f * 1024.f;
    const VkDeviceSize vidmemFreeSize = vidmemSize - std::min(vidmemUsedSize, vidmemSize);
    const float vidmemTotalSizeMB = (float)((double) vidmemSize / bytesPerMebibyte);
    const float vidmemUsedSizeMB = (float)((double) vidmemUsedSize / bytesPerMebibyte);
    const float vidmemFreeSizeMB = (float)((double) vidmemFreeSize / bytesPerMebibyte);
    const float freeVidMemRatio = (float)std::min((double) vidmemFreeSize / (double) vidmemSize, 1.0);

    // Display video memory information

#ifdef REMIX_DEVELOPMENT
    ImGui::Text("Video Memory Usage: %.f MiB / %.f MiB (%.f MiB free)", vidmemUsedSizeMB, vidmemTotalSizeMB, vidmemFreeSizeMB);
#else
    // Note: Simplify for end users, free memory is usually not as important to list and can just be observed visually with the graph.
    ImGui::Text("Video Memory Usage: %.f MiB / %.f MiB", vidmemUsedSizeMB, vidmemTotalSizeMB);
#endif

    // Note: Map the range [0.1, 0.6] to [0, 1] and clamp outside it to bias and clamp the green->red color transition more.
    const float remappedFreeVidMemRatio = std::max(std::min(freeVidMemRatio + 0.4f, 1.0f) - 0.5f, 0.0f) * 2.0f;
    ImVec4 barColor = ImVec4{ 1.0f, 1.0f, 1.0f, 1.0f };

    ImGui::ColorConvertHSVtoRGB(
      remappedFreeVidMemRatio * 0.32f, 0.717f, 0.704f,
      barColor.x, barColor.y, barColor.z);

    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, barColor);
    ImGui::ProgressBar(vidmemUsedSizeMB / vidmemTotalSizeMB);
    ImGui::PopStyleColor();

    ImGui::TextWrapped("RTX Remix dynamically uses available VRAM to maximize texture quality.");
    
    ImGui::Dummy(ImVec2 { 4, 0 });
  }

  void ImGUI::switchMenu(UIType type, bool force) {
    UIType oldType = RtxOptions::showUI();
    if (oldType == type && !force) {
      return;
    }
    
    if (type == UIType::None) {
      onCloseMenus();
    } else {
      onOpenMenus();
    }

    {
      // Target user layer for UI state changes (this is a user preference)
      RtxOptionLayerTarget layerTarget(RtxOptionEditTarget::User);
      RtxOptions::showUI.setDeferred(type);
    }

    if (RtxOptions::blockInputToGameInUI()) {
      BridgeMessageChannel::get().send("UWM_REMIX_UIACTIVE_MSG",
                                       type != UIType::None ? 1 : 0, 0);
    }
  }
  
  void ImGUI::showMaterialOptions() {
    if (RemixGui::CollapsingHeader("Material Options (optional)", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      if (RemixGui::CollapsingHeader("Legacy Material Defaults", collapsingHeaderFlags)) {
        ImGui::Indent();

        RemixGui::Checkbox("Use Albedo/Opacity Texture (if present)", &LegacyMaterialDefaults::useAlbedoTextureIfPresentObject());
        RemixGui::Checkbox("Ignore Texture Alpha Channel", &LegacyMaterialDefaults::ignoreAlphaChannelObject());
        RemixGui::ColorEdit3("Albedo", &LegacyMaterialDefaults::albedoConstantObject());
        RemixGui::DragFloat("Opacity", &LegacyMaterialDefaults::opacityConstantObject(), 0.01f, 0.f, 1.f);
        RemixGui::ColorEdit3("Emissive Color", &LegacyMaterialDefaults::emissiveColorConstantObject());
        RemixGui::DragFloat("Emissive Intensity", &LegacyMaterialDefaults::emissiveIntensityObject(), 0.01f, 0.01f, FLT_MAX, "%.3f", sliderFlags);
        RemixGui::DragFloat("Roughness", &LegacyMaterialDefaults::roughnessConstantObject(), 0.01f, 0.02f, 1.f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Metallic", &LegacyMaterialDefaults::metallicConstantObject(), 0.01f, 0.0f, 1.f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Anisotropy", &LegacyMaterialDefaults::anisotropyObject(), 0.01f, -1.0f, 1.f, "%.3f", sliderFlags);

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("PBR Material Modifiers", collapsingHeaderFlags)) {
        ImGui::Indent();

        if (RemixGui::CollapsingHeader("Opaque", collapsingHeaderFlags)) {
          ImGui::Indent();

          RemixGui::SliderFloat("Albedo Scale", &OpaqueMaterialOptions::albedoScaleObject(), 0.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Albedo Bias", &OpaqueMaterialOptions::albedoBiasObject(), -1.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Metallic Scale", &OpaqueMaterialOptions::metallicScaleObject(), 0.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Metallic Bias", &OpaqueMaterialOptions::metallicBiasObject(), -1.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Roughness Scale", &OpaqueMaterialOptions::roughnessScaleObject(), 0.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Roughness Bias", &OpaqueMaterialOptions::roughnessBiasObject(), -1.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Normal Strength##1", &OpaqueMaterialOptions::normalIntensityObject(), -10.0f, 10.f, "%.3f", sliderFlags);

          RemixGui::Checkbox("Enable dual-layer animated water normal for Opaque", &OpaqueMaterialOptions::layeredWaterNormalEnableObject());

          if (OpaqueMaterialOptions::layeredWaterNormalEnable()) {
            ImGui::TextWrapped("Animated water with Opaque material is dependent on the original draw call animating using a texture transform.");
            RemixGui::SliderFloat2("Layered Motion Direction", &OpaqueMaterialOptions::layeredWaterNormalMotionObject(), -1.0f, 1.0f, "%.3f", sliderFlags);
            RemixGui::SliderFloat("Layered Motion Scale", &OpaqueMaterialOptions::layeredWaterNormalMotionScaleObject(), -10.0f, 10.0f, "%.3f", sliderFlags);
            RemixGui::SliderFloat("LOD bias", &OpaqueMaterialOptions::layeredWaterNormalLodBiasObject(), 0.0f, 16.0f, "%.3f", sliderFlags);
          }

          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Translucent", collapsingHeaderFlags)) {
          ImGui::Indent();

          RemixGui::SliderFloat("Transmit. Color Scale", &TranslucentMaterialOptions::transmittanceColorScaleObject(), 0.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Transmit. Color Bias", &TranslucentMaterialOptions::transmittanceColorBiasObject(), -1.0f, 1.f, "%.3f", sliderFlags);
          RemixGui::SliderFloat("Normal Strength##2", &TranslucentMaterialOptions::normalIntensityObject(), -10.0f, 10.f, "%.3f", sliderFlags);
          RemixGui::DragFloat("IOR Scale", &TranslucentMaterialOptions::refractiveIndexScaleObject(), 0.01f, 0.1f, 3.0f);

          RemixGui::Checkbox("Enable dual-layer animated water normal for Translucent", &TranslucentMaterialOptions::animatedWaterEnableObject());
          if (TranslucentMaterialOptions::animatedWaterEnable()) {
            ImGui::TextWrapped("Animated water with Translucent materials will animate using Remix animation time.");

            RemixGui::SliderFloat2("Primary Texcoord Velocity", &TranslucentMaterialOptions::animatedWaterPrimaryNormalMotionObject(), -0.5f, 0.5f, "%.3f", sliderFlags);
            RemixGui::SliderFloat2("Secondary Normal Texcoord Velocity", &TranslucentMaterialOptions::animatedWaterSecondaryNormalMotionObject(), -0.5f, 0.5f, "%.3f", sliderFlags);
            RemixGui::SliderFloat("Secondary Normal LOD bias", &TranslucentMaterialOptions::animatedWaterSecondaryNormalLodBiasObject(), 0.0f, 16.0f, "%.3f", sliderFlags);
          }
          ImGui::Unindent();
        }

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("PBR Material Overrides", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        if (RemixGui::CollapsingHeader("Opaque", collapsingHeaderFlags)) {
          ImGui::Indent();

          RemixGui::Checkbox("Enable Thin-Film Layer", &OpaqueMaterialOptions::enableThinFilmOverrideObject());

          if (OpaqueMaterialOptions::enableThinFilmOverride()) {
            RemixGui::SliderFloat("Thin Film Thickness", &OpaqueMaterialOptions::thinFilmThicknessOverrideObject(), 0.0f, OPAQUE_SURFACE_MATERIAL_THIN_FILM_MAX_THICKNESS, "%.1f nm", sliderFlags);
          }

          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Translucent", collapsingHeaderFlags)) {
          ImGui::Indent();

          RemixGui::Checkbox("Enable Diffuse Layer", &TranslucentMaterialOptions::enableDiffuseLayerOverrideObject());

          ImGui::Unindent();
        }

        ImGui::Unindent();
      }

      ImGui::Unindent();
    }
  }

  // DX11_V270_MENU_TOGGLE_DEBOUNCE
  bool ImGUI::consumeMenuToggleHotkey() {
    using namespace std::chrono;
    // 200ms: comfortably longer than the cross-path duplication window (the
    // three paths fire within the same or adjacent frames, ~16-33ms apart),
    // yet short enough not to block an intentional rapid re-toggle.
    constexpr uint64_t kDebounceMs = 200;
    static dxvk::mutex s_mutex;
    static uint64_t s_lastToggleMs = 0;
    const uint64_t nowMs = static_cast<uint64_t>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    std::lock_guard<dxvk::mutex> lock(s_mutex);
    if (s_lastToggleMs != 0 && nowMs - s_lastToggleMs < kDebounceMs) {
      return false;
    }
    s_lastToggleMs = nowMs;
    return true;
  }

  void ImGUI::toggleMenuFromHotkey() {
    if (!consumeMenuToggleHotkey()) {
      return;
    }
    const UIType next = (RtxOptions::showUI() != UIType::None)
      ? UIType::None
      : (RtxOptions::defaultToAdvancedUI() ? UIType::Advanced : UIType::Basic);
    switchMenu(next, true);
  }

  void ImGUI::processHotkeys() {
    auto& io = ImGui::GetIO();

    if (checkHotkeyState(RtxOptions::remixMenuKeyBinds())) {
      toggleMenuFromHotkey();
    }


    // Toggle ImGUI mouse cursor. Alt-Del
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Delete))) {
      RtxOptions::showUICursor.setDeferred(!RtxOptions::showUICursor());
    }

    // Toggle input blocking. Alt-Backspace
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Backspace))) {
      RtxOptions::blockInputToGameInUI.setDeferred(!RtxOptions::blockInputToGameInUI());
    }
  }

  void ImGUI::update(const Rc<DxvkContext>& ctx) {
    // DX11_V297_TEXTURE_RELEASE_QUEUE: retire textures destroyed by the game
    // since the last frame (single-threaded map, hence drained here). With
    // rtx.keepTexturesForTagging enabled, ReleaseTexture keeps the entries.
    drainPendingTextureReleases();

    ImGui_ImplDxvk::NewFrame();
    ImGui_ImplWin32_NewFrame();

    // DX11_V270_UI_DISPLAY_MATCHES_SURFACE: ImGui_ImplWin32_NewFrame just set
    // io.DisplaySize to the game WINDOW client rect, but the menu is
    // composited into the RT surface (m_renderSurfaceExtent) and object
    // picking rescales clicks against the RT target extent. When the window
    // rect diverges from the surface (DPI scaling, windowed mode, internal
    // render-scale), the menu and every click landed on the wrong region -
    // "raytracer reading the wrong viewport" + "can't select in the
    // viewport". Force ImGui's coordinate space to BE the render surface so
    // the whole chain (layout, compositing viewport, pick rescale) is
    // consistent in render-target space.
    if (m_renderSurfaceExtent.width > 0u && m_renderSurfaceExtent.height > 0u) {
      ImGui::GetIO().DisplaySize =
        ImVec2((float) m_renderSurfaceExtent.width, (float) m_renderSurfaceExtent.height);
    }

    ImGui::NewFrame();

    // DX11_V225: clear the per-frame Remix-menu hotkey latch at the start of each
    // frame so the DX11 in-process WndProc paths can toggle the menu once per press.
    m_remixMenuHotkeyLatched = false;

    processHotkeys();
    updateQuickActions(ctx);

    m_splash->update(m_largeFont);

    m_about->update(ctx);
    
    m_capture->update(ctx);

    showDebugVisualizations(ctx);

    const auto showUI = RtxOptions::showUI();
    if (showUI == UIType::Advanced) {
      showMainMenu(ctx);

      // Uncomment to see the ImGUI demo, good reference!  Also, need to undefine IMGUI_DISABLE_DEMO_WINDOWS (in "imconfig.h")
      //ImGui::ShowDemoWindow();
    } else if (showUI == UIType::Basic) {
      showUserMenu(ctx);
    }
    
    // Render any blocked edit popup warnings
    RemixGui::RenderRtxOptionBlockedEditPopup();

    // Note: Only display the latency stats window when the Advanced UI is active as the Basic UI acts as a modal which blocks other
    // windows from being interacted with.
    if (showUI == UIType::Advanced && m_reflexLatencyStatsOpen) {
      showReflexLatencyStats();
    }

    if (showUI == UIType::None) {
      ImGui::CloseCurrentPopup();
      ImGui::GetIO().MouseDrawCursor = false;
    } else {
      if (RtxOptions::showUICursor()) {
        ImGui::GetIO().MouseDrawCursor = true;
        // Force display counter into invisible state
        while (ShowCursor(FALSE) >= 0) { }
      } else {
        // Force display counter into visible state
        while (ShowCursor(TRUE) < 0) {  }
      }
    }

    showHudMessages(ctx);

#ifdef REMIX_DEVELOPMENT
    // Show visual indicator when crash hotkey is armed
    if (RtxOptions::enableCrashHotkey()) {
      const auto crashHotkeyStr = buildKeyBindDescriptorString(RtxOptions::crashHotkey());
      const auto warningText = str::format("!! CRASH HOTKEY ARMED (", crashHotkeyStr, ") !!");
      const ImVec2 textSize = ImGui::CalcTextSize(warningText.c_str());
      const ImGuiViewport* viewport = ImGui::GetMainViewport();
      const ImVec2 textPos(viewport->Size.x - textSize.x - 10.0f, 10.0f);
      ImGui::GetForegroundDrawList()->AddText(textPos, IM_COL32(255, 50, 50, 255), warningText.c_str());
    }
#endif

    ImGui::Render();
  }

  void ImGUI::updateQuickActions(const Rc<DxvkContext>& ctx) {
#ifdef REMIX_DEVELOPMENT
    enum RtxQuickAction : uint32_t {
      kOriginal = 0,
      kRtxOnEnhanced,
      kRtxOn,
      kCount
    };

    auto common = ctx->getCommonObjects();
    static RtxQuickAction sQuickAction = common->getSceneManager().areAllReplacementsLoaded() ? RtxQuickAction::kRtxOnEnhanced : RtxQuickAction::kRtxOn;

    if (ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_KeypadAdd))) {
      sQuickAction = (RtxQuickAction) ((sQuickAction + 1) % RtxQuickAction::kCount);

      // Skip over the enhancements quick option if no replacements are loaded
      if(!common->getSceneManager().areAllReplacementsLoaded() && sQuickAction == RtxQuickAction::kRtxOnEnhanced)
        sQuickAction = (RtxQuickAction) ((sQuickAction + 1) % RtxQuickAction::kCount);

      switch (sQuickAction) {
      case RtxQuickAction::kOriginal:
        RtxOptions::enableRaytracing.setDeferred(false);
        RtxOptions::enableReplacementLights.setDeferred(false);
        RtxOptions::enableReplacementMaterials.setDeferred(false);
        RtxOptions::enableReplacementMeshes.setDeferred(false);
        break;
      case RtxQuickAction::kRtxOnEnhanced:
        RtxOptions::enableRaytracing.setDeferred(true);
        RtxOptions::enableReplacementLights.setDeferred(true);
        RtxOptions::enableReplacementMaterials.setDeferred(true);
        RtxOptions::enableReplacementMeshes.setDeferred(true);
        break;
      case RtxQuickAction::kRtxOn:
        RtxOptions::enableRaytracing.setDeferred(true);
        RtxOptions::enableReplacementLights.setDeferred(false);
        RtxOptions::enableReplacementMaterials.setDeferred(false);
        RtxOptions::enableReplacementMeshes.setDeferred(false);
        break;
      case RtxQuickAction::kCount:
        assert(false && "invalid RtxQuickAction::kCount in ImGUI::updateQuickActions");
        break;
      }
    }
#endif
  }


  void ImGUI::showDebugVisualizations(const Rc<DxvkContext>& ctx) {
    auto common = ctx->getCommonObjects();
    common->getSceneManager().getLightManager().showImguiDebugVisualization();
  }

  void ImGUI::showMainMenu(const Rc<DxvkContext>& ctx) {
    // Target rtx.conf layer for developer menu changes
    RtxOptionLayerTarget layerTarget(RtxOptionEditTarget::User);

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(m_windowOnRight ? viewport->Size.x - m_windowWidth : 0.f, viewport->Pos.y));
    ImGui::SetNextWindowSize(ImVec2(m_windowWidth, viewport->Size.y));

    // Remember switch state first, the switch UI when the curent window is finished.
    int switchUI = -1;
    bool advancedMenuOpen = RtxOptions::showUI() == UIType::Advanced;

    if (ImGui::Begin("RTX Remix Developer Menu", &advancedMenuOpen, windowFlags)) {
      // Begin handles window resize so this is fine. Do not set m_windowWidth after tabs so that tabs can modify the width
      m_windowWidth = ImGui::GetWindowWidth();

      if (ImGui::Button("Graphics Settings Menu", ImVec2(ImGui::GetContentRegionAvail().x * 0.5f, 0))) {
        switchUI = (int) UIType::Basic;
      }

      ImGui::SameLine();
      RemixGui::Checkbox("Default Menu", &RtxOptions::defaultToAdvancedUIObject());
      
      RemixGui::Separator();

      const static ImGuiTabBarFlags tab_bar_flags = ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_NoCloseWithMiddleMouseButton;
      const static ImGuiTabItemFlags tab_item_flags = ImGuiTabItemFlags_NoCloseWithMiddleMouseButton;

      // Tab Bar
      if (ImGui::BeginTabBar("Developer Tabs", tab_bar_flags)) {
        for (int n = 0; n < kTab_Count; n++) {
          auto tabItemFlags = tab_item_flags;
          if(n == m_triggerTab) {
            tabItemFlags |= ImGuiTabItemFlags_SetSelected;
            m_triggerTab = kTab_Count;
          }
          if (ImGui::BeginTabItem(tabNames[n], nullptr, tabItemFlags)) {
            const Tabs tab = (Tabs) n;
            switch (tab) {
            case kTab_Rendering:
              showRenderingSettings(ctx);
              break;
            case kTab_Setup:
              showSetupWindow(ctx);
              break;
            case kTab_Enhancements:
              showEnhancementsWindow(ctx);
              break;
            case kTab_About:
              m_about->show(ctx);
              break;
            case kTab_Development:
              showDevelopmentSettings(ctx);
              break;
            case kTab_Count:
              assert(false && "kTab_Count hit in ImGUI::showMainMenu");
              break;
            }
            m_curTab = tab;
            ImGui::EndTabItem();
          }
        }

        if (ImGui::TabItemButton(m_windowOnRight ? "<<" : ">>")) {
          m_windowOnRight = !m_windowOnRight;
        }

        ImGui::EndTabBar();
      }
    }

    ImGui::Dummy(ImVec2(0, 2));
    RemixGui::Separator();
    ImGui::Dummy(ImVec2(0, 2));

    // Get layer pointers and check for unsaved changes
    RtxOptionLayer* rtxConfLayer = RtxOptionLayer::getRtxConfLayer();
    RtxOptionLayer* userLayer = const_cast<RtxOptionLayer*>(RtxOptionLayer::getUserLayer());
    const bool rtxHasUnsaved = rtxConfLayer && rtxConfLayer->hasUnsavedChanges();
    const bool userHasUnsaved = userLayer && userLayer->hasUnsavedChanges();
    
    // ============================================================================
    // Settings Management Section
    // ============================================================================
    if (RemixGui::CollapsingHeader("Settings Management", ImGuiTreeNodeFlags_DefaultOpen)) {

      // --- User Config Layer (higher priority, shown first) ---
      ImGui::Text("User Settings (user.conf):");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("All settings edited in either menu are saved to user.conf,\n"
          "including Kenshi settings and developer settings.");
      }
      if (userHasUnsaved) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.0f, 1.0f), "(unsaved changes)");
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Changes have been made since the user.conf file was last saved.");
        }
      }

      // Show unsaved changes in a CollapsingHeader
      if (userHasUnsaved && userLayer) {
        if (RemixGui::CollapsingHeader("View Changes##User")) {
          ImGui::Indent();
          OptionLayerUI::RenderOptions renderOpts;
          renderOpts.uniqueId = "##UserLayerList";
          OptionLayerUI::renderToImGui(userLayer, renderOpts);
          ImGui::Unindent();
        }
      }
      
      OptionLayerUI::renderLayerButtons(userLayer, "User");

      ImGui::Separator();

      // --- Create .conf file for Logic ---
      ImGui::Text("Create .conf file for Logic:");
      ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "(Only unsaved User Settings changes will be exported)");
      static char exportFileName[512] = "exported_rtx.conf";
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 100);
      ImGui::InputText("##ExportFileName", exportFileName, IM_ARRAYSIZE(exportFileName));
      ImGui::SameLine();
      ImGui::BeginDisabled(!userHasUnsaved);
      if (ImGui::Button("Create", ImVec2(-1, 0))) {
        if (userLayer) {
          std::string exportPath(exportFileName);
          userLayer->exportUnsavedChanges(exportPath);
        }
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (userHasUnsaved) {
          ImGui::SetTooltip("Create a .conf file containing only the unsaved changes from user.conf.\nIf the file already exists, changes will be merged into it.");
        } else {
          ImGui::SetTooltip("No unsaved changes in user.conf to export.");
        }
      }
      ImGui::EndDisabled();

    }

    ImGui::Spacing();

    // --- Bottom Buttons ---
    const float buttonWidth = ImGui::GetContentRegionAvail().x / 2 - (ImGui::GetStyle().ItemSpacing.x / 2);
    const bool anyUnsavedChanges = rtxHasUnsaved || userHasUnsaved;
    ImGui::BeginDisabled(!anyUnsavedChanges);
    if (ImGui::Button("Revert All Unsaved Changes", ImVec2(buttonWidth, 0))) {
      // Reload all layers that have unsaved changes
      if (rtxConfLayer && rtxConfLayer->hasUnsavedChanges()) {
        rtxConfLayer->reload();
      }
      if (userLayer && userLayer->hasUnsavedChanges()) {
        userLayer->reload();
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (anyUnsavedChanges) {
        ImGui::SetTooltip("Reload rtx.conf and user.conf from disk,\ndiscarding all unsaved changes in both layers.");
      } else {
        ImGui::SetTooltip("No unsaved changes to revert.");
      }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Hide UI", ImVec2(buttonWidth, 0))) {
      switchUI = (int) UIType::None;
    }

    RemixGui::TextCentered("[Alt + Del] Toggle cursor        [Alt + Backspace] Toggle game input");
    ImGui::End();

    // Close via titlebar close button
    if (!advancedMenuOpen) {
      switchUI = (int) UIType::None;
    }

    if (switchUI >= 0) {
      switchMenu((UIType) switchUI);
    }
  }

  struct HudMessage {
    HudMessage(const std::string& text, const std::optional<std::string>& subText) : text{ text }, subText{ subText } {}

    std::string text;
    std::optional<std::string> subText;
  };

  void ImGUI::showHudMessages(const Rc<DxvkContext>& ctx) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    auto common = ctx->getCommonObjects();
    const auto& pipelineManager = common->pipelineManager();

    std::vector<HudMessage> hudMessages;

    // Add Shader Compilation HUD messages

    uint32_t asyncShaderCompilationCount = 0;
    if (RtxOptions::Shader::enableAsyncCompilation()) {
      asyncShaderCompilationCount = pipelineManager.remixShaderCompilationCount();
    }

    if (RtxOptions::Shader::enableAsyncCompilationUI() && asyncShaderCompilationCount > 0) {
      const auto compilationText = str::format("Compiling shaders (", asyncShaderCompilationCount, " remaining)");

      hudMessages.emplace_back(std::move(compilationText), "This may take some time if shaders are not cached yet.\nRemix will not render properly until compilation is finished.");
    }

    // Add Enhancement Loading HUD messages

    const auto replacementStates = common->getSceneManager().getReplacementStates();
    std::string replacementLoadingSubtext;
    std::uint32_t loadingReplacementStateCount{ 0U };

    for (std::size_t i{ 0U }; i < replacementStates.size(); ++i) {
      auto&& replacementState = replacementStates[i];

      // Add a newline when reporting on more than one mod in a loading state

      if (loadingReplacementStateCount != 0) {
        replacementLoadingSubtext += '\n';
      }

      // Hide individual mod progress messages beyond a requested amount
      // Note: This ensures if for some reason there are a significant amount of mods in place that the screen will not be filled with progress hud messages.

      constexpr std::size_t maxModProgressCount{ 4 };

      if (loadingReplacementStateCount >= maxModProgressCount) {
        replacementLoadingSubtext += str::format(replacementStates.size() - maxModProgressCount, " more hidden...");

        break;
      }

      // Set the progress message if the mod is in a loading state and increment the number of currently loading mods

      switch (replacementState.progressState) {
      case Mod::ProgressState::OpeningUSD: replacementLoadingSubtext += str::format("Opening USD"); break;
      case Mod::ProgressState::ProcessingMaterials: replacementLoadingSubtext += str::format("Processing Materials (", replacementState.progressCount, " processed)"); break;
      case Mod::ProgressState::ProcessingMeshes: replacementLoadingSubtext += str::format("Processing Meshes (", replacementState.progressCount, " processed)"); break;
      case Mod::ProgressState::ProcessingLights: replacementLoadingSubtext += str::format("Processing Lights (", replacementState.progressCount, " processed)"); break;
      default: break;
      }

      if (
        replacementState.progressState == Mod::ProgressState::OpeningUSD ||
        replacementState.progressState == Mod::ProgressState::ProcessingMaterials ||
        replacementState.progressState == Mod::ProgressState::ProcessingMeshes ||
        replacementState.progressState == Mod::ProgressState::ProcessingLights
      ) {
        ++loadingReplacementStateCount;
      }
    }

    assert((loadingReplacementStateCount == 0U) == replacementLoadingSubtext.empty());

    if (loadingReplacementStateCount != 0U) {
      hudMessages.emplace_back("Loading enhancements", replacementLoadingSubtext);
    }

    // Draw Hud Messages

    if (!hudMessages.empty()) {
      // Reset Hud Message time if needed
      // Note: This is done to minimize any potential precision issues if the game is left running for a long time.
      // Not the best solution ever, ideally just accumulating time with delta time passed in would probably be better
      // rather than querying the OS for timestamps, but getting delta time in the ImGui system is rather annoying, so
      // this is fine for now as this code isn't performance-critical anyways.

      const auto currentTime = std::chrono::steady_clock::now();

      if (!m_hudMessageTimeReset) {
        m_hudMessageStartTime = currentTime;
        m_hudMessageTimeReset = true;
      }

      // Calculate the length of the animated dot sequence based on the current time

      const auto hudMessageDisplayDuration{ currentTime - m_hudMessageStartTime };
      const auto hudMessageDisplayMilliseconds{
        std::chrono::duration_cast<std::chrono::milliseconds>(hudMessageDisplayDuration).count()
      };
      // Note: Generates a looping set of values in the range [1, 3] based on the time and the duration of each dot.
      const auto dotSequenceLength{ (hudMessageDisplayMilliseconds / hudMessageAnimatedDotDurationMilliseconds()) % 3 + 1 };

      ImGui::SetNextWindowPos(ImVec2(0, viewport->Size.y), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
      // Note: 368 pixels chosen as a minimum width for the message box width to ensure the current length of text has enough space
      // to render an animated dot sequence without causing the width of the window to change, as this is visually distracting.
      // If longer message box text fields are ever desired than the current ones, this number will have to be updated.
      // Hack: Currently ImGui does not properly respect the window size constraints when ImGuiWindowFlags_AlwaysAutoResize is set.
      // This call should be using the size constraints (368, -1), (-1, -1) as -1 indicates "don't care" (and we only care about setting
      // a minimum width), but for some reason that does not work as reported by this bug: https://github.com/ocornut/imgui/issues/2629
      ImGui::SetNextWindowSizeConstraints(ImVec2(368.0f, 0.0f), ImVec2(1000.0f, 1000.0f));
      ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.5f, 0.2f, 0.2f, 0.35f));

      const ImGuiWindowFlags hud_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
      if (ImGui::Begin("HUD", nullptr, hud_flags)) {
        for (std::size_t i{ 0U }; i < hudMessages.size(); ++i) {
          auto&& message{ hudMessages[i] };

          // Append the animated dot sequence to the message main text

          constexpr auto dotSequence{ "..." };
          std::string animatedMessageText{ message.text };

          animatedMessageText.append(dotSequence, dotSequenceLength);

          // Add a large main text and smaller sub text for each message

          ImGui::PushFont(m_largeFont);
          ImGui::Text(animatedMessageText.c_str());
          ImGui::PopFont();

          if (message.subText) {
            ImGui::Text(message.subText->c_str());
          }

          // Add a seperator between messages

          if (i != hudMessages.size() - 1) {
            RemixGui::Separator();
          }
        }
      }

      ImGui::PopStyleColor();
      ImGui::End();
    } else {
      // Note: Indicate that the Hud Message time will need to be reset the next time it is used.
      m_hudMessageTimeReset = false;
    }
  }

  void ImGUI::showDevelopmentSettings(const Rc<DxvkContext>& ctx) {
    ImGui::PushItemWidth((largeUiMode() ? m_largeWindowWidgetWidth : m_regularWindowWidgetWidth) + 50.0f);
    if (ImGui::Button("Take Screenshot")) {
      RtxContext::triggerScreenshot();
    }

    RemixGui::SetTooltipToLastWidgetOnHover("Screenshot will be dumped to, '<exe-dir>/Screenshots'");

    ImGui::SameLine(200.f);
    RemixGui::Checkbox("Include G-Buffer", &RtxOptions::captureDebugImageObject());

    RemixGui::Separator();
        
#ifdef REMIX_DEVELOPMENT
    { // Recompile Shaders button and its status information (Only available for Development Remix builds)
      const auto& shaderManager{ ShaderManager::getInstance() };
      const auto shaderReloadPhase{ shaderManager->getShaderReloadPhase() };
      const auto lastShaderReloadStatus{ shaderManager->getLastShaderReloadStatus() };

      // Note: Only allow the Recompile Shaders button to function if a shader recompile is not currently in progress (be
      // it one manually initiated by the user, or something automatic from the live shader edit mode).
      ImGui::BeginDisabled(shaderReloadPhase != ShaderManager::ShaderReloadPhase::Idle);

      if (ImGui::Button("Recompile Shaders")) {
        shaderManager->requestReloadShaders();
      }

      ImGui::EndDisabled();

      ImGui::SameLine(200.f);
      RemixGui::Checkbox("Live shader edit mode", &RtxOptions::Shader::useLiveEditModeObject());

      const char* shaderReloadPhaseText;
      const char* lastShaderReloadStatusText;
      ImVec4 shaderReloadPhaseTextColor;
      ImVec4 lastShaderReloadStatusTextColor;

      switch (shaderReloadPhase) {
      default: assert(false); [[fallthrough]];
      case ShaderManager::ShaderReloadPhase::Idle:
        shaderReloadPhaseText = "Idle";
        shaderReloadPhaseTextColor = ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
        break;
      case ShaderManager::ShaderReloadPhase::SPIRVRecompilation:
        shaderReloadPhaseText = "Working (SPIR-V Recompilation)";
        shaderReloadPhaseTextColor = ImVec4(0.73f, 0.87f, 0.54f, 1.0f);
        break;
      case ShaderManager::ShaderReloadPhase::ShaderRecreation:
        shaderReloadPhaseText = "Working (Shader Recreation)";
        shaderReloadPhaseTextColor = ImVec4(0.73f, 0.87f, 0.54f, 1.0f);
        break;
      }

      switch (lastShaderReloadStatus) {
      default: assert(false); [[fallthrough]];
      case ShaderManager::ShaderReloadStatus::Unknown:
        lastShaderReloadStatusText = "N/A";
        lastShaderReloadStatusTextColor = ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
        break;
      case ShaderManager::ShaderReloadStatus::Failure:
        lastShaderReloadStatusText = "Failure";
        lastShaderReloadStatusTextColor = ImVec4(0.83f, 0.32f, 0.32f, 1.0f);
        break;
      case ShaderManager::ShaderReloadStatus::Success:
        lastShaderReloadStatusText = "Success";
        lastShaderReloadStatusTextColor = ImVec4(0.44f, 0.81f, 0.42f, 1.0f);
        break;
      }

      ImGui::TextUnformatted("Shader Reload Phase:");
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Text, shaderReloadPhaseTextColor);
      ImGui::TextUnformatted(shaderReloadPhaseText);
      ImGui::PopStyleColor();

      ImGui::TextUnformatted("Last Shader Reload Status:");
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Text, lastShaderReloadStatusTextColor);
      ImGui::TextUnformatted(lastShaderReloadStatusText);
      ImGui::PopStyleColor();
    }

    ImGui::Separator();

    { // Crash Hotkey Feature - allows triggering a deliberate crash for testing crash handling
      const bool isArmed = RtxOptions::enableCrashHotkey();
      
      // Use warning color when armed to make it visually distinct
      if (isArmed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
      }
      
      // ImGui::Checkbox returns true when the checkbox state changes
      const bool changed = RemixGui::Checkbox("Arm Crash Hotkey", &RtxOptions::enableCrashHotkeyObject());
      
      if (isArmed) {
        ImGui::PopStyleColor();
      }
      
      const auto crashHotkeyStr = buildKeyBindDescriptorString(RtxOptions::crashHotkey());
      RemixGui::SetTooltipToLastWidgetOnHover(
        str::format("When armed, pressing ", crashHotkeyStr, " will trigger a deliberate crash.\n"
        "Useful for testing crash handling, crash dumps, and crash reporting.\n"
        "A red warning indicator will appear on screen while armed.").c_str());
      
      // Log state changes for crash dump analysis
      if (changed) {
        const bool nowArmed = RtxOptions::enableCrashHotkey();
        if (nowArmed) {
          Logger::warn(str::format("Crash hotkey ARMED - press ", crashHotkeyStr, " to trigger crash"));
        } else {
          Logger::warn("Crash hotkey disarmed");
        }
      }
    }
#endif

    RemixGui::Separator();

    showVsyncOptions(false);

    // Render GUI for memory profiler here
    GpuMemoryTracker::renderGui();

    if (RemixGui::CollapsingHeader("Camera", collapsingHeaderFlags)) {
      ImGui::Indent();

      RtCamera::showImguiSettings();

      if (RemixGui::CollapsingHeader("Manager", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Log Main Camera Updates", &CameraManager::logMainCameraUpdatesObject());
        ImGui::Unindent();
      }

      {
        ImGui::PushID("CameraInfos");
        auto& cameraManager = ctx->getCommonObjects()->getSceneManager().getCameraManager();
        if (RemixGui::CollapsingHeader("Types", collapsingHeaderClosedFlags)) {
          ImGui::Indent();
          constexpr static std::pair<CameraType::Enum, const char*> cameras[] = {
            { CameraType::Main,             "Main" },
            { CameraType::ViewModel,        "ViewModel" },
            { CameraType::Portal0,          "Portal0" },
            { CameraType::Portal1,          "Portal1" },
            { CameraType::Sky,              "Sky" },
            { CameraType::RenderToTexture,  "RenderToTexture" },
          };
          // C++20: should be static_assert with std::ranges::find_if
          assert(
            std::find_if(
              std::begin(cameras),
              std::end(cameras),
              [](const auto& p) { return p.first == CameraType::Unknown; })
            == std::end(cameras));
          static_assert(std::size(cameras) == CameraType::Count - 1);

          static auto printCamera = [](const char* name, const RtCamera* c) {
            if (RemixGui::CollapsingHeader(name, collapsingHeaderFlags)) {
              ImGui::Indent();
              if (c) {
                ImGui::Text("Position: %.2f %.2f %.2f", c->getPosition().x, c->getPosition().y, c->getPosition().z);
                ImGui::Text("Direction: %.2f %.2f %.2f", c->getDirection().x, c->getDirection().y, c->getDirection().z);
                ImGui::Text("Vertical FOV: %.1f", c->getFov() * kRadiansToDegrees);
                ImGui::Text("Near / Far plane: %.1f / %.1f", c->getNearPlane(), c->getFarPlane());
                ImGui::Text("Projection Handedness: %s", c->isLHS() ? "Left-handed" : "Right-handed");
                ImGui::Text("Overall Handedness: %s", c->isLHS() ^ isMirrorTransform(c->getViewToWorld(false))   ? "Left-handed" : "Right-handed");
              } else {
                ImGui::Text("Position: -");
                ImGui::Text("Direction: -");
                ImGui::Text("Vertical FOV: -");
                ImGui::Text("Near / Far plane: -");
                ImGui::Text("-");
                ImGui::Text("-");
              }
              ImGui::Unindent();
            }
          };

          for (const auto& [type, name] : cameras) {
            printCamera(name, cameraManager.isCameraValid(type) ? &cameraManager.getCamera(type) : nullptr);
          }
          ImGui::Unindent();
        }
        ImGui::PopID();
      }

      if (RemixGui::CollapsingHeader("Camera Animation", collapsingHeaderClosedFlags)) {
        RemixGui::Checkbox("Animate Camera", &RtxOptions::shakeCameraObject());
        cameraAnimationModeCombo.getKey(&RtxOptions::cameraAnimationModeObject());
        RemixGui::DragFloat("Animation Amplitude", &RtxOptions::cameraAnimationAmplitudeObject(), 0.1f, 0.f, 1000.f, "%.2f", sliderFlags);
        RemixGui::DragInt("Shake Period", &RtxOptions::cameraShakePeriodObject(), 0.1f, 1, 100, "%d", sliderFlags);
      }

      if (RemixGui::CollapsingHeader("Advanced", collapsingHeaderClosedFlags)) {

        RemixGui::Checkbox("Portals: Camera History Correction", &RtxOptions::rayPortalCameraHistoryCorrectionObject());
        RemixGui::Checkbox("Portals: Camera In-Between Portals Correction", &RtxOptions::rayPortalCameraInBetweenPortalsCorrectionObject());

        if (RtxOptions::rayPortalCameraInBetweenPortalsCorrection()) {
          ImGui::Indent();

          RemixGui::DragFloat("Portals: Camera In-Between Portals Correction Threshold", &RtxOptions::rayPortalCameraInBetweenPortalsCorrectionThresholdObject(), 0.01f, 0.0f, FLT_MAX, "%.3f", sliderFlags);

          ImGui::Unindent();
        }

        RemixGui::Checkbox("Skip Objects Rendered with Unknown Camera", &RtxOptions::skipObjectsWithUnknownCameraObject());

        RemixGui::Checkbox("Override Near Plane (if less than original)", &RtxOptions::enableNearPlaneOverrideObject());
        ImGui::BeginDisabled(!RtxOptions::enableNearPlaneOverride());
        RemixGui::DragFloat("Desired Near Plane Distance", &RtxOptions::nearPlaneOverrideObject(), 0.01f, 0.0001f, FLT_MAX, "%.3f");
        ImGui::EndDisabled();
      }
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Camera Sequence", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      RtCameraSequence::getInstance()->showImguiSettings();
      ImGui::Unindent();
    }

    // DX11_V292_PRECOMPILER_WIDGET: Fossilize / Steam-precache-style
    // on-demand shader precompilation with visible progress. "Precompile
    // cached shaders" recompiles everything the game has ever created (plus
    // anything the boot scan harvested); "Deep scan" additionally re-reads
    // the game's own data files with a generous budget to collect shaders
    // the game has not created yet this session.
    if (RemixGui::CollapsingHeader("Shader Precompiler", collapsingHeaderFlags)) {
      ImGui::Indent();

      const RtxShaderPrecompiler::Status precompiler = RtxShaderPrecompiler::status();
      const uint32_t pendingPipelines =
        m_device->getCommon()->pipelineManager().shaderCompilationCount();

      ImGui::TextUnformatted("Compiles every shader the game has used, or that a deep scan");
      ImGui::TextUnformatted("finds inside the game's files, before gameplay stalls on them.");
      ImGui::Separator();
      ImGui::Text("Cached shaders on disk:    %u", precompiler.cachedShadersOnDisk);
      ImGui::Text("Compiled this session:     %u  (rejected: %u)",
        precompiler.loadedShaders, precompiler.rejectedShaders);
      ImGui::Text("Pipelines still compiling: %u", pendingPipelines);

      switch (precompiler.phase) {
        case RtxShaderPrecompiler::Phase::Scanning: {
          const float fraction = precompiler.scanFilesTotal > 0u
            ? float(precompiler.scanFilesExamined) / float(precompiler.scanFilesTotal)
            : 0.0f;
          ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f));
          ImGui::Text("Scanning game files: %u / %u  (new shaders found: %u)",
            precompiler.scanFilesExamined, precompiler.scanFilesTotal,
            precompiler.scanNewShaders);
          break;
        }
        case RtxShaderPrecompiler::Phase::Compiling: {
          const uint32_t processed =
            precompiler.loadedShaders + precompiler.rejectedShaders;
          const float fraction = precompiler.cachedShadersOnDisk > 0u
            ? float(processed) / float(precompiler.cachedShadersOnDisk)
            : 0.0f;
          ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f));
          ImGui::Text("Compiling cached shaders: %u / %u",
            processed, precompiler.cachedShadersOnDisk);
          break;
        }
        default: {
          if (!precompiler.runnerAvailable) {
            ImGui::TextUnformatted(
              "Precompiler unavailable (game shader cache disabled or helper process).");
          } else {
            if (ImGui::Button("Precompile cached shaders"))
              RtxShaderPrecompiler::start(false);
            ImGui::SameLine();
            if (ImGui::Button("Deep scan game files + precompile"))
              RtxShaderPrecompiler::start(true);
          }
          break;
        }
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Developer Options", collapsingHeaderFlags)) {
      ImGui::Indent();
      RemixGui::Checkbox("Enable Instance Debugging", &RtxOptions::enableInstanceDebuggingToolsObject());
      RemixGui::Checkbox("Disable Draw Calls Post RTX Injection", &RtxOptions::skipDrawCallsPostRTXInjectionObject());
      RemixGui::Checkbox("Break into Debugger On Press of Key 'B'", &RtxOptions::enableBreakIntoDebuggerOnPressingBObject());
      RemixGui::Checkbox("Block Input to Game in UI", &RtxOptions::blockInputToGameInUIObject());
      RemixGui::Checkbox("Force Camera Jitter", &RtxOptions::forceCameraJitterObject());
      RemixGui::DragInt("Camera Jitter Sequence Length", &RtxOptions::cameraJitterSequenceLengthObject());
      
      RemixGui::DragIntRange2("Draw Call Range Filter", &RtxOptions::drawCallRangeObject(), 1.f, 0, INT32_MAX, nullptr, nullptr, ImGuiSliderFlags_AlwaysClamp);
      RemixGui::InputInt("Instance Index Start", &RtxOptions::instanceOverrideInstanceIdxObject());
      RemixGui::InputInt("Instance Index Range", &RtxOptions::instanceOverrideInstanceIdxRangeObject());
      RemixGui::DragFloat3("Instance World Offset", &RtxOptions::instanceOverrideWorldOffsetObject(), 0.1f, -100.f, 100.f, "%.3f", sliderFlags);
      RemixGui::Checkbox("Instance - Print Hash", &RtxOptions::instanceOverrideSelectedInstancePrintMaterialHashObject());

      ImGui::Unindent();
      RemixGui::Checkbox("Throttle presents", &RtxOptions::enablePresentThrottleObject());
      if (RtxOptions::enablePresentThrottle()) {
        ImGui::Indent();
        RemixGui::SliderInt("Present delay", &RtxOptions::presentThrottleDelayObject(), 1, 1000, "%d ms", sliderFlags);
        ImGui::Unindent();
      }
      RemixGui::Checkbox("Hash Collision Detection", &HashCollisionDetectionOptions::enableObject());
      RemixGui::Checkbox("Validate CPU index data", &RtxOptions::validateCPUIndexDataObject());

#ifdef REMIX_DEVELOPMENT
      if (RemixGui::CollapsingHeader("Resource Aliasing Query", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        aliasingBeginPassCombo.getKey(&RtxOptions::Aliasing::beginPassObject());
        aliasingEndPassCombo.getKey(&RtxOptions::Aliasing::endPassObject());
        aliasingFormatCombo.getKey(&RtxOptions::Aliasing::formatCategoryObject());
        aliasingExtentCombo.getKey(&RtxOptions::Aliasing::extentTypeObject());
        const auto aliasingExtentType = RtxOptions::Aliasing::extentType();
        if (aliasingExtentType == RtxTextureExtentType::Custom) {
          RemixGui::DragInt("Aliasing Width", &RtxOptions::Aliasing::widthObject());
          RemixGui::DragInt("Aliasing Height", &RtxOptions::Aliasing::heightObject());
        }
        if (RtxOptions::Aliasing::imageType() == VkImageType::VK_IMAGE_TYPE_3D)
        {
          RemixGui::DragInt("Aliasing Depth", &RtxOptions::Aliasing::depthObject());
        }
        RemixGui::DragInt("Aliasing Layer", &RtxOptions::Aliasing::layerObject());
        aliasingImageTypeCombo.getKey(&RtxOptions::Aliasing::imageTypeObject());
        aliasingImageViewTypeCombo.getKey(&RtxOptions::Aliasing::imageViewTypeObject());

        if (IMGUI_ADD_TOOLTIP(ImGui::Button("Check aliasing for a new resource"),
          "Make sure to check the resources can be aliased under all major settings. For example, DLSS-RR or NRD, NRC or ReSTIR-GI.")) {
          Resources::s_queryAliasing = true;
        } else {
          Resources::s_queryAliasing = false;
        }
        std::string resourceAliasingQueryText = "Resource Aliasing Query Result: (";
        if (RtxOptions::enableRayReconstruction()) {
          resourceAliasingQueryText += "DLSS-RR, ";
        } else {
          resourceAliasingQueryText += "NRD, ";
        }
        if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::NeuralRadianceCache) {
          resourceAliasingQueryText += "NRC)";
        } else if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::ReSTIRGI) {
          resourceAliasingQueryText += "ReSTIR-GI)";
        } else if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::Sharc) {
          resourceAliasingQueryText += "SHaRC)";
        } else {
          resourceAliasingQueryText += "ImportanceSampled)";
        }

        ImGui::Text(resourceAliasingQueryText.c_str());
        ImGui::Text("%s", Resources::s_resourceAliasingQueryText.c_str());

        if (IMGUI_ADD_TOOLTIP(ImGui::Button("Check aliasing for current resources"), "Make sure the resources are being active when checking for aliasing.")) {
          Resources::s_startAliasingAnalyzer = true;
        } else {
          Resources::s_startAliasingAnalyzer = false;
        }
        auto& str = Resources::s_aliasingAnalyzerResultText;
        ImGui::Text("Available Aliasing:\n%s", Resources::s_aliasingAnalyzerResultText.c_str());
        ImGui::Unindent();
      }
#endif
    }

    if (IMGUI_ADD_TOOLTIP(RemixGui::CollapsingHeader("Option Layers"), "View what options are present in each layer, and alter the blend strength and threshold for them.")) {
      ImGui::Indent();
      static char optionLayerFilter[256] = "";
      // Filter for option layer contents
      IMGUI_ADD_TOOLTIP(ImGui::InputText("RtxOption Display Filter", optionLayerFilter, IM_ARRAYSIZE(optionLayerFilter)), 
          "Filter options displayed in the Contents sections. Only options containing this text will be shown.");

          RemixGui::Checkbox("Pause Graph Execution", &GraphManager::pauseGraphUpdatesObject());
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
          "Many graphs set `enable`, `blendStrength`, and `blendThreshold` every frame.\n"
          "Pausing the graph execution will allow controlling these values without interference.");
      }

        // Pre-compute lowercased filter once for efficiency
      std::string filterLower = optionLayerFilter;
      std::transform(filterLower.begin(), filterLower.end(), filterLower.begin(), ::tolower);

      uint32_t optionLayerCounter = 1;
      for (auto& [layerKey, optionLayerPtr] : RtxOptionManager::getLayerRegistry()) {
        RtxOptionLayer& optionLayer = *optionLayerPtr;

        const bool isDefaultLayer = layerKey == kRtxOptionLayerDefaultKey;
        const bool isUserLayer = layerKey == kRtxOptionLayerUserKey;
        const bool isQualityLayer = layerKey == kRtxOptionLayerQualityKey;
        const bool isDxvkLayer = layerKey == kRtxOptionLayerDxvkConfKey;
        const bool isRtxConfLayer = layerKey == kRtxOptionLayerRtxConfKey;
        const bool hasSaveableConfig = optionLayer.hasSaveableConfigFile() && !isDxvkLayer;
        const bool hasUnsaved = hasSaveableConfig && optionLayer.hasUnsavedChanges();

        // Skip layers with no values (empty layers), unless they have a saveable config
        // Dynamic layers with saveable configs should still be shown even when empty/disabled
        if (!optionLayer.hasValues() && !hasSaveableConfig) {
          continue;
        }
        
        // Determine display name - system layers have proper names,
        // dynamically loaded layers have file paths as names which need shortening
        std::string displayName = optionLayer.getName();
        
        // Add config file indicator for layers with associated config files
        if (isRtxConfLayer) {
          displayName += " (rtx.conf)";
        } else if (isUserLayer) {
          displayName += " (user.conf)";
        } else if (isDxvkLayer) {
          displayName += " (dxvk.conf)";
        }
        
        // For non-system layers, shorten long file paths for display
        if (displayName.length() > 40) {
          // Try to extract just the file name from the path
          const std::string modsMarker = (std::filesystem::path("rtx-remix") / "mods" / "").string();
          size_t modsPos = displayName.find(modsMarker);
          if (modsPos != std::string::npos) {
            displayName = displayName.substr(modsPos + modsMarker.length());
          } else {
            // Just take the last portion of the path
            size_t lastSep = displayName.find_last_of("/\\");
            if (lastSep != std::string::npos) {
              displayName = displayName.substr(lastSep + 1);
            }
          }
        }
        
        // Build header text and styling
        std::string unsavedIndicator = hasUnsaved ? " *" : "";
        const std::string optionLayerText = std::to_string(optionLayerCounter++) + ". " + displayName + unsavedIndicator + "###" + displayName;
        
        // Determine if layer is active (only applies to layers with blend controls)
        bool pendingEnabled = optionLayer.getPendingEnabled();
        float pendingStrength = optionLayer.getPendingBlendStrength();
        float pendingThreshold = optionLayer.getPendingBlendThreshold();
        const bool isLayerActive = !hasSaveableConfig || (pendingEnabled && pendingStrength > pendingThreshold);
        
        // Apply header styling
        bool pushedStyle = false;
        if (!isLayerActive) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
          pushedStyle = true;
        } else if (hasUnsaved) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.2f, 1.0f));
          pushedStyle = true;
        }
        
        // Build tooltip
        std::string tooltipText;
        if (isQualityLayer) {
          tooltipText = "Quality preset settings (highest priority). Empty when Graphics Preset is Custom.";
        } else if (isUserLayer) {
          tooltipText = "A User's local graphics settings.  Overrides all other layers except Quality Presets.";
        } else if (isDefaultLayer) {
          tooltipText = "Default values for each option, as defined in RtxOptions.md.";
        } else {
          tooltipText = optionLayer.getName();
        }
        if (!optionLayer.getFilePath().empty() && optionLayer.getFilePath() != optionLayer.getName()) {
          tooltipText += "\nFile: " + optionLayer.getFilePath();
        }
        if (hasUnsaved) {
          tooltipText += "\n[Has unsaved changes]";
        }
        
        bool headerOpen = IMGUI_ADD_TOOLTIP(RemixGui::CollapsingHeader(optionLayerText.c_str(), collapsingHeaderClosedFlags), tooltipText.c_str());
        
        if (pushedStyle) {
          ImGui::PopStyleColor();
        }
        
        if (headerOpen) {
          ImGui::Indent();
          
          // Priority display
          if (isQualityLayer) {
            ImGui::Text("Priority: MAX");
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip("Highest possible priority - quality preset settings control these options when preset is not Custom.\nThis layer is empty when Graphics Preset is set to Custom.");
            }
          } else if (isUserLayer) {
            ImGui::Text("Priority: MAX - 1");
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip("Second highest priority - user settings that override all layers except Quality Presets.\nWhen Graphics Preset is Custom, this becomes the effective highest priority layer.");
            }
          } else if (isDefaultLayer) {
            ImGui::Text("Priority: 0");
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip("Lowest possible priority - every other layer will be applied on top of this layer.");
            }
          } else {
            ImGui::Text("Priority: %u", optionLayer.getLayerKey().priority);
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                "Layers are applied starting with the lowest priority layer, ending with the highest.\n"
                "Each layer overrides the values written before it.\n"
                "If a layer's blendWeight is not 1 and the option is a float or Vector type,\n"
                "then the values will be calculated as LERP(previousValue, layerValue, blendWeight).");
            }
          }
          
          // Enable/blend controls only for saveable config layers (Remix Config, User, dynamically loaded mods)
          if (hasSaveableConfig && !isUserLayer) {
            const std::string optionLayerEnabledText = "Enabled###Enabled_" + displayName;
            const std::string optionLayerStrengthText = " Strength###Strength_" + displayName;
            const std::string optionLayerThresholdText = " Threshold###Threshold_" + displayName;
            
            if (IMGUI_ADD_TOOLTIP(ImGui::Checkbox(optionLayerEnabledText.c_str(), &pendingEnabled), "Check to enable the option layer. Uncheck to disable it.")) {
              optionLayer.requestEnabled(pendingEnabled);
            }

            if (IMGUI_ADD_TOOLTIP(ImGui::SliderFloat(optionLayerStrengthText.c_str(), &pendingStrength, 0.0f, 1.0f),
                                  "Adjusts the blending strength of this option layer (0 = off, 1 = full effect).")) {
              optionLayer.requestBlendStrength(pendingStrength);
            }

            if (IMGUI_ADD_TOOLTIP(ImGui::SliderFloat(optionLayerThresholdText.c_str(), &pendingThreshold, 0.0f, 1.0f),
                                  "Sets the blending strength threshold for this option layer.")) {
              optionLayer.requestBlendThreshold(pendingThreshold);
            }
          }
          
          // Action buttons only for saveable config layers
          if (hasSaveableConfig) {
            OptionLayerUI::renderLayerButtons(optionLayerPtr.get(), displayName.c_str());
          }
          
          // Contents section
          const std::string optionLayerContentsText = "Contents###Contents_" + displayName;
          if (RemixGui::CollapsingHeader(optionLayerContentsText.c_str(), collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            OptionLayerUI::displayContents(optionLayer, filterLower);
            ImGui::Unindent();
          }
          
          ImGui::Unindent();
        }
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("UI Options")) {
      ImGui::Indent();

      if (m_pendingUIOptionsScroll) {
        ImGui::SetScrollHereY(0.0f);
        m_pendingUIOptionsScroll = false;
      }

      {
        if (RemixGui::Checkbox("Compact UI", &compactGuiObject())) {
          // Scroll to UI Options on the next frame
          m_pendingUIOptionsScroll = true;
        }
      }

      RemixGui::Checkbox("Always Developer Menu", &RtxOptions::defaultToAdvancedUIObject());

      if (RemixGui::SliderFloat("Background Alpha", &backgroundAlphaObject(), 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
        adjustStyleBackgroundAlpha(backgroundAlpha());
      }

      
      if (RemixGui::Checkbox("Use Large UI", &largeUiModeObject())) {
        m_pendingUIOptionsScroll = true;
      }

      {
        constexpr float indent = 60.0f;
        ImGui::PushID("gui theme");
        ImGui::Dummy(ImVec2(0, 2));
        ImGui::Text("GUI Theme:");
        ImGui::PushItemWidth(ImGui::GetContentRegionMax().x - indent);

        if (themeCombo.getKey(&themeGuiObject())) {
          m_pendingUIOptionsScroll = true;
        }

        ImGui::PopItemWidth();
        ImGui::PopID();
      }

      ImGui::Unindent();
    }

    ImGui::PopItemWidth();
  }

  namespace {
    Vector2i tovec2i(const ImVec2& v) {
      return Vector2i { static_cast<int>(v.x), static_cast<int>(v.y) };
    };

    bool isWorldTextureSelectionAllowed() {
      // mouse cursor is not obstructed by any imgui window
      return !ImGui::GetIO().WantCaptureMouse;
    }

    bool isMaterialReplacement(SceneManager& sceneManager, XXH64_hash_t texHash) {
      return sceneManager.getAssetReplacer()->getReplacementMaterial(texHash) != nullptr;
    }

    std::string makeTextureInfo(XXH64_hash_t texHash, bool isMaterialReplacement, bool includeLayerInfo = true) {
      auto iter = g_imguiTextureMap.find(texHash);
      if (iter == g_imguiTextureMap.end()) {
        return {};
      }
      const auto& imageInfo = iter->second.imageView->imageInfo();

      const auto isRT = (imageInfo.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

      const auto vkFormatName = (std::stringstream{} << imageInfo.format).str();
      const auto formatName = std::string_view { vkFormatName }.substr(std::string_view{"VK_FORMAT_"}.length());

      auto str = std::ostringstream {};
      str << (isMaterialReplacement ? "Replaced material" : "Legacy material") << '\n';
      str << (isRT ? "Render Target " : "Texture ") << imageInfo.extent.width << 'x' << imageInfo.extent.height << '\n';
      str << formatName << '\n';
      str << "Hash: " << hashToString(texHash) << '\n';
      
      if (!includeLayerInfo) {
        return str.str();
      }
      
      // For each category, show which layers add/remove this hash
      for (const auto& category : rtxTextureOptions) {
        if (!category.textureSetOption) {
          continue;
        }
        
        std::string layerValues = RemixGui::FormatOptionLayerValues(category.textureSetOption, texHash, true);
        if (!layerValues.empty()) {
          str << '\n' << category.displayName << ":\n" << layerValues;
        }
      }
      
      return str.str();
    }

    float computeTexturePopupLabelColumnWidth(uint32_t textureFeatureFlags) {
      float maxWidth = 0.0f;
      for (const auto& rtxOption : rtxTextureOptions) {
        if ((rtxOption.featureFlagMask & textureFeatureFlags) != rtxOption.featureFlagMask) {
          continue;
        }
        const std::string labelForWidth = std::string(rtxOption.displayName) + " [!]";
        maxWidth = ImMax(maxWidth, ImGui::CalcTextSize(labelForWidth.c_str()).x);
      }
      return maxWidth + ImGui::GetStyle().FramePadding.x * 2.0f;
    }

    void toggleTextureSelection(XXH64_hash_t textureHash, const char* uniqueId, RtxOption<fast_unordered_set>* textureSet) {
      if (textureHash == kEmptyHash) {
        return;
      }
      
      // Determine if user wants to add (currently unchecked) or remove (currently checked)
      const bool userWantsRemove = textureSet->containsHash(textureHash);

      // Analyze the layer state in a single pass
      const RtxOptionLayer* targetLayer = textureSet->getTargetLayer();
      const auto& targetKey = targetLayer->getLayerKey();
      
      // Track target layer's opinion and strongest weaker layer's opinion
      bool targetHasPositive = false;
      bool targetHasNegative = false;
      bool weakerLayerAddsHash = false;  // True if strongest weaker layer adds this hash
      
      textureSet->forEachLayerValue([&](const RtxOptionLayer* layer, const GenericValue& value) {
        const HashSetLayer* hashSet = value.hashSet;
        const auto& layerKey = layer->getLayerKey();
        
        if (layerKey == targetKey) {
          targetHasPositive = hashSet->hasPositive(textureHash);
          targetHasNegative = hashSet->hasNegative(textureHash);
        } else if (targetKey < layerKey) {
          // First weaker layer with an opinion - determines what happens without target layer
          weakerLayerAddsHash = hashSet->hasPositive(textureHash);
          return false; // Stop iteration
        }
        return true; // Continue
      }, textureHash);

      // Lambda to apply the user's intended action to the target layer
      auto applyAction = [textureSet, textureHash, targetLayer, userWantsRemove, weakerLayerAddsHash, uniqueId,
                          targetHasPositive, targetHasNegative]() {
        const char* action;
        if (userWantsRemove) {
          // User wants to remove this hash from the resolved set
          if (!targetHasNegative) {
            // Either the target has a positive opinion, or no opinion at all
            // In both cases, create a negative opinion to express "I don't want this"
            textureSet->removeHash(textureHash, targetLayer);
            action = "removed (negative opinion)";
          } else {
            // Already has a negative opinion - nothing to do
            action = "already removed";
          }
        } else {
          // User wants to add this hash to the resolved set
          if (!targetHasPositive) {
            // Either the target has a negative opinion, or no opinion at all
            // In both cases, create a positive opinion to express "I want this"
            textureSet->addHash(textureHash, targetLayer);
            action = "added (positive opinion)";
          } else {
            // Already has a positive opinion - nothing to do
            action = "already added";
          }
        }

        char buffer[256];
        sprintf_s(buffer, "%s - %s %016llX\n", uniqueId, action, textureHash);
        Logger::info(buffer);
      };

      // Check for blocking layers using the standardized popup system.
      // If blocked, popup is shown and applyAction will be called after user clears blockers.
      // If not blocked, apply directly.
      if (!RemixGui::CheckRtxOptionPopups(textureSet, textureHash, applyAction)) {
        applyAction();
      }
    }

    RtxOption<fast_unordered_set>* findTextureSetByUniqueId(const char* uniqueId) {
      if (uniqueId) {
        for (RtxTextureOption& category : rtxTextureOptions) {
          if (strcmp(category.uniqueId, uniqueId) == 0) {
            return category.textureSetOption;
          }
        }
      }
      return nullptr;
    }

    namespace texture_popup {
      constexpr char POPUP_NAME[] = "rtx_texture_selection_popup";

      bool lastOpenCategoryActive { false };
      std::string lastOpenCategoryId {};

      bool g_wasLeftClick { false };

      // need to keep a reference to a texture that was passed to 'open()',
      // as 'open()' is called only once, but popup needs to reference that texture throughout open-close
      std::atomic<XXH64_hash_t> g_holdingTexture {};
      bool g_openWhenAvailable {};

      void openImguiPopupOrToggle() {
        // don't show popup window and toggle the list directly,
        // if was a left mouse click in the splitted lists
        bool toggleWithoutPopup = ImGUI::showLegacyTextureGui() &&
                                  g_wasLeftClick &&
                                  !lastOpenCategoryId.empty();
        g_wasLeftClick = false;

        if (toggleWithoutPopup) {
          if (auto textureSet = findTextureSetByUniqueId(lastOpenCategoryId.c_str())) {
            toggleTextureSelection(g_holdingTexture.load(),
                                   lastOpenCategoryId.c_str(),
                                   textureSet);
          }
        } else {
          ImGui::OpenPopup(POPUP_NAME);
        }
      }

      void open(std::optional<XXH64_hash_t> texHash) {
        g_holdingTexture.exchange(texHash.value_or(kEmptyHash));
        g_openWhenAvailable = false;
        // no need to wait, open immediately
        openImguiPopupOrToggle();
      }

      void openAsync() {
        g_holdingTexture.exchange(kEmptyHash);
        g_openWhenAvailable = true;
      }

      bool isOpened() {
        return ImGui::IsPopupOpen(POPUP_NAME);
      }

      // Returns a texture hash that it holds, if the popup is opened.
      // Must be called every frame.
      std::optional<XXH64_hash_t> produce(SceneManager& sceneMgr) {
        // delayed open, if waiting async to set g_holdingTexture
        if (g_openWhenAvailable) {
          if (g_holdingTexture.load() != kEmptyHash) {
            openImguiPopupOrToggle();
            g_openWhenAvailable = false;
          }
        }

        const XXH64_hash_t texHashForSizing = g_holdingTexture.load();
        float texturePopupLabelColumnW = 0.0f;
        if (texHashForSizing != kEmptyHash) {
          uint32_t textureFeatureFlagsForSizing = 0;
          const auto pairForSizing = g_imguiTextureMap.find(texHashForSizing);
          if (pairForSizing != g_imguiTextureMap.end()) {
            textureFeatureFlagsForSizing = pairForSizing->second.textureFeatureFlags;
          }
          texturePopupLabelColumnW = computeTexturePopupLabelColumnWidth(textureFeatureFlagsForSizing);
          if (ImGui::IsPopupOpen(POPUP_NAME, ImGuiPopupFlags_None)) {
            const ImGuiStyle& sizingStyle = ImGui::GetStyle();
            const float minPopupW =
              texturePopupLabelColumnW + sizingStyle.ItemInnerSpacing.x + ImGui::GetFrameHeight() + sizingStyle.WindowPadding.x * 2.0f;
            ImGui::SetNextWindowSizeConstraints(ImVec2(minPopupW, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
          }
        }

        if (ImGui::BeginPopup(POPUP_NAME)) {
          const XXH64_hash_t texHash = g_holdingTexture.load();
          if (texHash != kEmptyHash) {
            ImGui::Text("Texture Info:\n%s", makeTextureInfo(texHash, isMaterialReplacement(sceneMgr, texHash), false).c_str());
            if (ImGui::Button("Copy Texture hash##texture_popup")) {
              ImGui::SetClipboardText(hashToString(texHash).c_str());
            }
            uint32_t textureFeatureFlags = 0;
            const auto& pair = g_imguiTextureMap.find(texHash);
            if (pair != g_imguiTextureMap.end()) {
              textureFeatureFlags = pair->second.textureFeatureFlags;
            }
            RemixGui::PushLabelColumnFixedWidth(texturePopupLabelColumnW);
            for (auto& rtxOption : rtxTextureOptions) {
              rtxOption.bufferToggle = rtxOption.textureSetOption->containsHash(texHash);
              if ((rtxOption.featureFlagMask & textureFeatureFlags) != rtxOption.featureFlagMask) {
                // option requires a feature, but the texture doesn't have that feature.
                continue;
              }
              
              // Quick check for blocking layer (need this for display name)
              bool hasBlockingLayer = false;
              const RtxOptionLayer* targetLayer = rtxOption.textureSetOption->getTargetLayer();
              if (targetLayer) {
                hasBlockingLayer = rtxOption.textureSetOption->getBlockingLayer(targetLayer, texHash) != nullptr;
              }
              
              // Build display name with warning indicator if hash is blocked by higher priority layer
              std::string displayName = rtxOption.displayName;
              if (hasBlockingLayer) {
                displayName = std::string(rtxOption.displayName) + " [!]";
              }

              if (RemixGui::Checkbox(displayName.c_str(), &rtxOption.bufferToggle)) {
                toggleTextureSelection(texHash, rtxOption.uniqueId, rtxOption.textureSetOption);
              }
              
              // Only build the expensive tooltip when this item is actually hovered
              if (ImGui::IsItemHovered()) {
                std::ostringstream tooltipStream;
                tooltipStream << rtxOption.textureSetOption->getDescription() << "\n";
                
                std::string layerValues = RemixGui::FormatOptionLayerValues(rtxOption.textureSetOption, texHash, false);
                if (!layerValues.empty()) {
                  tooltipStream << "\nPer-layer status for this hash:\n" << layerValues;
                }
                
                ImGui::SetTooltip("%s", tooltipStream.str().c_str());
              }
            }
            RemixGui::PopLabelColumnFixedWidth();

            ImGui::EndPopup();
            return texHash;
          }
          ImGui::EndPopup();
          return {};
        } else {
          // popup is closed, forget texture
          g_holdingTexture.exchange(kEmptyHash);
          return {};
        }
      }
    }

    // NOTE: this is temporary, might need to show a full replacement material info
    namespace replacement_popup {
      double g_startTime { 0 };

      void open(uint32_t surfMaterialIndex) {
        g_startTime = ImGui::GetTime();
      }

      // Must be called every frame.
      std::optional< uint32_t > produce(SceneManager& sceneMgr) {
        // if mouse is now over imgui windows or there was a click, close this tooltip
        if (ImGui::GetIO().WantCaptureMouse ||
            ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
            ImGui::IsMouseClicked(ImGuiMouseButton_Middle) ||
            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
          g_startTime = 0;
        }
        if (ImGui::GetTime() - g_startTime < 1.5f) {
          ImGui::SetTooltip("Replacement material");
        }
        return {};
      }
    }

    float fract(float v) {
      return v - std::floor(v);
    }

    // should be in sync with post_fx_highlight.comp.slang::highlightIntensity(),
    // so animation of post-effect highlight and UI are same
    float animatedHighlightIntensity(uint64_t timeSinceStartMS) {
      constexpr float ymax = 0.65f;
      float t10 = 1.0f - fract(static_cast<float>(timeSinceStartMS) / 1000.0f);
      return clamp(t10 > ymax ? t10 - (1.0f - ymax) : t10, 0.0f, 1.0f) / ymax;
    }

    constexpr const char* Uncategorized = "_nocategory";
  } // anonymous namespace

  void ImGUI::showTextureSelectionGrid(const Rc<DxvkContext>& ctx, const char* uniqueId, const uint32_t texturesPerRow, const float thumbnailSize, const float minChildHeight) {
    ImGui::PushID(uniqueId);
    auto common = ctx->getCommonObjects();
    uint32_t cnt = 0;
    float x = 0;
    const float startX = ImGui::GetCursorPosX();
    const float thumbnailSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float thumbnailPadding = ImGui::GetStyle().CellPadding.x;

    bool isListFiltered = false;
    RtxTextureOption listRtxOption{};

    for (auto rtxOption : rtxTextureOptions) {
      if (strcmp(rtxOption.uniqueId, uniqueId) == 0) {
        listRtxOption = rtxOption;
        isListFiltered = true;
        break;
      }
    }

    const ImVec2 availableSize = ImGui::GetContentRegionAvail();
    const float childWindowHeight = minChildHeight <= 600.0f ? minChildHeight
                                                             : availableSize.y < 600 ? 600.0f : availableSize.y;
    ImGuiWindowFlags window_flags = ImGuiWindowFlags_None;
    ImGui::BeginChild(str::format("Child", uniqueId).c_str(), ImVec2(availableSize.x, childWindowHeight), false, window_flags);

    bool clickedOnTextureButton = false;
    static std::atomic<XXH64_hash_t> g_jumpto {};

    const XXH64_hash_t textureInPopup = texture_popup::g_holdingTexture.load();

    auto foundTextureHash = std::optional<XXH64_hash_t> {};
    auto highlightColor = HighlightColor::World;

    for (auto& [texHash, texImgui] : g_imguiTextureMap) {
      bool textureHasSelection = false;

      if (isListFiltered) {
        const auto& textureSet = listRtxOption.textureSetOption->get();
        textureHasSelection = listRtxOption.textureSetOption->containsHash(texHash);

        if ((listRtxOption.featureFlagMask & texImgui.textureFeatureFlags) != listRtxOption.featureFlagMask) {
          // If the list needs to be filtered by texture feature, skip it for this category.
          continue;
        }
      } else {
        for (const auto rtxOption : rtxTextureOptions) {
          textureHasSelection = rtxOption.textureSetOption->containsHash(texHash);
          if (textureHasSelection) {
            break;
          }
        }
      }

      // Only apply "show assigned only" filtering when using the legacy split texture GUI
      // When showLegacyTextureGui() is false, we want to show ALL textures in the single grid
      if (showLegacyTextureGui() && legacyTextureGuiShowAssignedOnly()) {
        if (std::string_view { uniqueId } == Uncategorized) {
          if (textureHasSelection) {
            continue; // Currently handling the uncategorized texture tab and current texture is assigned to a category -> skip
          }
        } else {
          if (!textureHasSelection) {
            continue; // Texture is not assigned to this category -> skip
          }
        }
      }

      if (texImgui.texID == VK_NULL_HANDLE && texImgui.imageView->image()->stored()) {
        const auto local = kenshi_residency::shown(texImgui.imageView);
        if (local == nullptr) continue; // there in a moment
        texImgui.imageView = local;
      }

      if (texHash == textureInPopup || texHash == g_jumpto.load()) {
        const auto blueColor = ImGui::GetStyleColorVec4(ImGuiCol_Button);
        const auto nvidiaColor = ImVec4(0.462745f, 0.725490f, 0.f, 1.f);

        const auto color = (texHash == textureInPopup ? blueColor : nvidiaColor);
        const float anim = animatedHighlightIntensity(GlobalTime::get().absoluteTimeMs());
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(anim * color.x, anim * color.y, anim * color.z, 1.f));
      } else if (textureHasSelection) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.996078f, 0.329412f, 0.f, 1.f));
      } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 1.00f));
      }

      // Lazily create the tex ID ImGUI wants
      if (texImgui.texID == VK_NULL_HANDLE) {
        texImgui.texID = ImGui_ImplDxvk::AddTexture(nullptr, texImgui.imageView);

        if (texImgui.texID == VK_NULL_HANDLE) {
          ONCE(Logger::err("Failed to allocate ImGUI handle for texture, likely because we're trying to render more textures than VkDescriptorPoolCreateInfo::maxSets.  As such, we will truncate the texture list to show only what we can."));
          return;
        }
      }

      const auto& imageInfo = texImgui.imageView->imageInfo();

      // Calculate thumbnail extent with respect to image aspect
      const float aspect = static_cast<float>(imageInfo.extent.width) / imageInfo.extent.height;
      const ImVec2 extent {
        aspect >= 1.f ? thumbnailSize : thumbnailSize * aspect,
        aspect <= 1.f ? thumbnailSize : thumbnailSize / aspect
      };

      // Align thumbnail image button
      const float y = ImGui::GetCursorPosY();
      ImGui::SetCursorPosX(x + startX + (thumbnailSize - extent.x) / 2.f);
      ImGui::SetCursorPosY(y + (thumbnailSize - extent.y) / 2.f);

      if (ImGui::ImageButton(texImgui.texID, extent)) {
        clickedOnTextureButton = true;
        texture_popup::g_wasLeftClick = true;
      }

      if (!showLegacyTextureGui() || uniqueId == texture_popup::lastOpenCategoryId) {
        if (g_jumpto.load() == texHash) {
          ImGui::SetScrollHereY(0);
          g_jumpto.exchange(kEmptyHash);
        }
      }

      if (!texture_popup::isOpened()) {
        // if ImageButton is hovered
        if (ImGui::IsItemHovered()) {
          // imgui doesn't have right-click on a button, emulate it
          if (showLegacyTextureGui()) {
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
              clickedOnTextureButton = true;
              texture_popup::g_wasLeftClick = false;
            }
          }

          foundTextureHash = texHash;
          highlightColor = HighlightColor::UI;

          // show additional info
          std::string rtxTextureSelection;
          for (auto& rtxOption : rtxTextureOptions) {
            if (rtxOption.textureSetOption->containsHash(texHash)) {
              if (rtxTextureSelection.empty()) {
                rtxTextureSelection = "\n";
              }
              rtxTextureSelection = str::format(rtxTextureSelection, " - ", rtxOption.displayName, "\n");
            }
          }
          ImGui::SetTooltip("%s\n(Left click to assign categories. Middle click to copy a texture hash.)\n\nCurrent categories:%s",
                            makeTextureInfo(texHash, isMaterialReplacement(common->getSceneManager(), texHash)).c_str(),
                            rtxTextureSelection.empty() ? "\n - None\n" : rtxTextureSelection.c_str());
          if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) {
            ImGui::SetClipboardText(hashToString(texHash).c_str());
          }
          texture_popup::lastOpenCategoryId = uniqueId;
        }
      }

      ImGui::PopStyleColor(1);

      if (++cnt % texturesPerRow != 0) {
        x += thumbnailSize + thumbnailSpacing + thumbnailPadding;
        ImGui::SetCursorPosY(y);
      } else {
        x = 0;
        ImGui::SetCursorPosY(y + thumbnailSize + thumbnailSpacing + thumbnailPadding);
      }
    }

    // popup for texture selection from world / ui
    // Only the "active" category is allowed to control the texture popup and highlighting logic
    if (!showLegacyTextureGui() || uniqueId == texture_popup::lastOpenCategoryId) {
      const bool wasUIClick = 
        !texture_popup::isOpened() && 
        clickedOnTextureButton;

      const bool wasWorldClick =
        isWorldTextureSelectionAllowed() &&
        !texture_popup::isOpened() &&
        !clickedOnTextureButton && 
        (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right));

      if (wasUIClick) {
        texture_popup::open(foundTextureHash);
      } else if (wasWorldClick) {
        texture_popup::g_wasLeftClick = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        // open as empty
        texture_popup::openAsync();
        // and make a request on a mouse click
        common->metaDebugView().ObjectPicking.request(
          tovec2i(ImGui::GetMousePos()),
          tovec2i(ImGui::GetMousePos()) + Vector2i { 1, 1 },

          // and callback on result:
          [](std::vector<ObjectPickingValue>&& objectPickingValues, std::optional<XXH64_hash_t> legacyTextureHash) {
            // DX11_V269: log how each world-click pick resolved (capped).
            // "Clicking the game view does nothing" previously left no trace:
            // the popup only opens when the pick resolves to a nonzero
            // texture hash, so a pick landing on a hash-0 texture (any
            // texture created before content hashing existed) silently
            // selects nothing.
            static uint32_t s_pickLogCount = 0;
            if (s_pickLogCount < 16) {
              ++s_pickLogCount;
              Logger::info(str::format("[D3D11Rtx] world-click pick resolved: values=",
                objectPickingValues.size(),
                " textureHash=0x", std::hex, legacyTextureHash.value_or(kEmptyHash), std::dec,
                legacyTextureHash.value_or(kEmptyHash) == kEmptyHash
                  ? " (EMPTY - nothing selectable at that pixel)" : ""));
            }
            // assert(legacyTextureHash);
            // found asynchronously the legacy texture hash, place it into texture_popup; so we would highlight it
            texture_popup::g_holdingTexture.exchange(legacyTextureHash.value_or(kEmptyHash));
            // move UI menu focus
            g_jumpto.exchange(legacyTextureHash.value_or(kEmptyHash));
          });
      }

      if (wasUIClick) {
        texture_popup::lastOpenCategoryId = uniqueId;
      }

      auto texHashToHighlight = std::optional<XXH64_hash_t>{};

      // top priority for what's inside a currently open texture popup
      if (auto texInPopup = texture_popup::produce(common->getSceneManager())) {
        texHashToHighlight = *texInPopup;
        highlightColor = HighlightColor::UI;
      } else {
        if (foundTextureHash) {
          texHashToHighlight = *foundTextureHash;
        }
      }

      if (texHashToHighlight) {
        common->metaDebugView().Highlighting.requestHighlighting(*texHashToHighlight, highlightColor, ctx->getDevice()->getCurrentFrameId());
      } else {
        // if no hash to highlight: world -- highlight under a mouse cursor, ui - just desaturate
        if (isWorldTextureSelectionAllowed()) {
          common->metaDebugView().Highlighting.requestHighlighting(tovec2i(ImGui::GetMousePos()), highlightColor, ctx->getDevice()->getCurrentFrameId());
        } else {
          common->metaDebugView().Highlighting.requestHighlighting(XXH64_hash_t { kEmptyHash }, HighlightColor::UI, ctx->getDevice()->getCurrentFrameId());
        }
      }

      // checked after the last 'showTextureSelectionGrid' call to see if saved category is still active
      texture_popup::lastOpenCategoryActive = true;
    }

    ImGui::EndChild();

    ImGui::NewLine();
    ImGui::PopID();
  }

  void ImGUI::showEnhancementsWindow(const Rc<DxvkContext>& ctx) {
    ImGui::PushItemWidth(largeUiMode() ? m_largeWindowWidgetWidth : m_regularWindowWidgetWidth);

    m_capture->show(ctx);
    
    if(RemixGui::CollapsingHeader("Enhancements", collapsingHeaderFlags | ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::Indent();
      showEnhancementsTab(ctx);
      ImGui::Unindent();
    }
    
    // Graph Visualization Section
    RemixGui::Separator();
    if (RemixGui::CollapsingHeader("Remix Logic", ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::Indent();
      m_graphGUI->showGraphVisualization(ctx);
      ImGui::Unindent();
    }
  }
  
  void ImGUI::showEnhancementsTab(const Rc<DxvkContext>& ctx) {
    if (!ctx->getCommonObjects()->getSceneManager().areAllReplacementsLoaded()) {
      ImGui::Text("No USD enhancements detected, the following options have been disabled.  See documentation for how to use enhancements with Remix.");
    }

    ImGui::BeginDisabled(!ctx->getCommonObjects()->getSceneManager().areAllReplacementsLoaded());
    RemixGui::Checkbox("Enable Enhanced Assets", &RtxOptions::enableReplacementAssetsObject());
    {
      ImGui::Indent();
      ImGui::BeginDisabled(!RtxOptions::enableReplacementAssets());

      RemixGui::Checkbox("Enable Enhanced Materials", &RtxOptions::enableReplacementMaterialsObject());
      RemixGui::Checkbox("Enable Enhanced Meshes", &RtxOptions::enableReplacementMeshesObject());
      RemixGui::Checkbox("Enable Enhanced Lights", &RtxOptions::enableReplacementLightsObject());

      ImGui::EndDisabled();
      ImGui::Unindent();
    }
    ImGui::EndDisabled();
    RemixGui::Separator();
    RemixGui::Checkbox("Highlight Legacy Materials (flash red)", &RtxOptions::useHighlightLegacyModeObject());
    RemixGui::Checkbox("Highlight Legacy Meshes with Shared Vertex Buffers (dull purple)", &RtxOptions::useHighlightUnsafeAnchorModeObject());
    RemixGui::Checkbox("Highlight Replacements with Unstable Anchors (flash red)", &RtxOptions::useHighlightUnsafeReplacementModeObject());

  }

  namespace {
    std::optional<float> calculateTextureCategoryHeight(bool onlySelected, const char* uniqueId,
                                                        uint32_t numThumbnailsPerRow, float thumbnailSize) {
      constexpr float HeightLimit = 600;
      if (strcmp(uniqueId, Uncategorized) == 0) {
        return HeightLimit;
      }

      const RtxOption<fast_unordered_set>* selected = nullptr;
      if (onlySelected) {
        const auto found = std::find_if(rtxTextureOptions.begin(), rtxTextureOptions.end(),
          [&](const RtxTextureOption& o) {
            return strcmp(o.uniqueId, uniqueId) == 0;
          });
        if (found == rtxTextureOptions.end() || !found->textureSetOption) {
          assert(0);
          return {};
        }
        selected = found->textureSetOption;
      }

      float height = -1;
      uint32_t textureCount = 0;
      for (const auto& [texHash, texImgui] : g_imguiTextureMap) {
        if (selected) {
          if (!selected->containsHash(texHash)) {
            continue;
          }
        }
        textureCount++;

        uint32_t rows = (textureCount + numThumbnailsPerRow - 1) / numThumbnailsPerRow;
        height = rows * thumbnailSize + 16.0f;
        if (height >= HeightLimit) {
          return HeightLimit;
        }
      }
      if (height <= 0) {
        return {};
      }
      assert(height >= thumbnailSize);
      return height;
    }
  }

  void ImGUI::showSetupWindow(const Rc<DxvkContext>& ctx) {
    static auto spacing = []() {
      ImGui::Dummy({ 0,2 });
    };
    static auto separator = []() {
      spacing();
      RemixGui::Separator();
      spacing();
    };

    constexpr ImGuiTabBarFlags tab_bar_flags = ImGuiTabBarFlags_NoCloseWithMiddleMouseButton;
    constexpr ImGuiTabItemFlags tab_item_flags = ImGuiTabItemFlags_NoCloseWithMiddleMouseButton;
    if (!ImGui::BeginTabBar("##showSetupWindow", tab_bar_flags)) {
      return;
    }
    ImGui::PushItemWidth(largeUiMode() ? m_largeWindowWidgetWidth : m_regularWindowWidgetWidth);

    texture_popup::lastOpenCategoryActive = false;

    const float thumbnailScale = RtxOptions::textureGridThumbnailScale();
    const float thumbnailSize = (120.f * thumbnailScale);
    const float thumbnailSpacing = ImGui::GetStyle().ItemSpacing.x;
    const float thumbnailPadding = ImGui::GetStyle().CellPadding.x;
    const uint32_t numThumbnailsPerRow = uint32_t(std::max(1.f, (m_windowWidth - 18.f) / (thumbnailSize + thumbnailSpacing + thumbnailPadding * 2.f)));

    if (IMGUI_ADD_TOOLTIP(ImGui::BeginTabItem("Step 1: Categorize Textures", nullptr, tab_item_flags), "Select texture definitions for Remix")) {
      spacing();
      RemixGui::Checkbox("Preserve discarded textures", &RtxOptions::keepTexturesForTaggingObject());
      separator();

      // set thumbnail size
      {
        constexpr int step = 25;
        int percentage = static_cast<int>(round(100.f * RtxOptions::textureGridThumbnailScale()));
        bool changed = false;

        float buttonsize = ImGui::GetFont() ? ImGui::GetFont()->FontSize * 1.3f : 4;
        if (ImGui::Button("-##thumbscale", { buttonsize, buttonsize })) {
          percentage = std::max(25, percentage - step);
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("+##thumbscale", { buttonsize, buttonsize })) {
          percentage = std::min(300, percentage + step);
          changed = true;
        }
        ImGui::SameLine();
        ImGui::Text("Texture Thumbnail Scale: %d%%", percentage);
        if (ImGui::IsItemHovered()) {
          RemixGui::SetTooltipUnformatted(RemixGui::BuildRtxOptionTooltip(&RtxOptions::textureGridThumbnailScale).c_str());
        }

        if (changed) {
          RemixGui::CheckRtxOptionPopups(&RtxOptions::textureGridThumbnailScaleObject());
          RtxOptions::textureGridThumbnailScale.setDeferred(static_cast<float>(percentage) / 100.f);
        }
      }

      RemixGui::Checkbox("Split Texture Category List", &showLegacyTextureGuiObject());
      ImGui::BeginDisabled(!showLegacyTextureGui());
      RemixGui::Checkbox("Only Show Assigned Textures in Category Lists", &legacyTextureGuiShowAssignedOnlyObject());
      ImGui::EndDisabled();

      separator();

      if (showLegacyTextureGui()) {
        ImGui::TextUnformatted(
          "Hover over an object on screen, or an icon in the grid below.\n"
          "Left click to toggle the currently active category.\n"
          "Right click to open a category selection window.");
      } else {
        ImGui::TextUnformatted(
          "Hover over an object on screen, or an icon in the grid below.\n"
          "Left click to open a category selection window.");
      }

      spacing();

      if (!showLegacyTextureGui()) {
        showTextureSelectionGrid(ctx, Uncategorized, numThumbnailsPerRow, thumbnailSize);
      } else {

        auto showLegacyGui = [&](const char* uniqueId, const char* displayName, const char* description) {
          const bool countOnlySelected = legacyTextureGuiShowAssignedOnly() && !(strcmp(uniqueId, Uncategorized) == 0);
          const auto height = calculateTextureCategoryHeight(countOnlySelected, uniqueId, numThumbnailsPerRow, thumbnailSize);
          if (!height.has_value()) {
            ImGui::BeginDisabled(true);
            const auto label = displayName + std::string { " [Empty]" };
            RemixGui::CollapsingHeader(label.c_str(), collapsingHeaderClosedFlags);
            ImGui::EndDisabled();
            return;
          }
          const bool isForToggle = (texture_popup::lastOpenCategoryId == uniqueId);
          if (isForToggle) {
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4 { 0.996078f, 0.329412f, 0.f, 1.f });
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4 { 0.996078f, 0.329412f, 0.f, 1.f });
          }
          if (IMGUI_ADD_TOOLTIP(RemixGui::CollapsingHeader(displayName, collapsingHeaderClosedFlags), description)) {
            if (height) {
              if (ImGui::IsItemToggledOpen() || texture_popup::lastOpenCategoryId.empty()) {
                // Update last opened category ID if texture category (RemixGui::CollapsingHeader) was just toggled open or if ID is empty
                texture_popup::lastOpenCategoryId = uniqueId;
              }

              showTextureSelectionGrid(ctx, uniqueId, numThumbnailsPerRow, thumbnailSize, *height);
            }
          }
          if (isForToggle) {
            ImGui::PopStyleColor(2);
          }
        };

        if (legacyTextureGuiShowAssignedOnly()) {
          showLegacyGui(Uncategorized, "Uncategorized", "Textures that are not assigned to any category");
          spacing();
        }
        for (const RtxTextureOption& category : rtxTextureOptions) {
          showLegacyGui(category.uniqueId, category.displayName, RemixGui::BuildRtxOptionTooltip(category.textureSetOption).c_str());
        }

        // Check if last saved category was closed this frame
        if (!texture_popup::lastOpenCategoryActive) {
          texture_popup::lastOpenCategoryId.clear();
        }
      }

      //separator();
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("Step 2: Parameter Tuning", nullptr, tab_item_flags)) {
      spacing();
      RemixGui::DragFloat("Scene Unit Scale", &RtxOptions::sceneScaleObject(), 0.00001f, 0.00001f, FLT_MAX, "%.5f", sliderFlags);
      RemixGui::Checkbox("Scene Z-Up", &RtxOptions::zUpObject());
      RemixGui::Checkbox("Scene Left-Handed Coordinate System", &RtxOptions::leftHandedCoordinateSystemObject());
      RemixGui::Checkbox("Override Projection Y Axis", &D3D11Rtx::projectionYFlipOverrideObject());
      ImGui::BeginDisabled(!D3D11Rtx::projectionYFlipOverride());
      RemixGui::Checkbox("Flip Projection Y Axis (Unity)", &D3D11Rtx::projectionYFlipObject());
      ImGui::EndDisabled();
      fusedWorldViewModeCombo.getKey(&RtxOptions::fusedWorldViewModeObject());
      RemixGui::Separator();

      RemixGui::DragFloat("Unique Object Search Distance", &RtxOptions::uniqueObjectDistanceObject(), 0.01f, FLT_MIN, FLT_MAX, "%.3f", sliderFlags);
      RemixGui::Separator();

      RemixGui::DragFloat("Vertex Color Strength", &RtxOptions::vertexColorStrengthObject(), 0.001f, 0.0f, 1.0f);
      RemixGui::Checkbox("Vertex Color Is Baked Lighting", &RtxOptions::vertexColorIsBakedLightingObject());
      RemixGui::Checkbox("Ignore All Baked Lighting", &RtxOptions::ignoreAllVertexColorBakedLightingObject());
      RemixGui::Separator();

      if (RemixGui::CollapsingHeader("Heuristics", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Orthographic Is UI", &D3D11Rtx::orthographicIsUIObject());
        RemixGui::Checkbox("Allow Cubemaps", &D3D11Rtx::allowCubemapsObject());
        RemixGui::Checkbox("Always Calculate AABB (For Instance Matching)", &RtxOptions::enableAlwaysCalculateAABBObject());
        RemixGui::Checkbox("Skip Sky Fog Values", &RtxOptions::fogIgnoreSkyObject());
        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Texture Parameters", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::DragFloat("Force Cutout Alpha", &RtxOptions::forceCutoutAlphaObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("World Space UI Background Offset", &RtxOptions::worldSpaceUiBackgroundOffsetObject(), 0.01f, -FLT_MAX, FLT_MAX, "%.3f", sliderFlags);
        RemixGui::Checkbox("Ignore last texture stage", &RtxOptions::ignoreLastTextureStageObject());
        RemixGui::Checkbox("Enable Multiple Stage Texture Factor Blending", &RtxOptions::enableMultiStageTextureFactorBlendingObject());
        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Shader Support (Experimental)", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Prewarm Remix Shaders On Boot", &RtxOptions::Shader::prewarmOnBootObject());
        ImGui::BeginDisabled(!RtxOptions::Shader::prewarmOnBoot());
        RemixGui::Checkbox("Wait For Shader Prewarm Before Game Init", &RtxOptions::Shader::waitForPrewarmOnBootObject());
        RemixGui::Checkbox("Show Shader Compiler Please Wait Dialog", &RtxOptions::Shader::showPrewarmDialogObject());
        RemixGui::Checkbox("Prewarm All Shader Variants", &RtxOptions::Shader::prewarmAllVariantsObject());
        ImGui::EndDisabled();
        RemixGui::Separator();
        RemixGui::Checkbox("Capture Vertices from Shader", &D3D11Rtx::useVertexCaptureObject());
        RemixGui::Checkbox("Capture Normals from Shader", &D3D11Rtx::useVertexCapturedNormalsObject());
        RemixGui::Separator();
        RemixGui::Checkbox("Use World Transforms", &D3D11Rtx::useWorldMatricesForShadersObject());
        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("View Model", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Enable View Model", &RtxOptions::ViewModel::enableObject());
        RemixGui::SliderFloat("Max Z Threshold", &RtxOptions::ViewModel::maxZThresholdObject(), 0.0f, 1.0f);
        RemixGui::Checkbox("Virtual Instances", &RtxOptions::ViewModel::enableVirtualInstancesObject());
        RemixGui::Checkbox("Perspective Correction", &RtxOptions::ViewModel::perspectiveCorrectionObject());
        RemixGui::DragFloat("Scale", &RtxOptions::ViewModel::scaleObject(), 0.01f, 0.01f, 2.0f);
        ImGui::Unindent();
      }

      // Every Kenshi-specific control in one place, separate from stock Remix tuning: what is in here is
      // translated from the game's own data. A few stock options (sky brightness, probe light brightness)
      // are repeated because they are tuned alongside these; they are the same options, not copies.
      if (RemixGui::CollapsingHeader("Kenshi", collapsingHeaderClosedFlags)) {
        RemixGui::Checkbox("Project Telemetry", &KenshiOptions::kenshiTelemetryObject());
        RemixGui::SetTooltipToLastWidgetOnHover(
          "Enable development diagnostics and diagnostic capture controls.\n"
          "Log files and Ctrl+Alt+O follow the value saved at launch: save it on and restart\n"
          "to write logs to the game folder (up to ~190 MB per session).\n"
          "Leave off for normal gameplay. Errors and crash handling remain available.\n"
          "Detailed tools still require their individual controls.");
#if DXVK_KENSHI_DIAGNOSTIC_FILE_OUTPUT == 2
        if (kenshi_telemetry::fileOutputEnabled() != KenshiOptions::kenshiTelemetry())
          ImGui::TextDisabled("%s", kenshi_telemetry::fileOutputEnabled()
            ? "Log files continue until restart."
            : "Save Settings and restart for log files and Ctrl+Alt+O.");
#endif
        ImGui::Indent();

        if (RemixGui::CollapsingHeader("Direct Rendering##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          const bool direct = KenshiOptions::kenshiDirectScene();
          const auto counts = kenshi_scene::published.load();
          using kenshi_scene::Status;
          const Status status = direct ? counts.status : Status::Off;
          if (status == Status::Ready) {
            ImGui::Text("Plants %u  Rocks %u  Terrain features %u  Grass patches %u  Building parts %u",
              counts.vegetation, counts.rocks, counts.features, counts.grass, counts.buildings);
            if (counts.missing) ImGui::Text("%u object types could not be loaded.", counts.missing);
          } else {
            ImGui::TextDisabled("%s",
                kenshi_direct::unknownGame.load(std::memory_order_relaxed) ? "The game's own draws are captured."
              : status == Status::Off ? (direct ? "Starts when the game shows its world." : "Off, see Tools. The game's own draws are captured.")
              : status == Status::Loading ? "Reading game files. The game's own draws are used until ready."
              : status == Status::Failed ? "The game files could not be read. The game's own draws are used."
              : "Preparing this area. The game's own draws are used until ready.");
          }
          RemixGui::Checkbox("Stop the Game's Own Drawing", &KenshiOptions::kenshiDirectHideNativeObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "While the direct scene is on, let the game skip the plants, rocks, landmarks and grass\n"
            "it replaces, instead of drawing them unseen. Saves CPU time. Works in memory only:\n"
            "game files, saves and mods are not touched, and switching it off takes effect at once.\n"
            "Buildings are still drawn by the game, which is how their state is followed.");
          ImGui::Separator();
          kenshi_menu::showViewDistance();
          RemixGui::DragFloat("Ground Shape Distance", &KenshiOptions::kenshiGroundShapeDistanceObject(), 0.02f, 1.0f, 4.0f, "%.1f x", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How far the ground keeps its detailed shape. 1 is what the game's terrain settings ask for.\n"
            "Higher values keep hills and ridges from getting simpler as early. 2 takes about 0.5 GB\n"
            "more video memory than 1, 4 takes over 1.5 GB. The view distance Low always uses 1.");
          RemixGui::DragFloat("Ground Detail Distance", &KenshiOptions::kenshiGroundDetailDistanceObject(), 0.02f, 1.0f, 10.0f, "%.1f x", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How far the ground keeps its detailed textures. 1 is the game's own distance: it fades to one\n"
            "colour, for most of the map between about 3500 and 15000. Higher values cost next to nothing,\n"
            "but the textures' repetition becomes visible far away. Also applies to the game's own ground.");
          RemixGui::DragFloat("Captured Grass Limit", &KenshiOptions::kenshiGrassRangeObject(), 25.0f, 0.0f, 20000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Hide the game's own grass beyond this distance. 0 keeps its full range. Only matters while\n"
            "grass is captured: with Direct Scene off, or a custom grass distance of 0.");
          RemixGui::DragInt("Maximum Objects", &KenshiOptions::kenshiDirectMaxObjectsObject(), 500.0f, 1000, 400000, "%d", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover("When a dense area needs more, the smallest are left out, first those of which there are very many.\n"
            "What the game itself would show always stays.");
          RemixGui::DragFloat("Smallest Object out of View (pixels)", &KenshiOptions::kenshiDirectOffscreenPixelsObject(), 0.5f, 0.0f, 200.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Objects out of view that would cover fewer output pixels are left out, unless their shadow\n"
            "could reach the view. They only make rays slower there. 0 keeps them all.");
          RemixGui::DragFloat("Keep Everything Within", &KenshiOptions::kenshiDirectKeepDistanceObject(), 50.0f, 0.0f, 50000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Nothing is left out up to this distance from the camera, in view or not, so that reflections\n"
            "and shadows nearby are complete.");
          RemixGui::Checkbox("Turning Windmills", &KenshiOptions::kenshiDirectTurningObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Windmills and fans of the direct scene turn as the game's own do, with the wind where the camera is.\n"
            "Ones that look too small for it to be seen stand still.");
          RemixGui::Checkbox("Closed Rooms", &KenshiOptions::kenshiClosedRoomsObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "When you look into a building, the game hides the floors above, and with them the ceiling.\n"
            "On keeps sun and sky out of the room all the same, except through doors, windows and holes.\n"
            "Beams, logs and the like of hidden floors do not count, they would cast shadows in the room.\n"
            "Off lights it as if the building ended there.");
          ImGui::Separator();
          RemixGui::Checkbox("Coarser Leaves for Soft Light", &KenshiOptions::kenshiCoarseLeafLightObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Soft bounce light and the light in fog see the outlines of leaves a little coarser. What you\n"
            "see directly, direct shadows and sharp reflections keep the exact outline.");
          ImGui::Separator();
          RemixGui::Checkbox("Keep Game Data in System Memory", &KenshiOptions::kenshiGameDataInSystemMemoryObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Frees video memory by using more RAM. Works best with more than 16 GB of RAM.\n"
            "Save Settings and restart after changing it.");
          if (RemixGui::CollapsingHeader("Tools##KenshiDirect", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            RemixGui::Checkbox("Direct Scene", &KenshiOptions::kenshiDirectSceneObject());
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Draw the ground, plants, rocks, landmarks, grass and buildings from the installed game and mod\n"
              "files. Off captures the game's own draws instead, to compare when something looks wrong.\n"
              "On again at the next start.");
            if (status == Status::Ready) {
              ImGui::Text("Discarded game draws: landscape %u  ground %u  buildings %u  distant towns %u",
                counts.dropped, counts.groundDropped, counts.matched, counts.standIns);
              ImGui::Text("Batches %u  Ground tiles %u  Too small %u (limit %.1f px)  Removed parts %u (%u keep light out)",
                counts.batches, counts.ground, counts.tooSmall, counts.pixels, counts.hidden, counts.unseen);
              ImGui::Text("Buildings with hidden floors %u (%u only told from draws)  Building draws of unknown shape %u  Not in the save %u  Drawn one by one %u",
                counts.opened, counts.guessed, counts.unsure, counts.live, counts.alone);
              ImGui::Text("Plants and rocks in the ray tracing scene: %u of %u  (areas behind hills %u)", counts.listed, counts.vegetation + counts.rocks, counts.hiddenAreas);
              if (counts.cut) ImGui::Text("Very many of %u kinds: limit up to %.1f px for those", counts.cut, counts.most);
              ImGui::Text("Opacity micromaps %u of %u cutout batches", counts.bound, counts.cutouts);
            }
            if (kenshi_cpu::shortPathWrong.load(std::memory_order_relaxed))
              ImGui::TextWrapped("The short way of preparing characters gave a different result and is off until the next start.");
            RemixGui::Checkbox("Identify Object at Screen Centre", &KenshiOptions::kenshiDirectIdentifyObject());
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Names the direct scene object in the middle of the screen, how far away it is and up to\n"
              "which distance the game itself shows it. For checking placement. Costs some CPU time.");
            if (KenshiOptions::kenshiDirectIdentify() && status == Status::Ready) {
              std::lock_guard<std::mutex> lock(kenshi_scene::identifiedMutex);
              ImGui::TextWrapped("%s", kenshi_scene::identified.c_str());
            }
            {
              std::lock_guard<std::mutex> lock(kenshi_scene::gpuMutex);
              if (!kenshi_scene::gpuProgress.empty()) ImGui::TextWrapped("%s", kenshi_scene::gpuProgress.c_str());
              else if (ImGui::Button("Measure GPU Cost")) KenshiOptions::kenshiMeasureGpuObject().setDeferred(true);
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Measures what the CPU is busy with, then how long the GPU spends on each part of a frame, with your settings and with a few of\n"
                "them changed for some seconds each. Also names objects whose broken shape slows down all rays.\n"
                "Keep the camera still until it is done. Your settings come\n"
                "back by themselves. The result appears here and in the game folder, in a file\n"
                "kenshi-gpu-breakdown-<date>-<time>.txt for each measurement.");
              const auto& report = kenshi_scene::gpuReport;
              for (const auto& l : report.objects) {
                if (l.rfind("Widest", 0) == 0) break; // these are in the file
                ImGui::TextWrapped("%s", l.c_str());
              }
              if (!report.rows.empty() && ImGui::BeginTable("GPU cost##Kenshi", int(report.columns.size()) + 1, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("ms per frame");
                for (const auto& c : report.columns) ImGui::TableSetupColumn(c.c_str());
                ImGui::TableHeadersRow();
                for (const auto& row : report.rows) {
                  if (row.depth > 3) continue;
                  ImGui::TableNextRow();
                  ImGui::TableNextColumn();
                  ImGui::Text("%*s%s", row.depth * 2, "", row.name.c_str());
                  for (float ms : row.ms) { ImGui::TableNextColumn(); ImGui::Text("%.2f", ms); }
                }
                ImGui::EndTable();
              }
            }
            ImGui::Unindent();
          }
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Sun##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Game-Driven Sun", &RtxOptions::kenshiSunDriveObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Aim, fade and tint the sun from Kenshi's own lighting constants instead of\n"
            "static settings. Off reverts to the stock atmosphere sun.");
          RemixGui::DragFloat("Sunlight Brightness", &RtxOptions::kenshiSunRadianceObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Brightness of sunlight on the scene when using Kenshi's captured sky.\n"
            "0 turns sunlight off. Time-of-day and biome changes still apply.\n"
            "Does not change the visible sky or skylight.");
          RemixGui::DragFloat("Sun Colour Blend", &RtxOptions::kenshiSunColourBlendObject(),
                              0.01f, 0.0f, 1.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "1.0 = the game's own sun hue at full strength. 0.0 = white.\n"
            "Luminance-normalised, so this shifts colour without changing exposure.");
          RemixGui::DragFloat("Sun Shadow Softness (deg)", &RtxOptions::sunShadowSoftnessDegObject(),
                              0.1f, 0.0f, 30.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Widens the sun's angular size beyond its physical 0.545 degree disc, so\n"
            "shadows soften AND the specular highlight broadens - the way an overcast\n"
            "sky diffuses sunlight. 0 = physical disc.\n"
            "Brightness-neutral by construction, so it will not fight auto-exposure,\n"
            "and it does not enlarge the visible sun disc.");
          RemixGui::DragFloat("Overcast Sun Strength", &KenshiOptions::kenshiOvercastSunStrengthObject(),
                              0.01f, 0.0f, 1.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Sunlight under full overcast, as a fraction of normal. 1 = unchanged.\n"
            "Follows Kenshi's own cloud cover: clear weather is unaffected,\n"
            "Deadlands' heavy rain is full overcast.");
          RemixGui::DragFloat("Overcast Sun Softness (deg)", &KenshiOptions::kenshiOvercastSunSoftnessObject(),
                              0.1f, 0.0f, 30.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Sun size under full overcast: softer shadows, broader and dimmer highlights.\n"
            "0 = unchanged. Brightness-neutral.");
          ImGui::Text("Current overcast: %.2f", kenshi_weather::overcast.load(std::memory_order_relaxed));
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Sky & Ambient##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::DragFloat("Sky Brightness", &RtxOptions::skyBrightnessObject(),
                              0.01f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Scales the VISIBLE sky and the lighting probe together.");
          RemixGui::DragFloat("Sky Light Brightness", &RtxOptions::skyProbeLightBrightnessObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Multiplies the probe ONLY - the light the sky casts, not how the sky looks.\n"
            "Use this to balance skylight against the sun without darkening the sky.");
          RemixGui::DragFloat("Sky Light Floor (night)", &KenshiOptions::skyLightFloorObject(),
                              0.005f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Minimum light the sky casts, so night never goes fully black. 0 = off.\n"
            "Kenshi's raster night ambient is a flat 20% of its daytime ambient and comes\n"
            "from a static cube, not the sky, so it never reaches black the way a\n"
            "path-traced night sky does. This reinstates that floor.\n"
            "NOTE: reaches only surfaces that can see the sky; it will not light an\n"
            "enclosed interior.");
          RemixGui::DragFloat("Overcast Sky Light", &KenshiOptions::kenshiOvercastSkyLightObject(),
                              0.01f, 0.0f, 2.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Sky light under full overcast, as a multiple of Sky Light Brightness.\n"
            "1 = unchanged. The visible sky is not affected.");
          RemixGui::Checkbox("Per-Region Ambient Map", &KenshiOptions::kenshiAmbientMapDriveObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Sample Kenshi's ambientmap.png at each shaded location, as the game\n"
            "does in raster: its alpha scales the sun, its rgb tints the skylight.\n"
            "Measured range is narrow - 81.6% of the world shares one sun value - so the\n"
            "effect is real but subtle outside a few strongly coloured regions.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Local Lights##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Enable Local Lights", &KenshiOptions::kenshiLightDriveObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Create Remix lights from Kenshi's campfires, lamps and ceiling spotlights.\n"
            "Off falls back to no local lights at all.");
          RemixGui::Checkbox("Use Kenshi's Light List", &KenshiOptions::kenshiLightListObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Take lights from the game's own list of all its lights, not from the ones it\n"
            "draws. Lights off screen stay, lights that go out are gone at once.\n"
            "Only reads the game's memory. Off: the lights the game draws.");
          {
            namespace list = kenshi_light_list;
            const auto value = [](const std::atomic<uint32_t>& v) { return v.load(std::memory_order_relaxed); };
            ImGui::Indent();
            switch (value(list::state)) {
            case list::Active:
              ImGui::Text("%u lights loaded, %u on (%u only by day options), %u used",
                          value(list::listed), value(list::lit), value(list::byDay), value(list::sent));
              ImGui::Text("Check: the game draws %u, %u of them on the list", value(list::compared), value(list::matched));
              break;
            case list::Off: ImGui::TextUnformatted("Off: using the lights the game draws"); break;
            case list::UnknownGame: ImGui::TextUnformatted("Unknown game version: using the lights the game draws"); break;
            case list::ReadFailed: ImGui::TextUnformatted("The list could not be read: using the lights the game draws"); break;
            case list::Disagrees:
              ImGui::Text("The game drew %u lights, only %u on its list: using the lights the game draws",
                          value(list::compared), value(list::matched));
              break;
            default: ImGui::TextUnformatted("Waiting for the game to draw its world"); break;
            }
            RemixGui::Checkbox("Fires Stay Lit by Day", &KenshiOptions::kenshiLightFiresByDayObject());
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Campfires, cooking fires and torches keep their light by day. The game\n"
              "turns it off from sunrise to sunset. Nothing in the game changes.");
            RemixGui::Checkbox("Carried Lanterns Stay Lit by Day", &KenshiOptions::kenshiLightLampsByDayObject());
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Lanterns on characters and pack animals keep their light by day. The game\n"
              "turns it off from sunrise to sunset. Nothing in the game changes.");
            ImGui::Unindent();
          }
          RemixGui::DragFloat("Local Light Brightness", &KenshiOptions::kenshiLightIntensityScaleObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Brightness of every local light. Linear - 2.0 is twice as bright.\n"
            "Does not affect the sun or the sky, and does not change how bright the\n"
            "lights are relative to each other.");
          RemixGui::Checkbox("Use Per-Light Power", &KenshiOptions::kenshiLightUsePowerObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Let each light's own 'power' constant scale its brightness, so a dim lamp\n"
            "and a bright spotlight keep their relative strengths (measured 0.56 to 0.79).\n"
            "Turn off to give every light the same brightness for its radius.");

          // DX11_V849_KENSHI_LIGHT_PROFILES. Edits write rtx.dx11.kenshiLightProfiles,
          // saved by Save Settings like any other option.
          if (RemixGui::CollapsingHeader("Light Types##Kenshi", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            namespace klp = kenshi_light_profiles;
            static std::string s_selectedType;
            const std::vector<klp::TypeInfo> types = klp::types();
            const auto describe = [](const klp::TypeInfo& type) {
              std::string text = type.label + (type.spot ? " (spot)" : " (point)");
              if (type.seen)
                text += str::format(" - ", type.visible, " visible");
              else
                text += " - not seen yet";
              if (!type.profile.isDefault())
                text += " *";
              return text;
            };

            size_t selected = types.size();
            for (size_t i = 0; i < types.size(); ++i)
              if (types[i].key == s_selectedType) selected = i;
            if (selected == types.size() && !types.empty()) {
              selected = 0;
              s_selectedType = types[0].key;
            }

            if (types.empty()) {
              ImGui::TextWrapped("No Kenshi lights seen yet this session.");
            } else {
              const klp::TypeInfo& type = types[selected];
              if (ImGui::BeginCombo("Type##KenshiLightType", describe(type).c_str())) {
                for (size_t i = 0; i < types.size(); ++i) {
                  if (ImGui::Selectable((describe(types[i]) + "##" + types[i].key).c_str(), i == selected))
                    s_selectedType = types[i].key;
                }
                ImGui::EndCombo();
              }
              RemixGui::SetTooltipToLastWidgetOnHover(
                "The game-data LIGHT record a light was made from. Records that are\n"
                "identical in the light shader are one type, and one record can serve\n"
                "several fixtures (indoor_lamp_light: ceiling lamp, gas lamp, ceiling fan).\n"
                "* marks a changed type.");
              if (type.seen) {
                ImGui::Text("Radius %.0f-%.0f, power %.2f-%.2f", type.radiusMin, type.radiusMax,
                            type.powerMin, type.powerMax);
                RemixGui::SetTooltipToLastWidgetOnHover(
                  "Kenshi's own radius and power for this type, as seen this session.");
              }

              klp::Profile profile = type.profile;
              bool changed = false;
              changed |= RemixGui::DragFloat("Brightness##KenshiLightType", &profile.brightness,
                                             0.01f, 0.0f, 100.0f, "%.2f", sliderFlags);
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Multiplier for this type, on top of Local Light Brightness and the game's\n"
                "own power, so dimming from a power shortage still comes through.");
              float emitterRadius = profile.emitterRadius > 0.0f ? profile.emitterRadius
                : LightManager::lightConversionSphereLightFixedRadius() * RtxOptions::sceneScale();
              if (RemixGui::DragFloat("Emitter Size##KenshiLightType", &emitterRadius,
                                      0.05f, 0.1f, 1000.0f, "%.2f", sliderFlags)) {
                profile.emitterRadius = emitterRadius;
                changed = true;
              }
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Radius of the light's emitter in game units (tube thickness for a vertical\n"
                "tube). Brightness stays the same; a larger emitter gives softer shadows.");
              changed |= RemixGui::DragFloat("Vertical Offset##KenshiLightType", &profile.verticalOffset,
                                             0.1f, -1000.0f, 1000.0f, "%.1f", sliderFlags);
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Moves this type's lights up (positive) or down (negative), in game units.\n"
                "Only the path-traced light moves; Kenshi's own light is untouched.");
              changed |= RemixGui::Checkbox("Vertical Tube##KenshiLightType", &profile.verticalTube);
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Make this type a tube standing upright instead of a sphere, with the same\n"
                "total brightness. A tube has no cone, so a spotlight loses its shaping.");
              if (profile.verticalTube) {
                changed |= RemixGui::DragFloat("Tube Length##KenshiLightType", &profile.tubeLength,
                                               0.1f, 0.1f, 1000.0f, "%.1f", sliderFlags);
                RemixGui::SetTooltipToLastWidgetOnHover("Length of the tube in game units, centred on the light.");
              }
              if (changed)
                klp::setProfile(type.key, profile);

              if (ImGui::Button("Reset Type##KenshiLightType"))
                klp::setProfile(type.key, klp::Profile {});
              RemixGui::SetTooltipToLastWidgetOnHover("Return this type to the light as harvested.");

              bool solo = klp::solo() == type.key;
              if (RemixGui::Checkbox("Solo##KenshiLightType", &solo))
                klp::setSolo(solo ? type.key : std::string());
              RemixGui::SetTooltipToLastWidgetOnHover(
                "Show only this type's lights, to see which fixtures it covers.\n"
                "Not saved: every launch starts with all lights.");

              if (ImGui::Button("Reset Observed Ranges##KenshiLightType"))
                klp::resetObserved();
              ImGui::TextDisabled("Key: %s", type.key.c_str());
            }
            ImGui::Unindent();
          }
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Distance Fog##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Enable Distance Fog", &KenshiOptions::kenshiFogDriveObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Reproduce Kenshi's own distance fog from the fog colour and density the\n"
            "game computes for the current biome and weather, using the game's own\n"
            "curve rather than an exponential.");
          RemixGui::DragFloat("Fog Brightness", &KenshiOptions::kenshiFogBrightnessObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Brightness of the distance fog, on top of the automatic match to Sky\n"
            "Brightness. The game gives its fog colour in display space, so it has to\n"
            "be brought into the path tracer's radiance space or it blows out white.");
          RemixGui::DragFloat("Fog Density Scale", &KenshiOptions::kenshiFogDensityScaleObject(),
                              0.01f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Multiplier on the game's own fog density. 1.0 is what Kenshi computes.");
          RemixGui::DragFloat("Biome Fog Density", &KenshiOptions::kenshiFogVolumeDensityScaleObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Thickness of the local biome fog volumes, on top of the density the\n"
            "game itself authored for each one. 1.0 is the game's own value.");
          RemixGui::Checkbox("Physically Lit Biome Fog", &KenshiOptions::kenshiPhysicalFogVolumesObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Use Remix lighting and shadows inside Kenshi's fog shapes.\n"
            "Requires Enable Volumetric Lighting. Blends to Kenshi's unlit fog\n"
            "over the last 20% of the volumetric range and continues it beyond.");
          RemixGui::DragFloat("Biome Fog Ambient", &KenshiOptions::kenshiFogVolumeAmbientObject(),
                              0.0001f, 0.0f, FLT_MAX, "%.4f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Ambient fill inside Physically Lit Biome Fog, using each volume's colour.\n"
            "Keeps dense fog visible in shadow and at night. Default 0.0012; 0 disables.\n"
            "Does not illuminate objects or affect other volumetrics.");
          RemixGui::DragFloat("Sky Tint Strength", &KenshiOptions::kenshiFogSkyBlendObject(),
                              0.01f, 0.0f, 1.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Strength of the far half of the fog, which is tinted by the ray-traced\n"
            "sky in the view direction. 0 leaves only the flat global fog colour.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Geometry##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Game Normal Maps", &KenshiOptions::kenshiNormalMapsObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Use the game's own normal maps instead of geometric normals alone.\n"
            "Found by name in the shader, so one rule covers every material. Terrain\n"
            "already had its own path and is unaffected.\n"
            "Creatures are excluded for now - their maps use a different encoding.\n"
            "Turn off if the maps look worse than flat shading; they were authored in\n"
            "2013 for a much flatter raster ambient.");
          RemixGui::DragFloat("Wetness", &KenshiOptions::kenshiWetnessObject(),
                              0.02f, 0.0f, 4.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How strongly the game's own wetness affects surfaces.\n"
            "\n"
            "Kenshi raises gloss toward 0.5 and darkens albedo by up to 20% as its weather wetness\n"
            "rises and near its water level - terrain, objects and characters alike. 1 reproduces\n"
            "the game's own strength.\n"
            "\n"
            "Gloss is only ever raised here: an already glossy surface keeps its shine in the rain.\n"
            "\n"
            "This is WEATHER state: in clear weather away from water the game's own wetness is zero\n"
            "and no value here will show anything.");
          RemixGui::Checkbox("Vertex Tint", &KenshiOptions::kenshiVertexTintObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Use the game's own per-vertex material tint.\n"
            "\n"
            "Most of Kenshi's object shaders finish their albedo with a multiply by the vertex colour.\n"
            "It is how one mesh becomes many: recoloured armour, tinted building sets, props matched\n"
            "to their region.\n"
            "\n"
            "The multiply was always happening, but Remix assumes vertex colour is baked lighting and\n"
            "normalises it away - which turned every authored tint nearly white. This treats it as the\n"
            "albedo it actually is.\n"
            "\n"
            "Applied only to draws whose pixel shader really reads the vertex colour, read from the\n"
            "shader's own input signature, so untinted materials are untouched.");
          RemixGui::DragFloat("Biome Dust", &KenshiOptions::kenshiDustObject(),
                              0.02f, 0.0f, 4.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Strength of the game's own biome dust on buildings, structures and props.\n"
            "\n"
            "Kenshi tints a surface toward its region dust colour AND flattens its normal, gated by a\n"
            "world-space noise texture, how up-facing the surface is, and its own gloss - so dust settles\n"
            "on tops and in hollows rather than uniformly.\n"
            "\n"
            "This is BIOME state: in a region whose dust amount is zero, nothing here will show anything.\n"
            "\n"
            "0 disables it, 1 is the game own strength, above 1 amplifies.");
          RemixGui::Checkbox("Game Metalness", &KenshiOptions::kenshiGameMetalnessObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Use the game's own metal map instead of a flat metallic constant.\n"
            "\n"
            "Kenshi shades with the same metallic workflow Remix does - diffuse is albedo x (1 - metal)\n"
            "and F0 is lerp(0.04, albedo, metal) - so this is a direct copy, not an approximation.\n"
            "Without it every material sits at a flat 0.1 and nothing in the game reads as metal.");
          RemixGui::DragFloat("Character Gloss", &KenshiOptions::kenshiCharacterGlossObject(),
                              0.02f, 0.0f, 4.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How strongly the game's own gloss drives roughness on CHARACTERS - skin and worn clothing.\n"
            "\n"
            "Kenshi keeps a character's gloss in the alpha of whichever layer covers the texel, and blends\n"
            "the two by the same coverage mask it uses for the colour - skin and clothing each keep their finish.\n"
            "\n"
            "Separate from Object Gloss Multiplier because the character shader declares no glossMult constant,\n"
            "which is why object gloss never reached characters and they had no gloss at all.\n"
            "\n"
            "0 disables it and leaves roughness as it was, 1 is the faithful translation, above 1 amplifies.");
          RemixGui::DragFloat("Object Gloss Multiplier", &KenshiOptions::kenshiObjectGlossMultiplierObject(),
                              0.02f, 0.0f, 4.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How strongly the game's per-object gloss drives roughness.\n"
            "\n"
            "Kenshi stores it in the ALPHA of the diffuse texture, scaled by the shader's glossMult,\n"
            "and shades GGX with alpha = 1 - 0.99 x gloss. Applied only to materials whose pixel shader\n"
            "declares that constant - on anything else the diffuse alpha is coverage, not gloss.\n"
            "\n"
            "0 disables it outright, 1 is the faithful translation, above 1 amplifies.\n"
            "\n"
            "The game's gloss maps are bunched near zero, so a faithful translation leaves most of a\n"
            "surface unchanged. Multiplying suits that shape: near-zero stays near-zero however hard\n"
            "it is pushed, so matte stays matte while the glossy minority separates quickly. Past\n"
            "1/multiplier the glossiest texels clip together.\n"
            "\n"
            "Terrain has its own control and is not affected by this.");
          RemixGui::DragFloat("Dust Definition", &KenshiOptions::kenshiDustDefinitionObject(), 0.01f, 0.0f, 4.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How much shape puffs of dust and smoke have. 0 is the game's own low\n"
            "contrast. Higher values give them denser, brighter cores and thinner rims.");
          RemixGui::DragFloat("Dust Minimum Brightness", &KenshiOptions::kenshiDustMinimumBrightnessObject(), 0.01f, 0.0f, 10.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How bright dust and smoke stay without any light on them, at night for\n"
            "example. 1 is about what the game itself does, 0 lets them turn black.");
          RemixGui::DragFloat("Particle Brightness", &KenshiOptions::kenshiParticleLightIntensityObject(),
                              0.05f, 0.0f, FLT_MAX, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Brightness of dust, smoke and haze billboards. Their light comes from\n"
            "the volumetric radiance cache rather than from the sun directly, so they\n"
            "do not follow the sun and sky scalars and can read brighter than raster.\n"
            "Affects only these particles - no other geometry, decal or reflection.");
          RemixGui::DragFloat("Rain Brightness", &KenshiOptions::kenshiRainBrightnessObject(),
                              0.01f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Brightness of rain after its captured sun-height factor. Rain is added\n"
            "to raster's LDR forward target but enters PT as HDR emission, so a unit\n"
            "value is far too strong after tone mapping. 0.05 is the raster-matched\n"
            "default; 0 hides rain. Does not affect dust, smoke or haze.");
          RemixGui::DragFloat("Rain Exposure Influence", &KenshiOptions::kenshiRainExposureInfluenceObject(),
                              0.01f, 0.0f, 1.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How much Remix's auto-exposure affects rain. 1 = full effect (rain\n"
            "brightens and dims with the scene's exposure). 0 = none: rain keeps its\n"
            "clear-daylight on-screen brightness everywhere, like raster rain.\n"
            "Applies to light and swamp rain too.");
          ImGui::Text("Current auto-exposure: %.1f (neutral at %.0f)",
                      kenshi_exposure::autoExposure.load(std::memory_order_relaxed),
                      kenshi_exposure::kRainReferenceExposure);

          // The heat haze reads a deferred G-buffer target the path-traced world
          // never writes, so without this it runs at full strength on every
          // pixel.
          RemixGui::DragFloat("Heat Haze Distance", &KenshiOptions::kenshiHeatHazeDistanceScaleObject(),
                              0.05f, 0.05f, 16.0f, "%.2f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Scales the distance at which the heat haze reaches full strength.\n"
            "1.0 reproduces the game's own ramp exactly - saturation at farClip/6,\n"
            "matching raster. Higher pushes full strength further away, so near and\n"
            "mid-range objects shimmer less; lower brings it closer.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Blood##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::DragFloat("Blood Roughness", &KenshiOptions::kenshiBloodRoughnessObject(),
                              0.01f, 0.0f, 1.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Roughness of blood on characters, creatures, severed limbs and the ground.\n"
            "\n"
            "LOW reads as wet and glossy; around 0.6 reads as dried. Blended by the same influence\n"
            "that blends the blood colour, so it only touches texels blood actually covers.\n"
            "\n"
            "The game gives blood no roughness at all, which is why it otherwise vanishes into skin\n"
            "under path-traced lighting.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Water##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Path-Traced Water", &KenshiOptions::kenshiWaterAdmitObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Admit Kenshi's water into the ray-traced scene.\n"
            "\n"
            "Off, the game still draws its water into a target the Remix composite overwrites,\n"
            "so it costs frame time and never appears. On, the whole-map water grid is traced;\n"
            "the per-zone near-water patches stay on the raster layer because they sit at the\n"
            "same height and would z-fight the grid.\n"
            "\n"
            "Takes effect on the next draw of each water family.");
          RemixGui::DragFloat("Water Roughness", &KenshiOptions::kenshiWaterRoughnessObject(),
                              0.005f, 0.0f, 1.0f, "%.3f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Perceptual roughness of the water surface.\n"
            "\n"
            "LOW reads as a calm mirror; around 0.3 reads as choppy. Everything that made the\n"
            "raster surface look wet lives in shading Remix never runs - two IBL cubemaps, a\n"
            "planar reflection mask and a Fresnel term - so without this water inherits the\n"
            "flat rtx.legacyMaterial.roughnessConstant and shades as matte paint.\n"
            "\n"
            "Rides the same per-draw field as object gloss, so Object Gloss Multiplier at 0\n"
            "disables it along with object gloss.");
          RemixGui::DragFloat("Water Reflection Clearance", &KenshiOptions::kenshiWaterReflectionClearanceObject(),
                              0.01f, 0.05f, 1.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Minimum outgoing-ray clearance relative to the flat water reflection.\n"
            "\n"
            "0.05 is the safe minimum; 1 prevents a ripple from lowering the ray beneath\n"
            "the flat reflection angle. Ripple normals whose rays\n"
            "already clear the selected limit are left exactly unchanged.");
          RemixGui::Checkbox("Rain Ripples", &KenshiOptions::kenshiWaterRainRipplesObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Apply animated rain-ring normals to path-traced water.\n"
            "This does not disable the visible rain weather effect.");
          RemixGui::DragFloat("Water Transparency", &KenshiOptions::kenshiWaterTransparencyObject(),
                              0.02f, 0.0f, 2.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "0 keeps water fully opaque. With Simulated Depth OFF, values above 0 select\n"
            "proper translucent water and scale its absorption distance.\n"
            "\n"
            "With Simulated Depth ON, water stays in the opaque primary G-buffer and this value\n"
            "scales the fade distance. 1 matches Kenshi's range; smaller values become opaque sooner.");
          RemixGui::Checkbox("Simulated Depth", &KenshiOptions::kenshiWaterSimulatedDepthObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Use a stable opaque primary water surface with a raster-style depth blend.\n"
            "\n"
            "A depth probe measures the bottom, then the normal path tracer shades submerged\n"
            "terrain and objects with their own materials, normals, shadows and indirect light.\n"
            "Terrain quality follows Secondary Ray Shading (Full blending is the default). The\n"
            "water surface keeps opaque-path reflections and receives Kenshi's primary-only glow.\n"
            "\n"
            "Turn this off to restore the normal Water Transparency switch between fully opaque\n"
            "and proper translucent water.");
          RemixGui::DragFloat("Water Glow", &KenshiOptions::kenshiWaterGlowBoostObject(),
                              0.01f, 0.0f, 2.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Primary-only unlit water colour, added on top of the lit surface.\n"
            "\n"
            "Reaches Kenshi's own glow term (water.hlsl:210), which the shipped game leaves\n"
            "at 0.0 in every water material - so the raster effect is inert too and this is\n"
            "the only way to see it.\n"
            "\n"
            "Weighted by the depth blend, so shallows stay clear while deeper water keeps its\n"
            "biome colour instead of collapsing onto the sun and sky reflection. Only the\n"
            "AMOUNT is global: the colour still comes from the per-biome colour map.\n"
            "\n"
            "Water never becomes a light source - shadows, NEE and indirect light do not see\n"
            "this. Requires Simulated Depth.");
          RemixGui::DragFloat("Water Colour Gain", &KenshiOptions::kenshiWaterColourGainObject(),
                              0.05f, 0.0f, 12.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How saturated the water's own colour is in the lit surface term.\n"
            "\n"
            "Kenshi does not light its water physically - it multiplies the sun diffuse by PI\n"
            "where a correct BRDF divides by it, and scales the ambient probe by 4. Biome colour\n"
            "only reaches the image through that term, so path-traced water lit correctly comes\n"
            "out roughly ten times less saturated than the raster original.\n"
            "\n"
            "1.0 is physically correct. Raise it to recover the raster look: more biome colour\n"
            "over the bottom in the shallows, and deep water that reads coloured rather than\n"
            "dark.\n"
            "\n"
            "Unlike Water Glow this term is LIT, so it still follows sun angle, time of day and\n"
            "cloud shadow. The two are independent - this does not touch the glow colour.\n"
            "\n"
            "Applies to the water colour only. The scum layer is an ordinary authored albedo\n"
            "that is already lit correctly, so it is not gained with it.");
          RemixGui::DragFloat("Rain Ripple Distance", &KenshiOptions::kenshiWaterRainDistanceObject(),
                              50.0f, 0.0f, 20000.0f, "%.0f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "World-unit distance beyond which rain rings fade out. 0 removes the limit.\n"
            "\n"
            "The game only draws rain on its NEAR water patches - the whole-map distant\n"
            "shader compiles rain out entirely - so its rings never appear beyond about\n"
            "4000 units. Remix traces ONE surface for both families, so without this the\n"
            "rings run to the clipmap's full reach.\n"
            "\n"
            "That range is also where distant reflections start to breathe: the rain map's\n"
            "alpha is a per-drop PHASE, and a mip is an average, so once a pixel covers many\n"
            "drops their phases collapse to one and every ring in view pulses together.\n"
            "\n"
            "Fades over the last quarter of the range, so no ring edge is visible.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Building Interiors##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Interior Culling", &KenshiOptions::kenshiInteriorClipObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Hide terrain, rock and vegetation that pokes into a building interior.\n"
            "Kenshi's raster does this with a screen-space depth slab, which cannot be\n"
            "ported: it is only valid along the view ray, so the intruding geometry\n"
            "would stay in every reflection and keep bleeding light into the room.\n"
            "This is the same cull done as a world-space volume test at the shading\n"
            "point, so reflections, GI and shadows all agree.\n"
            "Only active while the game is actually drawing an interior mask shell.");
          RemixGui::Checkbox("Also Cull Rock, Props and Weather",
                             &KenshiOptions::kenshiInteriorClipObjectsObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Raster parity. Extends the cull from terrain and grass to every other\n"
            "family that samples Kenshi's interior mask:\n"
            "  - rock and blended world meshes (triplanar)\n"
            "  - building parts, props and armour (objects)\n"
            "  - all 41 ambient weather particle materials, through one shared\n"
            "    pixel shader - rain, ash, blowing dust, wisps, drifting foliage.\n"
            "That last group is what keeps rain out of a room you are standing in.\n"
            "It needs the shell-accurate cull volume. Against the old bounding box\n"
            "it shaved slivers off the walls themselves, showing up as cracks along\n"
            "the terrain/building seams - if those ever come back, turn this off.");
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Anti-Culling##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          ImGui::TextWrapped("The game leaves out what is out of view. These keep it for shadows, light and reflections.");
          RemixGui::Checkbox("Buildings and Props Anti-Culling", &KenshiOptions::kenshiInstanceAntiCullingObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Keep buildings, furniture, crates and birds around the camera when they are out of view.\n"
            "Changes live.");
          RemixGui::DragFloat("Buildings and Props Radius", &KenshiOptions::kenshiInstanceAntiCullingRadiusObject(),
                              50.0f, 100.0f, 10000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Game units from the camera to the nearest point of each object's bounding box.\n"
            "At most 1500 while Direct Scene draws the buildings itself. Larger values cost\n"
            "more performance.");
          RemixGui::Checkbox("Universal Anti-Culling", &KenshiOptions::kenshiUniversalAntiCullingObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Keep every other nearby off-screen object for shadows and lighting:\n"
            "furniture, doors, interiors, lamps, items, characters and grass.\n"
            "Changes live. Off restores native culling for them.");
          RemixGui::DragFloat("Universal Radius", &KenshiOptions::kenshiUniversalAntiCullingRadiusObject(),
                              50.0f, 100.0f, 10000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Game units from the camera to the nearest point of each object's bounding box.\n"
            "Remix also stops keeping undrawn objects beyond this range.");
          RemixGui::DragFloat("Character Radius", &KenshiOptions::kenshiCharacterAntiCullingRadiusObject(),
                              50.0f, 0.0f, 10000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Bodies, heads, clothing, armour and weapons. Skinned characters are expensive.\n"
            "0 leaves characters to native culling.");
          RemixGui::Checkbox("Skip Characters Behind Hills", &KenshiOptions::kenshiHideBehindHillsObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Leave out characters that hills hide completely from the camera. The game draws them all.\n"
            "Only the ground counts as cover, never within 1000 units. Changes live.");
          RemixGui::Checkbox("Shadow Anti-Culling", &KenshiOptions::kenshiShadowAntiCullingObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Beyond each range, also keep off-screen objects whose sun shadow can fall on screen.\n"
            "Inactive at night and with the sun near the horizon. Grass excluded. Changes live.");
          RemixGui::DragFloat("Shadow Distance", &KenshiOptions::kenshiShadowAntiCullingDistanceObject(),
                              100.0f, 0.0f, 30000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Farthest distance for the shadow check, in game units from the camera.\n"
            "Larger values keep longer evening shadows and cost more memory.");
          RemixGui::DragFloat("Shadow Height Factor", &KenshiOptions::kenshiShadowHeightFactorObject(),
                              1.0f, 0.0f, 1000.0f, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Shadow-check an object only up to this many times its own height.\n"
            "Tall cliffs, ridges and buildings reach far; small objects and flat ground do not.\n"
            "Characters, grass, interiors and items are never shadow-checked, furniture, lamps and\n"
            "doors only when they are large, such as gates and windmills. 0 = no limit.");
          if (RemixGui::CollapsingHeader("Without Direct Scene##KenshiAntiCulling", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::TextWrapped("These do little or nothing while Direct Scene is on and its ranges are above 0.");
            RemixGui::Checkbox("Terrain Features Anti-Culling", &KenshiOptions::kenshiTerrainFeatureAntiCullingObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
              "Keep nearby off-screen rocks, cliffs, landmark formations, static debris\n"
              "and rigid scenery batches available for shadows and lighting.\n"
              "Changes live. Off restores native culling. Wind-animated batches are excluded.");
            RemixGui::DragFloat("Terrain Features Radius", &KenshiOptions::kenshiTerrainFeatureAntiCullingRadiusObject(),
                                50.0f, 100.0f, 10000.0f, "%.0f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Game units from the camera to the nearest point of each feature's bounding box.\n"
              "Larger values retain more geometry and can noticeably increase CPU, GPU and memory cost.");
            RemixGui::DragFloat("Vegetation Radius", &KenshiOptions::kenshiVegetationAntiCullingRadiusObject(),
                                50.0f, 0.0f, 10000.0f, "%.0f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Forest pages: batched trees and bushes, static or wind-animated.\n"
              "Separate from rocks and cliffs. 0 leaves them to native culling.");
            RemixGui::DragFloat("Grass Radius", &KenshiOptions::kenshiGrassAntiCullingRadiusObject(),
                                50.0f, 0.0f, 10000.0f, "%.0f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Grass pages. 0 leaves grass to native culling.");
          RemixGui::Checkbox("Terrain Anti-Culling", &KenshiTerrainOptions::antiCullingObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
              "Keep nearby off-screen terrain available for shadows and lighting. Changes live.");
            RemixGui::DragFloat("Terrain Radius", &KenshiTerrainOptions::antiCullingRadiusObject(),
                              50.0f, 100.0f, FLT_MAX, "%.0f", sliderFlags);
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Game units from the camera to the nearest point of each terrain section's bounds.\n"
            "Ctrl+click to type a radius. Minimum 100; no fixed upper limit.\n"
              "Larger values retain more terrain and cost more performance.");
            RemixGui::Checkbox("Light Anti-Culling", &KenshiOptions::kenshiLightAntiCullingObject());
            RemixGui::SetTooltipToLastWidgetOnHover(
              "Keep local lights the game culls off-screen while their light still reaches the screen.\n"
              "Not needed while Kenshi's Light List is in use, which has them all.");
          ImGui::Unindent();
        }
          ImGui::Unindent();
        }

        if (RemixGui::CollapsingHeader("Terrain##Kenshi", collapsingHeaderFlags)) {
          ImGui::Indent();
          RemixGui::Checkbox("Biome Cross-Fade", &KenshiTerrainOptions::biomeBlendObject());
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Fade between neighbouring biome material sets instead of stepping at the\n"
            "boundary. One of the meeting biomes is chosen per hit, weighted by the\n"
            "game's own blendMap, and the path tracer resolves the mixture.\n"
            "Off restores the hard boundary and makes every terrain record identical\n"
            "to the single-set runtime.\n"
            "Takes effect as chunks are resubmitted; reload to apply it everywhere.");
          RemixGui::DragFloat("Layer Gloss", &KenshiTerrainOptions::glossStrengthObject(),
                              0.01f, 0.0f, 1.0f, "%.2f");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "How strongly the terrain's own gloss drives roughness.\n"
            "Kenshi stores it in the alpha of every terrain detail layer and blends it\n"
            "with the same weights as the colour; this maps it to perceptual roughness\n"
            "as 1 - gloss.\n"
            "0 keeps the flat rtx.legacyMaterial.roughnessConstant that every\n"
            "non-replaced material uses. 1 uses the game's value outright.\n"
            "Terrain only - no other material family exposes a gloss the bridge can\n"
            "read yet, so they stay on the flat default either way.");
          RemixGui::Combo("Secondary Ray Shading",
                          &KenshiTerrainOptions::secondaryShadingModeObject(),
                          "Full blending\0One tiled base layer\0Macro colour only\0");
          RemixGui::SetTooltipToLastWidgetOnHover(
            "Terrain shading quality on indirect ray hits. Primary terrain is always\n"
            "fully blended, and visibility rays never run the terrain compositor in\n"
            "any mode - they read opacity, which it does not affect.\n"
            "The image history resets once after changing this.");
          ImGui::Unindent();
        }

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Sky Tuning", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        // Sky mode selection.
        skyModeCombo.getKey(&RtxOptions::skyModeObject());
        RemixGui::SetTooltipToLastWidgetOnHover("Skybox Rasterization: Traditional skybox rendering\nPhysical Atmosphere: Hillaire atmospheric scattering");

        if (RtxOptions::skyMode() == SkyMode::SkyboxRasterization) {
          RemixGui::DragFloat("Sky Brightness", &RtxOptions::skyBrightnessObject(), 0.01f, 0.01f, FLT_MAX, "%.3f", sliderFlags);
        } else {
          ImGui::Separator();
          ImGui::Text("Atmosphere Presets:");

          if (ImGui::Button("Earth (Default)", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(20.0f, 20.0f, 20.0f));
            RtxOptions::planetRadiusObject().setImmediately(6371.0f);
            RtxOptions::atmosphereThicknessObject().setImmediately(100.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(5.8e-3f, 13.5e-3f, 33.1e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(3.996e-3f, 3.996e-3f, 3.996e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.8f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(2.04e-3f, 4.97e-3f, 2.14e-4f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(25.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(15.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Physically accurate Earth atmosphere parameters from Hillaire paper");

          ImGui::SameLine();
          if (ImGui::Button("Mars", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(15.0f, 12.0f, 10.0f));
            RtxOptions::planetRadiusObject().setImmediately(3389.5f);
            RtxOptions::atmosphereThicknessObject().setImmediately(50.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(8.0e-3f, 10.0e-3f, 12.0e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(8.0e-3f, 8.0e-3f, 8.0e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.7f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(0.0f, 0.0f, 0.0f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(0.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(1.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Mars-like atmosphere: thin, dusty, yellowish sky with blue sunsets");

          ImGui::SameLine();
          if (ImGui::Button("Clear Sky", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(25.0f, 25.0f, 25.0f));
            RtxOptions::planetRadiusObject().setImmediately(6371.0f);
            RtxOptions::atmosphereThicknessObject().setImmediately(80.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(4.0e-3f, 9.0e-3f, 22.0e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(1.0e-3f, 1.0e-3f, 1.0e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.9f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(2.04e-3f, 4.97e-3f, 2.14e-4f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(25.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(15.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Crystal clear atmosphere with minimal haze");

          if (ImGui::Button("Polluted/Hazy", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(18.0f, 18.0f, 18.0f));
            RtxOptions::planetRadiusObject().setImmediately(6371.0f);
            RtxOptions::atmosphereThicknessObject().setImmediately(100.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(5.8e-3f, 13.5e-3f, 33.1e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(12.0e-3f, 12.0e-3f, 12.0e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.65f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(2.04e-3f, 4.97e-3f, 2.14e-4f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(25.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(15.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Heavy atmospheric haze with strong light scattering");

          ImGui::SameLine();
          if (ImGui::Button("Alien World", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(15.0f, 22.0f, 18.0f));
            RtxOptions::planetRadiusObject().setImmediately(5000.0f);
            RtxOptions::atmosphereThicknessObject().setImmediately(120.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(4.0e-3f, 18.0e-3f, 10.0e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(5.0e-3f, 5.0e-3f, 5.0e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.75f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(1.0e-3f, 0.5e-3f, 3.0e-3f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(30.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(20.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Fictional alien atmosphere with green-tinted scattering");

          ImGui::SameLine();
          if (ImGui::Button("Desert Planet", ImVec2(120, 0))) {
            RtxOptions::sunIlluminanceObject().setImmediately(Vector3(28.0f, 24.0f, 18.0f));
            RtxOptions::planetRadiusObject().setImmediately(6000.0f);
            RtxOptions::atmosphereThicknessObject().setImmediately(90.0f);
            RtxOptions::rayleighScatteringObject().setImmediately(Vector3(7.0e-3f, 11.0e-3f, 18.0e-3f));
            RtxOptions::mieScatteringObject().setImmediately(Vector3(15.0e-3f, 12.0e-3f, 8.0e-3f));
            RtxOptions::mieAnisotropyObject().setImmediately(0.6f);
            RtxOptions::ozoneAbsorptionObject().setImmediately(Vector3(0.5e-3f, 1.0e-3f, 0.1e-3f));
            RtxOptions::ozoneLayerAltitudeObject().setImmediately(20.0f);
            RtxOptions::ozoneLayerWidthObject().setImmediately(10.0f);
          }
          RemixGui::SetTooltipToLastWidgetOnHover("Hot, arid world with sandy atmospheric dust");

          ImGui::Separator();

          RemixGui::Checkbox("Use Sky View LUT", &RtxOptions::useSkyViewLutObject());
          RemixGui::SetTooltipToLastWidgetOnHover("Sample the precomputed sky-view LUT on ray misses instead of ray marching the atmosphere per ray.\nVisually identical at a fraction of the GPU cost; disable only to A/B compare against the reference inline evaluation.");

          if (ImGui::TreeNode("Atmosphere Parameters")) {
            RemixGui::DragFloat("Sun Size", &RtxOptions::sunSizeObject(), 0.01f, 0.0f, 10.0f, "%.3f deg", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Size of sun disc in degrees");

            RemixGui::DragFloat("Sun Intensity", &RtxOptions::sunIntensityObject(), 0.01f, 0.0f, 100.0f, "%.2f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Strength of Sun");

            RemixGui::DragFloat("Sun Elevation", &RtxOptions::sunElevationObject(), 0.01f, -90.0f, 90.0f, "%.2f deg", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Sun angle from horizon");

            RemixGui::DragFloat("Sun Rotation", &RtxOptions::sunRotationObject(), 0.01f, 0.0f, 360.0f, "%.1f deg", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Rotation of sun around zenith");

            RemixGui::DragFloat("Altitude", &RtxOptions::altitudeObject(), 1.0f, 0.0f, 100000.0f, "%.0f m", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Height from sea level");

            RemixGui::DragFloat("Air", &RtxOptions::airDensityObject(), 0.01f, 0.0f, 100.0f, "%.2f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Density of air molecules");

            RemixGui::DragFloat("Dust", &RtxOptions::aerosolDensityObject(), 0.01f, 0.0f, 100.0f, "%.2f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Density of aerosols/dust");

            RemixGui::DragFloat("Ozone", &RtxOptions::ozoneDensityObject(), 0.01f, 0.0f, 100.0f, "%.2f", sliderFlags);
            RemixGui::SetTooltipToLastWidgetOnHover("Density of ozone layer");

            if (ImGui::TreeNode("Advanced")) {
              RemixGui::DragFloat("Planet Radius", &RtxOptions::planetRadiusObject(), 10.0f, 1000.0f, 10000.0f, "%.0f km", sliderFlags);
              RemixGui::DragFloat("Atmosphere Thickness", &RtxOptions::atmosphereThicknessObject(), 1.0f, 10.0f, 500.0f, "%.0f km", sliderFlags);
              RemixGui::DragFloat("Mie Anisotropy", &RtxOptions::mieAnisotropyObject(), 0.01f, -1.0f, 1.0f, "%.2f", sliderFlags);

              RemixGui::DragFloat3("Base Sun Illuminance", &RtxOptions::sunIlluminanceObject(), 0.1f, 0.0f, 100.0f, "%.1f", sliderFlags);
              RemixGui::DragFloat3("Base Rayleigh", &RtxOptions::rayleighScatteringObject(), 0.0001f, 0.0f, 0.1f, "%.6f", sliderFlags);
              RemixGui::DragFloat3("Base Mie", &RtxOptions::mieScatteringObject(), 0.0001f, 0.0f, 0.1f, "%.6f", sliderFlags);
              RemixGui::DragFloat3("Base Ozone", &RtxOptions::ozoneAbsorptionObject(), 0.0001f, 0.0f, 0.01f, "%.6f", sliderFlags);
              RemixGui::DragFloat("Ozone Layer Altitude", &RtxOptions::ozoneLayerAltitudeObject(), 0.5f, 0.0f, 50.0f, "%.1f km", sliderFlags);
              RemixGui::DragFloat("Ozone Layer Width", &RtxOptions::ozoneLayerWidthObject(), 0.5f, 1.0f, 30.0f, "%.1f km", sliderFlags);

              ImGui::TreePop();
            }

            ImGui::TreePop();
          }
        }

        RemixGui::InputInt("First N Untextured Draw Calls", &RtxOptions::skyDrawcallIdThresholdObject(), 1, 1, 0);
        RemixGui::SliderFloat("Sky Min Z Threshold", &RtxOptions::skyMinZThresholdObject(), 0.0f, 1.0f);
        skyAutoDetectCombo.getKey(&RtxOptions::skyAutoDetectObject());

        if (RemixGui::CollapsingHeader("Advanced", collapsingHeaderClosedFlags)) {
          ImGui::Indent();

          RemixGui::Checkbox("Reproject Sky to Main Camera", &RtxOptions::skyReprojectToMainCameraSpaceObject());
          {
            ImGui::BeginDisabled(!RtxOptions::skyReprojectToMainCameraSpace());
            RemixGui::DragFloat("Reprojected Sky Scale", &RtxOptions::skyReprojectScaleObject(), 1.0f, 0.1f, 1000.0f);
            RemixGui::Checkbox("Force Auto-Detected Sky to Reproject", &RtxOptions::skyForceAutoDetectedToReprojectObject());
            ImGui::EndDisabled();
          }
          RemixGui::DragFloat("Sky Auto-Detect Unique Camera Search Distance", &RtxOptions::skyAutoDetectUniqueCameraDistanceObject(), 1.0f, 0.1f, 1000.0f);

          RemixGui::Checkbox("Force HDR sky", &RtxOptions::skyForceHDRObject());

          static const char* exts[] = { "256 (1.5MB vidmem)", "512 (6MB vidmem)", "1024 (24MB vidmem)",
            "2048 (96MB vidmem)", "4096 (384MB vidmem)", "8192 (1.5GB vidmem)" };

          static int extIdx;
          extIdx = std::clamp(bit::tzcnt(RtxOptions::skyProbeSide()), 8u, 13u) - 8;

          if (RemixGui::Combo("Sky Probe Extent", &extIdx, exts, IM_ARRAYSIZE(exts))) {
            RemixGui::CheckRtxOptionPopups(&RtxOptions::skyProbeSideObject());
          }
          RtxOptions::skyProbeSide.setDeferred(1 << (extIdx + 8));

          ImGui::Unindent();
        }
        ImGui::Unindent();
      }

      if (RtxOptions::Eye::showOptions() && RemixGui::CollapsingHeader("Eyes", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Enable eye shading", &RtxOptions::Eye::enableObject());
        ImGui::BeginDisabled(!RtxOptions::Eye::enable());
        RemixGui::Checkbox("Detect texture-generation draw call as Eye", &RtxOptions::Eye::assumeViewTexgenModeAsEyeObject());
        RemixGui::DragFloat("Eye Whites Albedo Scale", &RtxOptions::Eye::eyeWhitesAlbedoScaleObject(), 0.01F);
        RemixGui::DragFloat("Normals: Eyeball Offset", &RtxOptions::Eye::eyeballSphereOffsetObject(), 0.001F);
        RemixGui::DragFloat("Normals: Cornea Offset", &RtxOptions::Eye::corneaSphereOffsetObject(), 0.001F);
        RemixGui::DragFloat("Iris Radius", &RtxOptions::Eye::irisRadiusObject(), 0.001F);
        RemixGui::DragFloat("Iris Depth", &RtxOptions::Eye::irisDepthObject(), 0.001F);
        ImGui::EndDisabled();
        ImGui::Unindent();
      }

      auto common = ctx->getCommonObjects();
      common->getSceneManager().getLightManager().showImguiSettings();

      showMaterialOptions();

      if (RemixGui::CollapsingHeader("Fog Tuning", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        ImGui::PushID("FogInfos");
        if (RemixGui::CollapsingHeader("Explanation", collapsingHeaderClosedFlags)) {
          ImGui::Indent();
          ImGui::TextWrapped("In D3D11, every draw call comes with its own fog settings."
            " In Remix pathtracing, all rays need to use the same fog setting."
            " So Remix will choose the earliest valid non-sky fog to use."

            "\n\nIn some games, fog can be used to indicate the player is inside some "
            "translucent medium, like being underwater.  In path tracing this is "
            "better represented as starting inside a translucent material.  To "
            "support this, you can copy one or more of the fog hashes listed below, "
            "and specify a translucent replacement material in your mod.usda."

            "\n\nThis replacement material should share transmittance and ior properties"
            " with your water material, but does not need any textures set."

            "\n\nReplacing a given fog state with a translucent material will disable that "
            "fog."
          );
          ImGui::Unindent();
        }

        constexpr static const char* fogModes[] = {
          "DX11_FOG_NONE",
          "DX11_FOG_EXP",
          "DX11_FOG_EXP2",
          "DX11_FOG_LINEAR",
        };

        {
          const std::lock_guard<std::mutex> lock(g_imguiFogMapMutex);
          for (const auto& pair : g_imguiFogMap) {
            const std::string hashString = hashToString(pair.first);
            const char* replaced = ctx->getCommonObjects()->getSceneManager().getAssetReplacer()->getReplacementMaterial(pair.first) ? 
              " (Replaced)" : "";
            const char* usedAsMain = (g_usedFogStateHash == pair.first) ? " (Used for Rendering)" : "";
            ImGui::Text("Hash: %s%s%s", hashString.c_str(), replaced, usedAsMain);
            const FogState& fog = pair.second;
            ImGui::Indent();

            if (ImGui::Button(str::format("Copy hash to clipboard##fog_list", hashString).c_str())) {
              ImGui::SetClipboardText(hashString.c_str());
            }
            if (uint32_t(fog.mode) < 4) {
              ImGui::Text("Mode: %s", fogModes[uint32_t(fog.mode)]);
            } else {
              ImGui::Text("Mode: unknown enum value: %u", uint32_t(fog.mode));
            }
            ImGui::Text("Color: %.2f %.2f %.2f", fog.color.r, fog.color.g, fog.color.b);
            ImGui::Text("Scale: %.2f", fog.scale);
            ImGui::Text("End: %.2f", fog.end);
            ImGui::Text("Density: %.2f", fog.density);
            
            ImGui::Unindent();
          }
        }
        ImGui::PopID();
        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Input", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Restore Mouse Position on Remix UI Close", &RtxOptions::restoreCursorPositionObject());
        ImGui::Unindent();
      }

      //separator();
      ImGui::EndTabItem();
    }

    ImGui::PopItemWidth();
    ImGui::EndTabBar();
  }

  void ImGUI::adjustStyleBackgroundAlpha(const float& alpha, ImGuiStyle* dst) {
    ImGuiStyle* style = dst ? dst : &ImGui::GetStyle();
    ImVec4& currColor = style->Colors[ImGuiCol_WindowBg];
    currColor.w = alpha;
  }

  void ImGUI::updateWindowWidths() {
    // Developer menu
    m_windowWidth = largeUiMode() ? m_largeWindowWidth : m_regularWindowWidth + (compactGui() ? 0.0f : 42.0f);

    // User menu popup
    m_userWindowWidth = largeUiMode() ? m_largeUserWindowWidth : m_regularUserWindowWidth;
    m_userWindowHeight = largeUiMode() ? m_largeUserWindowHeight : m_regularUserWindowHeight;
  }

  void ImGUI::setToolkitStyle(ImGuiStyle* dst) {
    ImGuiStyle* style = dst ? dst : &ImGui::GetStyle();

    style->Alpha = 1.0f;
    style->DisabledAlpha = 0.5f;

    style->WindowPadding = ImVec2(8.0f, 10.0f);
    style->FramePadding = compactGui() ? ImVec2(4.0f, 3.0f) : ImVec2(5.0f, 4.0f);
    style->CellPadding = ImVec2(5.0f, 4.0f);
    style->ItemSpacing = compactGui() ? ImVec2(8.0f, 4.0f) : ImVec2(3.0f, 5.0f);
    style->ItemInnerSpacing = ImVec2(4.0f, 4.0f);
    style->IndentSpacing = 10.0f;
    style->ColumnsMinSpacing = 10.0f;
    style->ScrollbarSize = 15.0f;
    style->GrabMinSize = 10.0f;

    style->WindowBorderSize = 1.5f;
    style->ChildBorderSize = 1.5f;
    style->PopupBorderSize = 1.5f;
    style->FrameBorderSize = 1.5f;
    style->TabBorderSize = 0.0f;

    style->WindowRounding = 0.0f;
    style->ChildRounding = 2.0f;
    style->FrameRounding = 3.0f;
    style->PopupRounding = 2.0f;
    style->ScrollbarRounding = 2.0f;
    style->GrabRounding = 1.0f;
    style->TabRounding = 2.0f;
    style->WindowMenuButtonPosition = ImGuiDir_None;

    style->WindowMinSize = ImVec2(32, 32);
    style->TouchExtraPadding = ImVec2(0, 0);
    style->LogSliderDeadzone = 4.0f;
    style->TabMinWidthForCloseButton = 0.0f;
    style->DisplayWindowPadding = ImVec2(19, 19);
    style->DisplaySafeAreaPadding = ImVec2(3, 3);
    style->MouseCursorScale = 1.0f;

    style->Colors[ImGuiCol_WindowBg] = ImVec4(0.188f, 0.188f, 0.188f, backgroundAlpha());
    style->Colors[ImGuiCol_PopupBg] = ImVec4(0.188f, 0.188f, 0.188f, 1.00f);
    style->Colors[ImGuiCol_Text] = ImVec4(0.8f, 0.8f, 0.8f, 1.00f);
    style->Colors[ImGuiCol_TextDisabled] = ImVec4(0.44f, 0.44f, 0.44f, 1.00f);
    style->Colors[ImGuiCol_ChildBg] = ImVec4(0.16f, 0.16f, 0.16f, 0.86f);
    style->Colors[ImGuiCol_Border] = ImVec4(0.34f, 0.34f, 0.34f, 1.0f);
    style->Colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    style->Colors[ImGuiCol_FrameBg] = ImVec4(0.188f, 0.188f, 0.188f, 1.00f);
    style->Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.15f, 0.30f, 0.35f, 1.00f);
    style->Colors[ImGuiCol_FrameBgActive] = ImVec4(0.10f, 0.15f, 0.16f, 0.59f);
    style->Colors[ImGuiCol_TitleBg] = ImVec4(0.06f, 0.06f, 0.06f, 1.00f);
    style->Colors[ImGuiCol_TitleBgActive] = ImVec4(0.06f, 0.06f, 0.06f, 1.00f);
    style->Colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.15f, 0.15f, 0.15f, 0.98f);
    style->Colors[ImGuiCol_MenuBarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    style->Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.24f);
    style->Colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.25f, 0.25f, 0.25f, 1.00f);
    style->Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.31f, 0.31f, 0.31f, 0.78f);
    style->Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.78f, 0.78f, 0.78f, 0.33f);
    style->Colors[ImGuiCol_CheckMark] = ImVec4(0.53f, 0.53f, 0.53f, 1.00f);
    style->Colors[ImGuiCol_SliderGrab] = ImVec4(1.00f, 1.00f, 1.00f, 0.39f);
    style->Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.10f, 0.46f, 0.56f, 1.00f);
    style->Colors[ImGuiCol_Button] = ImVec4(0.121f, 0.129f, 0.141f, 1.00f);
    style->Colors[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.27f, 0.27f, 1.00f);
    style->Colors[ImGuiCol_ButtonActive] = ImVec4(0.40f, 0.44f, 0.45f, 1.00f);
    style->Colors[ImGuiCol_Header] = ImVec4(0.125f, 0.125f, 0.125f, 1.00f);
    style->Colors[ImGuiCol_HeaderHovered] = ImVec4(0.17f, 0.25f, 0.27f, 0.78f);
    style->Colors[ImGuiCol_HeaderActive] = ImVec4(0.17f, 0.25f, 0.27f, 0.78f);
    style->Colors[ImGuiCol_Separator] = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
    style->Colors[ImGuiCol_SeparatorHovered] = ImVec4(0.15f, 0.52f, 0.66f, 0.30f);
    style->Colors[ImGuiCol_SeparatorActive] = ImVec4(0.30f, 0.69f, 0.84f, 0.39f);
    style->Colors[ImGuiCol_ResizeGrip] = ImVec4(0.43f, 0.43f, 0.43f, 0.51f);
    style->Colors[ImGuiCol_ResizeGripHovered] = ImVec4(0.07f, 0.39f, 0.47f, 0.59f);
    style->Colors[ImGuiCol_ResizeGripActive] = ImVec4(0.30f, 0.69f, 0.84f, 0.39f);
    style->Colors[ImGuiCol_Tab] = ImVec4(0.00f, 0.00f, 0.00f, 0.37f);
    style->Colors[ImGuiCol_TabHovered] = ImVec4(0.22f, 0.33f, 0.36f, 1.00f);
    style->Colors[ImGuiCol_TabActive] = ImVec4(0.11f, 0.42f, 0.51f, 1.00f);
    style->Colors[ImGuiCol_TabUnfocused] = ImVec4(0.00f, 0.00f, 0.00f, 0.16f);
    style->Colors[ImGuiCol_TabUnfocusedActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    style->Colors[ImGuiCol_PlotLines] = ImVec4(1.00f, 1.00f, 1.00f, 0.35f);
    style->Colors[ImGuiCol_PlotLinesHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    style->Colors[ImGuiCol_PlotHistogram] = ImVec4(1.00f, 1.00f, 1.00f, 0.35f);
    style->Colors[ImGuiCol_PlotHistogramHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    style->Colors[ImGuiCol_TableHeaderBg] = ImVec4(0.16f, 0.16f, 0.16f, 1.00f);
    style->Colors[ImGuiCol_TableBorderStrong] = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_TableBorderLight] = ImVec4(0.00f, 0.00f, 0.00f, 0.54f);
    style->Colors[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.39f);
    style->Colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.11f, 0.42f, 0.51f, 0.35f);
    style->Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_DragDropTarget] = ImVec4(0.00f, 0.51f, 0.39f, 0.31f);
    style->Colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    style->Colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.80f, 0.80f, 0.80f, 0.20f);
    style->Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.56f);
  }

  void ImGUI::setLegacyStyle(ImGuiStyle* dst) {
    ImGuiStyle* style = dst ? dst : &ImGui::GetStyle();

    // Original ImGui theme from ImGuiStyle::ImGuiStyle()
    style->Alpha = 1.0f;
    style->DisabledAlpha = 0.60f;
    style->WindowPadding = ImVec2(8, 8);
    style->WindowRounding = 0.0f;
    style->WindowBorderSize = 1.0f;
    style->WindowMinSize = ImVec2(32, 32);
    style->WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style->WindowMenuButtonPosition = ImGuiDir_Left;
    style->ChildRounding = 0.0f;
    style->ChildBorderSize = 1.0f;
    style->PopupRounding = 0.0f;
    style->PopupBorderSize = 1.0f;
    style->FramePadding = compactGui() ? ImVec2(4, 3) : ImVec2(7, 5);
    style->FrameRounding = 0.0f;
    style->FrameBorderSize = 0.0f;
    style->ItemSpacing = compactGui() ? ImVec2(8, 4) : ImVec2(3, 5);
    style->ItemInnerSpacing = compactGui() ? ImVec2(4, 4) : ImVec2(3, 8);
    style->CellPadding = ImVec2(4, 2);
    style->TouchExtraPadding = ImVec2(0, 0);
    style->IndentSpacing = 21.0f;
    style->ColumnsMinSpacing = 6.0f;
    style->ScrollbarSize = 14.0f;
    style->ScrollbarRounding = 9.0f;
    style->GrabMinSize = 10.0f;
    style->GrabRounding = 0.0f;
    style->LogSliderDeadzone = 4.0f;
    style->TabRounding = 4.0f;
    style->TabBorderSize = 0.0f;
    style->TabMinWidthForCloseButton = 0.0f;
    style->ColorButtonPosition = ImGuiDir_Right;
    style->ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style->SelectableTextAlign = ImVec2(0.0f, 0.0f);
    style->DisplayWindowPadding = ImVec2(19, 19);
    style->DisplaySafeAreaPadding = ImVec2(3, 3);
    style->MouseCursorScale = 1.0f;
    style->AntiAliasedLines = true;
    style->AntiAliasedLinesUseTex = true;
    style->AntiAliasedFill = true;
    style->CurveTessellationTol = 1.25f;
    style->CircleTessellationMaxError = 0.30f;
    ImGui::StyleColorsDark(style);

    // Remix changes
    style->Colors[ImGuiCol_WindowBg] = ImVec4(0.f, 0.f, 0.f, backgroundAlpha());
    style->Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.f, 0.f, 0.f, 0.4f);
    style->TabRounding = 1;
  }

  void ImGUI::setNvidiaStyle(ImGuiStyle* dst) {
    ImGuiStyle* style = dst ? dst : &ImGui::GetStyle();

    // Based on legacy theme
    setLegacyStyle(style);

    style->Colors[ImGuiCol_Text] = ImVec4(0.91f, 0.91f, 0.91f, 1.00f);
    style->Colors[ImGuiCol_TextDisabled] = ImVec4(0.44f, 0.44f, 0.44f, 1.00f);
    style->Colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.10f, 0.10f, 0.90f);
    style->Colors[ImGuiCol_ChildBg] = ImVec4(0.19f, 0.19f, 0.19f, 0.80f);
    style->Colors[ImGuiCol_PopupBg] = ImVec4(0.28f, 0.28f, 0.28f, 1.00f);
    style->Colors[ImGuiCol_Border] = ImVec4(0.31f, 0.31f, 0.31f, 0.20f);
    style->Colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.23f);
    style->Colors[ImGuiCol_FrameBg] = ImVec4(0.19f, 0.19f, 0.19f, 1.00f);
    style->Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.33f, 0.47f, 0.08f, 1.00f);
    style->Colors[ImGuiCol_FrameBgActive] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_TitleBg] = ImVec4(0.20f, 0.20f, 0.20f, 0.98f);
    style->Colors[ImGuiCol_TitleBgActive] = ImVec4(0.15f, 0.15f, 0.15f, 0.98f);
    style->Colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.15f, 0.15f, 0.15f, 0.98f);
    style->Colors[ImGuiCol_MenuBarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    style->Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.24f);
    style->Colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.34f, 0.34f, 0.34f, 0.39f);
    style->Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.54f, 0.54f, 0.54f, 0.47f);
    style->Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.78f, 0.78f, 0.78f, 0.33f);
    style->Colors[ImGuiCol_CheckMark] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    style->Colors[ImGuiCol_SliderGrab] = ImVec4(1.00f, 1.00f, 1.00f, 0.39f);
    style->Colors[ImGuiCol_SliderGrabActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.31f);
    style->Colors[ImGuiCol_Button] = ImVec4(0.15f, 0.15f, 0.15f, 1.00f);
    style->Colors[ImGuiCol_ButtonHovered] = ImVec4(0.33f, 0.47f, 0.08f, 1.00f);
    style->Colors[ImGuiCol_ButtonActive] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_Header] = ImVec4(0.13f, 0.13f, 0.13f, 1.00f);
    style->Colors[ImGuiCol_HeaderHovered] = ImVec4(0.33f, 0.47f, 0.08f, 1.00f);
    style->Colors[ImGuiCol_HeaderActive] = ImVec4(0.33f, 0.47f, 0.08f, 1.00f);
    style->Colors[ImGuiCol_Separator] = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
    style->Colors[ImGuiCol_SeparatorHovered] = ImVec4(0.32f, 0.46f, 0.06f, 1.00f);
    style->Colors[ImGuiCol_SeparatorActive] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_ResizeGrip] = ImVec4(0.43f, 0.43f, 0.43f, 0.51f);
    style->Colors[ImGuiCol_ResizeGripHovered] = ImVec4(0.32f, 0.46f, 0.06f, 1.00f);
    style->Colors[ImGuiCol_ResizeGripActive] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_Tab] = ImVec4(0.00f, 0.00f, 0.00f, 0.37f);
    style->Colors[ImGuiCol_TabHovered] = ImVec4(0.32f, 0.46f, 0.06f, 1.00f);
    style->Colors[ImGuiCol_TabActive] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_TabUnfocused] = ImVec4(0.00f, 0.00f, 0.00f, 0.16f);
    style->Colors[ImGuiCol_TabUnfocusedActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    style->Colors[ImGuiCol_PlotLines] = ImVec4(1.00f, 1.00f, 1.00f, 0.35f);
    style->Colors[ImGuiCol_PlotLinesHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    style->Colors[ImGuiCol_PlotHistogram] = ImVec4(1.00f, 1.00f, 1.00f, 0.35f);
    style->Colors[ImGuiCol_PlotHistogramHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    style->Colors[ImGuiCol_TableHeaderBg] = ImVec4(0.16f, 0.16f, 0.16f, 1.00f);
    style->Colors[ImGuiCol_TableBorderStrong] = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_TableBorderLight] = ImVec4(0.00f, 0.00f, 0.00f, 0.54f);
    style->Colors[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.39f);
    style->Colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.46f, 0.73f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
    style->Colors[ImGuiCol_DragDropTarget] = ImVec4(0.00f, 0.51f, 0.39f, 0.31f);
    style->Colors[ImGuiCol_NavHighlight] = ImVec4(0.26f, 0.59f, 0.98f, 1.00f);
    style->Colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    style->Colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.80f, 0.80f, 0.80f, 0.20f);
    style->Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.56f);
  }

  void ImGUI::onThemeChange(DxvkDevice* device) {
    if (GImGui != nullptr) {
      ImGUI& gui = device->getCommon()->getImgui();
      gui.setupStyle();

    }
  }

  void ImGUI::onBackgroundAlphaChange(DxvkDevice* device) {
    if (GImGui != nullptr) {
      ImGUI& gui = device->getCommon()->getImgui();
      gui.adjustStyleBackgroundAlpha(backgroundAlpha());
    }
  }

  void ImGUI::setupStyle(ImGuiStyle* dst) {
    ImGui::GetIO().FontDefault = largeUiMode() ? m_largeFont : m_regularFont;
    updateWindowWidths();
   
    ImGuiStyle* style = dst ? dst : &ImGui::GetStyle();
    switch (themeGui())
    {
    default:
    case Theme::Toolkit:
      setToolkitStyle(style);
      break;

    case Theme::Legacy:
      setLegacyStyle(style);
      break;
    
    case Theme::Nvidia:
      setNvidiaStyle(style);
      break;
    }
  }

  void ImGUI::showVsyncOptions(bool enableDLFGGuard) {
    // we should never get here without a swapchain, so we must have latched the vsync value already
    assert(RtxOptions::enableVsyncState != EnableVsync::WaitingForImplicitSwapchain);
    
    if (enableDLFGGuard && DxvkDLFG::enable()) {
      ImGui::BeginDisabled();
    }

    bool vsyncEnabled = RtxOptions::enableVsyncState == EnableVsync::On;
    bool changed = RemixGui::Checkbox("Enable V-Sync", &vsyncEnabled);
    if (changed) {
      // option has been toggled manually, so we need to actually store the value in the option.
      // RtxOptions::enableVsyncState will be changed by the onChange handler at the end of the frame.
      RemixGui::CheckRtxOptionPopups(&RtxOptions::enableVsyncObject());
      RtxOptions::enableVsync.setDeferred(vsyncEnabled ? EnableVsync::On : EnableVsync::Off);
    }

    ImGui::BeginDisabled();
    ImGui::Indent();
    ImGui::TextWrapped("This setting overrides the native game's V-Sync setting.");
    ImGui::Unindent();
    ImGui::EndDisabled();
    
    if (enableDLFGGuard && DxvkDLFG::enable()) {
      ImGui::Indent();
      ImGui::TextWrapped("When Frame Generation is active, V-Sync is automatically disabled.");
      ImGui::Unindent();

      ImGui::EndDisabled();
    }
  }

  void ImGUI::showDLFGOptions(const Rc<DxvkContext>& ctx) {
    const bool supportsDLFG = ctx->getCommonObjects()->metaNGXContext().supportsDLFG() && !ctx->getCommonObjects()->metaDLFG().hasDLFGFailed();
    const uint32_t maxInterpolatedFrames = ctx->getCommonObjects()->metaNGXContext().dlfgMaxInterpolatedFrames();
    const bool supportsMultiFrame = maxInterpolatedFrames > 1;

    if (!supportsDLFG) {
      ImGui::BeginDisabled();
    }

    bool dlfgChanged = RemixGui::Checkbox("Enable DLSS Frame Generation", &DxvkDLFG::enableObject());
    if (supportsMultiFrame) {
      dlfgMfgModeCombo.getKey(&DxvkDLFG::maxInterpolatedFramesObject());
    }

    const auto& reason = ctx->getCommonObjects()->metaNGXContext().getDLFGNotSupportedReason();
    if (reason.size()) {
      RemixGui::SetTooltipToLastWidgetOnHover(reason.c_str());
      ImGui::TextWrapped("%s", reason.c_str());
    }

    if (!supportsDLFG) {
      ImGui::EndDisabled();
    }

    // Need to change Reflex in sync with DLFG, not on the next frame.
    if (dlfgChanged) {
      if (!supportsDLFG) {
        DxvkDLFG::enable.setDeferred(false);
      } else if (!DxvkDLFG::enable()){
        // DLFG was just enabled.  force Reflex to Low Latency.
        RtxOptions::reflexMode.setDeferred(ReflexMode::LowLatency);
      }
    }

  }

  void ImGUI::showReflexOptions(const Rc<DxvkContext>& ctx, bool displayStatsWindowToggle) {
    RtxReflex& reflex = m_device->getCommon()->metaReflex();

    // Note: Skip Reflex ImGUI options if Reflex is not initialized (either fully disabled or failed to be initialized).
    if (!reflex.reflexInitialized()) {
      return;
    }

    // Display Reflex mode selector

    {
      bool disableReflexUI = ctx->isDLFGEnabled();
      ImGui::BeginDisabled(disableReflexUI);
      reflexModeCombo.getKey(&RtxOptions::reflexModeObject());
      ImGui::EndDisabled();
    }

    // Add a button to toggle the Reflex latency stats Window if requested

    if (displayStatsWindowToggle) {
      if (ImGui::Button("Toggle Reflex Stats Window", ImVec2(ImGui::GetContentRegionAvail().x - GImGui->Style.FramePadding.x * 2, 0))) {
        m_reflexLatencyStatsOpen = !m_reflexLatencyStatsOpen;
      }
    }

  }

  void ImGUI::showReflexLatencyStats() {
    // Set up the latency stats Window

    ImGui::SetNextWindowSize(ImVec2(m_reflexLatencyStatsWindowWidth, m_reflexLatencyStatsWindowHeight), ImGuiCond_Once);

    if (!ImGui::Begin("Reflex Latency Stats", &m_reflexLatencyStatsOpen, popupWindowFlags)) {
      ImGui::End();

      return;
    }

    RtxReflex& reflex = m_device->getCommon()->metaReflex();
    const auto latencyStats = reflex.getLatencyStats();

    constexpr ImPlotFlags druationGraphFlags = ImPlotFlags_NoMouseText | ImPlotFlags_NoInputs | ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect;
    constexpr ImPlotAxisFlags graphFrameAxisFlags = ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_NoTickLabels | ImPlotAxisFlags_Lock;
    constexpr ImPlotAxisFlags graphDurationAxisFlags = ImPlotAxisFlags_Lock;

    constexpr ImPlotFlags timingGraphFlags = ImPlotFlags_NoMouseText | ImPlotFlags_NoInputs | ImPlotFlags_NoMenus | ImPlotFlags_NoBoxSelect | ImPlotFlags_NoLegend;
    constexpr ImPlotAxisFlags graphTimeAxisFlags = ImPlotAxisFlags_Lock;
    constexpr ImPlotAxisFlags graphRegionAxisFlags = ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks;

    // Update Reflex stat ranges

    const auto& interpolationRate = reflexStatRangeInterpolationRate();
    const auto& paddingRatio = reflexStatRangePaddingRatio();

    const auto newCurrentGameToRenderDurationMin = std::max(latencyStats.gameToRenderDurationMin - latencyStats.gameToRenderDurationMin * paddingRatio, 0.0f);
    const auto newCurrentGameToRenderDurationMax = latencyStats.gameToRenderDurationMax + latencyStats.gameToRenderDurationMax * paddingRatio;
    const auto newCurrentCombinedDurationMin = std::max(latencyStats.combinedDurationMin - latencyStats.combinedDurationMin * paddingRatio, 0.0f);
    const auto newCurrentcombinedDurationMax = latencyStats.combinedDurationMax + latencyStats.combinedDurationMax * paddingRatio;

    // Note: Check if the various range members have been initialized yet to allow the first frame to set them rather than interpolate (since they are
    // left as undefined values right now, and even if they were set to 0 or some other value it might give slightly jarring initial behavior).
    if (m_reflexRangesInitialized) {
      // Note: Exponential-esque moving averages.
      m_currentGameToRenderDurationMin = lerp(m_currentGameToRenderDurationMin, newCurrentGameToRenderDurationMin, interpolationRate);
      m_currentGameToRenderDurationMax = lerp(m_currentGameToRenderDurationMax, newCurrentGameToRenderDurationMax, interpolationRate);
      m_currentCombinedDurationMin = lerp(m_currentCombinedDurationMin, newCurrentCombinedDurationMin, interpolationRate);
      m_currentCombinedDurationMax = lerp(m_currentCombinedDurationMax, newCurrentcombinedDurationMax, interpolationRate);
    } else {
      m_currentGameToRenderDurationMin = newCurrentGameToRenderDurationMin;
      m_currentGameToRenderDurationMax = newCurrentGameToRenderDurationMax;
      m_currentCombinedDurationMin = newCurrentCombinedDurationMin;
      m_currentCombinedDurationMax = newCurrentcombinedDurationMax;

      m_reflexRangesInitialized = true;
    }

    // Draw Total Duration Plot

    if (ImPlot::BeginPlot("Total Duration", ImVec2(-1, 200), druationGraphFlags)) {
      ImPlot::SetupAxes("Frame", "Duration (ms)", graphFrameAxisFlags, graphDurationAxisFlags);
      ImPlot::SetupAxisLimits(ImAxis_X1, static_cast<double>(latencyStats.frameIDMin), static_cast<double>(latencyStats.frameIDMax), ImGuiCond_Always);
      ImPlot::SetupAxisLimits(ImAxis_Y1, static_cast<double>(m_currentGameToRenderDurationMin), static_cast<double>(m_currentGameToRenderDurationMax), ImPlotCond_Always);

      ImPlot::PlotLine("Game to Render", latencyStats.frameID, latencyStats.gameToRenderDuration, LatencyStats::statFrames, 0, 0);

      ImPlot::EndPlot();
    }

    ImGui::Text("Game to Render Duration: %.2f ms", latencyStats.gameToRenderDuration[LatencyStats::statFrames - 1]);
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    RemixGui::SetTooltipToLastWidgetOnHover("This measures the time from the start of the simulation to the end of the GPU rendering as a total game to render latency.");

    RemixGui::Separator();

    // Draw Region Duration Plot

    if (ImPlot::BeginPlot("Region Durations", ImVec2(-1, 250), druationGraphFlags)) {
      ImPlot::SetupAxes("Frame", "Duration (ms)", graphFrameAxisFlags, graphDurationAxisFlags);
      ImPlot::SetupAxisLimits(ImAxis_X1, static_cast<double>(latencyStats.frameIDMin), static_cast<double>(latencyStats.frameIDMax), ImGuiCond_Always);
      ImPlot::SetupAxisLimits(ImAxis_Y1, static_cast<double>(m_currentCombinedDurationMin), static_cast<double>(m_currentCombinedDurationMax), ImPlotCond_Always);

      ImPlot::PlotLine("Simulation", latencyStats.frameID, latencyStats.simDuration, LatencyStats::statFrames, 0, 0);
      ImPlot::PlotLine("Render Submit", latencyStats.frameID, latencyStats.renderSubmitDuration, LatencyStats::statFrames, 0, 0);
      ImPlot::PlotLine("Present", latencyStats.frameID, latencyStats.presentDuration, LatencyStats::statFrames, 0, 0);
      ImPlot::PlotLine("Driver", latencyStats.frameID, latencyStats.driverDuration, LatencyStats::statFrames, 0, 0);
      ImPlot::PlotLine("OS Queue", latencyStats.frameID, latencyStats.osRenderQueueDuration, LatencyStats::statFrames, 0, 0);
      ImPlot::PlotLine("GPU Render", latencyStats.frameID, latencyStats.gpuRenderDuration, LatencyStats::statFrames, 0, 0);

      ImPlot::EndPlot();
    }

    ImGui::Text("Simulation Duration: %.2f ms", latencyStats.simDuration[LatencyStats::statFrames - 1]);
    ImGui::Text("Render Submit Duration: %.2f ms", latencyStats.renderSubmitDuration[LatencyStats::statFrames - 1]);
    ImGui::Text("Present Duration: %.2f ms", latencyStats.presentDuration[LatencyStats::statFrames - 1]);
    ImGui::Text("Driver Duration: %.2f ms", latencyStats.driverDuration[LatencyStats::statFrames - 1]);
    ImGui::Text("OS Queue Duration: %.2f ms", latencyStats.osRenderQueueDuration[LatencyStats::statFrames - 1]);
    ImGui::Text("GPU Render Duration: %.2f ms", latencyStats.gpuRenderDuration[LatencyStats::statFrames - 1]);

    RemixGui::Separator();

    // Draw Region Timing Plot

    constexpr float microsecondsPerMillisecond { 1000.0f };

    if (ImPlot::BeginPlot("Region Timings", ImVec2(-1, 150), timingGraphFlags)) {
      ImPlot::SetupAxes(nullptr, nullptr, graphTimeAxisFlags, graphRegionAxisFlags);
      ImPlot::SetupAxisLimits(ImAxis_X1, 0.0f, static_cast<double>(static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond), ImPlotCond_Always);

      constexpr const char* regions[]{ "Simulation", "Render Submit", "Present", "Driver", "OS Queue", "GPU Render" };
      ImPlot::SetupAxisTicks(ImAxis_Y1, 0, 5, 6, regions, false);

      // Note: Name needed to color label.
      constexpr const char* labels[]{ "", "Time", "" };
      const float timeData[]{
        // Pre-Span
        static_cast<float>(latencyStats.simCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.renderSubmitCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.presentCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.driverCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.osRenderQueueCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.gpuRenderCurrentStartTime - latencyStats.combinedCurrentTimeMin) / microsecondsPerMillisecond,
        // Current Span
        latencyStats.simDuration[LatencyStats::statFrames - 1],
        latencyStats.renderSubmitDuration[LatencyStats::statFrames - 1],
        latencyStats.presentDuration[LatencyStats::statFrames - 1],
        latencyStats.driverDuration[LatencyStats::statFrames - 1],
        latencyStats.osRenderQueueDuration[LatencyStats::statFrames - 1],
        latencyStats.gpuRenderDuration[LatencyStats::statFrames - 1],
        // Post-Span
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.simCurrentEndTime) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.renderSubmitCurrentEndTime) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.presentCurrentEndTime) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.driverCurrentEndTime) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.osRenderQueueCurrentEndTime) / microsecondsPerMillisecond,
        static_cast<float>(latencyStats.combinedCurrentTimeMax - latencyStats.gpuRenderCurrentEndTime) / microsecondsPerMillisecond,
      };

      ImPlot::PlotBarGroups(labels, timeData, 3, 6, 0.75, 0, ImPlotBarGroupsFlags_Stacked | ImPlotBarGroupsFlags_Horizontal);

      ImPlot::EndPlot();
    }

    ImGui::End();
  }

  void ImGUI::showRenderingSettings(const Rc<DxvkContext>& ctx) {
    ImGui::PushItemWidth(largeUiMode() ? m_largeWindowWidgetWidth : m_regularWindowWidgetWidth);
    auto common = ctx->getCommonObjects();

    ImGui::Text("Disclaimer: The following settings are intended for developers,\nchanging them may introduce instability.");
    RemixGui::Separator();

    // Always display memory stats to user.
    showMemoryStats();

    RemixGui::Separator();

    if (RemixGui::CollapsingHeader("General", collapsingHeaderFlags)) {
      auto& dlss = common->metaDLSS();
      auto& rayReconstruction = common->metaRayReconstruction();
      ImGui::Indent();

      if (RtxOptions::showRaytracingOption()) {
        RemixGui::Checkbox("Raytracing Enabled", &RtxOptions::enableRaytracingObject());

        renderPassGBufferRaytraceModeCombo.getKey(&RtxOptions::renderPassGBufferRaytraceModeObject());
        renderPassIntegrateDirectRaytraceModeCombo.getKey(&RtxOptions::renderPassIntegrateDirectRaytraceModeObject());
        renderPassIntegrateIndirectRaytraceModeCombo.getKey(&RtxOptions::renderPassIntegrateIndirectRaytraceModeObject());

        RemixGui::Separator();
      }

      showDLFGOptions(ctx);

      RemixGui::Separator();

      showReflexOptions(ctx, true);

      RemixGui::Separator();

      if (ctx->getCommonObjects()->metaDLSS().supportsDLSS()) {
        // Show upscaler and DLSS-RR option.
        auto oldUpscalerType = RtxOptions::upscalerType();
        bool oldDLSSRREnabled = RtxOptions::enableRayReconstruction();
        getUpscalerCombo(dlss, rayReconstruction).getKey(&RtxOptions::upscalerTypeObject());
        showRayReconstructionEnable(rayReconstruction.supportsRayReconstruction());

        // Update path tracer settings when upscaler is changed or DLSS-RR is toggled.
        if (oldUpscalerType != RtxOptions::upscalerType() || oldDLSSRREnabled != RtxOptions::enableRayReconstruction()) {
          RtxOptions::updateLightingSetting();
        }
      } else {
        getUpscalerCombo(dlss, rayReconstruction).getKey(&RtxOptions::upscalerTypeObject());
      }

      RtxOptions::updatePresetFromUpscaler();

      if (RtxOptions::upscalerType() == UpscalerType::DLSS && !ctx->getCommonObjects()->metaDLSS().supportsDLSS()) {
        RtxOptions::upscalerType.setDeferred(UpscalerType::TAAU);
      }

      if (RtxOptions::isRayReconstructionEnabled()) {
        dlssProfileCombo.getKey(&RtxOptions::qualityDLSSObject());
        rayReconstruction.showRayReconstructionImguiSettings(false);
      } else if (RtxOptions::upscalerType() == UpscalerType::DLSS) {
        dlssProfileCombo.getKey(&RtxOptions::qualityDLSSObject());
        dlss.showImguiSettings();
      } else if (RtxOptions::upscalerType() == UpscalerType::NIS) {
        RemixGui::SliderFloat("Resolution scale", &RtxOptions::resolutionScaleObject(), 0.5f, 1.0f);
        RemixGui::SliderFloat("Sharpness", &ctx->getCommonObjects()->metaNIS().m_sharpness, 0.1f, 1.0f);
        RemixGui::Checkbox("Use FP16", &ctx->getCommonObjects()->metaNIS().m_useFp16);
      } else if (RtxOptions::upscalerType() == UpscalerType::XeSS) {
          xessPresetCombo.getKey(&DxvkXeSS::XessOptions::presetObject());

          // Show resolution slider only for Custom preset
          if (DxvkXeSS::XessOptions::preset() == XeSSPreset::Custom) {
            RemixGui::SliderFloat("Resolution Scale", &RtxOptions::resolutionScaleObject(), 0.1f, 1.0f, "%.2f");
          }

          // Display XeSS internal resolution
          auto& xess = ctx->getCommonObjects()->metaXeSS();

          uint32_t inputWidth;
          uint32_t inputHeight;
          xess.getInputSize(inputWidth, inputHeight);
          ImGui::TextWrapped(str::format("Render Resolution: ", inputWidth, "x", inputHeight).c_str());
        } else if (RtxOptions::upscalerType() == UpscalerType::TAAU) {
        RemixGui::SliderFloat("Resolution scale", &RtxOptions::resolutionScaleObject(), 0.5f, 1.0f);
      }

      RemixGui::Separator();

      RemixGui::Checkbox("Allow Full Screen Exclusive?", &RtxOptions::allowFSEObject());

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Pathtracing", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      RemixGui::Checkbox("RNG: seed with frame index", &RtxOptions::rngSeedWithFrameIndexObject());
      RemixGui::Checkbox("Advance time", &RtxOptions::advanceTimeObject());

      if (RemixGui::CollapsingHeader("Resolver", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        RemixGui::DragInt("Max Primary Interactions", &RtxOptions::primaryRayMaxInteractionsObject(), 1.0f, 1, 255, "%d", sliderFlags);
        RemixGui::DragInt("Max PSR Interactions", &RtxOptions::psrRayMaxInteractionsObject(), 1.0f, 1, 255, "%d", sliderFlags);
        RemixGui::DragInt("Max Secondary Interactions", &RtxOptions::secondaryRayMaxInteractionsObject(), 1.0f, 1, 255, "%d", sliderFlags);
        RemixGui::Checkbox("Separate Unordered Approximations", &RtxOptions::enableSeparateUnorderedApproximationsObject());
        RemixGui::Checkbox("Direct Translucent Shadows", &RtxOptions::enableDirectTranslucentShadowsObject());
        RemixGui::Checkbox("Direct Alpha Blended Shadows", &RtxOptions::enableDirectAlphaBlendShadowsObject());
        RemixGui::Checkbox("Indirect Translucent Shadows", &RtxOptions::enableIndirectTranslucentShadowsObject());
        RemixGui::Checkbox("Indirect Alpha Blended Shadows", &RtxOptions::enableIndirectAlphaBlendShadowsObject());
        RemixGui::Checkbox("Decal Material Blending", &RtxOptions::enableDecalMaterialBlendingObject());
        RemixGui::Checkbox("Billboard Orientation Correction", &RtxOptions::enableBillboardOrientationCorrectionObject());
        if (RtxOptions::enableBillboardOrientationCorrection()) {
          ImGui::Indent();
          RemixGui::Checkbox("Dev: Use i-prims on primary rays", &RtxOptions::useIntersectionBillboardsOnPrimaryRaysObject());
          ImGui::Unindent();
        }
        RemixGui::Checkbox("Track Particle Object", &RtxOptions::trackParticleObjectsObject());

        RemixGui::SliderFloat("Resolve Transparency Threshold", &RtxOptions::resolveTransparencyThresholdObject(), 0.0f, 1.0f);
        RemixGui::SliderFloat("Resolve Opaqueness Threshold", &RtxOptions::resolveOpaquenessThresholdObject(), 0.0f, 1.0f);

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("PSR", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        RemixGui::Checkbox("Reflection PSR Enabled", &RtxOptions::enablePSRRObject());
        RemixGui::Checkbox("Transmission PSR Enabled", &RtxOptions::enablePSTRObject());
        // # bounces limitted by 8b allocation in payload
        // Note: value of 255 effectively means unlimited bounces, and we don't want to allow that
        RemixGui::DragInt("Max Reflection PSR Bounces", &RtxOptions::psrrMaxBouncesObject(), 1.0f, 1, 254, "%d", sliderFlags);
        RemixGui::DragInt("Max Transmission PSR Bounces", &RtxOptions::pstrMaxBouncesObject(), 1.0f, 1, 254, "%d", sliderFlags);
        RemixGui::Checkbox("Outgoing Transmission Approx Enabled", &RtxOptions::enablePSTROutgoingSplitApproximationObject());
        RemixGui::Checkbox("Incident Transmission Approx Enabled", &RtxOptions::enablePSTRSecondaryIncidentSplitApproximationObject());
        RemixGui::DragFloat("Reflection PSR Normal Detail Threshold", &RtxOptions::psrrNormalDetailThresholdObject(), 0.001f, 0.f, 1.f);
        RemixGui::DragFloat("Transmission PSR Normal Detail Threshold", &RtxOptions::pstrNormalDetailThresholdObject(), 0.001f, 0.f, 1.f);

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("Integrator", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        RemixGui::Checkbox("Enable Secondary Bounces", &RtxOptions::enableSecondaryBouncesObject());
        RemixGui::Checkbox("Enable Russian Roulette", &RtxOptions::enableRussianRouletteObject());
        RemixGui::Checkbox("Enable Probability Dithering Filtering for Primary Bounce", &RtxOptions::enableFirstBounceLobeProbabilityDitheringObject());
        RemixGui::Checkbox("Unordered Resolve in Indirect Rays", &RtxOptions::enableUnorderedResolveInIndirectRaysObject());
        ImGui::BeginDisabled(!RtxOptions::enableUnorderedResolveInIndirectRays());
        RemixGui::Checkbox("Probabilistic Unordered Resolve in Indirect Rays", &RtxOptions::enableProbabilisticUnorderedResolveInIndirectRaysObject());
        ImGui::EndDisabled();
        RemixGui::Checkbox("Unordered Emissive Particles in Indirect Rays", &RtxOptions::enableUnorderedEmissiveParticlesInIndirectRaysObject());
        RemixGui::Checkbox("Transmission Approximation in Indirect Rays", &RtxOptions::enableTransmissionApproximationInIndirectRaysObject());
        // # bounces limitted by 4b allocation in payload
        // Note: It's possible get up to 16 bounces => will require logic adjustment
        RemixGui::DragInt("Minimum Path Bounces", &RtxOptions::pathMinBouncesObject(), 1.0f, 0, 15, "%d", sliderFlags);
        RemixGui::DragInt("Maximum Path Bounces", &RtxOptions::pathMaxBouncesObject(), 1.0f, RtxOptions::pathMinBounces(), 15, "%d", sliderFlags);
        RemixGui::DragFloat("Firefly Filtering Luminance Threshold", &RtxOptions::fireflyFilteringLuminanceThresholdObject(), 0.1f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
        RemixGui::DragFloat("Secondary Specular Firefly Filtering Threshold", &RtxOptions::secondarySpecularFireflyFilteringThresholdObject(), 0.1f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
        RemixGui::DragFloat("Opaque Diffuse Lobe Probability Zero Threshold", &RtxOptions::opaqueDiffuseLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Opaque Diffuse Lobe Probability", &RtxOptions::minOpaqueDiffuseLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Opaque Specular Lobe Probability Zero Threshold", &RtxOptions::opaqueSpecularLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Opaque Specular Lobe Probability", &RtxOptions::minOpaqueSpecularLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Opaque Opacity Transmission Lobe Probability Zero Threshold", &RtxOptions::opaqueOpacityTransmissionLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Opaque Opacity Transmission Lobe Probability", &RtxOptions::minOpaqueOpacityTransmissionLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Diffuse Transmission Lobe Probability Zero Threshold", &RtxOptions::opaqueDiffuseTransmissionLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Diffuse Transmission Lobe Probability", &RtxOptions::minOpaqueDiffuseTransmissionLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Translucent Specular Lobe Probability Zero Threshold", &RtxOptions::translucentSpecularLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Translucent Specular Lobe Probability", &RtxOptions::minTranslucentSpecularLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Translucent Transmission Lobe Probability Zero Threshold", &RtxOptions::translucentTransmissionLobeSamplingProbabilityZeroThresholdObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Min Translucent Transmission Lobe Probability", &RtxOptions::minTranslucentTransmissionLobeSamplingProbabilityObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);
        RemixGui::DragFloat("Indirect Ray Spread Angle Factor", &RtxOptions::indirectRaySpreadAngleFactorObject(), 0.001f, 0.0f, 1.0f, "%.3f", sliderFlags);

        if (RtxOptions::enableRussianRoulette() && RemixGui::CollapsingHeader("Russian Roulette", collapsingHeaderClosedFlags)) {
          ImGui::Indent();

          RemixGui::DragFloat("1st bounce: Min Continue Probability", &RtxOptions::russianRoulette1stBounceMinContinueProbabilityObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
          RemixGui::DragFloat("1st bounce: Max Continue Probability", &RtxOptions::russianRoulette1stBounceMaxContinueProbabilityObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
          
          secondPlusBounceRussianRouletteModeCombo.getKey(&RtxOptions::russianRouletteModeObject());
          if (RtxOptions::russianRouletteMode() == RussianRouletteMode::ThroughputBased)
          {
            RemixGui::DragFloat("2nd+ bounce: Max Continue Probability", &RtxOptions::russianRouletteMaxContinueProbabilityObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
          }
          else
          {
            RemixGui::DragFloat("2nd+ bounce: Diffuse Continue Probability", &RtxOptions::russianRouletteDiffuseContinueProbabilityObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
            RemixGui::DragFloat("2nd+ bounce: Specular Continue Probability", &RtxOptions::russianRouletteSpecularContinueProbabilityObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
            RemixGui::DragFloat("2nd+ bounce: Distance Factor", &RtxOptions::russianRouletteDistanceFactorObject(), 0.01f, 0.0f, 1.0f, "%.3f", sliderFlags);
          }
          
          ImGui::Unindent();
        }
        ImGui::Unindent();
      }

      if (RtxOptions::getIsOpacityMicromapSupported() && 
          RemixGui::CollapsingHeader("Opacity Micromap", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        RemixGui::Checkbox("Enable Opacity Micromap", &RtxOptions::OpacityMicromap::enableObject());
        
        if (common->getOpacityMicromapManager()) {
          common->getOpacityMicromapManager()->showImguiSettings();
        }
        ImGui::Unindent();
      }

      const VkPhysicalDeviceProperties& props = m_device->adapter()->deviceProperties();
      const NV_GPU_ARCHITECTURE_ID archId = RtxOptions::getNvidiaArch();

      // Shader Execution Reordering
      if (RtxOptions::isShaderExecutionReorderingSupported()) {
        if (RemixGui::CollapsingHeader("Shader Execution Reordering", collapsingHeaderClosedFlags)) {
          ImGui::Indent();

          if (RtxOptions::renderPassIntegrateIndirectRaytraceMode() == DxvkPathtracerIntegrateIndirect::RaytraceMode::TraceRay)
            RemixGui::Checkbox("Enable In Integrate Indirect Pass", &RtxOptions::enableShaderExecutionReorderingInPathtracerIntegrateIndirectObject());

          ImGui::Unindent();
        }
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Lighting", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      common->getSceneManager().getLightManager().showImguiLightOverview();

      if (RemixGui::CollapsingHeader("Effect Light", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        ImGui::TextWrapped("These settings control the effect lights, which are created by Remix, and attached to objects tagged using the rtx.lightConverter option (found in the texture tagging menu as 'Add Light to Texture').");

        RemixGui::DragFloat("Light Intensity", &RtxOptions::effectLightIntensityObject(), 0.01f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
        RemixGui::DragFloat("Light Radius", &RtxOptions::effectLightRadiusObject(), 0.01f, 0.01f, FLT_MAX, "%.3f", sliderFlags);
        // Plasma ball has first priority
        RemixGui::Checkbox("Plasma Ball Effect", &RtxOptions::effectLightPlasmaBallObject());
        ImGui::BeginDisabled(RtxOptions::effectLightPlasmaBall());
        RemixGui::ColorPicker3("Light Color", &RtxOptions::effectLightColorObject());
        ImGui::EndDisabled();
        ImGui::Unindent();
      }

      RemixGui::DragFloat("Emissive Intensity", &RtxOptions::emissiveIntensityObject(), 0.01f, 0.0f, FLT_MAX, "%.3f", sliderFlags);
      RemixGui::Separator();
      RemixGui::SliderInt("RIS Light Sample Count", &RtxOptions::risLightSampleCountObject(), 0, 64);
      RemixGui::Separator();
      RemixGui::Checkbox("Direct Lighting Enabled", &RtxOptions::enableDirectLightingObject());
      RemixGui::Checkbox("Indirect Lighting Enabled", &RtxOptions::enableSecondaryBouncesObject());

      if (RemixGui::CollapsingHeader("RTXDI", collapsingHeaderClosedFlags)) {
        ImGui::Indent();

        RemixGui::Checkbox("Enable RTXDI", &RtxOptions::useRTXDIObject());

        auto& rtxdi = common->metaRtxdiRayQuery();
        rtxdi.showImguiSettings();
        ImGui::Unindent();
      }

      // Indirect Illumination Integration Mode
      if (RemixGui::CollapsingHeader("Indirect Illumination", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        integrateIndirectModeCombo.getKey(&RtxOptions::integrateIndirectModeObject());

        if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::ReSTIRGI) {
          if (RemixGui::CollapsingHeader("ReSTIR GI", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::PushID("ReSTIR GI");
            auto& restirGI = common->metaReSTIRGIRayQuery();
            restirGI.showImguiSettings();
            ImGui::PopID();
            ImGui::Unindent();
          }
        } else if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::Sharc) {
          if (RemixGui::CollapsingHeader("SHaRC", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::PushID("SHaRC");
            common->metaSharc().showImguiSettings();
            ImGui::PopID();
            ImGui::Unindent();
          }
        } else if (RtxOptions::integrateIndirectMode() == IntegrateIndirectMode::NeuralRadianceCache) {
          if (RemixGui::CollapsingHeader("RTX Neural Radiance Cache", collapsingHeaderClosedFlags)) {

            ImGui::Indent();
            ImGui::PushID("Neural Radiance Cache");
            NeuralRadianceCache& nrc = common->metaNeuralRadianceCache();
            nrc.showImguiSettings(*ctx);
            ImGui::PopID();
            ImGui::Unindent();
          }
        }

        ImGui::Unindent();
      }

      if (RemixGui::CollapsingHeader("NEE Cache", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        ImGui::PushID("NEE Cache");
        auto& neeCache = common->metaNeeCache();
        neeCache.showImguiSettings();
        ImGui::PopID();
        ImGui::Unindent();
      }

      ImGui::Unindent();
    }

    RtxParticleSystemManager::showImguiSettings();

    RtxPointInstancerSystem::showImguiSettings();

    if (RemixGui::CollapsingHeader("RTX Volumetrics (Global)", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      common->metaGlobalVolumetrics().showImguiSettings();

      common->metaDustParticles().showImguiSettings();

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Subsurface Scattering", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      RemixGui::Checkbox("Enable Thin Opaque", &RtxOptions::SubsurfaceScattering::enableThinOpaqueObject());
      RemixGui::Checkbox("Enable Texture Maps", &RtxOptions::SubsurfaceScattering::enableTextureMapsObject());

      RemixGui::Checkbox("Enable Diffusion Profile SSS", &RtxOptions::SubsurfaceScattering::enableDiffusionProfileObject());

      if (RtxOptions::SubsurfaceScattering::enableDiffusionProfile()) {
        RemixGui::SliderFloat("SSS Scale", &RtxOptions::SubsurfaceScattering::diffusionProfileScaleObject(), 0.0f, 100.0f);

        RemixGui::Checkbox("Enable SSS Transmission", &RtxOptions::SubsurfaceScattering::enableTransmissionObject());
        if (RtxOptions::SubsurfaceScattering::enableTransmission()) {
          RemixGui::Checkbox("Enable SSS Transmission Single Scattering", &RtxOptions::SubsurfaceScattering::enableTransmissionSingleScatteringObject());
          RemixGui::Checkbox("Enable Transmission Diffusion Profile Correction [Experimental]", &RtxOptions::SubsurfaceScattering::enableTransmissionDiffusionProfileCorrectionObject());
          RemixGui::DragInt("SSS Transmission BSDF Sample Count", &RtxOptions::SubsurfaceScattering::transmissionBsdfSampleCountObject(), 0.1f, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
          RemixGui::DragInt("SSS Transmission Single Scattering Sample Count", &RtxOptions::SubsurfaceScattering::transmissionSingleScatteringSampleCountObject(), 0.1f, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp);
        }
      }

      RemixGui::DragInt2("Diffusion Profile Sampling Debugging Pixel Position", &RtxOptions::SubsurfaceScattering::diffusionProfileDebugPixelPositionObject(), 0.1f, 0, INT32_MAX, "%d", ImGuiSliderFlags_AlwaysClamp);

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Alpha Test/Blending", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      RemixGui::Checkbox("Render Alpha Blended", &RtxOptions::enableAlphaBlendObject());
      RemixGui::Checkbox("Render Alpha Tested", &RtxOptions::enableAlphaTestObject());
      RemixGui::Separator();

      RemixGui::Checkbox("Emissive Blend Translation", &RtxOptions::enableEmissiveBlendModeTranslationObject());

      RemixGui::Checkbox("Emissive Blend Override", &RtxOptions::enableEmissiveBlendEmissiveOverrideObject());
      RemixGui::DragFloat("Emissive Blend Override Intensity", &RtxOptions::emissiveBlendOverrideEmissiveIntensityObject(), 0.001f, 0.0f, FLT_MAX, "%.3f", sliderFlags);

      RemixGui::Separator();
      RemixGui::SliderFloat("Particle Softness", &RtxOptions::particleSoftnessFactorObject(), 0.f, 0.5f);
      RemixGui::Separator();
      if (RemixGui::CollapsingHeader("Weighted Blended OIT", collapsingHeaderClosedFlags)) {
        RemixGui::Checkbox("Enable", &RtxOptions::wboitEnabledObject());
        ImGui::BeginDisabled(!RtxOptions::wboitEnabled());
        RemixGui::SliderFloat("Energy Compensation", &RtxOptions::wboitEnergyLossCompensationObject(), 1.f, 10.f);
        RemixGui::SliderFloat("Depth Weight Tuning", &RtxOptions::wboitDepthWeightTuningObject(), 0.01f, 10.f);
        ImGui::EndDisabled();
      }
      common->metaComposite().showStochasticAlphaBlendImguiSettings();
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Denoising", collapsingHeaderClosedFlags)) {
      bool isRayReconstructionEnabled = RtxOptions::isRayReconstructionEnabled();
      bool useNRD = !isRayReconstructionEnabled || common->metaRayReconstruction().enableNRDForTraining();
      ImGui::Indent();
      ImGui::BeginDisabled(!useNRD);
      RemixGui::Checkbox("Denoising Enabled", &RtxOptions::useDenoiserObject());
      RemixGui::Checkbox("Reference Mode | Accumulation", &RtxOptions::useDenoiserReferenceModeObject());

      if (RtxOptions::useDenoiserReferenceMode()) {
        common->metaComposite().showAccumulationImguiSettings();
      }

      ImGui::EndDisabled();

      if(RemixGui::CollapsingHeader("Settings", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::Checkbox("Separate Primary Direct/Indirect Denoiser", &RtxOptions::denoiseDirectAndIndirectLightingSeparatelyObject());
        RemixGui::Checkbox("Reset History On Settings Change", &RtxOptions::resetDenoiserHistoryOnSettingsChangeObject());
        RemixGui::Checkbox("Replace Direct Specular HitT with Indirect Specular HitT", &RtxOptions::replaceDirectSpecularHitTWithIndirectSpecularHitTObject());
        RemixGui::Checkbox("Use Virtual Shading Normals", &RtxOptions::useVirtualShadingNormalsForDenoisingObject());
        RemixGui::Checkbox("Adaptive Resolution Denoising", &RtxOptions::adaptiveResolutionDenoisingObject());
        RemixGui::Checkbox("Adaptive Accumulation", &RtxOptions::adaptiveAccumulationObject());
        common->metaDemodulate().showImguiSettings();
        common->metaComposite().showDenoiseImguiSettings();
        ImGui::Unindent();
      }
      bool useDoubleDenoisers = RtxOptions::denoiseDirectAndIndirectLightingSeparately();
      if (isRayReconstructionEnabled) {
        if (RemixGui::CollapsingHeader("DLSS-RR", collapsingHeaderClosedFlags)) {
          ImGui::Indent();
          ImGui::PushID("DLSS-RR");
          common->metaRayReconstruction().showRayReconstructionImguiSettings(true);
          ImGui::PopID();
          ImGui::Unindent();
        }
      }
      
      if (useNRD)
      {
        if (useDoubleDenoisers) {
          if (RemixGui::CollapsingHeader("Primary Direct Light Denoiser", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::PushID("Primary Direct Light Denoiser");
            common->metaPrimaryDirectLightDenoiser().showImguiSettings();
            ImGui::PopID();
            ImGui::Unindent();
          }

          if (RemixGui::CollapsingHeader("Primary Indirect Light Denoiser", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::PushID("Primary Indirect Light Denoiser");
            common->metaPrimaryIndirectLightDenoiser().showImguiSettings();
            ImGui::PopID();
            ImGui::Unindent();
          }
        } else {
          if (RemixGui::CollapsingHeader("Primary Direct/Indirect Light Denoiser", collapsingHeaderClosedFlags)) {
            ImGui::Indent();
            ImGui::PushID("Primary Direct/Indirect Light Denoiser");
            common->metaPrimaryCombinedLightDenoiser().showImguiSettings();
            ImGui::PopID();
            ImGui::Unindent();
          }
        }

        if (RemixGui::CollapsingHeader("Secondary Direct/Indirect Light Denoiser", collapsingHeaderClosedFlags)) {
          ImGui::Indent();
          ImGui::PushID("Secondary Direct/Indirect Light Denoiser");
          common->metaSecondaryCombinedLightDenoiser().showImguiSettings();
          ImGui::PopID();
          ImGui::Unindent();
        }
      }

      // Show secondary denoiser settings when RR is enabled and secondary signal uses external denoiser
      if (!useNRD && isRayReconstructionEnabled && common->metaRayReconstruction().denoiseSecondarySignalWithExternalDenoiser()) {
        if (RemixGui::CollapsingHeader("Secondary Direct/Indirect Light Denoiser", collapsingHeaderClosedFlags)) {
          ImGui::Indent();
          ImGui::PushID("Secondary Direct/Indirect Light Denoiser");
          common->metaSecondaryCombinedLightDenoiser().showImguiSettings();
          ImGui::PopID();
          ImGui::Unindent();
        }
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Post-Processing", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      if (RemixGui::CollapsingHeader("Composition", collapsingHeaderClosedFlags))
        common->metaComposite().showImguiSettings();

      if (RtxOptions::upscalerType() == UpscalerType::TAAU) {
        if (RemixGui::CollapsingHeader("TAA-U", collapsingHeaderClosedFlags))
          common->metaTAA().showImguiSettings();
      }

      if (RemixGui::CollapsingHeader("Bloom", collapsingHeaderClosedFlags))
        common->metaBloom().showImguiSettings();

      if (RemixGui::CollapsingHeader("Auto Exposure", collapsingHeaderClosedFlags))
        common->metaAutoExposure().showImguiSettings();

      if (RemixGui::CollapsingHeader("Tonemapping", collapsingHeaderClosedFlags))
      {
        RemixGui::SliderInt("User Brightness", &RtxOptions::userBrightnessObject(), 0, 100, "%d");
        RemixGui::DragFloat("User Brightness EV Range", &RtxOptions::userBrightnessEVRangeObject(), 0.5f, 0.f, 10.f, "%.1f");
        RemixGui::Separator();
        RemixGui::Combo("Tonemapping Mode", &RtxOptions::tonemappingModeObject(), "Global\0Local\0Remix Plus\0");
        if (RtxOptions::tonemappingMode() == TonemappingMode::Global) {
          common->metaToneMapping().showImguiSettings();
        } else if (RtxOptions::tonemappingMode() == TonemappingMode::Plus) {
          showPlusToneMappingSettings();
        } else {
          common->metaLocalToneMapping().showImguiSettings();
        }
        if (RtxOptions::tonemappingMode() != TonemappingMode::Plus && RtxOptions::showLegacyACESOption()) {
          RemixGui::Separator();
          RemixGui::Checkbox("Use Legacy ACES", &RtxOptions::useLegacyACESObject());
          if (!RtxOptions::useLegacyACES()) {
            ImGui::Indent();
            ImGui::TextWrapped("WARNING: Non-legacy ACES is currently experimental and the implementation is a subject to change.");
            ImGui::Unindent();
          }
        }
      }

      if (RemixGui::CollapsingHeader("Post FX", collapsingHeaderClosedFlags))
        common->metaPostFx().showImguiSettings();
      
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Debug", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      common->metaDebugView().showImguiSettings();
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Geometry", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      RemixGui::Checkbox("Enable Triangle Culling (Globally)", &RtxOptions::enableCullingObject());
      RemixGui::Checkbox("Enable Triangle Culling (Override Secondary Rays)", &RtxOptions::enableCullingInSecondaryRaysObject());
      RemixGui::Separator();
      RemixGui::DragInt("Min Prims in Dynamic BLAS", &RtxOptions::minPrimsInDynamicBLASObject(), 1.f, 100, 0);
      RemixGui::DragInt("Max Prims in Merged BLAS", &RtxOptions::maxPrimsInMergedBLASObject(), 1.f, 100, 0);
      RemixGui::Checkbox("Force Merge All Meshes", &RtxOptions::forceMergeAllMeshesObject());
      RemixGui::Checkbox("Minimize BLAS Merging", &RtxOptions::minimizeBlasMergingObject());
      RemixGui::Separator();
      RemixGui::Checkbox("Portals: Virtual Instance Matching", &RtxOptions::useRayPortalVirtualInstanceMatchingObject());
      RemixGui::Checkbox("Portals: Fade In Effect", &RtxOptions::enablePortalFadeInEffectObject());
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Shadow Terminator Fix", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      RemixGui::Checkbox("Enable Terminator Offset", &RtxOptions::ShadowTerminator::enableOffsetObject());
      ImGui::Indent();
      ImGui::BeginDisabled(!RtxOptions::ShadowTerminator::enableOffset());
      RemixGui::DragFloat("Angle Limit, Buildings and Rocks (degrees)", &RtxOptions::ShadowTerminator::maxAngleObject(), 0.5f, 0.f, 89.f);
      RemixGui::DragFloat("Angle Limit, Ground and Characters (degrees)", &RtxOptions::ShadowTerminator::maxAngleGroundObject(), 0.5f, 0.f, 89.f);
      ImGui::EndDisabled();
      ImGui::Unindent();

      RemixGui::Separator();
      RemixGui::Checkbox("Terminator Transition Softening", &RtxOptions::ShadowTerminator::softenObject());

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Texture Streaming [Experimental]", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      if (RtxOptions::TextureManager::hotReload()) {
        ImGui::TextColored(ImVec4{ 250 / 255.F, 176 / 255.F, 50 / 255.F, 1.F }, "Hot-reloading active.");
        ImGui::Dummy({ 0, 2 });
      }
      ImGui::BeginDisabled(!RtxOptions::TextureManager::samplerFeedbackEnable());
      {
        if (RtxOptions::TextureManager::fixedBudgetEnable() && RtxOptions::TextureManager::samplerFeedbackEnable()) {
          if (RemixGui::DragFloatMB_showGB("Texture Budget##1",
                                        &RtxOptions::TextureManager::fixedBudgetMiBObject(),
                                        0.5f, 1.f, 32.f, "%.1f GB", ImGuiSliderFlags_NoRoundToFormat)) {
            ctx->getCommonObjects()->getSceneManager().requestVramCompaction();
          }
        } else {
          // always disabled drag float just to show the available texture cache budget
          ImGui::BeginDisabled(true);
          const char* formatstr = RtxOptions::TextureManager::samplerFeedbackEnable()
            ? "%.1f GB"
            : "UNB%0.0fUND";
          static float s_dummy{};
          s_dummy = RtxOptions::TextureManager::samplerFeedbackEnable()
            ? float(g_streamedTextures_budgetBytes) / 1024.F / 1024.F / 1024.F
            : 0.F;
          RemixGui::DragFloat("Texture Cache##2", &s_dummy, 0.5f, 1.f, 32.f, formatstr, ImGuiSliderFlags_NoRoundToFormat);
          ImGui::EndDisabled();
        }
      }
      {
        ImGui::BeginDisabled(RtxOptions::TextureManager::fixedBudgetEnable());
        if (RemixGui::DragInt("of VRAM is dedicated to Textures",
                            &RtxOptions::TextureManager::budgetPercentageOfAvailableVramObject(),
                            10.F,
                            10,
                            100,
                            "%d%%")) {
          ctx->getCommonObjects()->getSceneManager().requestVramCompaction();
        }
        ImGui::EndDisabled();
      }
      if (RemixGui::Checkbox("Force Fixed Texture Budget", &RtxOptions::TextureManager::fixedBudgetEnableObject())) {
        // budgeting technique changed => ask DXVK to return unused VRAM chunks to OS to better represent consumption
        ctx->getCommonObjects()->getSceneManager().requestVramCompaction();
      }
      ImGui::EndDisabled();

      ImGui::Dummy({ 0, 2 });
      if (RemixGui::CollapsingHeader("Advanced##texstream", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        ImGui::Text("Streamed Texture VRAM usage: %.1f GB", float(g_streamedTextures_usedBytes) / 1024.F / 1024.F / 1024.F);
        ImGui::Dummy({ 0, 2 });
        RemixGui::Separator();
        ImGui::Dummy({ 0, 2 });
        ImGui::TextUnformatted("Warning: toggling this option will enforce a full texture reload.");
        if (RemixGui::Checkbox("Sampler Feedback", &RtxOptions::TextureManager::samplerFeedbackEnableObject())) {
          // sampler feedback ON/OFF changed => free all to refit textures in VRAM
          ctx->getCommonObjects()->getSceneManager().requestTextureVramFree();
        }
        ImGui::Dummy({ 0, 2 });
        RemixGui::Separator();
        ImGui::Dummy({ 0, 2 });
        if (ImGui::Button("Demote All Textures")) {
          ctx->getCommonObjects()->getSceneManager().requestTextureVramFree();
        }
        RemixGui::Checkbox("Reload Textures on Window Resize", &RtxOptions::reloadTextureWhenResolutionChangedObject());
        ImGui::Unindent();
      }
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Terrain [Experimental]")) {
      ImGui::Indent();

      {
        TerrainMode mode = TerrainMode::None;
        if (TerrainBaker::enableBaking()) {
          mode = TerrainMode::TerrainBaker;
        } else {
          if (RtxOptions::terrainAsDecalsEnabledIfNoBaker()) {
            mode = TerrainMode::AsDecals;
          }
        }

        bool terrainModeChanged = IMGUI_ADD_TOOLTIP(
          terrainModeCombo.getKey(&mode),
          "\'Terrain Baker\': rasterize the draw calls marked as \'Terrain\' into a single mesh that would be used for ray tracing.\n"
          "\n"
          "\'Terrain-as-Decals\': draw calls marked as 'Terrain' are ray traced as decals.");

        if (terrainModeChanged) {
          if (mode == TerrainMode::TerrainBaker) {
            RemixGui::CheckRtxOptionPopups(&TerrainBaker::enableBakingObject());
          } else if (mode == TerrainMode::AsDecals) {
            RemixGui::CheckRtxOptionPopups(&RtxOptions::terrainAsDecalsEnabledIfNoBakerObject());
          }
        }

        switch (mode) {
        case TerrainMode::None: {
          TerrainBaker::enableBaking.setDeferred(false);
          RtxOptions::terrainAsDecalsEnabledIfNoBaker.setDeferred(false);
          break;
        }
        case TerrainMode::TerrainBaker: {
          TerrainBaker::enableBaking.setDeferred(true);
          RtxOptions::terrainAsDecalsEnabledIfNoBaker.setDeferred(false);
          break;
        }
        case TerrainMode::AsDecals: {
          TerrainBaker::enableBaking.setDeferred(false);
          RtxOptions::terrainAsDecalsEnabledIfNoBaker.setDeferred(true);
          break;
        }
        default: break;
        }
      }

      RemixGui::Separator();
      if (TerrainBaker::enableBaking()) {
        common->getTerrainBaker().showImguiSettings();
      } else if (RtxOptions::terrainAsDecalsEnabledIfNoBaker()) {
        RemixGui::Checkbox("Over-modulate Blending", &RtxOptions::terrainAsDecalsAllowOverModulateObject());
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Player Model", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      RemixGui::Checkbox("Primary Shadows", &RtxOptions::PlayerModel::enablePrimaryShadowsObject());
      RemixGui::Checkbox("Show in Primary Space", &RtxOptions::PlayerModel::enableInPrimarySpaceObject());
      RemixGui::Checkbox("Create Virtual Instances", &RtxOptions::PlayerModel::enableVirtualInstancesObject());
      if (RemixGui::CollapsingHeader("Calibration", collapsingHeaderClosedFlags)) {
        ImGui::Indent();
        RemixGui::DragFloat("Backward Offset", &RtxOptions::PlayerModel::backwardOffsetObject(), 0.01f, 0.f, 100.f);
        RemixGui::DragFloat("Horizontal Detection Distance", &RtxOptions::PlayerModel::horizontalDetectionDistanceObject(), 0.01f, 0.f, 100.f);
        RemixGui::DragFloat("Vertical Detection Distance", &RtxOptions::PlayerModel::verticalDetectionDistanceObject(), 0.01f, 0.f, 100.f);
        ImGui::Unindent();
      }
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Displacement [Experimental]", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      ImGui::TextWrapped("Warning: This is currently implemented using POM with a simple height map, displacing inwards.  The implementation may change in the future, which could include changes to the texture format or displacing outwards.\nRaymarched POM will use a simple raymarch algorithm, and will show artifacts on thin features and at oblique angles.\nQuadtree POM depends on custom mipmaps with maximums instead of averages, which can be generated using `generate_max_mip.py`.");
      RemixGui::Combo("Mode", &RtxOptions::Displacement::modeObject(), "Off\0Raymarched POM\0Quadtree POM\0");
      RemixGui::Checkbox("Enable Direct Lighting", &RtxOptions::Displacement::enableDirectLightingObject());
      RemixGui::Checkbox("Enable Indirect Lighting", &RtxOptions::Displacement::enableIndirectLightingObject());
      RemixGui::Checkbox("Enable Indirect Hit", &RtxOptions::Displacement::enableIndirectHitObject());
      RemixGui::Checkbox("Enable NEE Cache", &RtxOptions::Displacement::enableNEECacheObject());
      RemixGui::Checkbox("Enable ReSTIR_GI", &RtxOptions::Displacement::enableReSTIRGIObject());
      RemixGui::Checkbox("Enable PSR", &RtxOptions::Displacement::enablePSRObject());
      RemixGui::DragFloat("Global Displacement Factor", &RtxOptions::Displacement::displacementFactorObject(), 0.01f, 0.0f, 20.0f);
      RemixGui::DragFloat("Displacement In Factor", &RtxOptions::Displacement::displacementInFactorObject(), 0.01f, 0.0f, 20.0f);
      RemixGui::DragFloat("Displacement Out Factor", &RtxOptions::Displacement::displacementOutFactorObject(), 0.01f, 0.0f, 20.0f);
      RemixGui::DragInt("Max Iterations", &RtxOptions::Displacement::maxIterationsObject(), 1.f, 1, 256, "%d", sliderFlags);
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Raytraced Render Target [Experimental]", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      ImGui::TextWrapped("When a screen in-game is displaying the rasterized results of another camera, this can be used to raytrace that scene.\nNote that the render target texture containing the rasterized results needs to be set to `raytracedRenderTargetTextures` in the texture selection menu.");

      RemixGui::Checkbox("Enable Raytraced Render Targets", &RtxOptions::RaytracedRenderTarget::enableObject());
      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("View Distance", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      viewDistanceModeCombo.getKey(&ViewDistanceOptions::distanceModeObject());

      if (ViewDistanceOptions::distanceMode() != ViewDistanceMode::None) {
        viewDistanceFunctionCombo.getKey(&ViewDistanceOptions::distanceFunctionObject());

        if (ViewDistanceOptions::distanceMode() == ViewDistanceMode::HardCutoff) {
          RemixGui::DragFloat("Distance Threshold", &ViewDistanceOptions::distanceThresholdObject(), 0.1f, 0.0f, 0.0f, "%.2f", sliderFlags);
        } else if (ViewDistanceOptions::distanceMode() == ViewDistanceMode::CoherentNoise) {
          RemixGui::DragFloat("Distance Fade Min", &ViewDistanceOptions::distanceFadeMinObject(), 0.1f, 0.0f, ViewDistanceOptions::distanceFadeMax(), "%.2f", sliderFlags);
          RemixGui::DragFloat("Distance Fade Max", &ViewDistanceOptions::distanceFadeMaxObject(), 0.1f, ViewDistanceOptions::distanceFadeMin(), 0.0f, "%.2f", sliderFlags);
          RemixGui::DragFloat("Noise Scale", &ViewDistanceOptions::noiseScaleObject(), 0.1f, 0.0f, 0.0f, "%.2f", sliderFlags);
        }
      }

      ImGui::Unindent();
    }

    if (RemixGui::CollapsingHeader("Material Filtering", collapsingHeaderClosedFlags)) {
      ImGui::Indent();

      RemixGui::Checkbox("Use White Material Textures", &RtxOptions::useWhiteMaterialModeObject());
      RemixGui::Separator();
      constexpr float kMipBiasRange = 32;
      RemixGui::DragFloat("Mip LOD Bias", &RtxOptions::nativeMipBiasObject(), 0.01f, -kMipBiasRange, kMipBiasRange, "%.2f", sliderFlags);
      RemixGui::DragFloat("Upscaling LOD Bias", &RtxOptions::upscalingMipBiasObject(), 0.01f, -kMipBiasRange, kMipBiasRange, "%.2f", sliderFlags);
      RemixGui::Separator();
      RemixGui::Checkbox("Use Anisotropic Filtering", &RtxOptions::useAnisotropicFilteringObject());
      if (RtxOptions::useAnisotropicFiltering()) {
        RemixGui::DragFloat("Max Anisotropy Samples", &RtxOptions::maxAnisotropySamplesObject(), 0.5f, 1.0f, 16.f, "%.3f", sliderFlags);
      }
      RemixGui::DragFloat("Translucent Decal Albedo Factor", &RtxOptions::translucentDecalAlbedoFactorObject(), 0.01f);
      ImGui::Unindent();
    }

    if (!RtCamera::enableFreeCamera() &&
        RemixGui::CollapsingHeader("Anti-Culling", collapsingHeaderClosedFlags)) {

      ImGui::Indent();

      if (ctx->getCommonObjects()->getSceneManager().isAntiCullingSupported()) {
        RemixGui::Checkbox("Anti-Culling Objects", &RtxOptions::AntiCulling::Object::enableObject());
        if (RtxOptions::AntiCulling::Object::enable()) {
          RemixGui::Checkbox("High precision Anti-Culling", &RtxOptions::AntiCulling::Object::enableHighPrecisionAntiCullingObject());
          if (RtxOptions::AntiCulling::Object::enableHighPrecisionAntiCulling()) {
            RemixGui::Checkbox("Infinity Far Frustum", &RtxOptions::AntiCulling::Object::enableInfinityFarFrustumObject());
          }
          RemixGui::Checkbox("Enable Bounding Box Hash For Duplication Check", &RtxOptions::AntiCulling::Object::hashInstanceWithBoundingBoxHashObject());
          RemixGui::InputInt("Instance Max Size", &RtxOptions::AntiCulling::Object::numObjectsToKeepObject(), 1, 1, 0);
          RemixGui::DragFloat("Anti-Culling Fov Scale", &RtxOptions::AntiCulling::Object::fovScaleObject(), 0.01f, 0.1f, 2.0f);
          RemixGui::DragFloat("Anti-Culling Far Plane Scale", &RtxOptions::AntiCulling::Object::farPlaneScaleObject(), 0.1f, 0.1f, 10000.0f);
        }
        RemixGui::Separator();
        RemixGui::Checkbox("Anti-Culling Lights", &RtxOptions::AntiCulling::Light::enableObject());
        if (RtxOptions::AntiCulling::Light::enable()) {
          RemixGui::InputInt("Max Number Of Lights", &RtxOptions::AntiCulling::Light::numLightsToKeepObject(), 1, 1, 0);
          RemixGui::InputInt("Max Number of Frames to keep lights", &RtxOptions::AntiCulling::Light::numFramesToExtendLightLifetimeObject(), 1, 1, 0);
          RemixGui::DragFloat("Anti-Culling Lights Fov Scale", &RtxOptions::AntiCulling::Light::fovScaleObject(), 0.01f, 0.1f, 2.0f);
        }
      } else {
        ImGui::Text("The game doesn't set up the View Matrix, \nAnti-Culling is disabled to prevent visual corruption.");
      }

      ImGui::Unindent();
    }

    // DX11_V229: GPU Scene significance culling - a performance lever that reduces the
    // number of instances the path tracer builds/traces each frame. Grouped next to
    // Anti-Culling since it is the inverse operation (drop insignificant instances).
    if (RemixGui::CollapsingHeader("GPU Scene (Significance Culling)", collapsingHeaderClosedFlags)) {
      ImGui::Indent();
      ImGui::TextWrapped("Performance: drops scene instances whose projected on-screen size is sub-pixel, "
                         "so the path tracer builds and traces fewer instances. Disabled by default so ALL "
                         "geometry is always present; when enabled it is fail-safe and only removes already-"
                         "invisible geometry (it skips the player model, sky, and any instance whose bounding "
                         "box is not yet known).");
      RemixGui::Checkbox("Enable Significance Culling", &RtxOptions::significanceCullingObject());
      if (RtxOptions::significanceCulling()) {
        RemixGui::DragFloat("Min On-Screen Size (object world-size / camera distance)",
                            &RtxOptions::significanceCullingMinScreenFractionObject(), 0.0001f, 0.0f, 0.05f, "%.4f");
        ImGui::TextWrapped("0.0003 is sub-pixel even at 4K. Higher = cull more aggressively (may pop small "
                           "objects). 0 = keep everything.");
        RemixGui::InputInt("Max Instances Per Frame (hard cap)",
                           &RtxOptions::maxInstanceSubmissionsObject(), 1000, 10000, 0);
      }
      ImGui::Unindent();
    }

    ImGui::PopItemWidth();
  }

  void ImGUI::render(
    const HWND gameHwnd,
    const Rc<DxvkContext>& ctx,
    VkExtent2D         surfaceSize,
    bool               vsync) {
    ScopedGpuProfileZone(ctx, "ImGUI Render");

    // DX11_V270_UI_DISPLAY_MATCHES_SURFACE: hand update() the true render
    // surface so it can pin io.DisplaySize to it (see update()).
    m_renderSurfaceExtent = surfaceSize;

    if (m_overlayWin.ptr() != nullptr) {
      m_overlayWin->update(gameHwnd);

      // DX11_V246_RAW_INPUT_HANDOFF: the overlay may only hold the process's
      // raw-input registration while the Remix menu is open; otherwise games
      // that read input via WM_INPUT receive nothing (registration is
      // per-process, last writer wins). Idempotent, so syncing every frame is
      // cheap and also self-heals the boot case where the menu opens before
      // the overlay window exists.
      m_overlayWin->setInputCapture(isMenuOpen());
    }

    m_lastRenderVsyncStatus = vsync;

    ImGui::SetCurrentContext(m_context);
    ImPlot::SetCurrentContext(m_plotContext);

    // Sometimes games can change windows on us, so we need to check that here and tell ImGUI
    if (m_gameHwnd != gameHwnd) {
      m_gameHwnd = gameHwnd;

      if (m_init) {
        ImGui_ImplWin32_Shutdown();
      }

      ImGui_ImplWin32_Init(gameHwnd);
    }

    if (!m_init) {
      ImGui_ImplDxvk::Init(m_device);

      //execute a gpu command to upload imgui font textures
      createFontsTexture(ctx);

      m_init = true;
    }

    update(ctx);

    ImGui_ImplDxvk::RenderDrawData(ImGui::GetDrawData(), ctx.ptr(), surfaceSize.width, surfaceSize.height);

    ctx->setSpecConstant(VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 0);
  }

  void ImGUI::createFontsTexture(const Rc<DxvkContext>& ctx) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui_ImplDxvk::Data* bd = (ImGui_ImplDxvk::Data*)io.BackendRendererUserData;
    
    // Range of characters we want to use the primary font
    ImVector<ImWchar> characterRange;
    {
      ImFontGlyphRangesBuilder builder;
      builder.AddText("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!\"#$ % &\'()*+,-./:;<=>?@[\\]^_`{|}~ \t\n\r\x0b\x0c");
      builder.BuildRanges(&characterRange);
    }

    // Range of characters we want to use the second (monospaced) font for
    ImVector<ImWchar> numericalRange;
    {
      ImFontGlyphRangesBuilder builder;
      builder.AddText("0123456789");
      builder.BuildRanges(&numericalRange);
    }

    // Build a second font, where all characters are consistent.  This will be used for non-field/title text
    ImVector<ImWchar> allRange;
    {
      ImFontGlyphRangesBuilder builder;
      builder.AddText("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!\"#$ % &\'()*+,-./:;<=>?@[\\]^_`{|}~ \t\n\r\x0b\x0c");
      builder.BuildRanges(&allRange);
    }

    // Normal Size Font (Default)

    ImFontConfig normalFontCfg = ImFontConfig();
    normalFontCfg.SizePixels = 16.f;
    normalFontCfg.FontDataOwnedByAtlas = false;

    const size_t nvidiaSansLength = sizeof(___NVIDIASansMd) / sizeof(___NVIDIASansMd[0]);
    const size_t nvidiaSansBdLength = sizeof(___NVIDIASansBd) / sizeof(___NVIDIASansBd[0]);
    const size_t robotoMonoLength = sizeof(___RobotoMonoRg) / sizeof(___RobotoMonoRg[0]);

    {
      // Add letters/symbols (NVIDIA-Sans)
      m_regularFont = io.Fonts->AddFontFromMemoryTTF(&___NVIDIASansMd[0], nvidiaSansLength, 0, &normalFontCfg, characterRange.Data);

      // Enable merging
      normalFontCfg.MergeMode = true;

      // Add numbers (Roboto-Mono)
      io.Fonts->AddFontFromMemoryTTF(&___RobotoMonoRg[0], robotoMonoLength, 0, &normalFontCfg, numericalRange.Data);

      normalFontCfg.MergeMode = false;
      m_boldFont = io.Fonts->AddFontFromMemoryTTF(&___NVIDIASansBd[0], nvidiaSansBdLength, 0, &normalFontCfg, allRange.Data);
    }

    // Large Size Font

    ImFontConfig largeFontCfg = ImFontConfig();
    largeFontCfg.SizePixels = 24.f;
    largeFontCfg.FontDataOwnedByAtlas = false;

    {
      // Add letters/symbols (NVIDIA-Sans)
      m_largeFont = io.Fonts->AddFontFromMemoryTTF(&___NVIDIASansBd[0], nvidiaSansLength, 0, &largeFontCfg, characterRange.Data);

      // Enable merging
      largeFontCfg.MergeMode = true;

      // Add numbers (Roboto-Mono)
      io.Fonts->AddFontFromMemoryTTF(&___RobotoMonoRg[0], robotoMonoLength, 0, &largeFontCfg, numericalRange.Data);
    }

    // Build the fonts

    io.Fonts->Build();

    // Apply the correct default font based on largeUiMode setting
    io.FontDefault = largeUiMode() ? m_largeFont : m_regularFont;


    // Allocate/upload glyph cache...

    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    size_t row_pitch = (size_t)width * 4 * sizeof(char);
    size_t upload_size = height * row_pitch;

    VkResult err;

    // Create the Image:
    {
      DxvkImageCreateInfo info = {};
      info.type = VK_IMAGE_TYPE_2D;
      info.format = VK_FORMAT_R8G8B8A8_UNORM;
      info.extent.width = width;
      info.extent.height = height;
      info.extent.depth = 1;
      info.mipLevels = 1;
      info.numLayers = 1;
      info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.layout = VK_IMAGE_LAYOUT_GENERAL;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      m_fontTexture = m_device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, DxvkMemoryStats::Category::AppTexture, "imgui font texture");
      bd->FontImage = m_fontTexture->handle();
    }

    // Create the Image View:
    {
      DxvkImageViewCreateInfo info = {};
      info.type = VK_IMAGE_VIEW_TYPE_2D;
      info.format = VK_FORMAT_R8G8B8A8_UNORM;
      info.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
      info.numLevels = 1;
      info.numLayers = 1;
      info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      m_fontTextureView = m_device->createImageView(m_fontTexture, info);
      bd->FontView = m_fontTextureView->handle();
    }

    ctx->updateImage(m_fontTexture,
      VkImageSubresourceLayers{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
      VkOffset3D{ 0, 0, 0 },
      m_fontTexture->mipLevelExtent(0),
      pixels, row_pitch, upload_size);

    Rc<DxvkSampler> sampler = m_device->getCommon()->getResources().getSampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

    // Store our identifier
    io.Fonts->SetTexID(ImGui_ImplDxvk::AddTexture(sampler, m_fontTextureView));
  }

  bool ImGUI::checkHotkeyState(const VirtualKeys& virtKeys, const bool allowContinuousPress) {
    bool result = false;
    if(virtKeys.size() > 0) {
      auto& io = ImGui::GetIO();
      result = true;
      for(const auto& vk : virtKeys) {
        if(vk.val == VK_SHIFT) {
          result = result && io.KeyShift;
        } else if(vk.val == VK_CONTROL) {
          result = result && io.KeyCtrl;
        } else if(vk.val == VK_MENU) {
          result = result && io.KeyAlt;
        } else {
          ImGuiKey key = ImGui::GetKeyIndex(ImGui_ImplWin32_VirtualKeyToImGuiKey(vk.val));
          if (allowContinuousPress) {
            result = result && ImGui::IsKeyDown(key);
          } else {
            result = result && ImGui::IsKeyPressed(key, false);
          }
        }
      }
    }
    return result;
  }

  void ImGUI::onCloseMenus() {
    // When closing the menus, try and free up some extra memory, just in case
    //  the user has toggled a bunch of systems while in menus causing an artificial
    //  inflation.
    freeUnusedMemory();

    ::ShowCursor(m_prevCursorVisible);
    if (RtxOptions::restoreCursorPosition()) {
      ::SetPhysicalCursorPos(m_cachedGameCursorX, m_cachedGameCursorY);
    }
  }

  void ImGUI::onOpenMenus() {
    // Before opening the menus, try free some memory, the idea being the 
    //  user may want to make some changes to various settings and so they
    //  should have all available memory to do so.
    freeUnusedMemory();

    CURSORINFO info;
    GetCursorInfo(&info);
    m_prevCursorVisible = info.flags == CURSOR_SHOWING;

    // Use physical cursor position to avoid DPI scaling issues
    POINT pt;
    ::GetPhysicalCursorPos(&pt);
    m_cachedGameCursorX = pt.x;
    m_cachedGameCursorY = pt.y;
  }

  void ImGUI::freeUnusedMemory() {
    if (!m_device) {
      return;
    }

    m_device->getCommon()->getSceneManager().requestVramCompaction();
  }

}
