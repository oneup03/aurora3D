#pragma once

#include "types.hpp"

#include <cstddef>
#include <string>

namespace aurora::gfx::detail {

struct FramePacket;

struct RecordedFrame {
  FramePacket* packet;
  size_t frameSlot;
};

void begin_recording(FramePacket& packet, size_t frameSlot);
RecordedFrame end_recording();
void shutdown_recording();
void increment_merged_draw_count() noexcept;

namespace testing {
void suppress_render_worker(bool suppress) noexcept;
// eye: 0 for the shared / left-eye offscreen targets, 1 for the right-eye set a
// replayed single-pass stereo session encodes into.
void seed_offscreen_cache(uint32_t width, uint32_t height, wgpu::TextureFormat colorFormat,
                          wgpu::TextureFormat depthFormat, uint32_t eye = 0);
bool offscreen_cache_contains(uint32_t width, uint32_t height, uint32_t eye) noexcept;
}

} // namespace aurora::gfx::detail

namespace aurora::gfx {
struct ColorPassDescriptor {
  const char* label = nullptr;
  wgpu::TextureView colorView;
  wgpu::TextureView resolveView;
  wgpu::TextureFormat colorFormat = wgpu::TextureFormat::Undefined;
  wgpu::TextureView depthStencilView;
  wgpu::TextureFormat depthStencilFormat = wgpu::TextureFormat::Undefined;
  wgpu::Extent3D targetSize;
  uint32_t sampleCount = 1;
  wgpu::LoadOp colorLoadOp = wgpu::LoadOp::Clear;
  wgpu::StoreOp colorStoreOp = wgpu::StoreOp::Store;
  wgpu::Color clearColor{0.f, 0.f, 0.f, 0.f};
  bool hasDepth = false;
  wgpu::LoadOp depthLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp depthStoreOp = wgpu::StoreOp::Undefined;
  float depthClearValue = 0.f;
  bool hasStencil = false;
  wgpu::LoadOp stencilLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp stencilStoreOp = wgpu::StoreOp::Undefined;
  uint32_t stencilClearValue = 0;
};

void finish();
void begin_color_pass(const ColorPassDescriptor& desc);
void end_color_pass();
void queue_texture_copy(wgpu::TexelCopyTextureInfo src, wgpu::TexelCopyTextureInfo dst, wgpu::Extent3D size);
// stereoReplay: in a single-pass stereo frame, let the session be encoded once
// per eye into per-eye targets, from its first eye-dependent draw on (see
// note_eye_dependent_draw); until then, and if none comes, it is encoded once.
// For the game's own offscreen framebuffers, whose inputs are often per-eye EFB
// copies. Passes opened through the public create_pass API leave it off: their
// consumers take single snapshots.
void begin_offscreen(uint32_t width, uint32_t height, bool stereoReplay = false);
void end_offscreen();
bool has_normal_attachment() noexcept;
RenderTargetLayout get_render_target_layout() noexcept;
void clear_caches() noexcept;

namespace tex_palette_conv {
struct ConvRequest;
}
void queue_palette_conv(tex_palette_conv::ConvRequest req);

Range push_verts(const uint8_t* data, size_t length, size_t alignment);
template <typename T>
Range push_verts(ArrayRef<T> data, size_t alignment) {
  return push_verts(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T), alignment);
}
Range push_indices(const uint8_t* data, size_t length, size_t alignment);
template <typename T>
Range push_indices(ArrayRef<T> data, size_t alignment) {
  return push_indices(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T), alignment);
}
Range push_uniform(const uint8_t* data, size_t length);
template <typename T>
Range push_uniform(const T& data) {
  return push_uniform(reinterpret_cast<const uint8_t*>(&data), sizeof(T));
}
Range push_storage(const uint8_t* data, size_t length);
template <typename T>
Range push_storage(ArrayRef<T> data) {
  return push_storage(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T));
}
template <typename T>
Range push_storage(const T& data) {
  return push_storage(reinterpret_cast<const uint8_t*>(&data), sizeof(T));
}
Range push_texture_data(const uint8_t* data, uint32_t bytesPerRow, uint32_t rowsPerImage);

template <typename DrawData>
void push_draw_command(DrawData data);
template <typename DrawData>
DrawData* get_last_draw_command();
template <typename PipelineConfig>
PipelineRef pipeline_ref(const PipelineConfig& config);

// rightTexture: single-pass stereo twin, resolved by the right-eye encode of a
// replayed pass (see current_pass_replays_stereo). Must be null otherwise.
void resolve_pass_into(TextureHandle texture, ClipRect rect, bool clearColor, bool clearAlpha, bool clearDepth,
                       Vec4<float> clearColorValue, float clearDepthValue, GXTexFmt resolveFormat,
                       GXPixelFmt sourceFormat, TextureHandle rightTexture = {});
// Single-pass stereo: whether the pass being recorded will be encoded once per
// eye. False outside replay frames, for color passes and create_pass passes, and
// for an offscreen pass that has recorded nothing eye-dependent so far.
bool current_pass_replays_stereo() noexcept;
// Single-pass stereo: the GX draw being recorded can differ between the eyes (it
// samples a right-eye copy twin, or has a non-zero stereo shift). Turns the
// current pass of a lazy offscreen session, and every later pass of it,
// replayed; a no-op anywhere else. Call only in replay frames, before any copy
// that seals the pass, so the copy's twin decision sees it.
void note_eye_dependent_draw() noexcept;
uint32_t align_uniform(uint32_t value);
Vec2<uint32_t> get_render_target_size() noexcept;
void set_viewport(const Viewport& viewport) noexcept;
void set_scissor(const ClipRect& scissor) noexcept;
// Single-pass stereo. A scissor rectangle is recorded once and replayed for
// both eyes, but 2D drawn under a constant stereo shift (the HUD's depth) lands
// that many pixels to the side in each eye: left alone, the clip window stays
// at screen depth while what shows through it sits at HUD depth, and a clipped
// panel reads as two layers. `rightEyePixels` is the shift of the draws that
// follow, in render pixels for the right eye; the encoder moves the rectangle by
// it (negated for the left eye), leaving alone any side that lies on the
// target's edge, which is no limit at all. 0 for depth-dependent (world) draws.
void set_scissor_stereo_shift(float rightEyePixels) noexcept;
void push_debug_group(std::string label);
void insert_debug_marker(std::string label);
} // namespace aurora::gfx
