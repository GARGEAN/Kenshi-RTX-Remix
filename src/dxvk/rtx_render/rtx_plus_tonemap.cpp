// Tonemapping operators and controls adapted from Remix Plus 9aab34bd306f890933eb83dda84c7cd37bd8260f.
#include "rtx_plus_tonemap.h"
#include "rtx_plus_tonemap_options.h"
#include "rtx_context.h"
#include "rtx_shader_manager.h"
#include "dxvk_device.h"
#include "dxvk_limits.h"
#include "dxvk_scoped_annotation.h"
#include "rtx_imgui.h"
#include "../shaders/rtx/pass/tonemap/plus_tonemapping.h"
#include <rtx_shaders/plus_tonemapping.h>
#include <algorithm>
#include <cmath>
#include <cstddef>

static_assert(sizeof(PlusToneMappingArgs) <= dxvk::MaxPushConstantSize);
static_assert(offsetof(PlusToneMappingArgs, colorBalance) == 32);
static_assert(offsetof(PlusToneMappingArgs, params0) == 48);
static_assert(offsetof(PlusToneMappingArgs, params1) == 64);
static_assert(offsetof(PlusToneMappingArgs, params2) == 80);

namespace dxvk {
  namespace {
    class PlusTonemappingShader : public ManagedShader {
      SHADER_SOURCE(PlusTonemappingShader, VK_SHADER_STAGE_COMPUTE_BIT, plus_tonemapping)
      PUSH_CONSTANTS(PlusToneMappingArgs)
      BEGIN_PARAMETER()
        TEXTURE2DARRAY(PLUS_TONEMAP_BLUE_NOISE)
        RW_TEXTURE2D(PLUS_TONEMAP_COLOR_INPUT)
        RW_TEXTURE1D_READONLY(PLUS_TONEMAP_EXPOSURE)
        RW_TEXTURE2D(PLUS_TONEMAP_COLOR_OUTPUT)
      END_PARAMETER()
    };
    PREWARM_SHADER_PIPELINE(PlusTonemappingShader);

    void populateOperatorArgs(PlusToneMappingArgs& args) {
      using Op = PlusTonemapOperator;
      const auto op = RtxPlusGlobalTonemap::tonemapOperator();
      args.operatorId = static_cast<uint32_t>(op);
      switch (op) {
      case Op::HableFilmic:
        args.params0 = vec4(RtxPlusHableFilmic::exposureBias(), RtxPlusHableFilmic::shoulderStrength(),
                            RtxPlusHableFilmic::linearStrength(), RtxPlusHableFilmic::linearAngle());
        args.params1 = vec4(RtxPlusHableFilmic::toeStrength(), RtxPlusHableFilmic::toeNumerator(),
                            std::max(RtxPlusHableFilmic::toeDenominator(), 0.0001f),
                            std::max(RtxPlusHableFilmic::whitePoint(), 0.0001f));
        // A zero curve denominator or zero white response is not a valid Hable curve.
        args.params1.x = std::max(args.params1.x, 0.0001f);
        args.params0.z = std::max(args.params0.z, 0.0001f);
        args.params0.w = std::clamp(args.params0.w, 0.0f, 1.0f);
        args.params1.y = std::clamp(args.params1.y, 0.0f, args.params1.z * 0.99f);
        break;
      case Op::AgX:
        args.params0 = vec4(RtxPlusAgX::saturation(), float(std::clamp(RtxPlusAgX::look(), 0, 2)), 0, 0);
        break;
      case Op::Lottes:
        args.params0 = vec4(RtxPlusLottes::hdrMax(), RtxPlusLottes::contrast(),
                            RtxPlusLottes::shoulder(), RtxPlusLottes::midIn());
        args.params1.x = RtxPlusLottes::midOut();
        // Keep the two reference points distinct to avoid a zero curve denominator.
        args.params0.x = std::max(args.params0.x, args.params0.w + 0.0001f);
        break;
      case Op::Psycho17:
        args.params0 = vec4(RtxPlusPsycho17::exposure(), RtxPlusPsycho17::highlights(),
                            RtxPlusPsycho17::shadows(), RtxPlusPsycho17::contrast());
        args.params1 = vec4(RtxPlusPsycho17::purityScale(), RtxPlusPsycho17::bleachingIntensity(),
                            RtxPlusPsycho17::hueRestore(), RtxPlusPsycho17::coneResponseExponent());
        args.params2 = vec4(RtxPlusPsycho17::gamutCompression(),
                            float(std::clamp(RtxPlusPsycho17::gamutCompressionMode(), 0, 1)), 0, 0);
        break;
      default: break;
      }
    }

    // Combo items string uses ImGui's \0-separated format. User-requested
    // dropdown label for the Psycho operator is `PsychoV17_Beta`.
    static const char* k_operatorItems = "None\0Hill ACES\0Narkowicz ACES\0Hable Filmic\0AgX\0Lottes\0PsychoV17_Beta\0Gran Turismo 7\0Neutwo\0\0";

    // Shared slider rendering for per-operator parameter panels.
    static void showHableFilmicSliders() {
      ImGui::Indent();
      ImGui::Text("Hable Filmic Parameters:");
      // Presets shape the A-F+W curve only; exposureBias is a fork-added control
      // that gmod's reference presets don't cover, so it is deliberately untouched.
      if (ImGui::Button("Preset: Uncharted 2")) {
        RtxPlusHableFilmic::shoulderStrengthObject().setDeferred(0.15f);
        RtxPlusHableFilmic::linearStrengthObject()  .setDeferred(0.50f);
        RtxPlusHableFilmic::linearAngleObject()     .setDeferred(0.10f);
        RtxPlusHableFilmic::toeStrengthObject()     .setDeferred(0.20f);
        RtxPlusHableFilmic::toeNumeratorObject()    .setDeferred(0.02f);
        RtxPlusHableFilmic::toeDenominatorObject()  .setDeferred(0.30f);
        RtxPlusHableFilmic::whitePointObject()      .setDeferred(11.2f);
      }
      ImGui::SameLine();
      if (ImGui::Button("Preset: Half-Life: Alyx")) {
        RtxPlusHableFilmic::shoulderStrengthObject().setDeferred(0.319f);
        RtxPlusHableFilmic::linearStrengthObject()  .setDeferred(0.5047f);
        RtxPlusHableFilmic::linearAngleObject()     .setDeferred(0.1619f);
        RtxPlusHableFilmic::toeStrengthObject()     .setDeferred(0.4667f);
        RtxPlusHableFilmic::toeNumeratorObject()    .setDeferred(0.0f);
        RtxPlusHableFilmic::toeDenominatorObject()  .setDeferred(0.7475f);
        RtxPlusHableFilmic::whitePointObject()      .setDeferred(3.9996f);
      }
      RemixGui::DragFloat("Exposure Bias",     &RtxPlusHableFilmic::exposureBiasObject(),     0.05f,  0.0f,  8.0f, "%.2f");
      RemixGui::DragFloat("Shoulder Strength", &RtxPlusHableFilmic::shoulderStrengthObject(), 0.005f, 0.0f,  1.0f, "%.4f");
      RemixGui::DragFloat("Linear Strength",   &RtxPlusHableFilmic::linearStrengthObject(),   0.005f, 0.0f,  1.0f, "%.4f");
      RemixGui::DragFloat("Linear Angle",      &RtxPlusHableFilmic::linearAngleObject(),      0.005f, 0.0f,  1.0f, "%.4f");
      RemixGui::DragFloat("Toe Strength",      &RtxPlusHableFilmic::toeStrengthObject(),      0.005f, 0.0f,  1.0f, "%.4f");
      RemixGui::DragFloat("Toe Numerator",     &RtxPlusHableFilmic::toeNumeratorObject(),     0.001f, 0.0f,  0.5f, "%.4f");
      RemixGui::DragFloat("Toe Denominator",   &RtxPlusHableFilmic::toeDenominatorObject(),   0.005f, 0.0f,  1.0f, "%.4f");
      RemixGui::DragFloat("White Point",       &RtxPlusHableFilmic::whitePointObject(),       0.1f,   0.1f, 20.0f, "%.4f");
      ImGui::Unindent();
    }

    template<typename AgXClass>
    static void showAgXSlidersImpl(float minValue) {
      ImGui::Indent();
      ImGui::Text("AgX Controls:");
      ImGui::Separator();
      RemixGui::DragFloat("Saturation", &AgXClass::saturationObject(), 0.01f, 0.0f, 2.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
      ImGui::Separator();
      RemixGui::Combo(    "Look",       &AgXClass::lookObject(),        "None\0Golden\0Punchy\0\0");
      ImGui::Unindent();
    }

    static void showGlobalAgXSliders() { showAgXSlidersImpl<RtxPlusAgX>(0.0f); }

    template<typename LottesClass>
    static void showLottesSlidersImpl() {
      ImGui::Indent();
      ImGui::Text("Lottes 2016 Parameters:");
      ImGui::Separator();
      RemixGui::DragFloat("HDR Max",         &LottesClass::hdrMaxObject(),   0.5f,   1.0f,  64.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Lottes Contrast", &LottesClass::contrastObject(), 0.01f,  1.0f,   3.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Shoulder",        &LottesClass::shoulderObject(), 0.01f,  0.5f,   2.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Mid In",          &LottesClass::midInObject(),    0.005f, 0.01f,  1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Mid Out",         &LottesClass::midOutObject(),   0.005f, 0.01f,  1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
      ImGui::Unindent();
    }

    static void showGlobalLottesSliders() { showLottesSlidersImpl<RtxPlusLottes>     (); }

    template<typename Psycho17Class>
    static void showPsycho17SlidersImpl() {
      ImGui::Indent();
      ImGui::Text("PsychoV17_Beta Parameters:");
      ImGui::Separator();
      RemixGui::DragFloat("Exposure",               &Psycho17Class::exposureObject(),             0.01f,  0.01f,  10.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Highlights",             &Psycho17Class::highlightsObject(),           0.01f,  0.0f,    5.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Shadows",                &Psycho17Class::shadowsObject(),              0.01f,  0.0f,    5.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Contrast",               &Psycho17Class::contrastObject(),             0.01f,  0.0f,    5.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Purity Scale",           &Psycho17Class::purityScaleObject(),          0.01f,  0.0f,    5.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Bleaching Intensity",    &Psycho17Class::bleachingIntensityObject(),   0.01f,  0.0f,    1.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Hue Restore",            &Psycho17Class::hueRestoreObject(),           0.01f,  0.0f,    1.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Cone Response Exponent", &Psycho17Class::coneResponseExponentObject(), 0.01f,  0.01f,  10.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::DragFloat("Gamut Compression",      &Psycho17Class::gamutCompressionObject(),     0.01f,  0.0f,    1.f, "%.3f",  ImGuiSliderFlags_AlwaysClamp);
      RemixGui::Combo(    "Gamut Compression Mode", &Psycho17Class::gamutCompressionModeObject(), "BT.709\0BT.2020\0\0");
      ImGui::Unindent();
    }

    static void showGlobalPsycho17Sliders() { showPsycho17SlidersImpl<RtxPlusPsycho17>     (); }

    static void showPlusTonemapOperatorUI() {
      RemixGui::Combo("Tonemapping Operator",
                      &RtxPlusGlobalTonemap::tonemapOperatorObject(),
                      k_operatorItems);

      const PlusTonemapOperator op = RtxPlusGlobalTonemap::tonemapOperator();
      if (op == PlusTonemapOperator::HableFilmic)  { showHableFilmicSliders();   }
      if (op == PlusTonemapOperator::AgX)          { showGlobalAgXSliders();     }
      if (op == PlusTonemapOperator::Lottes)       { showGlobalLottesSliders();  }
      if (op == PlusTonemapOperator::Psycho17)     { showGlobalPsycho17Sliders(); }
    }


  }

  void showPlusToneMappingSettings() {
    using Settings = RtxPlusTonemapSettings;
    ImGui::PushID("RemixPlusTonemapping");
    RemixGui::DragFloat("Exposure (EV)", &Settings::exposureBiasObject(), 0.05f, -8.0f, 8.0f);
    showPlusTonemapOperatorUI();
    RemixGui::Combo("Dither Mode", &Settings::ditherModeObject(), "Disabled\0Spatial\0Spatial + Temporal\0");
    RemixGui::Checkbox("Color Grading Enabled", &Settings::colorGradingEnabledObject());
    if (Settings::colorGradingEnabled()) {
      RemixGui::DragFloat3("Color Balance", &Settings::colorBalanceObject(), 0.01f, 0.0f, 1.0f);
      RemixGui::DragFloat("Contrast", &Settings::contrastObject(), 0.01f, 0.0f, 1.0f);
      RemixGui::DragFloat("Saturation", &Settings::saturationObject(), 0.01f, 0.0f, 2.0f);
    }
    ImGui::PopID();
  }

  void showPlusLottesFinishSettings() {
    using Settings = RtxPlusTonemapSettings;
    ImGui::PushID("LocalLottesFinish");
    ImGui::TextDisabled("Shared with Remix Plus Lottes:");
    showGlobalLottesSliders();
    RemixGui::Checkbox("Color Grading Enabled", &Settings::colorGradingEnabledObject());
    if (Settings::colorGradingEnabled()) {
      RemixGui::DragFloat3("Color Balance", &Settings::colorBalanceObject(), 0.01f, 0.0f, 1.0f);
      RemixGui::DragFloat("Contrast", &Settings::contrastObject(), 0.01f, 0.0f, 1.0f);
      RemixGui::DragFloat("Saturation", &Settings::saturationObject(), 0.01f, 0.0f, 2.0f);
    }
    ImGui::PopID();
  }

  void dispatchPlusToneMapping(RtxContext* ctx, const Resources::RaytracingOutput& output,
                              Rc<DxvkImageView> exposure, bool srgb, bool autoExposure) {
    using Settings = RtxPlusTonemapSettings;
    ScopedGpuProfileZone(ctx, "Remix Plus Tone Mapping");
    PlusToneMappingArgs args = {};
    populateOperatorArgs(args);
    args.enableAutoExposure = autoExposure;
    args.performSRGBConversion = srgb;
    args.frameIndex = ctx->getDevice()->getCurrentFrameId();
    args.exposureFactor = std::exp2(Settings::exposureBias() + RtxOptions::calcUserEVBias());
    args.ditherMode = uint32_t(std::clamp(Settings::ditherMode(), 0, 2));
    args.colorGradingEnabled = Settings::colorGradingEnabled();
    const Vector3 balance = Settings::colorBalance();
    args.colorBalance = vec3(balance.x, balance.y, balance.z);
    args.contrast = Settings::contrast();
    args.saturation = Settings::saturation();

    ctx->setPushConstantBank(DxvkPushConstantBank::RTX);
    ctx->bindResourceView(PLUS_TONEMAP_BLUE_NOISE, ctx->getResourceManager().getBlueNoiseTexture(ctx), nullptr);
    // Access and bind aliased views in order, as in the existing tonemapper.
    ctx->bindResourceView(PLUS_TONEMAP_COLOR_INPUT,
                         output.m_finalOutput.resource(Resources::AccessType::Read).view, nullptr);
    ctx->bindResourceView(PLUS_TONEMAP_EXPOSURE, exposure, nullptr);
    const auto& colorOutput = output.m_finalOutput.resource(Resources::AccessType::Write);
    ctx->bindResourceView(PLUS_TONEMAP_COLOR_OUTPUT, colorOutput.view, nullptr);
    ctx->bindShader(VK_SHADER_STAGE_COMPUTE_BIT, PlusTonemappingShader::getShader());
    ctx->pushConstants(0, sizeof(args), &args);
    const auto groups = util::computeBlockCount(colorOutput.view->imageInfo().extent, VkExtent3D {16, 16, 1});
    ctx->dispatch(groups.width, groups.height, groups.depth);
  }
}
