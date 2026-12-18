#pragma once

#include "pipeline_cache.hpp"
#include "types.hpp"
#include "tex_palette_conv.hpp"
#include "texture.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace aurora::gfx::detail {

struct StagingHighWater {
  uint32_t verts = 0;
  uint32_t uniforms = 0;
  uint32_t indices = 0;
  uint32_t storage = 0;
  uint32_t textureUpload = 0;
  size_t textureUploadCount = 0;
};

struct CustomDrawCommand {
  DrawTypeId type = 0;
  uint32_t payloadSize = 0;
  alignas(std::max_align_t) std::array<std::byte, InlineDrawPayloadSize> payload{};
};

struct RenderPass;
using DrawEncoder = void (*)(void* payload, const wgpu::RenderPassEncoder& pass, const RenderPass& passInfo);

struct DrawCommand {
  DrawEncoder encoder = nullptr;
  alignas(std::max_align_t) std::array<std::byte, InlineDrawPayloadSize> payload{};
};

enum class CommandType {
  SetViewport,
  SetScissor,
  // Single-pass stereo: how far the scissor rectangle moves with the draws
  // under it, in render pixels for the right eye (the left eye takes the
  // negative). See gfx::set_scissor_stereo_shift.
  SetScissorStereoShift,
  Draw,
  CustomDraw,
  DebugMarker,
};

struct Command {
  CommandType type;
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> debugGroupStack;
#endif
  union Data {
    Viewport setViewport;
    ClipRect setScissor;
    float scissorStereoShift;
    DrawCommand draw;
    CustomDrawCommand customDraw;
    size_t debugMarkerIndex;
  } data;
};

using CommandList = std::vector<Command>;

struct RenderPass {
  struct ColorAttachment {
    ColorAttachmentSemantic semantic = ColorAttachmentSemantic::Auxiliary;
    wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
    wgpu::Extent3D size;
    wgpu::TextureView view;
    wgpu::TextureView resolveView;
    Vec4<float> clearValue{0.f, 0.f, 0.f, 0.f};
    wgpu::LoadOp loadOp = wgpu::LoadOp::Undefined;
    wgpu::StoreOp storeOp = wgpu::StoreOp::Store;
    bool clear = true;
  };

  std::string label;
  std::array<ColorAttachment, MaxColorAttachments> colorAttachments;
  uint32_t colorAttachmentCount = 0;
  wgpu::TextureView depthStencilView;
  wgpu::TextureFormat depthStencilFormat = wgpu::TextureFormat::Undefined;
  wgpu::Texture copySourceTexture;
  wgpu::TextureView copySourceView;
  wgpu::TextureView copySourceDepthView;
  wgpu::Texture copySourceNormalTexture;
  uint32_t msaaSamples = 1;

  TextureHandle resolveTarget;
  GXTexFmt resolveFormat = GX_TF_RGBA8;
  GXPixelFmt resolveSourceFormat = GX_PF_RGBA6_Z24;
  ClipRect resolveRect;
  Range resolveUniformRange;
  wgpu::Texture snapshotColorDst;
  wgpu::TextureView snapshotDepthDst;
  wgpu::Texture snapshotNormalDst;
  float clearDepthValue = 1.f;
  wgpu::LoadOp depthLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp depthStoreOp = wgpu::StoreOp::Store;
  wgpu::LoadOp stencilLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp stencilStoreOp = wgpu::StoreOp::Undefined;
  uint32_t stencilClearValue = 0;
  CommandList commands;
  bool clearDepth = true;
  bool hasDepth = true;
  bool hasStencil = false;
  bool hasDraws = false;
  bool discardable = false;
  bool captureDepthSnapshot = false;
  bool sealed = false;
  // Record-time cache: the last SetScissorStereoShift pushed into `commands`
  // (the encoder starts every pass at 0).
  float recordedScissorStereoShift = 0.f;
  std::vector<tex_palette_conv::ConvRequest> paletteConvs;

  // Single-pass stereo: a pass recorded in a replay frame may be encoded twice,
  // left then right (encoding.cpp render()) -- every EFB pass, and a game-driven
  // offscreen pass from its first eye-dependent draw on (see
  // note_eye_dependent_draw). The attachment/copy-source fields above are the
  // left eye's; rightEye holds the right eye's, captured at record time like the
  // left ones because the game thread may recreate the EFB textures while the
  // render worker is still encoding.
  struct EyeTargets {
    std::array<wgpu::TextureView, MaxColorAttachments> views;
    std::array<wgpu::TextureView, MaxColorAttachments> resolveViews;
    wgpu::TextureView depthStencilView;
    wgpu::Texture copySourceTexture;
    wgpu::TextureView copySourceView;
    wgpu::TextureView copySourceDepthView;
    wgpu::Texture copySourceNormalTexture;
  };
  bool replayStereo = false;
  EyeTargets rightEye;
  // The right-eye twin of resolveTarget, filled by the right encode. Null when
  // the copy has no twin, in which case the right encode resolves nothing.
  TextureHandle resolveTargetRight;
  // Single-pass stereo: set on the offscreen pass that turned replayed after
  // earlier passes of its session had been encoded once, into the shared (left)
  // targets only. The right targets do not hold what this pass loads, so the
  // encoder copies each loaded attachment left -> right before either eye's
  // encode. Not carried into continuation passes.
  struct RightEyeSeed {
    bool color = false;
    bool depth = false;
    wgpu::Texture colorSrc;
    wgpu::Texture colorDst;
    wgpu::Texture depthSrc;
    wgpu::Texture depthDst;
  };
  RightEyeSeed rightEyeSeed;

  // The load ops the encoder begins this pass with (an Undefined loadOp falls
  // back to the clear flags).
  wgpu::LoadOp color_load_op(uint32_t i) const noexcept {
    const auto& color = colorAttachments[i];
    if (color.loadOp != wgpu::LoadOp::Undefined) {
      return color.loadOp;
    }
    return color.clear ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
  }
  wgpu::LoadOp depth_load_op() const noexcept {
    if (!hasDepth) {
      return wgpu::LoadOp::Undefined;
    }
    if (depthLoadOp != wgpu::LoadOp::Undefined) {
      return depthLoadOp;
    }
    return clearDepth ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
  }

  RenderTargetLayout target_layout() const noexcept;
  bool has_consumer() const { return resolveTarget || snapshotColorDst || snapshotDepthDst || snapshotNormalDst; }
  bool has_content() const {
    if (hasDraws || clearDepth) {
      return true;
    }
    for (uint32_t i = 0; i < colorAttachmentCount; ++i) {
      if (colorAttachments[i].clear) {
        return true;
      }
    }
    return false;
  }
};

inline void finalize_render_target_layout(RenderTargetLayout& layout) noexcept {
  Hasher hasher{};
  hasher.update(layout.colorAttachmentCount);
  for (uint32_t i = 0; i < layout.colorAttachmentCount; ++i) {
    hasher.update(layout.colorAttachments[i].semantic);
    hasher.update(layout.colorAttachments[i].format);
  }
  hasher.update(static_cast<uint32_t>(layout.depthStencilFormat));
  hasher.update(layout.sampleCount);
  layout.key = hasher.digest();
}

inline RenderTargetLayout RenderPass::target_layout() const noexcept {
  RenderTargetLayout layout{
      .colorAttachmentCount = colorAttachmentCount,
      .depthStencilFormat = hasDepth || hasStencil ? depthStencilFormat : wgpu::TextureFormat::Undefined,
      .sampleCount = msaaSamples,
  };
  for (uint32_t i = 0; i < colorAttachmentCount; ++i) {
    layout.colorAttachments[i] = {
        .semantic = colorAttachments[i].semantic,
        .format = colorAttachments[i].format,
        .width = colorAttachments[i].size.width,
        .height = colorAttachments[i].size.height,
    };
  }
  finalize_render_target_layout(layout);
  return layout;
}

struct TextureCopy {
  wgpu::TexelCopyTextureInfo src;
  wgpu::TexelCopyTextureInfo dst;
  wgpu::Extent3D size;
};

struct EncoderTask {
  EncoderTaskId type = InvalidEncoderTask;
  std::array<uint8_t, InlineDrawPayloadSize> payload{};
  uint32_t payloadSize = 0;
};

enum class FrameOpType : uint8_t {
  RenderPass,
  TextureCopy,
  EncoderTask,
};

struct FrameOp {
  FrameOpType type = FrameOpType::RenderPass;
  uint32_t index = 0;
  RenderPass* renderPass = nullptr;
  TextureCopy* textureCopy = nullptr;
  EncoderTask* encoderTask = nullptr;
  StagingHighWater highWater;
  std::vector<const TextureUpload*> textureUploads;
};

using RenderPassList = std::deque<RenderPass>;

struct FramePacket {
  RenderPassList renderPasses;
  std::deque<TextureCopy> textureCopies;
  std::deque<EncoderTask> encoderTasks;
  std::deque<FrameOp> ops;
  std::deque<TextureUpload> textureUploads;
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> debugMarkers;
#endif
  ByteBuffer verts;
  ByteBuffer uniforms;
  ByteBuffer indices;
  ByteBuffer storage;
  ByteBuffer textureUpload;
  wgpu::CommandEncoder encoder;
  std::vector<AfterSubmitCallback> afterSubmitCallbacks;
  uint64_t frameId = 0;
  uint32_t frameIndex = 0;
  size_t stagingBuffer = 0;
  StagingHighWater copied;
  AuroraStats stats{};
};

} // namespace aurora::gfx::detail
