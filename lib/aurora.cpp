#include <aurora/aurora.h>
#include <aurora/time.hpp>

#ifdef AURORA_ENABLE_GX
#include "gfx/resources.hpp"
#include "gfx/frame.hpp"
#include "gfx/recording.hpp"
#include "gfx/render_worker.hpp"
#include "gx/command_processor.hpp"
#include "gx/fifo.hpp"
#include "gx/gx.hpp"
#include "gx/texture.hpp"
#include "imgui.hpp"
#include "webgpu/gpu.hpp"
#include "webgpu/gpu_prof.hpp"
#ifdef AURORA_ENABLE_LEIASR
#  include "webgpu/leiasr.hpp"
#endif
#ifdef AURORA_ENABLE_STEAM_FRAME
#  include "webgpu/steam_frame.hpp"
#endif
#ifdef AURORA_ENABLE_KATANGA
#  include "webgpu/katanga.hpp"
#endif
#include <webgpu/webgpu_cpp.h>
#endif

#ifdef AURORA_ENABLE_RMLUI
#include "rmlui.hpp"
#endif

#include "input.hpp"
#include "internal.hpp"
#include "thread.hpp"
#include "window.hpp"

#include <SDL3/SDL_filesystem.h>
#include <magic_enum.hpp>

#include "system_info.hpp"
#include "tracy/Tracy.hpp"

namespace aurora {
AuroraConfig g_config;
uint32_t g_sdlCustomEventsStart;
char g_gameName[4];

namespace {
constexpr Module Log{"aurora"};

#ifdef AURORA_ENABLE_GX
// GPU
using webgpu::g_device;
using webgpu::g_queue;
using webgpu::g_surface;

uint32_t clamp_scissor_coord(double value, uint32_t maximum) noexcept {
  if (!std::isfinite(value)) {
    return 0;
  }
  return static_cast<uint32_t>(std::clamp(value, 0.0, static_cast<double>(maximum)));
}

void set_present_viewport(const wgpu::RenderPassEncoder& pass, const gfx::Viewport& viewport, uint32_t surfaceWidth,
                          uint32_t surfaceHeight) noexcept {
  pass.SetViewport(viewport.left, viewport.top, viewport.width, viewport.height, viewport.znear, viewport.zfar);
  const auto scissorX = clamp_scissor_coord(std::floor(viewport.left), surfaceWidth);
  const auto scissorY = clamp_scissor_coord(std::floor(viewport.top), surfaceHeight);
  const auto scissorRight = clamp_scissor_coord(std::ceil(viewport.left + viewport.width), surfaceWidth);
  const auto scissorBottom = clamp_scissor_coord(std::ceil(viewport.top + viewport.height), surfaceHeight);
  pass.SetScissorRect(scissorX, scissorY, scissorRight - scissorX, scissorBottom - scissorY);
}
#endif

#ifdef AURORA_ENABLE_GX
constexpr std::array PreferredBackendOrder{
#ifdef ENABLE_BACKEND_WEBGPU
    BACKEND_WEBGPU,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D12
    BACKEND_D3D12,
#endif
#ifdef DAWN_ENABLE_BACKEND_METAL
    BACKEND_METAL,
#endif
#ifdef DAWN_ENABLE_BACKEND_VULKAN
    BACKEND_VULKAN,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D11
    BACKEND_D3D11,
#endif
// #ifdef DAWN_ENABLE_BACKEND_DESKTOP_GL
//     BACKEND_OPENGL,
// #endif
#ifdef DAWN_ENABLE_BACKEND_OPENGLES
    BACKEND_OPENGLES,
#endif
#ifdef DAWN_ENABLE_BACKEND_NULL
    BACKEND_NULL,
#endif
};
#else
constexpr std::array<AuroraBackend, 0> PreferredBackendOrder{};
#endif

bool g_initialFrame = false;

AuroraInfo initialize(int argc, char* argv[], const AuroraConfig& config) noexcept {
  g_config = config;
  Log.info("Aurora initializing");
  log_system_information();
  if (g_config.appName == nullptr) {
    g_config.appName = "Aurora";
  } else {
    g_config.appName = strdup(g_config.appName);
  }
  if (g_config.userPath == nullptr) {
    g_config.userPath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.userPath = strdup(g_config.userPath);
  }
  if (g_config.cachePath == nullptr) {
    g_config.cachePath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.cachePath = strdup(g_config.cachePath);
  }
  if (g_config.resourcesPath == nullptr) {
    g_config.resourcesPath = SDL_GetBasePath();
  } else {
    g_config.resourcesPath = strdup(g_config.resourcesPath);
  }
  if (g_config.msaa == 0) {
    g_config.msaa = 1;
  }
  if (g_config.maxTextureAnisotropy == 0) {
    g_config.maxTextureAnisotropy = 16;
  }
  AURORA_ASSERT(window::initialize(), "Error initializing window");

  g_sdlCustomEventsStart = SDL_RegisterEvents(2);
  AURORA_ASSERT(g_sdlCustomEventsStart, "Failed to allocate user events: {}", SDL_GetError());
  AURORA_ASSERT(window::initialize_event_watch(), "Error initializing SDL event watch");

#ifdef AURORA_ENABLE_GX
  /* Attempt to create a window using the calling application's desired backend */
  AuroraBackend selectedBackend = config.desiredBackend;
  bool windowCreated = false;
  if (selectedBackend != BACKEND_AUTO && window::create_window(selectedBackend)) {
    if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
      windowCreated = true;
    } else {
      window::destroy_window();
    }
  }

  if (!windowCreated) {
    for (const auto backendType : PreferredBackendOrder) {
      selectedBackend = backendType;
      if (!window::create_window(selectedBackend)) {
        continue;
      }
      if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
        windowCreated = true;
        break;
      } else {
        window::destroy_window();
      }
    }
  }

  AURORA_ASSERT(windowCreated, "Error creating window: {}", SDL_GetError());

  // Initialize SDL_Renderer for ImGui when we can't use a Dawn backend
  if (webgpu::g_backendType == wgpu::BackendType::Null) {
    AURORA_ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
  }
#else
  AuroraBackend selectedBackend = BACKEND_NULL;
  AURORA_ASSERT(window::create_window(BACKEND_NULL), "Error creating window: {}", SDL_GetError());
  AURORA_ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
#endif

  window::show_window();
  thread::set_current({
      .name = "Main thread",
      .affinity = thread::Affinity::SharedCache,
  });

#ifdef AURORA_ENABLE_GX
  gfx::initialize();
  gx::fifo::init();
  imgui::create_context();
#endif
  const auto size = window::get_window_size();
  Log.info("Using framebuffer size {}x{} scale {}", size.fb_width, size.fb_height, size.scale);
#ifdef AURORA_ENABLE_GX
  if (g_config.imGuiInitCallback != nullptr) {
    g_config.imGuiInitCallback(&size);
  }
  imgui::initialize();
#endif

#ifdef AURORA_ENABLE_RMLUI
  rmlui::initialize(size);
#endif

  g_initialFrame = true;
  g_config.desiredBackend = selectedBackend;
  return {
      .backend = selectedBackend,
      .userPath = g_config.userPath,
      .cachePath = g_config.cachePath,
      .window = window::get_sdl_window(),
      .windowSize = size,
  };
}

void shutdown() noexcept {
#ifdef AURORA_ENABLE_GX
  gx::fifo::shutdown();
  gfx::render_worker::synchronize();
#ifdef AURORA_ENABLE_RMLUI
  rmlui::shutdown();
#endif
  imgui::shutdown();
  gfx::shutdown();
  webgpu::shutdown();
#endif
  input::shutdown();
  window::shutdown();
}

const AuroraEvent* update() noexcept {
  ZoneScoped;
  if (g_initialFrame) {
    g_initialFrame = false;
    input::initialize();
  }
#ifdef AURORA_ENABLE_GX
  gx::update();
#endif
  return window::poll_events();
}

bool begin_frame() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  {
    if (!window::is_presentable()) {
      webgpu::release_surface();
      return false;
    }
    if (window::is_paused()) {
      return false;
    }
    if (!g_surface) {
      webgpu::refresh_surface(true);
      if (!g_surface) {
        return false;
      }
    }
  }

  // Latch stereo here, before pass 0 is opened, and hold it for the whole
  // frame: the game pushes its config mid-frame and reads the latch to decide
  // how to paint, and recording, copy twins and the decoder's projection
  // handling must all agree on one answer. The FIFO is drained at end_frame, so
  // its processor is idle while this is written.
  const bool stereoFrame = webgpu::g_stereoCfg.mode != AURORA_STEREO_OFF;
  if (stereoFrame != webgpu::g_stereoFrame) {
    // Cached bindings carry the right-eye copy twins resolved under the old
    // latch (GXState::texturesRight); re-resolve them.
    gx::texture::invalidate_bindings();
    webgpu::g_stereoFrame = stereoFrame;
  }

  imgui::new_frame(window::get_window_size());
  if (!gfx::begin_frame()) {
    return false;
  }
  gx::fifo::begin_frame();
#endif
  return true;
}

void end_frame() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  gx::fifo::drain();
  gx::fifo::end_frame();
  gx::texture::end_frame();
  gfx::finish();
  auto imguiDrawData = imgui::freeze();

  const auto& presentSource = webgpu::present_source();
  const auto viewport = webgpu::calculate_present_viewport(webgpu::g_graphicsConfig.surfaceConfiguration.width,
                                                           webgpu::g_graphicsConfig.surfaceConfiguration.height,
                                                           presentSource.size.width, presentSource.size.height);

  wgpu::BindGroup rmlBindGroup;
  wgpu::BindGroup rmlOverlayBindGroup;
  bool rmlOverlay = false;
#if AURORA_ENABLE_RMLUI
  if (rmlui::is_initialized()) {
    auto rmlFrame = rmlui::record_frame(viewport);
    rmlBindGroup = std::move(rmlFrame.bindGroup);
    rmlOverlayBindGroup = std::move(rmlFrame.overlayBindGroup);
    rmlOverlay = rmlFrame.overlay;
  }
#endif

  gfx::end_frame([rmlBindGroup = std::move(rmlBindGroup), rmlOverlayBindGroup = std::move(rmlOverlayBindGroup),
                  rmlOverlay, viewport, imguiDrawData = std::move(imguiDrawData)](
                     wgpu::CommandEncoder& encoder, std::vector<gfx::AfterSubmitCallback> afterSubmitCallbacks) {
    wgpu::Texture currentTexture;
    wgpu::TextureView currentView;
    auto surfaceStatus = wgpu::SurfaceGetCurrentTextureStatus::Error;
    {
      window::SurfaceLock surfaceLock;
      if (window::is_presentable() && g_surface) {
        ZoneScopedN("Acquire texture");
        wgpu::SurfaceTexture surfaceTexture;
        g_surface.GetCurrentTexture(&surfaceTexture);
        surfaceStatus = surfaceTexture.status;
        if (surfaceStatus == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal) {
          currentTexture = std::move(surfaceTexture.texture);
          currentView = currentTexture.CreateView();
        }
      }
    }

    const bool canPresent = currentTexture && currentView;
    if (canPresent) {
      const bool stereo_active = webgpu::g_stereoCfg.mode != AURORA_STEREO_OFF;
#ifdef AURORA_ENABLE_STEAM_FRAME
      // Leaving the mode drops the context, which removes the SteamVR overlay.
      if (webgpu::g_stereoCfg.mode != AURORA_STEREO_STEAM_FRAME) {
        webgpu::steam_frame::shutdown();
      }
#endif
#ifdef AURORA_ENABLE_KATANGA
      // Leaving the mode withdraws the shared texture from the viewer.
      if (webgpu::g_stereoCfg.mode != AURORA_STEREO_KATANGA) {
        webgpu::katanga::shutdown();
      }
#endif
      {
        // Compose parameters for the stereo-aware XFB copy shader. Mode 0
        // (OFF) degenerates to a plain left-eye blit. The ghost-reduction
        // levers are already forced to their no-ops by the caller when stereo
        // is off (dusk::stereo::apply_config_from_settings).
        const webgpu::StereoUboData stereoUboData{
            .mode = static_cast<uint32_t>(webgpu::g_stereoCfg.mode),
            .w = viewport.width,
            .h = viewport.height,
            .ghostContrast = webgpu::g_stereoCfg.ghostContrast,
            .ghostBlackFloor = webgpu::g_stereoCfg.ghostBlackFloor,
        };
        g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &stereoUboData, sizeof(stereoUboData));
      }
      wgpu::BindGroup presentBindGroup;
      // Set when presentBindGroup holds the LeiaSR weaver's output, which is
      // panel-sized and carries its own letterbox (see the weave path below).
      bool wovenPresent = false;
      // Set when this frame went to the Steam Frame overlay instead; the window then
      // gets only a cleared frame (SteamVR covers its Steam screen with the overlay).
      bool windowBlank = false;
      if (rmlBindGroup && !rmlOverlay) {
        // Mono backdrop-filter path: RmlUi composited the scene into its own
        // target. record_frame forces the overlay path whenever stereo is on.
        presentBindGroup = rmlBindGroup;
      } else if (!stereo_active) {
        const auto& resampledSource = webgpu::resample_present_source(encoder, viewport);
        presentBindGroup = webgpu::create_copy_bind_group(resampledSource);
      } else {
        // Resample each eye's EFB to the present viewport size. The stereo
        // compose shader then samples both resampled textures and produces
        // SbS / TaB / interlaced / checkerboard / anaglyph.
        const auto& leftResampled = webgpu::resample_present_source_for(encoder, viewport, AURORA_EYE_LEFT);
        const auto& rightResampled = webgpu::resample_present_source_for(encoder, viewport, AURORA_EYE_RIGHT);
        presentBindGroup = webgpu::create_copy_bind_group_stereo(leftResampled, rightResampled);

#ifdef AURORA_ENABLE_LEIASR
        // LeiaSR autostereoscopic path: render SBS into a shared D3D12 texture,
        // run the native SR weaver, then sample the woven result in the EFB-copy
        // pass below. The flow needs an early Dawn submit so the weaver's native
        // command list (executed on the same queue) sees the SBS write.
        //
        // The weave target is sized to the PANEL, not to the content viewport.
        // A lenticular weave is only valid on the pixel grid it was computed
        // for: the lens assigns each physical column to an eye, so blitting a
        // woven image to the swap chain at any offset shifts every column into
        // a neighbouring lobe and the eyes swap. calculate_present_viewport's
        // `left` is (surface_width - viewport_width) / 2, which moves with the
        // EFB size and therefore with the internal resolution scale -- so a
        // resolution change alone was enough to inject that offset and invert
        // the image. Weaving at panel size and blitting 1:1 removes the offset
        // from the equation entirely; the letterbox is composed into the SbS
        // input below instead, so it comes out the far side of the weave as
        // correctly-woven black bars.
        const uint32_t panelWidth = webgpu::g_graphicsConfig.surfaceConfiguration.width;
        const uint32_t panelHeight = webgpu::g_graphicsConfig.surfaceConfiguration.height;
        const bool leiasr_active = webgpu::g_stereoCfg.mode == AURORA_STEREO_LEIASR &&
                                   webgpu::leiasr::is_supported() &&
                                   webgpu::leiasr::ensure_ready(panelWidth, panelHeight,
                                                                webgpu::g_graphicsConfig.surfaceConfiguration.format);
        if (leiasr_active) {
          // Each half of the SbS input is now a full panel-sized view, and the
          // eye image has to sit inside it exactly where it will appear on the
          // panel -- bars included. One SbS draw can't express that: the SbS
          // branch splits on uv.x >= 0.5 across whatever viewport it is given,
          // and the two content rects (one per half) aren't contiguous, so no
          // single viewport covers both without also covering the gap between
          // them. Two mono draws, each scissored to its own half's content
          // rect, place them directly.
          //
          // Mode OFF rather than SBS for those draws: the compose shader's
          // case 0 samples efb_texture_left, and create_copy_bind_group binds
          // the same texture to both slots, so each draw resolves to "blit
          // this one eye". Ghost reduction still applies -- ghost_reduce()
          // wraps the switch's result for every mode -- and it MUST, here on
          // the SbS intermediate, BEFORE the weave: residual ghosting on an SR
          // panel is the weaver's own crosstalk cancellation clipping at 0/1,
          // so the range has to be compressed on the pixels the weaver is
          // about to read. In linear light, because that is where the weaver
          // cancels (leiasr.cpp's SetShaderSRGBConversion).
          const webgpu::StereoUboData sbsUbo{
              .mode = 0u,
              .w = viewport.width,
              .h = viewport.height,
              .ghostContrast = webgpu::g_stereoCfg.ghostContrast,
              .ghostBlackFloor = webgpu::g_stereoCfg.ghostBlackFloor,
              .ghostLinear = 1u,
          };
          g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &sbsUbo, sizeof(sbsUbo));

          wgpu::TextureView sbsView = webgpu::leiasr::input_view();
          if (sbsView) {
            // The two draws below place content by hand at panel coordinates,
            // so they and ensure_ready() must agree on what the halves are.
            const auto sbsExtent = webgpu::leiasr::input_extent();
            AURORA_ASSERT(sbsExtent.width == panelWidth * 2u && sbsExtent.height == panelHeight,
                          "LeiaSR SbS input is {}x{}, expected {}x{}", sbsExtent.width, sbsExtent.height,
                          panelWidth * 2u, panelHeight);
            const std::array sbsAttachments{
                wgpu::RenderPassColorAttachment{
                    .view = sbsView,
                    .loadOp = wgpu::LoadOp::Clear,
                    .storeOp = wgpu::StoreOp::Store,
                },
            };
            const wgpu::RenderPassDescriptor sbsPassDesc{
                .label = "LeiaSR SBS compose pass",
                .colorAttachmentCount = sbsAttachments.size(),
                .colorAttachments = sbsAttachments.data(),
            };
            const auto sbsPass = encoder.BeginRenderPass(&sbsPassDesc);
            sbsPass.SetPipeline(webgpu::g_CopyPipeline);
            // LoadOp::Clear above already black-filled both halves, so anything
            // these two draws don't cover stays as the letterbox bars.
            const auto leftEyeBindGroup = webgpu::create_copy_bind_group(leftResampled);
            const auto rightEyeBindGroup = webgpu::create_copy_bind_group(rightResampled);
            for (uint32_t half = 0; half < 2; ++half) {
              const float halfOrigin = static_cast<float>(half * panelWidth);
              sbsPass.SetBindGroup(0, half == 0 ? leftEyeBindGroup : rightEyeBindGroup, 0, nullptr);
              sbsPass.SetViewport(halfOrigin + viewport.left, viewport.top, viewport.width, viewport.height,
                                  0.f, 1.f);
              sbsPass.Draw(3);
            }
            sbsPass.End();

            // Flush this encoder so the SBS write is visible to the native weaver.
            const wgpu::CommandBufferDescriptor preDesc{.label = "LeiaSR pre-weave buffer"};
            const auto preBuffer = encoder.Finish(&preDesc);
            g_queue.Submit(1, &preBuffer);

            webgpu::leiasr::weave();

            // Restart a fresh encoder for the woven-output -> swapchain copy, UI
            // overlay, and ImGui passes.
            const wgpu::CommandEncoderDescriptor postEncDesc{.label = "LeiaSR post-weave encoder"};
            encoder = g_device.CreateCommandEncoder(&postEncDesc);

            // Reset the StereoUbo to mode 0 (OFF) so the EFB-copy below samples
            // the woven texture cleanly through the case 0 branch (and the UI
            // overlay lands as a plain screen-depth blit). Ghost reduction is
            // left at its no-op defaults here -- it already ran on the SbS
            // input above, and running it a second time on the woven output
            // would double-compress the range.
            const webgpu::StereoUboData monoUbo{
                .mode = 0u, .w = viewport.width, .h = viewport.height};
            g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &monoUbo, sizeof(monoUbo));

            // Replace presentBindGroup with one bound to the woven output.
            presentBindGroup = webgpu::create_copy_bind_group(webgpu::leiasr::output_texture());
            wovenPresent = true;
          } else {
            // Couldn't acquire the SBS input texture this frame; fall back to a
            // plain mono compose so the user still sees something. No stereo
            // means no crosstalk, so ghost reduction stays at its no-ops.
            const webgpu::StereoUboData monoUbo{
                .mode = 0u, .w = viewport.width, .h = viewport.height};
            g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &monoUbo, sizeof(monoUbo));
          }
        } else if (webgpu::g_stereoCfg.mode == AURORA_STEREO_LEIASR) {
          // LeiaSR is selected but the weaver isn't available this frame: either
          // its lazy render-thread init hasn't succeeded yet, or it latched
          // Disabled (no SR display / SR service down). The stereo UBO was set
          // to LEIASR above (mode has no branch in the compose shader), so
          // rewrite it to mono and present a clean 2D (left-eye) image instead
          // of feeding the shader an unhandled mode. Previously the config
          // setter force-fell-back to OFF synchronously; that path did the
          // SR init on the UI thread and deadlocked, so the fallback moved
          // here where it costs one already-computed resample.
          const webgpu::StereoUboData monoUbo{
              .mode = 0u, .w = viewport.width, .h = viewport.height};
          g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &monoUbo, sizeof(monoUbo));
          presentBindGroup = webgpu::create_copy_bind_group(leftResampled);
        }
#endif
#ifdef AURORA_ENABLE_STEAM_FRAME
        if (webgpu::g_stereoCfg.mode == AURORA_STEREO_STEAM_FRAME) {
          // Steam Frame: compose a full SbS image into one of Frame-3D-Lib's images
          // and hand it to SteamVR. Each half gets one eye and the menu UI at screen
          // depth. Submitted early so the library's fence covers this work alone.
          //
          // Each eye is sized by the EFB -- the game's internal resolution -- and
          // NOT by the window's surface. The overlay is a SteamVR image of its own;
          // nothing ties it to the window, and on the Frame the window is only
          // gamescope's game display (1280x720 at the time of writing, whatever the
          // headset's panels are). Sizing the eyes by the surface, as this did,
          // resampled every frame down to that and capped the overlay there however
          // high the internal resolution was set. The EFB already has the display's
          // pixel aspect (window.cpp derives it from the window's aspect), and the
          // library fits the overlay inside Steam's screen at the image's aspect, so
          // each eye is its EFB copied 1:1 with no letterbox to place by hand.
          const auto& leftEyeSource = webgpu::present_source_for(AURORA_EYE_LEFT);
          const auto& rightEyeSource = webgpu::present_source_for(AURORA_EYE_RIGHT);
          const uint32_t eyeWidth = leftEyeSource.size.width;
          const uint32_t eyeHeight = leftEyeSource.size.height;
          wgpu::TextureView frameView;
          if (webgpu::steam_frame::ensure_ready(eyeWidth, eyeHeight,
                                                webgpu::g_graphicsConfig.surfaceConfiguration.format)) {
            frameView = webgpu::steam_frame::begin_frame();
          }
          // Mode 0: case 0 samples efb_texture_left, and create_copy_bind_group binds
          // one eye to both slots, so each draw is "blit this eye". The UBO was set to
          // STEAM_FRAME above, which neither shader has a branch for. Ghost reduction
          // stays as configured.
          const webgpu::StereoUboData monoUbo{
              .mode = 0u,
              .w = frameView ? static_cast<float>(eyeWidth) : viewport.width,
              .h = frameView ? static_cast<float>(eyeHeight) : viewport.height,
              .ghostContrast = webgpu::g_stereoCfg.ghostContrast,
              .ghostBlackFloor = webgpu::g_stereoCfg.ghostBlackFloor,
          };
          g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &monoUbo, sizeof(monoUbo));
          if (frameView) {
            const std::array frameAttachments{
                wgpu::RenderPassColorAttachment{
                    .view = frameView,
                    .loadOp = wgpu::LoadOp::Clear,
                    .storeOp = wgpu::StoreOp::Store,
                },
            };
            const wgpu::RenderPassDescriptor framePassDesc{
                .label = "Steam Frame SbS compose pass",
                .colorAttachmentCount = frameAttachments.size(),
                .colorAttachments = frameAttachments.data(),
            };
            const auto framePass = encoder.BeginRenderPass(&framePassDesc);
            const auto leftEyeBindGroup = webgpu::create_copy_bind_group(leftEyeSource);
            const auto rightEyeBindGroup = webgpu::create_copy_bind_group(rightEyeSource);
            for (uint32_t half = 0; half < 2; ++half) {
              framePass.SetViewport(static_cast<float>(half * eyeWidth), 0.f, static_cast<float>(eyeWidth),
                                    static_cast<float>(eyeHeight), 0.f, 1.f);
              framePass.SetPipeline(webgpu::g_CopyPipeline);
              framePass.SetBindGroup(0, half == 0 ? leftEyeBindGroup : rightEyeBindGroup, 0, nullptr);
              framePass.Draw(3);
              if (rmlOverlayBindGroup && rmlOverlay) {
                framePass.SetPipeline(webgpu::g_UIOverlayPipeline);
                framePass.SetBindGroup(0, rmlOverlayBindGroup, 0, nullptr);
                framePass.Draw(3);
              }
            }
            framePass.End();

            const wgpu::CommandBufferDescriptor frameBufferDesc{.label = "Steam Frame buffer"};
            const auto frameBuffer = encoder.Finish(&frameBufferDesc);
            g_queue.Submit(1, &frameBuffer);
            webgpu::steam_frame::end_frame();

            // Fresh encoder for the window's (blank) pass and ImGui.
            const wgpu::CommandEncoderDescriptor nextEncoderDesc{.label = "Steam Frame post-submit encoder"};
            encoder = g_device.CreateCommandEncoder(&nextEncoderDesc);
            windowBlank = true;
          } else {
            // Not running yet (no SteamVR, still retrying) or every image is still
            // in use: show the left eye in the window meanwhile.
            presentBindGroup = webgpu::create_copy_bind_group(leftResampled);
          }
        }
#endif
#ifdef AURORA_ENABLE_KATANGA
        if (webgpu::g_stereoCfg.mode == AURORA_STEREO_KATANGA) {
          // Katanga: the stereo pair goes to an external viewer as one full SbS
          // texture, and the window keeps a mono picture of the left eye. As with
          // the Steam Frame overlay, each eye is its EFB 1:1 -- the internal
          // resolution, whatever the window is -- with the menu UI at screen depth.
          //
          // Two things belong to the viewers' convention and not to ours: the RIGHT
          // eye goes in the left half, and no ghost reduction is baked in (it
          // corrects one display's crosstalk; the viewer shows this on another).
          const auto& leftEyeSource = webgpu::present_source_for(AURORA_EYE_LEFT);
          const auto& rightEyeSource = webgpu::present_source_for(AURORA_EYE_RIGHT);
          const uint32_t eyeWidth = leftEyeSource.size.width;
          const uint32_t eyeHeight = leftEyeSource.size.height;
          wgpu::TextureView pairView;
          if (webgpu::katanga::ensure_ready(eyeWidth, eyeHeight,
                                            webgpu::g_graphicsConfig.surfaceConfiguration.format)) {
            pairView = webgpu::katanga::begin_frame();
          }
          // Mode 0 for every draw of this mode, published or not: case 0 samples
          // efb_texture_left and create_copy_bind_group binds one eye to both
          // slots, so a draw is "blit this eye"; the UBO was set to KATANGA above,
          // which neither shader has a branch for.
          if (pairView) {
            const webgpu::StereoUboData pairUbo{
                .mode = 0u,
                .w = static_cast<float>(eyeWidth),
                .h = static_cast<float>(eyeHeight),
            };
            g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &pairUbo, sizeof(pairUbo));
            const std::array pairAttachments{
                wgpu::RenderPassColorAttachment{
                    .view = pairView,
                    .loadOp = wgpu::LoadOp::Clear,
                    .storeOp = wgpu::StoreOp::Store,
                },
            };
            const wgpu::RenderPassDescriptor pairPassDesc{
                .label = "Katanga SbS compose pass",
                .colorAttachmentCount = pairAttachments.size(),
                .colorAttachments = pairAttachments.data(),
            };
            const auto pairPass = encoder.BeginRenderPass(&pairPassDesc);
            const auto leftEyeBindGroup = webgpu::create_copy_bind_group(leftEyeSource);
            const auto rightEyeBindGroup = webgpu::create_copy_bind_group(rightEyeSource);
            for (uint32_t half = 0; half < 2; ++half) {
              pairPass.SetViewport(static_cast<float>(half * eyeWidth), 0.f, static_cast<float>(eyeWidth),
                                   static_cast<float>(eyeHeight), 0.f, 1.f);
              pairPass.SetPipeline(webgpu::g_CopyPipeline);
              // Left half <- right eye, right half <- left eye.
              pairPass.SetBindGroup(0, half == 0 ? rightEyeBindGroup : leftEyeBindGroup, 0, nullptr);
              pairPass.Draw(3);
              if (rmlOverlayBindGroup && rmlOverlay) {
                pairPass.SetPipeline(webgpu::g_UIOverlayPipeline);
                pairPass.SetBindGroup(0, rmlOverlayBindGroup, 0, nullptr);
                pairPass.Draw(3);
              }
            }
            pairPass.End();

            // Submitted on its own so the D3D11 pass that publishes it is queued
            // right behind the commands that drew it.
            const wgpu::CommandBufferDescriptor pairBufferDesc{.label = "Katanga buffer"};
            const auto pairBuffer = encoder.Finish(&pairBufferDesc);
            g_queue.Submit(1, &pairBuffer);
            webgpu::katanga::end_frame();

            // Fresh encoder for the window's preview and ImGui.
            const wgpu::CommandEncoderDescriptor nextEncoderDesc{.label = "Katanga post-submit encoder"};
            encoder = g_device.CreateCommandEncoder(&nextEncoderDesc);
          }
          const webgpu::StereoUboData previewUbo{
              .mode = 0u, .w = viewport.width, .h = viewport.height};
          g_queue.WriteBuffer(webgpu::g_StereoUbo, 0, &previewUbo, sizeof(previewUbo));
          presentBindGroup = webgpu::create_copy_bind_group(leftResampled);
        }
#endif
      }
      {
        const std::array attachments{
            wgpu::RenderPassColorAttachment{
                .view = currentView,
                .loadOp = wgpu::LoadOp::Clear,
                .storeOp = wgpu::StoreOp::Store,
            },
        };
        const wgpu::RenderPassDescriptor renderPassDescriptor{
            .label = "EFB copy render pass",
            .colorAttachmentCount = attachments.size(),
            .colorAttachments = attachments.data(),
            .timestampWrites = webgpu::gpu_prof::pass_writes("Present blit"),
        };
        const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
        // With windowBlank the frame went to the Steam Frame overlay, and the clear
        // is all the window needs.
        if (!windowBlank) {
          // Copy EFB -> XFB (swapchain)
          pass.SetPipeline(webgpu::g_CopyPipeline);
          pass.SetBindGroup(0, presentBindGroup, 0, nullptr);
          const uint32_t surfaceWidth = webgpu::g_graphicsConfig.surfaceConfiguration.width;
          const uint32_t surfaceHeight = webgpu::g_graphicsConfig.surfaceConfiguration.height;
          if (wovenPresent) {
            // 1:1, origin 0. Every column of a woven image belongs to a specific
            // physical panel column; an offset or a rescale here reassigns them
            // and the eyes swap. The letterbox is already inside this texture.
            pass.SetViewport(0.f, 0.f, static_cast<float>(surfaceWidth), static_cast<float>(surfaceHeight), 0.f,
                             1.f);
            pass.SetScissorRect(0, 0, surfaceWidth, surfaceHeight);
          } else {
            set_present_viewport(pass, viewport, surfaceWidth, surfaceHeight);
          }

          pass.Draw(3);
          if (rmlOverlayBindGroup && rmlOverlay) {
            if (wovenPresent) {
              // The UI is a flat overlay on the swap chain, not woven content, so
              // it keeps the aspect-correct placement it has in every other mode.
              set_present_viewport(pass, viewport, surfaceWidth, surfaceHeight);
            }
            // Alpha-blend the UI-only RmlUi target over the just-composited
            // image. g_UIOverlayPipeline remaps UVs for SbS / TaB so the menu
            // lands in each eye's half; in mono (and over the LeiaSR woven
            // output, where the UBO mode was reset to 0) it is a plain
            // premultiplied screen-depth blit.
            pass.SetPipeline(webgpu::g_UIOverlayPipeline);
            pass.SetBindGroup(0, rmlOverlayBindGroup, 0, nullptr);
            pass.Draw(3);
          }
        }
        pass.End();
      }
      {
        const std::array attachments{
            wgpu::RenderPassColorAttachment{
                .view = currentView,
                .loadOp = wgpu::LoadOp::Load,
                .storeOp = wgpu::StoreOp::Store,
            },
        };
        const wgpu::RenderPassDescriptor renderPassDescriptor{
            .label = "ImGui render pass",
            .colorAttachmentCount = attachments.size(),
            .colorAttachments = attachments.data(),
            .timestampWrites = webgpu::gpu_prof::pass_writes("ImGui"),
        };
        const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
        pass.SetViewport(0.f, 0.f, static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.width),
                         static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.height), 0.f, 1.f);
        imgui::render(pass, imguiDrawData);
        pass.End();
      }
    } else {
      Log.info("Skipping present; window not presentable");
    }
    webgpu::gpu_prof::frame_end(encoder);
    const wgpu::CommandBufferDescriptor cmdBufDescriptor{.label = "Redraw command buffer"};
    const auto buffer = encoder.Finish(&cmdBufDescriptor);
    {
      ZoneScopedN("Queue Submit");
      g_queue.Submit(1, &buffer);
    }
    webgpu::gpu_prof::after_submit();
    if (canPresent && g_surface) {
      ZoneScopedN("Present");
      wgpu::ConvertibleStatus status = wgpu::Status::Error;
      {
        window::SurfaceLock surfaceLock;
        if (window::is_presentable()) {
          status = g_surface.Present();
        }
      }
      if (status) {
        gfx::after_present();
      } else {
        Log.warn("Surface present failed");
        webgpu::release_surface();
      }
    } else if (g_surface) {
      switch (surfaceStatus) {
      case wgpu::SurfaceGetCurrentTextureStatus::Timeout:
        Log.warn("Surface texture acquisition timed out");
        break;
      case wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal:
      case wgpu::SurfaceGetCurrentTextureStatus::Outdated:
        Log.info("Surface texture is {}, reconfiguring swapchain", magic_enum::enum_name(surfaceStatus));
        window::push_custom_event(window::CustomEvent::RefreshSurface);
        break;
      case wgpu::SurfaceGetCurrentTextureStatus::Lost:
        Log.warn("Surface texture is {}, releasing surface", magic_enum::enum_name(surfaceStatus));
        webgpu::release_surface();
        break;
      case wgpu::SurfaceGetCurrentTextureStatus::Error:
        Log.warn("Surface texture is {}, dropping surface", magic_enum::enum_name(surfaceStatus));
        g_surface = {};
        break;
      default:
        if (!window::is_presentable()) {
          webgpu::release_surface();
        } else {
          Log.error("Failed to get surface texture: {}", magic_enum::enum_name(surfaceStatus));
        }
        break;
      }
    }
    for (auto& callback : afterSubmitCallbacks) {
      if (callback) {
        callback();
      }
    }
    gfx::after_submit();

    TracyPlotConfig("aurora: lastVertSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastUniformSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastIndexSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastStorageSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastTextureUploadSize", tracy::PlotFormatType::Memory, false, true, 0);

    const auto& stats = gfx::detail::resources().stats;
    TracyPlot("aurora: queuedPipelines", static_cast<int64_t>(stats.queuedPipelines));
    TracyPlot("aurora: createdPipelines", static_cast<int64_t>(stats.createdPipelines));
    TracyPlot("aurora: drawCallCount", static_cast<int64_t>(stats.drawCallCount));
    TracyPlot("aurora: mergedDrawCallCount", static_cast<int64_t>(stats.mergedDrawCallCount));
    TracyPlot("aurora: lastVertSize", static_cast<int64_t>(stats.lastVertSize));
    TracyPlot("aurora: lastUniformSize", static_cast<int64_t>(stats.lastUniformSize));
    TracyPlot("aurora: lastIndexSize", static_cast<int64_t>(stats.lastIndexSize));
    TracyPlot("aurora: lastStorageSize", static_cast<int64_t>(stats.lastStorageSize));
    TracyPlot("aurora: lastTextureUploadSize", static_cast<int64_t>(stats.lastTextureUploadSize));
  });

#endif
}
} // namespace
} // namespace aurora

// C API bindings
AuroraInfo aurora_initialize(int argc, char* argv[], const AuroraConfig* config) {
  return aurora::initialize(argc, argv, *config);
}
void aurora_shutdown() { aurora::shutdown(); }
const AuroraEvent* aurora_update() { return aurora::update(); }
bool aurora_begin_frame() { return aurora::begin_frame(); }
void aurora_end_frame() { aurora::end_frame(); }
AuroraBackend aurora_get_backend() { return aurora::g_config.desiredBackend; }
const AuroraBackend* aurora_get_available_backends(size_t* count) {
  if (count != nullptr) {
    *count = aurora::PreferredBackendOrder.size();
  }
  return aurora::PreferredBackendOrder.data();
}
void aurora_set_log_level(AuroraLogLevel level) { aurora::g_config.logLevel = level; }
void aurora_set_pause_on_focus_lost(bool value) { aurora::g_config.pauseOnFocusLost = value; }
void aurora_set_background_input(bool value) {
  aurora::g_config.allowJoystickBackgroundEvents = value;
  aurora::window::set_background_input(value);
}
void aurora_set_resampler(AuroraSampler sampler) {
#ifdef AURORA_ENABLE_GX
  aurora::webgpu::set_resampler(sampler);
#else
  (void)sampler;
#endif
}
void aurora_set_timescale(float scale) { aurora::time::set_scale(scale); }
float aurora_get_timescale() { return aurora::time::scale(); }

void aurora_set_stereo_config(const AuroraStereoConfig* cfg) {
#ifdef AURORA_ENABLE_GX
  if (cfg == nullptr) {
    return;
  }
  const auto previousMode = aurora::webgpu::g_stereoCfg.mode;
  aurora::webgpu::g_stereoCfg = *cfg;
  // Runs on the UI/main thread. aurora_stereo_mode_supported(LEIASR) is now a
  // cheap DLL-presence probe -- it must NOT trigger the real SR weaver init
  // here (that deadlocks; see leiasr::try_init). If the LeiaSR Platform DLLs
  // aren't installed we fall back to OFF now; if they are, we keep LEIASR and
  // the render worker lazily inits the weaver on the present path, falling back
  // to a mono compose for as long as the weaver isn't actually ready (e.g. no
  // SR display connected).
  if (!aurora_stereo_mode_supported(aurora::webgpu::g_stereoCfg.mode)) {
    aurora::webgpu::g_stereoCfg.mode = AURORA_STEREO_OFF;
  }
  // The EFB is sized for ONE eye, and on a full-SbS display that size depends
  // on the mode (webgpu::is_full_sbs_layout). Changing the mode therefore
  // changes the correct render size, and nothing else would notice: the window
  // has not moved and the render mode has not changed. Compared after the
  // fallback above so we react to the mode that actually took effect. Deferred
  // through an SDL event, like every other framebuffer-size change.
  if (aurora::webgpu::g_stereoCfg.mode != previousMode) {
    aurora::window::request_frame_buffer_resize();
  }
#endif
}

bool aurora_stereo_frame_active(void) {
#ifdef AURORA_ENABLE_GX
  return aurora::webgpu::g_stereoFrame;
#else
  return false;
#endif
}

bool aurora_stereo_mode_supported(AuroraStereoMode mode) {
  switch (mode) {
  case AURORA_STEREO_OFF:
  case AURORA_STEREO_SBS:
  case AURORA_STEREO_TAB:
  case AURORA_STEREO_ROW_INTERLACED:
  case AURORA_STEREO_COL_INTERLACED:
  case AURORA_STEREO_CHECKERBOARD:
  case AURORA_STEREO_ANAGLYPH:
    return true;
  case AURORA_STEREO_LEIASR:
#if defined(AURORA_ENABLE_LEIASR) && defined(AURORA_ENABLE_GX)
    // Cheap DLL-presence probe ONLY. This function is called from the UI/main
    // thread (settings dropdown gating + aurora_set_stereo_config below), where
    // the heavyweight is_supported()/try_init() path must never run -- it
    // deadlocks the SR runtime's window-proc re-entrancy and races the render
    // worker's own lazy init. The real weaver/display init happens on the
    // render thread via the present path (see leiasr::try_init's contract).
    return aurora::webgpu::leiasr::is_runtime_installed();
#else
    return false;
#endif
  case AURORA_STEREO_KATANGA:
#if defined(AURORA_ENABLE_KATANGA) && defined(AURORA_ENABLE_GX)
    // The device's backend only; the bridge and the shared texture are set up
    // lazily on the render thread, which presents mono until they are.
    return aurora::webgpu::katanga::is_available();
#else
    return false;
#endif
  case AURORA_STEREO_STEAM_FRAME:
#if defined(AURORA_ENABLE_STEAM_FRAME) && defined(AURORA_ENABLE_GX)
    // Same contract as LeiaSR: a cheap library probe here; the context, overlay and
    // the device's dma-buf support are set up lazily on the render thread, which
    // presents mono until they are.
    return aurora::webgpu::steam_frame::is_runtime_available();
#else
    return false;
#endif
  default:
    return false;
  }
}

bool aurora_leiasr_crosstalk_available(void) {
#if defined(AURORA_ENABLE_LEIASR) && defined(AURORA_ENABLE_GX)
  return aurora::webgpu::leiasr::crosstalk_available();
#else
  return false;
#endif
}
