#pragma once
// Composite mode (2.0 feasibility, 2026-11-06): the pure maths of a staged car "driving" through the exposure.
// No game calls, unit-tested on the host. World is Z-up; a car's rows are forward, left, up (Car+0x90).
#include <cmath>
#include <utility>

#include "u2sdk/u2math.h"

namespace photomode::composite {

using u2::Vec3;

// Where a car is t seconds after the shutter opened, driving at v (m/s) and turning at w (rad/s, + = to the left),
// on a level plane: a circular arc (a straight line when w is 0). Heading in radians from +x towards +y.
inline void Arc(const Vec3& p0, float heading, float v, float w, float t, Vec3* p, float* yaw) {
  const Vec3 f0{std::cos(heading), std::sin(heading), 0}, l0{-std::sin(heading), std::cos(heading), 0};
  *yaw = heading + w * t;
  if (std::fabs(w) < 1e-5f) {
    *p = p0 + f0 * (v * t);
    return;
  }
  const float r = v / w;
  *p = p0 + f0 * (r * std::sin(w * t)) + l0 * (r * (1 - std::cos(w * t)));
}

// Yaw rate of a car with steering angle delta (radians, + = left) and wheelbase L (bicycle model).
inline float YawRate(float v, float delta, float wheelbase) {
  return wheelbase > 0.5f ? v * std::tan(delta) / wheelbase : 0;
}

// Ground plane under the car from the ground height at its four wheels: z = z0 + a x + b y in the car's level heading
// frame (x forward, y left). Least squares; four points at the corners of a rectangle fit exactly when they are planar.
inline bool FitPlane(const float x[4], const float y[4], const float z[4], float* z0, float* a, float* b) {
  // Normal equations of [1 x y] [z0 a b]^T = z.
  double s[3][4] = {};
  for (int i = 0; i < 4; ++i) {
    const double r[3] = {1, x[i], y[i]};
    for (int j = 0; j < 3; ++j) {
      for (int k = 0; k < 3; ++k) s[j][k] += r[j] * r[k];
      s[j][3] += r[j] * z[i];
    }
  }
  for (int c = 0; c < 3; ++c) {  // Gauss-Jordan with partial pivoting
    int p = c;
    for (int r = c + 1; r < 3; ++r)
      if (std::fabs(s[r][c]) > std::fabs(s[p][c])) p = r;
    if (std::fabs(s[p][c]) < 1e-9) return false;
    for (int k = 0; k < 4; ++k) std::swap(s[c][k], s[p][k]);
    for (int r = 0; r < 3; ++r) {
      if (r == c) continue;
      const double f = s[r][c] / s[c][c];
      for (int k = 0; k < 4; ++k) s[r][k] -= f * s[c][k];
    }
  }
  *z0 = static_cast<float>(s[0][3] / s[0][0]);
  *a = static_cast<float>(s[1][3] / s[1][1]);
  *b = static_cast<float>(s[2][3] / s[2][2]);
  return true;
}

// The car's rows on that plane: forward and left follow the slopes a (along x) and b (along y), up is their normal.
inline void Rows(float yaw, float a, float b, Vec3 rows[3]) {
  const Vec3 fh{std::cos(yaw), std::sin(yaw), 0}, lh{-std::sin(yaw), std::cos(yaw), 0};
  const Vec3 f = u2::Normalize(fh + Vec3{0, 0, a});
  const Vec3 l = lh + Vec3{0, 0, b};
  const Vec3 up = u2::Normalize(u2::Cross(f, l));
  rows[0] = f;
  rows[2] = up;
  rows[1] = u2::Cross(up, f);
}

// Heading (radians) of a horizontal direction; 0 for a vertical one.
inline float HeadingOf(const Vec3& d) {
  return std::fabs(d.x) + std::fabs(d.y) > 1e-6f ? std::atan2(d.y, d.x) : 0;
}

// Wrap degrees into (-180, 180].
inline float WrapDeg(float d) {
  d = std::fmod(d, 360.0f);
  if (d > 180) d -= 360;
  if (d <= -180) d += 360;
  return d;
}

// Whether two cars' footprints overlap on the ground (user 2026-11-12: a car placed where another stands ended up on
// its roof). Each car: its position, forward axis (only x / y used) and its own box (x forward, y left; metres from the
// position), grown by margin on every side. Separating axis test of the two rectangles in x / y.
struct Footprint {
  Vec3 pos, fwd, mn, mx;
};
inline bool FootprintsOverlap(const Footprint& a, const Footprint& b, float margin) {
  auto corners = [margin](const Footprint& f, float out[4][2]) {
    float fx = f.fwd.x, fy = f.fwd.y;
    const float n = std::sqrt(fx * fx + fy * fy);
    if (n < 1e-4f) fx = 1, fy = 0;
    else fx /= n, fy /= n;
    const float lx = -fy, ly = fx;  // left
    const float xs[2] = {f.mn.x - margin, f.mx.x + margin}, ys[2] = {f.mn.y - margin, f.mx.y + margin};
    for (int i = 0; i < 4; ++i) {
      const float x = xs[i & 1], y = ys[i >> 1];
      out[i][0] = f.pos.x + fx * x + lx * y;
      out[i][1] = f.pos.y + fy * x + ly * y;
    }
  };
  float ca[4][2], cb[4][2];
  corners(a, ca);
  corners(b, cb);
  auto separated = [&](float ax, float ay) {
    float a0 = 1e30f, a1 = -1e30f, b0 = 1e30f, b1 = -1e30f;
    for (int i = 0; i < 4; ++i) {
      const float pa = ca[i][0] * ax + ca[i][1] * ay, pb = cb[i][0] * ax + cb[i][1] * ay;
      a0 = pa < a0 ? pa : a0, a1 = pa > a1 ? pa : a1;
      b0 = pb < b0 ? pb : b0, b1 = pb > b1 ? pb : b1;
    }
    return a1 < b0 || b1 < a0;
  };
  for (const float(*c)[2] : {ca, cb})
    for (int e = 0; e < 2; ++e) {  // two edge directions per rectangle (corners 0-1 along x, 0-2 along y)
      const int j = e == 0 ? 1 : 2;
      const float ex = c[j][0] - c[0][0], ey = c[j][1] - c[0][1];
      if (separated(-ey, ex)) return false;
    }
  return true;
}

}  // namespace photomode::composite
