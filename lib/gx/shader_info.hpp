#pragma once

#include "gx.hpp"

namespace aurora::gx {
ShaderInfo build_shader_info(const ShaderConfig& config) noexcept;
// config is the ShaderConfig info was built from (its texgen configuration
// feeds the single-pass stereo texgen detection).
gfx::Range build_uniform(const ShaderInfo& info, const ShaderConfig& config) noexcept;
u8 color_channel(GXChannelID id) noexcept;
}; // namespace aurora::gx
