#include "shader_info.hpp"

#include "../gfx/recording.hpp"
#include "../webgpu/gpu.hpp"
#include "stereo_texgen.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include <tracy/Tracy.hpp>

namespace aurora::gx {
namespace {
constexpr Module Log{"aurora::gx"};

bool is_alpha_bump_channel(GXChannelID id) { return id == GX_ALPHA_BUMP || id == GX_ALPHA_BUMPN; }

Vec4<float> texture_size_bias(const gfx::TextureBind& tex) {
  auto width = static_cast<float>(tex.texObj.width());
  auto height = static_cast<float>(tex.texObj.height());
  float vpBias = 0.f;
  if (tex.ref && tex.ref->hasArbitraryMips) {
    const float viewportScale =
        std::min(g_gxState.renderViewport.width / std::max(g_gxState.logicalViewport.width, 1.f),
                 g_gxState.renderViewport.height / std::max(g_gxState.logicalViewport.height, 1.f));
    const float replacementScale = static_cast<float>(tex.ref->size.width) / std::max(width, 1.f);
    vpBias = std::log2(viewportScale / std::max(replacementScale, 0.001f));
  }
  return {width, height, tex.texObj.lod_bias() + vpBias, 0.0f};
}

void color_arg_reg_info(GXTevColorArg arg, const TevStage& stage, ShaderInfo& info) {
  switch (arg) {
  case GX_CC_CPREV:
  case GX_CC_APREV:
    if (!info.writesTevReg.test(GX_TEVPREV)) {
      info.loadsTevReg.set(GX_TEVPREV);
    }
    break;
  case GX_CC_C0:
  case GX_CC_A0:
    if (!info.writesTevReg.test(GX_TEVREG0)) {
      info.loadsTevReg.set(GX_TEVREG0);
    }
    break;
  case GX_CC_C1:
  case GX_CC_A1:
    if (!info.writesTevReg.test(GX_TEVREG1)) {
      info.loadsTevReg.set(GX_TEVREG1);
    }
    break;
  case GX_CC_C2:
  case GX_CC_A2:
    if (!info.writesTevReg.test(GX_TEVREG2)) {
      info.loadsTevReg.set(GX_TEVREG2);
    }
    break;
  case GX_CC_TEXC:
  case GX_CC_TEXA:
    if (stage.texMapId != GX_TEXMAP_NULL) {
      CHECK(stage.texCoordId != GX_TEXCOORD_NULL, "tex coord not bound");
      info.sampledTexCoords.set(stage.texCoordId);
      info.sampledTextures.set(stage.texMapId);
    }
    break;
  case GX_CC_RASC:
  case GX_CC_RASA:
    if (stage.channelId != GX_COLOR_NULL && stage.channelId != GX_COLOR_ZERO &&
        !is_alpha_bump_channel(stage.channelId)) {
      info.sampledColorChannels.set(color_channel(stage.channelId));
    }
    break;
  case GX_CC_KONST:
    switch (stage.kcSel) {
    case GX_TEV_KCSEL_K0:
    case GX_TEV_KCSEL_K0_R:
    case GX_TEV_KCSEL_K0_G:
    case GX_TEV_KCSEL_K0_B:
    case GX_TEV_KCSEL_K0_A:
      info.sampledKColors.set(0);
      break;
    case GX_TEV_KCSEL_K1:
    case GX_TEV_KCSEL_K1_R:
    case GX_TEV_KCSEL_K1_G:
    case GX_TEV_KCSEL_K1_B:
    case GX_TEV_KCSEL_K1_A:
      info.sampledKColors.set(1);
      break;
    case GX_TEV_KCSEL_K2:
    case GX_TEV_KCSEL_K2_R:
    case GX_TEV_KCSEL_K2_G:
    case GX_TEV_KCSEL_K2_B:
    case GX_TEV_KCSEL_K2_A:
      info.sampledKColors.set(2);
      break;
    case GX_TEV_KCSEL_K3:
    case GX_TEV_KCSEL_K3_R:
    case GX_TEV_KCSEL_K3_G:
    case GX_TEV_KCSEL_K3_B:
    case GX_TEV_KCSEL_K3_A:
      info.sampledKColors.set(3);
      break;
    default:
      break;
    }
    break;
  default:
    break;
  }
}

void alpha_arg_reg_info(GXTevAlphaArg arg, const TevStage& stage, ShaderInfo& info) {
  switch (arg) {
  case GX_CA_APREV:
    if (!info.writesTevReg.test(GX_TEVPREV)) {
      info.loadsTevReg.set(GX_TEVPREV);
    }
    break;
  case GX_CA_A0:
    if (!info.writesTevReg.test(GX_TEVREG0)) {
      info.loadsTevReg.set(GX_TEVREG0);
    }
    break;
  case GX_CA_A1:
    if (!info.writesTevReg.test(GX_TEVREG1)) {
      info.loadsTevReg.set(GX_TEVREG1);
    }
    break;
  case GX_CA_A2:
    if (!info.writesTevReg.test(GX_TEVREG2)) {
      info.loadsTevReg.set(GX_TEVREG2);
    }
    break;
  case GX_CA_TEXA:
    if (stage.texMapId != GX_TEXMAP_NULL) {
      CHECK(stage.texCoordId != GX_TEXCOORD_NULL, "tex coord not bound");
      info.sampledTexCoords.set(stage.texCoordId);
      info.sampledTextures.set(stage.texMapId);
    }
    break;
  case GX_CA_RASA:
    if (stage.channelId != GX_COLOR_NULL && stage.channelId != GX_COLOR_ZERO &&
        !is_alpha_bump_channel(stage.channelId)) {
      info.sampledColorChannels.set(color_channel(stage.channelId));
    }
    break;
  case GX_CA_KONST:
    switch (stage.kaSel) {
    case GX_TEV_KASEL_K0_R:
    case GX_TEV_KASEL_K0_G:
    case GX_TEV_KASEL_K0_B:
    case GX_TEV_KASEL_K0_A:
      info.sampledKColors.set(0);
      break;
    case GX_TEV_KASEL_K1_R:
    case GX_TEV_KASEL_K1_G:
    case GX_TEV_KASEL_K1_B:
    case GX_TEV_KASEL_K1_A:
      info.sampledKColors.set(1);
      break;
    case GX_TEV_KASEL_K2_R:
    case GX_TEV_KASEL_K2_G:
    case GX_TEV_KASEL_K2_B:
    case GX_TEV_KASEL_K2_A:
      info.sampledKColors.set(2);
      break;
    case GX_TEV_KASEL_K3_R:
    case GX_TEV_KASEL_K3_G:
    case GX_TEV_KASEL_K3_B:
    case GX_TEV_KASEL_K3_A:
      info.sampledKColors.set(3);
      break;
    default:
      break;
    }
    break;
  default:
    break;
  }
}

f32 tex_offset(GXTexOffset offs) noexcept {
  switch (offs) {
  default:
  case GX_TO_ZERO:
    return 0.f;
  case GX_TO_SIXTEENTH:
    return 1.f / 16.f;
  case GX_TO_EIGHTH:
    return 1.f / 8.f;
  case GX_TO_FOURTH:
    return 1.f / 4.f;
  case GX_TO_HALF:
    return 1.f / 2.f;
  case GX_TO_ONE:
    return 1.f;
  }
}

u32 point_texcoord_mask() noexcept {
  u32 mask = 0;
  for (int i = 0; i < MaxTexCoord; ++i) {
    if (g_gxState.texCoordScales[i].pointOffset) {
      mask |= 1 << i;
    }
  }
  return mask;
}

u32 line_texcoord_mask() noexcept {
  u32 mask = 0;
  for (int i = 0; i < MaxTexCoord; ++i) {
    if (g_gxState.texCoordScales[i].lineOffset) {
      mask |= 1 << i;
    }
  }
  return mask;
}

// The uniform's postex_mtx[idx]: PNMTX slots 0-9, then TEXMTX slots 10-19.
const Mat3x4<float>* postex_mtx(u32 idx) noexcept {
  if (idx < MaxPnMtx) {
    return &g_gxState.pnMtx[idx].pos;
  }
  if (idx < MaxPnMtx + MaxTexMtx) {
    return &g_gxState.texMtxs[idx - MaxPnMtx];
  }
  return nullptr;
}

std::string tex_mtx_name(GXTexMtx mtx) {
  if (mtx == GX_IDENTITY) {
    return "IDENTITY";
  }
  if (mtx < GX_TEXMTX0) {
    return fmt::format("PNMTX{}", mtx / 3);
  }
  return fmt::format("TEXMTX{}", (mtx - GX_TEXMTX0) / 3);
}

std::string post_mtx_name(GXPTTexMtx mtx) {
  if (mtx == GX_PTIDENTITY) {
    return "PTIDENTITY";
  }
  return fmt::format("PTTEXMTX{}", (mtx - GX_PTTEXMTX0) / 3);
}

// Diagnostics: the first distinct detections (and, more sparingly, rejections)
// in this process, so a play session can confirm what the detection sees.
constexpr u32 MaxStereoTexGenLogLines = 24;      // in total
constexpr u32 MaxStereoTexGenRejectLogLines = 6; // of which rejections

void log_stereo_texgen(u32 texCoord, u32 posMtx, const TcgConfig& tcg, const ScreenTexGenFit& fit) {
  // One line per (texcoord, slots, outcome, coarse K/lambda) so a texgen drawn
  // every frame does not use up the budget on its own.
  struct Signature {
    u32 texCoord;
    u32 posMtx;
    GXTexMtx mtx;
    GXPTTexMtx postMtx;
    ScreenTexGenReject reject;
    s32 sx;
    s32 ty;
    bool operator==(const Signature&) const = default;
  };
  static std::array<Signature, MaxStereoTexGenLogLines> seen{};
  static u32 lines = 0;
  static u32 rejectLines = 0;
  const bool accepted = fit.screen_space();
  if (lines >= MaxStereoTexGenLogLines || (!accepted && rejectLines >= MaxStereoTexGenRejectLogLines)) {
    return;
  }
  const auto coarse = [&](double k) {
    const double v = fit.lambda != 0.0 ? k / fit.lambda : k;
    return std::isfinite(v) ? static_cast<s32>(std::lround(std::clamp(v, -1e6, 1e6) * 8.0)) : 0;
  };
  const Signature sig{texCoord, posMtx, tcg.mtx, tcg.postMtx, fit.reject, coarse(fit.ksx), coarse(fit.kty)};
  const auto seenEnd = seen.begin() + lines;
  if (std::find(seen.begin(), seenEnd, sig) != seenEnd) {
    return;
  }
  seen[lines++] = sig;
  if (!accepted) {
    ++rejectLines;
  }
  const auto stereoShift = g_gxState.stereoShift;
  if (accepted) {
    Log.debug("stereo texgen: tex{} screen-space (pos PNMTX{} mtx {} post {}) K=({:.5g}, {:.5g}; {:.5g}, {:.5g}) "
             "C=({:.5g}, {:.5g}) lambda={:.5g} resid={:.3g} shift=({:.4g}, {:.4g})",
             texCoord, posMtx, tex_mtx_name(tcg.mtx), post_mtx_name(tcg.postMtx), fit.ksx, fit.ksy, fit.ktx, fit.kty,
             fit.csw, fit.ctw, fit.lambda, fit.residualRatio, stereoShift.x, stereoShift.y);
  } else {
    Log.debug("stereo texgen: tex{} rejected ({}) (pos PNMTX{} mtx {} post {}) K=({:.5g}, {:.5g}; {:.5g}, {:.5g}) "
             "lambda={:.5g} resid={:.3g}",
             texCoord, screen_texgen_reject_name(fit.reject), posMtx, tex_mtx_name(tcg.mtx),
             post_mtx_name(tcg.postMtx), fit.ksx, fit.ksy, fit.ktx, fit.kty, fit.lambda, fit.residualRatio);
  }
}

// Single-pass stereo: (ksx, ktx) per texcoord for screen-space projective
// texgens (see fit_screen_space_texgen), which the shader multiplies by the
// vertex's clip-x stereo shift and adds to (s, t). Zero everywhere unless this
// is a replay frame and the draw carries a stereo shift, so it changes nothing
// outside replay frames; zero for every texcoord it cannot vouch for.
std::array<Vec2<f32>, MaxTexCoord> stereo_texgen_shift(const ShaderInfo& info, const ShaderConfig& config) noexcept {
  std::array<Vec2<f32>, MaxTexCoord> out{};
  if (info.stereoTexGens.none() || !webgpu::g_stereoFrame || g_gxState.stereoShift == Vec2<f32>{}) {
    return out;
  }
  // stereoTexGens excludes PNMTXIDX draws, so the shader's position matrix is
  // postex_mtx[imm.current_pnmtx]. command_processor rebuilds the uniform when
  // currentPnMtx changes for such a shader.
  const u32 posMtxIdx = g_gxState.currentPnMtx;
  const Mat3x4<float>* posMtx = postex_mtx(posMtxIdx);
  if (posMtx == nullptr) {
    return out;
  }
  for (u32 i = 0; i < MaxTexCoord; ++i) {
    if (!info.stereoTexGens.test(i)) {
      continue;
    }
    // The same matrix selection the shader generator makes for tc{i}_tmp / tc{i}_proj.
    const auto& tcg = config.tcgs[i];
    const Mat3x4<float>* texMtx = nullptr;
    if (tcg.mtx != GX_IDENTITY) {
      texMtx = postex_mtx(static_cast<u32>(tcg.mtx) / 3);
      if (texMtx == nullptr) {
        continue;
      }
    }
    const Mat3x4<float>* postMtx = nullptr;
    if (tcg.postMtx != GX_PTIDENTITY) {
      const u32 postMtxIdx = (static_cast<u32>(tcg.postMtx) - GX_PTTEXMTX0) / 3;
      if (postMtxIdx >= MaxPTTexMtx) {
        continue;
      }
      postMtx = &g_gxState.ptTexMtxs[postMtxIdx];
    }
    const auto fit = fit_screen_space_texgen(g_gxState.proj, *posMtx, texMtx, postMtx);
    log_stereo_texgen(i, posMtxIdx, tcg, fit);
    if (fit.screen_space()) {
      out[i] = {static_cast<f32>(fit.ksx), static_cast<f32>(fit.ktx)};
    }
  }
  return out;
}
} // namespace

ShaderInfo build_shader_info(const ShaderConfig& config) noexcept {
  ZoneScoped;

  ShaderInfo info{
      // render/logical viewport size, proj, stereo_shift
      .uniformSize = 8 + 8 + 64 + 16,
  };

  if (config.lineMode != 0) {
    info.uniformSize += 4 + 4 + 4 + 4; // line_width, line_aspect_y, line_tex_offset, line_texcoord_mask
    info.lineMode = config.lineMode;
  }

  for (int attr = 0; attr < config.attrs.size(); attr++) {
    const auto attrType = config.attrs[attr].attrType;
    if ((attr == GX_VA_PNMTXIDX || (attr >= GX_VA_TEX0MTXIDX && attr <= GX_VA_TEX7MTXIDX)) && attrType == GX_DIRECT) {
      info.indexAttr.set(attr);
    } else if (attrType == GX_INDEX8 || attrType == GX_INDEX16) {
      info.indexAttr.set(attr);
    }
  }

  // 10 position matrices, 10 texture matrices, 10 normal matrices.
  info.uniformSize += sizeof(Mat3x4<float>) * 30;

  for (int i = 0; i < config.tevStageCount; ++i) {
    const auto& stage = config.tevStages[i];
    // Color pass
    color_arg_reg_info(stage.colorPass.a, stage, info);
    color_arg_reg_info(stage.colorPass.b, stage, info);
    color_arg_reg_info(stage.colorPass.c, stage, info);
    color_arg_reg_info(stage.colorPass.d, stage, info);
    info.writesTevReg.set(stage.colorOp.outReg);

    // Alpha pass
    alpha_arg_reg_info(stage.alphaPass.a, stage, info);
    alpha_arg_reg_info(stage.alphaPass.b, stage, info);
    alpha_arg_reg_info(stage.alphaPass.c, stage, info);
    alpha_arg_reg_info(stage.alphaPass.d, stage, info);
    if (!info.writesTevReg.test(stage.alphaOp.outReg)) {
      // If we're writing alpha to a register that's not been
      // written to in the shader, load from uniform buffer
      info.loadsTevReg.set(stage.alphaOp.outReg);
      info.writesTevReg.set(stage.alphaOp.outReg);
    }
  }
  for (int i = 0; i < config.tevStageCount; ++i) {
    const auto& stage = config.tevStages[i];
    // Skip if not enabled
    if (stage.indTexStage >= config.numIndStages) {
      continue;
    }
    const bool usesIndStage = stage.indTexMtxId != GX_ITM_OFF || is_alpha_bump_channel(stage.channelId);
    const bool usesTevTexCoord = stage.indTexMtxId != GX_ITM_OFF || stage.indTexWrapS != GX_ITW_OFF ||
                                 stage.indTexWrapT != GX_ITW_OFF || stage.indTexAddPrev;
    if (usesTevTexCoord && stage.texCoordId != GX_TEXCOORD_NULL) {
      info.sampledTexCoords.set(stage.texCoordId);
    }
    if (usesTevTexCoord && stage.texMapId != GX_TEXMAP_NULL &&
        (stage.indTexMtxId != GX_ITM_OFF || stage.indTexAddPrev)) {
      info.sampledTextures.set(stage.texMapId);
    }
    if (!usesIndStage) {
      continue;
    }
    info.usedIndStages.set(stage.indTexStage);
    const auto& indStage = config.indStages[stage.indTexStage];
    info.sampledTextures.set(indStage.texMapId);
    info.sampledTexCoords.set(indStage.texCoordId);
    info.sampledIndTextures.set(indStage.texMapId);
    // Track which indirect matrix is used
    if (stage.indTexMtxId >= GX_ITM_0 && stage.indTexMtxId <= GX_ITM_2) {
      info.usedIndTexMtxs.set(stage.indTexMtxId - GX_ITM_0);
    } else if (stage.indTexMtxId >= GX_ITM_S0 && stage.indTexMtxId <= GX_ITM_S2) {
      info.usedIndTexMtxs.set(stage.indTexMtxId - GX_ITM_S0);
    } else if (stage.indTexMtxId >= GX_ITM_T0 && stage.indTexMtxId <= GX_ITM_T2) {
      info.usedIndTexMtxs.set(stage.indTexMtxId - GX_ITM_T0);
    }
  }

  // Emboss bump needs its source texcoord generated and a light enabled
  for (int i = 0; i < info.sampledTexCoords.size(); ++i) {
    if (!info.sampledTexCoords.test(i)) {
      continue;
    }
    const auto& tcg = config.tcgs[i];
    if (tcg.type >= GX_TG_BUMP0 && tcg.type <= GX_TG_BUMP7) {
      info.sampledTexCoords.set(tcg.embossSrc);
      info.lightingEnabled = true;
    }
  }

  info.uniformSize += info.loadsTevReg.count() * sizeof(Vec4<float>);
  for (int i = 0; i < info.sampledColorChannels.size(); ++i) {
    if (info.sampledColorChannels.test(i)) {
      const auto& cc = config.colorChannels[i];
      const auto& cca = config.colorChannels[i + GX_ALPHA0];
      if (cc.lightingEnabled || cca.lightingEnabled) {
        info.lightingEnabled = true;
      }
    }
  }
  if (info.lightingEnabled) {
    // Lights + light state for all channels
    info.uniformSize += 16 + sizeof(Light) * GX::MaxLights;
  }
  for (int i = 0; i < info.sampledColorChannels.size(); ++i) {
    if (info.sampledColorChannels.test(i)) {
      const auto& cc = config.colorChannels[i];
      if (cc.lightingEnabled && cc.ambSrc == GX_SRC_REG) {
        info.uniformSize += sizeof(Vec4<float>);
      }
      if (cc.matSrc == GX_SRC_REG) {
        info.uniformSize += sizeof(Vec4<float>);
      }
      const auto& cca = config.colorChannels[i + GX_ALPHA0];
      if (cca.lightingEnabled && cca.ambSrc == GX_SRC_REG) {
        info.uniformSize += sizeof(Vec4<float>);
      }
      if (cca.matSrc == GX_SRC_REG) {
        info.uniformSize += sizeof(Vec4<float>);
      }
    }
  }
  info.uniformSize += info.sampledKColors.count() * sizeof(Vec4<float>);
  // Single-pass stereo texgen candidates; see ShaderInfo::stereoTexGens. Points
  // and lines are left alone, and a per-vertex position matrix makes the
  // position matrix unknowable at uniform-build time.
  const bool stereoTexGenDraw = config.lineMode == 0 && config.attrs[GX_VA_PNMTXIDX].attrType == GX_NONE;
  for (int i = 0; i < info.sampledTexCoords.size(); ++i) {
    if (!info.sampledTexCoords.test(i)) {
      continue;
    }
    const auto& tcg = config.tcgs[i];
    if (stereoTexGenDraw && tcg.src == GX_TG_POS && tcg.type == GX_TG_MTX3x4 && !tcg.normalize &&
        config.attrs[GX_VA_TEX0MTXIDX + i].attrType == GX_NONE) {
      info.stereoTexGens.set(i);
    }
    if (tcg.postMtx != GX_PTIDENTITY) {
      u32 postMtxIdx = (tcg.postMtx - GX_PTTEXMTX0) / 3;
      info.usesPTTexMtx.set(postMtxIdx);
    }
  }
  if (info.usesPTTexMtx.any()) {
    info.uniformSize += sizeof(Mat3x4<float>) * MaxPTTexMtx;
  }
  if (config.fogType != GX_FOG_NONE) {
    info.usesFog = true;
    info.uniformSize += sizeof(Fog);
  }
  info.uniformSize += MaxTexCoord * sizeof(Vec4<float>);
  if (info.usedIndTexMtxs.any()) {
    info.uniformSize += MaxIndTexMtxs * sizeof(Mat2x4<float>);
  }
  info.uniformSize += info.sampledTextures.count() * sizeof(Vec4<float>);
  info.uniformSize = gfx::align_uniform(info.uniformSize);
  if (info.uniformSize > MaxUniformSize) {
    Log.fatal("Uniform size exceeds maximum: {} > {}", info.uniformSize, MaxUniformSize);
  }
  return info;
}

static void fill_uniform(ByteBuffer& buf, const ShaderInfo& info, const ShaderConfig& config) noexcept {
  buf.reserve_extra(info.uniformSize);

  buf.append<f32>(g_gxState.renderViewport.width);
  buf.append<f32>(g_gxState.renderViewport.height);
  buf.append<f32>(g_gxState.logicalViewport.width);
  buf.append<f32>(g_gxState.logicalViewport.height);
  if (info.lineMode != 0) {
    if (info.lineMode == 3) { // GX_POINTS
      buf.append<f32>(static_cast<f32>(g_gxState.pointSize) / 6.f);
      buf.append<f32>(1.0f);
      buf.append<f32>(tex_offset(g_gxState.pointTexOffset));
      buf.append<u32>(point_texcoord_mask());
    } else { // GX_LINES / GX_LINESTRIP
      buf.append<f32>(static_cast<f32>(g_gxState.lineWidth) / 6.f);
      buf.append<f32>(g_gxState.lineHalfAspect ? 0.5f : 1.f);
      buf.append<f32>(tex_offset(g_gxState.lineTexOffset));
      buf.append<u32>(line_texcoord_mask());
    }
  }
  auto proj = g_gxState.proj;
  if constexpr (UseReversedZ) {
    proj.m2 = proj.m2 * Vec4{-1.f, -1.f, -1.f, -1.f};
  } else {
    proj.m2 = proj.m2 + proj.m3;
  }
  buf.append(proj);
  // stereo_shift: vec4f, (wScale, offset) in xy. Inert unless the pass is
  // replayed, because only then does the eye sign in the immediates go non-zero.
  // z, w serve the fog range table lookup: how far an eye's projection axis sits
  // from the centre's in pixels (wScale in NDC over the render viewport), and
  // the table's last index to clamp the shifted lookup to.
  buf.append(Vec4<float>{
      g_gxState.stereoShift.x,
      g_gxState.stereoShift.y,
      g_gxState.stereoShift.x * 0.5f * std::max(g_gxState.renderViewport.width, 1.f),
      std::max(static_cast<float>(gfx::get_render_target_size().x), 1.f) - 1.f,
  });

  for (int i = 0; i < MaxPnMtx; i++) {
    buf.append(g_gxState.pnMtx[i].pos);
  }

  for (int i = 0; i < MaxTexMtx; i++) {
    buf.append(g_gxState.texMtxs[i]);
  }

  for (int i = 0; i < MaxPnMtx; i++) {
    buf.append(g_gxState.pnMtx[i].nrm);
  }

  for (int i = 0; i < info.loadsTevReg.size(); ++i) {
    if (info.loadsTevReg.test(i)) {
      buf.append(g_gxState.colorRegs[i]);
    }
  }
  if (info.lightingEnabled) {
    // Lights
    static_assert(sizeof(g_gxState.lights) == 80 * GX::MaxLights);
    buf.append(g_gxState.lights);
    // Light state for all channels
    for (int i = 0; i < 4; ++i) {
      buf.append<u32>(g_gxState.colorChannelState[i].lightMask.to_ulong());
    }
  }
  for (int i = 0; i < info.sampledColorChannels.size(); ++i) {
    if (!info.sampledColorChannels.test(i)) {
      continue;
    }
    const auto& ccc = g_gxState.colorChannelConfig[i];
    const auto& ccs = g_gxState.colorChannelState[i];
    if (ccc.lightingEnabled && ccc.ambSrc == GX_SRC_REG) {
      buf.append(ccs.ambColor);
    }
    if (ccc.matSrc == GX_SRC_REG) {
      buf.append(ccs.matColor);
    }
    const auto& ccca = g_gxState.colorChannelConfig[i + GX_ALPHA0];
    const auto& ccsa = g_gxState.colorChannelState[i + GX_ALPHA0];
    if (ccca.lightingEnabled && ccca.ambSrc == GX_SRC_REG) {
      buf.append(ccsa.ambColor);
    }
    if (ccca.matSrc == GX_SRC_REG) {
      buf.append(ccsa.matColor);
    }
  }
  for (int i = 0; i < info.sampledKColors.size(); ++i) {
    if (info.sampledKColors.test(i)) {
      buf.append(g_gxState.kcolors[i]);
    }
  }
  if (info.usesPTTexMtx.any()) {
    for (int i = 0; i < info.usesPTTexMtx.size(); ++i) {
      buf.append(g_gxState.ptTexMtxs[i]);
    }
  }
  if (info.usesFog) {
    const auto& state = g_gxState.fog;
    const float logicalWidth = std::max(g_gxState.logicalViewport.width, 1.f);
    const float renderWidth = std::max(g_gxState.renderViewport.width, 1.f);
    Fog fog{
        .color = state.color,
        .a = state.a,
        .b = state.b,
        .c = state.c,
        .rangeCenter = ((static_cast<float>(state.rangeCenter) - g_gxState.logicalViewport.left) / logicalWidth) * 2.f -
                       1.f + (g_gxState.renderViewport.left / renderWidth) * 2.f,
    };
    for (u32 i = 0; i < state.rangeK.size(); ++i) {
      const u32 source = (i & ~1u) | (1u - (i & 1u));
      fog.rangeK[i / 4][i % 4] = static_cast<float>(state.rangeK[source]) / 64.f;
    }
    fog.rangeK[2][2] = fog.rangeK[2][1];
    fog.rangeK[2][3] = fog.rangeK[2][1];
    buf.append(fog);
  }
  // texcoord_scale: xy = texture size scale (indirect stages read only .xy),
  // zw = single-pass stereo texgen shift coefficients (ksx, ktx).
  const auto stereoTexGen = stereo_texgen_shift(info, config);
  for (u32 i = 0; i < MaxTexCoord; ++i) {
    const auto& scale = g_gxState.texCoordScales[i];
    buf.append(Vec4{static_cast<f32>(scale.scaleS) + 1.0f, static_cast<f32>(scale.scaleT) + 1.0f, stereoTexGen[i].x,
                    stereoTexGen[i].y});
  }
  if (info.usedIndTexMtxs.any()) {
    for (u32 i = 0; i < MaxIndTexMtxs; ++i) {
      const auto& mtx = g_gxState.indTexMtxs[i];
      buf.append(Vec4{mtx.mtx.m0.x, mtx.mtx.m0.y, mtx.mtx.m1.x, mtx.mtx.m1.y});
      buf.append(Vec4{mtx.mtx.m2.x, mtx.mtx.m2.y, std::exp2f(mtx.scaleExp), 0.0f});
    }
  }
  for (int i = 0; i < info.sampledTextures.size(); ++i) {
    if (!info.sampledTextures.test(i)) {
      continue;
    }
    buf.append(texture_size_bias(get_texture(static_cast<GXTexMapID>(i))));
  }
}

gfx::Range build_uniform(const ShaderInfo& info, const ShaderConfig& config) noexcept {
  ZoneScoped;
  static ByteBuffer buf;
  buf.clear();
  fill_uniform(buf, info, config);
  return gfx::push_uniform(buf.data(), buf.size());
}
} // namespace aurora::gx
