#include "stereo_texgen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace aurora::gx {
namespace {
using Row = std::array<double, 4>;

// A translation residual is also accepted when it is no larger than the linear
// tolerance accumulated over this many model units. It only matters when the
// row's translation is ~0 (model origin near the camera), where the game's
// float32 view * model products leave cancellation noise far above
// tolerance * |translation|; a genuinely different projection is off by a
// sizeable fraction of the scene's coordinates, far beyond this.
constexpr double TranslationFloorLength = 100.0;

Row to_row(const Vec4<float>& v) noexcept {
  return {static_cast<double>(v[0]), static_cast<double>(v[1]), static_cast<double>(v[2]),
          static_cast<double>(v[3])};
}

// sum_k c[k] * rows[k]: the row of a matrix whose row is c, applied after rows.
Row combine(const Vec4<float>& c, const std::array<Row, 4>& rows) noexcept {
  Row out{};
  for (size_t k = 0; k < 4; ++k) {
    const double ck = static_cast<double>(c[k]);
    for (size_t j = 0; j < 4; ++j) {
      out[j] += ck * rows[k][j];
    }
  }
  return out;
}

double dot(const Row& a, const Row& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }
double lin_norm(const Row& r) noexcept { return std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]); }
bool finite(const Row& r) noexcept {
  return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) && std::isfinite(r[3]);
}

template <size_t N>
struct RowFit {
  bool solved = false;
  bool fits = false;
  std::array<double, N> k{};
  double ratio = 0.0;
};

// Least-squares fit r ~= sum_i k[i] * basis[i] over the four components, then
// the residual's linear part (x, y, z) and translation (w) are each judged
// against their own magnitude.
template <size_t N>
RowFit<N> fit_row(const Row& r, const std::array<const Row*, N>& basis) noexcept {
  RowFit<N> out;
  double linScale = 0.0;
  double trScale = 0.0;
  for (const Row* b : basis) {
    linScale = std::max(linScale, lin_norm(*b));
    trScale = std::max(trScale, std::abs((*b)[3]));
  }
  if (!(linScale > 0.0)) {
    return out;
  }
  // The linear part and the translation are in different units (clip per model
  // unit vs clip). Weight the translation equation down when it dominates so
  // the normal equations stay as well conditioned as the linear part; the
  // weighting does not change an exact solution, and the residual is judged
  // unweighted below.
  const double omega = trScale > linScale ? linScale / trScale : 1.0;
  std::array<Row, N> wb{};
  for (size_t i = 0; i < N; ++i) {
    wb[i] = *basis[i];
    wb[i][3] *= omega;
  }
  Row wr = r;
  wr[3] *= omega;

  // Normal equations, Gaussian elimination with partial pivoting.
  std::array<std::array<double, N + 1>, N> g{};
  double maxDiag = 0.0;
  for (size_t i = 0; i < N; ++i) {
    for (size_t j = 0; j < N; ++j) {
      g[i][j] = dot(wb[i], wb[j]);
    }
    g[i][N] = dot(wb[i], wr);
    maxDiag = std::max(maxDiag, g[i][i]);
  }
  for (size_t col = 0; col < N; ++col) {
    size_t pivot = col;
    for (size_t row = col + 1; row < N; ++row) {
      if (std::abs(g[row][col]) > std::abs(g[pivot][col])) {
        pivot = row;
      }
    }
    if (!(std::abs(g[pivot][col]) > 1e-12 * maxDiag)) {
      return out;
    }
    std::swap(g[col], g[pivot]);
    for (size_t row = col + 1; row < N; ++row) {
      const double f = g[row][col] / g[col][col];
      for (size_t c = col; c <= N; ++c) {
        g[row][c] -= f * g[col][c];
      }
    }
  }
  for (size_t i = N; i-- > 0;) {
    double sum = g[i][N];
    for (size_t j = i + 1; j < N; ++j) {
      sum -= g[i][j] * out.k[j];
    }
    out.k[i] = sum / g[i][i];
  }
  out.solved = true;

  Row res = r;
  double sumLin = 0.0;
  double sumTr = 0.0;
  for (size_t i = 0; i < N; ++i) {
    for (size_t j = 0; j < 4; ++j) {
      res[j] -= out.k[i] * (*basis[i])[j];
    }
    sumLin += std::abs(out.k[i]) * lin_norm(*basis[i]);
    sumTr += std::abs(out.k[i]) * std::abs((*basis[i])[3]);
  }
  // The row's own magnitude, or that of the terms it was fitted from when those
  // cancel (a row that is legitimately ~0 in one part).
  const double magLin = std::max(lin_norm(r), sumLin);
  const double magTr = std::max(std::abs(r[3]), sumTr);
  const double tolLin = ScreenTexGenTolerance * magLin + 1e-9 * linScale;
  const double tolTr = ScreenTexGenTolerance * (magTr + TranslationFloorLength * magLin) + 1e-9 * linScale;
  const double resLin = lin_norm(res);
  const double resTr = std::abs(res[3]);
  out.ratio = std::max(resLin / tolLin, resTr / tolTr);
  out.fits = resLin <= tolLin && resTr <= tolTr;
  return out;
}
} // namespace

ScreenTexGenFit fit_screen_space_texgen(const Mat4x4<float>& proj, const Mat3x4<float>& posMtx,
                                        const Mat3x4<float>* texMtx, const Mat3x4<float>* postMtx) noexcept {
  ScreenTexGenFit fit;

  // Perspective: clip w is a linear function of the view-space position with no
  // constant term (GX_PERSPECTIVE decodes it as (0, 0, -1, 0)).
  const Row projW = to_row(proj.m3);
  if (!finite(projW) || !(lin_norm(projW) > 0.0) || !(std::abs(projW[3]) <= 1e-6 * lin_norm(projW))) {
    fit.reject = ScreenTexGenReject::NotPerspective;
    return fit;
  }

  constexpr Row e0{1.0, 0.0, 0.0, 0.0};
  constexpr Row e1{0.0, 1.0, 0.0, 0.0};
  constexpr Row e2{0.0, 0.0, 1.0, 0.0};
  constexpr Row e3{0.0, 0.0, 0.0, 1.0};

  // Clip rows on the model-space position: proj * [posMtx; e3].
  const std::array<Row, 4> mv{to_row(posMtx.m0), to_row(posMtx.m1), to_row(posMtx.m2), e3};
  const Row cx = combine(proj.m0, mv);
  const Row cy = combine(proj.m1, mv);
  const Row cw = combine(proj.m3, mv);

  // Texgen rows on the model-space position: postMtx * [texMtx; e3].
  const std::array<Row, 4> tex = texMtx != nullptr
                                     ? std::array<Row, 4>{to_row(texMtx->m0), to_row(texMtx->m1),
                                                          to_row(texMtx->m2), e3}
                                     : std::array<Row, 4>{e0, e1, e2, e3};
  std::array<Row, 3> stq{tex[0], tex[1], tex[2]};
  if (postMtx != nullptr) {
    stq = {combine(postMtx->m0, tex), combine(postMtx->m1, tex), combine(postMtx->m2, tex)};
  }

  if (!finite(cx) || !finite(cy) || !finite(cw) || !finite(stq[0]) || !finite(stq[1]) || !finite(stq[2])) {
    fit.reject = ScreenTexGenReject::Degenerate;
    return fit;
  }

  const std::array<const Row*, 3> clipBasis{&cx, &cy, &cw};
  const auto s = fit_row<3>(stq[0], clipBasis);
  const auto t = fit_row<3>(stq[1], clipBasis);
  const auto q = fit_row<1>(stq[2], std::array<const Row*, 1>{&cw});
  if (!s.solved || !t.solved || !q.solved) {
    fit.reject = ScreenTexGenReject::Degenerate;
    return fit;
  }
  fit.ksx = s.k[0];
  fit.ksy = s.k[1];
  fit.csw = s.k[2];
  fit.ktx = t.k[0];
  fit.kty = t.k[1];
  fit.ctw = t.k[2];
  fit.lambda = q.k[0];
  fit.residualRatio = std::max({s.ratio, t.ratio, q.ratio});

  if (!s.fits) {
    fit.reject = ScreenTexGenReject::ResidualS;
  } else if (!t.fits) {
    fit.reject = ScreenTexGenReject::ResidualT;
  } else if (!q.fits) {
    fit.reject = ScreenTexGenReject::ResidualQ;
  } else {
    const double normS = std::hypot(fit.ksx, fit.ksy);
    const double normT = std::hypot(fit.ktx, fit.kty);
    const double det = fit.ksx * fit.kty - fit.ksy * fit.ktx;
    // Strict, so lambda == 0 is rejected even when K is 0 too.
    if (!(std::abs(fit.lambda) > 1e-6 * std::max(normS, normT))) {
      fit.reject = ScreenTexGenReject::ZeroQ;
    } else if (!(std::abs(det) > 1e-3 * normS * normT)) {
      fit.reject = ScreenTexGenReject::Singular2x2;
    } else {
      fit.reject = ScreenTexGenReject::None;
    }
  }
  return fit;
}

const char* screen_texgen_reject_name(ScreenTexGenReject reject) noexcept {
  switch (reject) {
  case ScreenTexGenReject::None:
    return "none";
  case ScreenTexGenReject::NotPerspective:
    return "not perspective";
  case ScreenTexGenReject::Degenerate:
    return "degenerate";
  case ScreenTexGenReject::ResidualS:
    return "s residual";
  case ScreenTexGenReject::ResidualT:
    return "t residual";
  case ScreenTexGenReject::ResidualQ:
    return "q residual";
  case ScreenTexGenReject::ZeroQ:
    return "q ~ 0";
  case ScreenTexGenReject::Singular2x2:
    return "singular 2x2";
  }
  return "?";
}

} // namespace aurora::gx
