#pragma once

#include <cstdint>

#include "gpu.hpp"

// Katanga stereo output (Windows, Dawn's D3D12 backend).
//
// The stereo pair leaves the process as one full side-by-side texture that an
// external viewer -- Katanga.exe, VRScreenCap, WibbleWobble -- opens and shows on
// its own display or headset, while the game's window keeps a normal mono
// picture. The contract is the viewers', not ours:
//
//   - an 8-byte page-file mapping `Local\KatangaMappedFile` holding the handle of
//     a D3D11 shared texture (legacy KMT handle, low 32 bits), zero while there is
//     none;
//   - the mutex `KatangaSetupMutex`, held while that texture is (re)created;
//   - the texture itself: (2 * eyeWidth) x eyeHeight, B8G8R8A8_UNORM, the RIGHT
//     eye in the left half and the LEFT eye in the right half, opaque, upright;
//   - optionally the auto-reset event `Local\KatangaFrameReady`, set once per
//     published frame, for viewers that would rather wait than poll.
//
// We create the named objects (viewers only open them), so launch order does not
// matter and a viewer can come and go while we keep publishing.
//
// The shared texture has to be a D3D11 one, so the bridge is D3D11On12 on Dawn's
// own D3D12 device and queue. The flow per frame, on the render worker:
//
//   1. ensure_ready() makes the D3D12 staging image for this eye size, imports it
//      into Dawn and wraps it for D3D11, and (re)publishes the shared texture.
//   2. begin_frame() begins Dawn access. Render the RIGHT eye into the left half
//      of the returned view and the LEFT eye into the right half.
//   3. Submit those commands, then end_frame() ends access and draws the staging
//      image into the shared texture through D3D11On12, on the same queue, so the
//      order of submission is the order of execution; no fence is needed.

namespace aurora::webgpu::katanga {

// Cheap, thread-safe, side-effect free: the device is on the D3D12 backend. For
// the settings UI and aurora_stereo_mode_supported.
bool is_available();

// Render thread. Recreates the images when the size or format changes; false while
// the output can't run, retrying every few seconds.
bool ensure_ready(uint32_t eyeWidth, uint32_t eyeHeight, wgpu::TextureFormat format);

// Render thread, after ensure_ready(). A (2 * eyeWidth) x eyeHeight render target,
// or null when Dawn access could not begin (skip publishing this frame).
wgpu::TextureView begin_frame();

// Render thread, after the Dawn submit that wrote begin_frame()'s view.
void end_frame();

// Withdraws the shared texture (the mapping reads zero again) and drops the
// bridge. Called when the stereo mode changes away and on GPU shutdown; cheap
// when nothing is up.
void shutdown();

} // namespace aurora::webgpu::katanga
