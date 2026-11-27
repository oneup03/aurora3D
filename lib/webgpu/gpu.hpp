#pragma once

#include <aurora/aurora.h>
#include <aurora/math.hpp>

#include "wgpu.hpp"

#include <array>
#include <cstdint>

struct SDL_Window;

namespace aurora::webgpu {
inline constexpr wgpu::TextureFormat NormalBufferFormat = wgpu::TextureFormat::RGB10A2Unorm;

struct GraphicsConfig {
  wgpu::SurfaceConfiguration surfaceConfiguration;
  wgpu::TextureFormat depthFormat;
  uint32_t msaaSamples;
  uint16_t textureAnisotropy;
  bool normalBuffer = false;
};
struct TextureWithSampler {
  wgpu::Texture texture;
  wgpu::TextureView view;
  wgpu::Extent3D size;
  wgpu::TextureFormat format;
  wgpu::Sampler sampler;
};
struct Viewport {
  float left;
  float top;
  float width;
  float height;
  float znear;
  float zfar;

  bool operator==(const Viewport& rhs) const {
    return left == rhs.left && top == rhs.top && width == rhs.width && height == rhs.height && znear == rhs.znear &&
           zfar == rhs.zfar;
  }
  bool operator!=(const Viewport& rhs) const { return !(*this == rhs); }
};

extern wgpu::Device g_device;
extern wgpu::Queue g_queue;
extern wgpu::Surface g_surface;
extern wgpu::BackendType g_backendType;
extern GraphicsConfig g_graphicsConfig;
extern TextureWithSampler g_frameBuffer;
extern TextureWithSampler g_frameBufferResolved;
extern TextureWithSampler g_depthBuffer;
extern TextureWithSampler g_normalBuffer;
extern TextureWithSampler g_frameBufferRight;
extern TextureWithSampler g_normalBufferRight;
extern TextureWithSampler g_frameBufferResolvedRight;
extern TextureWithSampler g_depthBufferRight;
extern wgpu::RenderPipeline g_CopyPipeline;
extern wgpu::RenderPipeline g_CopyPremultipliedAlphaPipeline;
extern wgpu::BindGroup g_CopyBindGroup;
extern wgpu::RenderPipeline g_UIOverlayPipeline;
extern wgpu::Buffer g_StereoUbo;
extern AuroraStereoConfig g_stereoCfg;
extern AuroraEye g_activeEye;
// Single-pass stereo latch for the frame being recorded; see
// aurora_stereo_single_pass_active(). Written only in begin_frame, when the GX
// FIFO is idle, so the FIFO processor reads one value for the whole frame.
extern bool g_stereoSinglePass;

// Byte size of g_StereoUbo. The six live scalars (mode, w, h, hudDepth,
// ghostContrast, ghostBlackFloor) occupy 24 bytes; WGSL rounds a uniform-
// address-space struct up to a 16-byte multiple, so the buffer, both WGSL
// `StereoUbo` declarations (compose + UI overlay), every bind-group entry's
// `.size`, every layout's `minBindingSize`, and every `StereoUboData` written
// through g_queue.WriteBuffer must all agree on 32.
inline constexpr uint64_t kStereoUboSize = 32;

// CPU-side mirror of the WGSL `StereoUbo` layout. Use this for every write to
// g_StereoUbo rather than a locally-declared struct -- the ghost-reduction
// fields default to their no-op values here, so a partially-initialized write
// can't accidentally flatten the image to mid-grey (ghostContrast == 0).
struct StereoUboData {
  uint32_t mode = 0;
  float w = 0.f;
  float h = 0.f;
  float hudDepth = 0.f;
  float ghostContrast = 1.f;
  float ghostBlackFloor = 0.f;
  // 1 = run ghost_reduce in linear light (pow 2.2 around it). Set only for the
  // LeiaSR SbS pass, whose weaver cancels crosstalk in linear light.
  uint32_t ghostLinear = 0;
  float _pad1 = 0.f;
};
static_assert(sizeof(StereoUboData) == kStereoUboSize, "StereoUboData must match the WGSL StereoUbo layout");
extern wgpu::Instance g_instance;
extern wgpu::AdapterInfo g_adapterInfo;
extern bool g_hasCoreFeatures;
extern bool g_bcTexturesSupported;
extern bool g_astcTexturesSupported;
extern bool g_textureComponentSwizzleSupported;
extern bool g_dualSourceBlendingSupported;

bool initialize(AuroraBackend backend, bool allowCpu);
void shutdown();
void release_surface() noexcept;
bool refresh_surface(bool recreate = true);
void resize_swapchain(uint32_t width, uint32_t height, uint32_t nativeWidth, uint32_t nativeHeight, bool force = false);
TextureWithSampler create_render_texture(uint32_t width, uint32_t height, bool multisampled);
bool enable_normal_buffer();
const TextureWithSampler& present_source() noexcept;
const TextureWithSampler& present_source_for(AuroraEye eye) noexcept;
wgpu::BindGroup create_copy_bind_group(const TextureWithSampler& source);
wgpu::BindGroup create_copy_bind_group_stereo(const TextureWithSampler& left, const TextureWithSampler& right);
wgpu::BindGroup create_ui_overlay_bind_group(const TextureWithSampler& uiTexture);
void set_resampler(AuroraSampler sampler) noexcept;
AuroraSampler get_resampler() noexcept;
// True when the surface is a "full SbS" stereo display: one about twice as wide
// as the aspect each eye is actually shown at, so the two halves TOGETHER fill
// it (a 32:9 panel showing two 16:9 eyes, 32:10 showing two 16:10). The
// ordinary "half SbS" case is the opposite -- both eyes share one 16:9 surface
// and each is deliberately squeezed to half width for a display that stretches
// it back -- so the two need opposite handling and the stereo mode alone cannot
// tell them apart.
bool is_full_sbs_layout(uint32_t surface_width, uint32_t surface_height) noexcept;

Viewport calculate_present_viewport(uint32_t surface_width, uint32_t surface_height, uint32_t content_width,
                                    uint32_t content_height) noexcept;
const TextureWithSampler& resample_present_source(const wgpu::CommandEncoder& encoder, const Viewport& viewport);
const TextureWithSampler& resample_present_source_for(const wgpu::CommandEncoder& encoder, const Viewport& viewport,
                                                      AuroraEye eye);
void draw_clear(const wgpu::RenderPassEncoder& pass, bool clearColor, bool clearAlpha, bool clearDepth,
                const Vec4<float>& clearColorValue, float clearDepthValue);

size_t load_from_cache(void const* key, size_t keySize, void* value, size_t valueSize, void* userdata);
void store_to_cache(void const* key, size_t keySize, void const* value, size_t valueSize, void* userdata);
void cache_prune();
void cache_shutdown();

} // namespace aurora::webgpu
