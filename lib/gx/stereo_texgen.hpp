#pragma once

#include <aurora/math.hpp>

#include <cstdint>

namespace aurora::gx {

// Single-pass stereo: recognising screen-space projective texgens.
//
// In a replay frame both eyes draw from the centre camera and the vertex shader
// shifts each projected position by clip.x += eye * (a * clip.w + b). A texgen
// whose (s, t, q) is an affine function of the vertex's own clip position --
// heat haze, refraction, anything sampling a capture of the screen -- is still
// computed from the centre camera, so it samples the capture at the centre
// position while the fragment lands at the eye's. When
//     s = ksx * cx + ksy * cy + csw * cw
//     t = ktx * cx + kty * cy + ctw * cw
//     q = lambda * cw
// holds as an identity in the model-space position, shifting cx by D needs
// s += ksx * D and t += ktx * D, which the shader applies from (ksx, ktx).
//
// All rows are 4-vectors acting on the model-space position (x, y, z, 1):
//   cx = proj.m0 . [M; e3], cy = proj.m1 . [M; e3], cw = proj.m3 . [M; e3]
// with M = posMtx (rows m0..m2), exactly as the shader evaluates
// `vec4f(vec4f(pos, 1) * postex_mtx[pnmtx], 1) * proj`. proj must be the
// projection as decoded (GXState::proj), before fill_uniform's depth remap of
// row m2, which this does not read.
enum class ScreenTexGenReject : uint8_t {
  None,
  NotPerspective, // proj row m3 is not a perspective w row
  Degenerate,     // cx / cy / cw are linearly dependent (or non-finite input)
  ResidualS,      // s row is not a combination of cx, cy, cw
  ResidualT,      // t row is not a combination of cx, cy, cw
  ResidualQ,      // q row is not a multiple of cw
  ZeroQ,          // q = lambda * cw with lambda ~ 0
  Singular2x2,    // [[ksx, ksy], [ktx, kty]] is (nearly) singular
};

struct ScreenTexGenFit {
  ScreenTexGenReject reject = ScreenTexGenReject::Degenerate;
  double ksx = 0.0, ksy = 0.0, csw = 0.0;
  double ktx = 0.0, kty = 0.0, ctw = 0.0;
  double lambda = 0.0;
  // Largest residual as a fraction of its tolerance (<= 1 for an accepted fit);
  // diagnostics only.
  double residualRatio = 0.0;

  [[nodiscard]] bool screen_space() const noexcept { return reject == ScreenTexGenReject::None; }
};

// Relative tolerance on each row's residual (linear part and translation judged
// separately, so a large translation cannot hide a mismatched linear part).
constexpr double ScreenTexGenTolerance = 1e-3;

// texMtx: the matrix tcg.mtx selects (a PNMTX or TEXMTX slot), or nullptr for
// GX_IDENTITY. postMtx: the dual-transform matrix tcg.postMtx selects, or
// nullptr for GX_PTIDENTITY. The texgen is (s, t, q) = postMtx * [texMtx * p; 1]
// for a GX_TG_POS / GX_TG_MTX3x4 texgen without normalisation.
ScreenTexGenFit fit_screen_space_texgen(const Mat4x4<float>& proj, const Mat3x4<float>& posMtx,
                                        const Mat3x4<float>* texMtx, const Mat3x4<float>* postMtx) noexcept;

const char* screen_texgen_reject_name(ScreenTexGenReject reject) noexcept;

} // namespace aurora::gx
