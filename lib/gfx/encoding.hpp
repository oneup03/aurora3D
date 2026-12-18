#pragma once

#include "frame_packet.hpp"

namespace aurora::gfx {

bool bind_pipeline(PipelineRef ref, const wgpu::RenderPassEncoder& pass);
void bind_pipeline(const wgpu::RenderPipeline& pipeline, const wgpu::RenderPassEncoder& pass);
// Single-pass stereo eye of the render pass being encoded, for draw encoders:
// -1 / +1 for the left / right encode of a replayed pass, 0 for any other pass.
// Render worker only.
int32_t current_encode_eye_sign() noexcept;

namespace detail {
void encode_op(wgpu::CommandEncoder& encoder, FramePacket& frame, const FrameOp& op);
}

} // namespace aurora::gfx
