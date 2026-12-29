// Forward complex FFT of 2048 points (radix 2 Stockham, separate real and imaginary parts so that the compiler can vectorise it).
// Written here rather than taken from a library, so that the phone app and the radio folder need nothing else.
#pragma once
#include <cmath>
#include <complex>
#include <vector>
namespace avrx {
class Fft2048 {
  static constexpr int N = 2048; std::vector<float> wr, wi, a, b, c, d;
public:
  Fft2048() : wr(N / 2), wi(N / 2), a(N), b(N), c(N), d(N) { for (int i = 0; i < N / 2; i++) { wr[i] = float(std::cos(-2 * M_PI * i / N)); wi[i] = float(std::sin(-2 * M_PI * i / N)); } }
  void run(const std::complex<float> *in, std::complex<float> *out) {
    float *xr = a.data(), *xi = b.data(), *yr = c.data(), *yi = d.data(); for (int i = 0; i < N; i++) { xr[i] = in[i].real(); xi[i] = in[i].imag(); }
    for (int l = N / 2, m = 1; l >= 1; l /= 2, m *= 2) {      // l butterflies groups of m
      // below 4 the inner loop is too short to be worth vectorising, so the loops change places
      if (m >= 4) for (int j = 0; j < l; j++) { const float cr = wr[j * m], ci = wi[j * m]; const float *__restrict pr = xr + j * m, *__restrict pi = xi + j * m, *__restrict qr = xr + (j + l) * m, *__restrict qi = xi + (j + l) * m; float *__restrict ur = yr + 2 * j * m, *__restrict ui = yi + 2 * j * m, *__restrict vr = ur + m, *__restrict vi = ui + m;
        for (int k = 0; k < m; k++) { const float sr = pr[k] - qr[k], si = pi[k] - qi[k]; ur[k] = pr[k] + qr[k]; ui[k] = pi[k] + qi[k]; vr[k] = cr * sr - ci * si; vi[k] = cr * si + ci * sr; } }
      else for (int k = 0; k < m; k++) for (int j = 0; j < l; j++) { const float cr = wr[j * m], ci = wi[j * m]; const int p = j * m + k, q = (j + l) * m + k, u = 2 * j * m + k; const float sr = xr[p] - xr[q], si = xi[p] - xi[q];
        yr[u] = xr[p] + xr[q]; yi[u] = xi[p] + xi[q]; yr[u + m] = cr * sr - ci * si; yi[u + m] = cr * si + ci * sr; }
      std::swap(xr, yr); std::swap(xi, yi); }
    for (int i = 0; i < N; i++) out[i] = {xr[i], xi[i]};
  }
};
} // namespace avrx
