// Single-pass stereo: screen-space projective texgen detection
// (fit_screen_space_texgen), on synthetic camera / model / texgen matrices in
// the conventions the decoder and shader use: Mat3x4 / Mat4x4 member m_j is the
// row producing output component j, applied to (x, y, z, 1).

#include <gtest/gtest.h>

#include "gx/stereo_texgen.hpp"

#include <cmath>

using aurora::Mat3x4;
using aurora::Mat4x4;
using aurora::Vec4;
using aurora::gx::fit_screen_space_texgen;
using aurora::gx::ScreenTexGenReject;

namespace {
constexpr double kPi = 3.14159265358979323846;

struct V3 {
  double x, y, z;
};
V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 normalize(V3 v) {
  const double l = std::sqrt(dot3(v, v));
  return {v.x / l, v.y / l, v.z / l};
}
Vec4<float> row(double a, double b, double c, double d) {
  return {static_cast<float>(a), static_cast<float>(b), static_cast<float>(c), static_cast<float>(d)};
}

// C_MTXLookAt: camera looks down -z.
Mat3x4<float> look_at(V3 eye, V3 target, V3 up) {
  const V3 look = normalize(sub(eye, target));
  const V3 right = normalize(cross(up, look));
  const V3 upv = cross(look, right);
  return {row(right.x, right.y, right.z, -dot3(right, eye)), row(upv.x, upv.y, upv.z, -dot3(upv, eye)),
          row(look.x, look.y, look.z, -dot3(look, eye))};
}

// a * b for affine 3x4 matrices (b applied first).
Mat3x4<float> mul(const Mat3x4<float>& a, const Mat3x4<float>& b) {
  const Vec4<float>* ar = &a.m0;
  const Vec4<float>* br = &b.m0;
  Mat3x4<float> out;
  Vec4<float>* orow = &out.m0;
  for (int j = 0; j < 3; ++j) {
    for (int c = 0; c < 4; ++c) {
      double v = 0.0;
      for (int k = 0; k < 3; ++k) {
        v += static_cast<double>(ar[j][k]) * br[k][c];
      }
      if (c == 3) {
        v += ar[j][3];
      }
      orow[j][c] = static_cast<float>(v);
    }
  }
  return out;
}

Mat3x4<float> model_mtx(double yaw, double scale, V3 pos) {
  const double c = std::cos(yaw) * scale;
  const double s = std::sin(yaw) * scale;
  return {row(c, 0, s, pos.x), row(0, scale, 0, pos.y), row(-s, 0, c, pos.z)};
}

// As GX decodes a GX_PERSPECTIVE projection (xf_load_projection).
Mat4x4<float> perspective(double fovyDeg, double aspect, double shear = 0.0) {
  const double cot = 1.0 / std::tan(fovyDeg * kPi / 360.0);
  const double n = 10.0;
  const double f = 100000.0;
  return {row(cot / aspect, 0, shear, 0), row(0, cot, 0, 0), row(0, 0, -n / (f - n), -(f * n) / (f - n)),
          row(0, 0, -1, 0)};
}

// C_MTXLightPerspective
Mat3x4<float> light_perspective(double fovyDeg, double aspect, double scaleS, double scaleT, double transS,
                                double transT) {
  const double cot = 1.0 / std::tan(fovyDeg * kPi / 360.0);
  return {row(cot / aspect * scaleS, 0, -transS, 0), row(0, cot * scaleT, -transT, 0), row(0, 0, -1, 0)};
}

constexpr double kFovy = 60.0;
constexpr double kAspect = 16.0 / 9.0;

struct Scene {
  Mat3x4<float> view = look_at({1200, 350, -800}, {1500, 300, 400}, {0, 1, 0});
  Mat3x4<float> model = model_mtx(0.7, 1.5, {1450, 280, 300});
  Mat3x4<float> pos = mul(view, model);
  Mat4x4<float> proj = perspective(kFovy, kAspect);
};
} // namespace

TEST(GXStereoTexGen, LightPerspectiveInTexMtxIsScreenSpace) {
  Scene sc;
  // GX_TG_POS through a TEXMTX slot holding LightPerspective * view * model.
  const auto lp = light_perspective(kFovy, kAspect, 0.5, -0.5, 0.5, 0.5);
  const auto tex = mul(lp, sc.pos);
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &tex, nullptr);
  ASSERT_EQ(fit.reject, ScreenTexGenReject::None);
  EXPECT_LT(fit.residualRatio, 0.1);
  EXPECT_NEAR(fit.ksx, 0.5, 1e-4);
  EXPECT_NEAR(fit.ksy, 0.0, 1e-4);
  EXPECT_NEAR(fit.ktx, 0.0, 1e-4);
  EXPECT_NEAR(fit.kty, -0.5, 1e-4);
  EXPECT_NEAR(fit.csw, 0.5, 1e-4);
  EXPECT_NEAR(fit.ctw, 0.5, 1e-4);
  EXPECT_NEAR(fit.lambda, 1.0, 1e-4);
}

TEST(GXStereoTexGen, PnMtxSlotWithProjectionPostMtxIsScreenSpace) {
  Scene sc;
  // J3D style: texgen matrix = the position matrix (PNMTX slot), dual-transform
  // post matrix = the projection.
  const auto lp = light_perspective(kFovy, kAspect, 0.5, -0.5, 0.5, 0.5);
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &sc.pos, &lp);
  ASSERT_EQ(fit.reject, ScreenTexGenReject::None);
  EXPECT_LT(fit.residualRatio, 0.1);
  EXPECT_NEAR(fit.ksx, 0.5, 1e-4);
  EXPECT_NEAR(fit.ktx, 0.0, 1e-4);
  EXPECT_NEAR(fit.kty, -0.5, 1e-4);
  EXPECT_NEAR(fit.lambda, 1.0, 1e-4);
}

TEST(GXStereoTexGen, RotatedScaledProjectionGivesFull2x2) {
  Scene sc;
  const double scaleS = 0.5;
  const double scaleT = -0.5;
  const auto lp = light_perspective(kFovy, kAspect, scaleS, scaleT, 0.5, 0.5);
  // A refraction particle's animated projection: rotate by th and scale by sg
  // about uv (0.5, 0.5), in projective (s, t, q) coordinates.
  const double th = 0.6;
  const double sg = 1.7;
  const double c = std::cos(th) * sg;
  const double s = std::sin(th) * sg;
  const Mat3x4<float> rot{row(c, -s, 0.5 * (1.0 - c + s), 0), row(s, c, 0.5 * (1.0 - s - c), 0), row(0, 0, 1, 0)};
  const auto post = mul(rot, lp);
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &sc.pos, &post);
  ASSERT_EQ(fit.reject, ScreenTexGenReject::None);
  EXPECT_LT(fit.residualRatio, 0.1);
  EXPECT_NEAR(fit.ksx, c * scaleS, 1e-4);
  EXPECT_NEAR(fit.ksy, -s * scaleT, 1e-4);
  EXPECT_NEAR(fit.ktx, s * scaleS, 1e-4);
  EXPECT_NEAR(fit.kty, c * scaleT, 1e-4);
  EXPECT_NEAR(fit.lambda, 1.0, 1e-4);
}

TEST(GXStereoTexGen, OffAxisProjectionKeepsK) {
  Scene sc;
  // The draw projection is off-axis (non-zero [0][2]) while the texgen was built
  // from the symmetric LightPerspective: the difference is a cw term only.
  sc.proj = perspective(kFovy, kAspect, 0.05);
  const auto lp = light_perspective(kFovy, kAspect, 0.5, -0.5, 0.5, 0.5);
  const auto tex = mul(lp, sc.pos);
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &tex, nullptr);
  ASSERT_EQ(fit.reject, ScreenTexGenReject::None);
  EXPECT_LT(fit.residualRatio, 0.1);
  EXPECT_NEAR(fit.ksx, 0.5, 1e-4);
  EXPECT_NEAR(fit.ktx, 0.0, 1e-4);
  EXPECT_NEAR(fit.csw, 0.5 + 0.5 * 0.05, 1e-4);
}

TEST(GXStereoTexGen, UnrelatedProjectorIsRejected) {
  Scene sc;
  // A projector (shadow / light texture) elsewhere in the scene.
  const auto lightView = look_at({1600, 2000, 200}, {1450, 280, 300}, {0, 0, 1});
  const auto lp = light_perspective(40.0, 1.0, 0.5, -0.5, 0.5, 0.5);
  const auto tex = mul(lp, mul(lightView, sc.model));
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &tex, nullptr);
  EXPECT_NE(fit.reject, ScreenTexGenReject::None);
  EXPECT_GT(fit.residualRatio, 2.0) << aurora::gx::screen_texgen_reject_name(fit.reject);
}

TEST(GXStereoTexGen, LargeTranslationCannotHideRotationMismatch) {
  // The model is 5000 units away, so every row's translation dwarfs its linear
  // part; the projector shares the camera position but is yawed by 0.5 degrees.
  const V3 eye{0, 100, 0};
  Scene sc;
  sc.view = look_at(eye, {0, 100, -1000}, {0, 1, 0});
  sc.model = model_mtx(0.3, 1.0, {300, 80, -5000});
  sc.pos = mul(sc.view, sc.model);
  const double yaw = 0.5 * kPi / 180.0;
  const auto yawedView = look_at(eye, {-1000 * std::sin(yaw), 100, -1000 * std::cos(yaw)}, {0, 1, 0});
  const auto lp = light_perspective(kFovy, kAspect, 0.5, -0.5, 0.5, 0.5);
  const auto tex = mul(lp, mul(yawedView, sc.model));
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &tex, nullptr);
  EXPECT_NE(fit.reject, ScreenTexGenReject::None);
  EXPECT_GT(fit.residualRatio, 2.0) << aurora::gx::screen_texgen_reject_name(fit.reject);

  // ...while the unyawed projector at the same distance is accepted.
  const auto texOk = mul(lp, sc.pos);
  const auto fitOk = fit_screen_space_texgen(sc.proj, sc.pos, &texOk, nullptr);
  ASSERT_EQ(fitOk.reject, ScreenTexGenReject::None);
  EXPECT_LT(fitOk.residualRatio, 0.1);
  EXPECT_NEAR(fitOk.ksx, 0.5, 1e-4);
}

TEST(GXStereoTexGen, ModelSpacePositionIsRejected) {
  Scene sc;
  // GX_IDENTITY texgen: (s, t, q) = model-space position.
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, nullptr, nullptr);
  EXPECT_NE(fit.reject, ScreenTexGenReject::None);
  EXPECT_GT(fit.residualRatio, 2.0) << aurora::gx::screen_texgen_reject_name(fit.reject);
}

TEST(GXStereoTexGen, DegenerateScreenMappingIsRejected) {
  Scene sc;
  // s follows screen x but t is constant: a 1D screen-space gradient, not a
  // screen capture lookup.
  const auto lp = light_perspective(kFovy, kAspect, 0.5, 0.0, 0.5, 0.5);
  const auto tex = mul(lp, sc.pos);
  const auto fit = fit_screen_space_texgen(sc.proj, sc.pos, &tex, nullptr);
  EXPECT_EQ(fit.reject, ScreenTexGenReject::Singular2x2);
}

TEST(GXStereoTexGen, OrthographicProjectionIsRejected) {
  Scene sc;
  const Mat4x4<float> ortho{row(2.0 / 640.0, 0, 0, -1), row(0, -2.0 / 480.0, 0, 1), row(0, 0, -0.001, 0),
                            row(0, 0, 0, 1)};
  const auto lp = light_perspective(kFovy, kAspect, 0.5, -0.5, 0.5, 0.5);
  const auto tex = mul(lp, sc.pos);
  const auto fit = fit_screen_space_texgen(ortho, sc.pos, &tex, nullptr);
  EXPECT_EQ(fit.reject, ScreenTexGenReject::NotPerspective);
}
