#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "rrc.h"
#include "types.h"

namespace {

static uint64_t splitmix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

static float randSigned(uint64_t& state) {
  uint32_t u = static_cast<uint32_t>(splitmix64(state) >> 40);
  return (static_cast<float>(u) / 16777216.0f) - 0.5f;
}

static std::vector<float> referenceRrcTaps(int sampleRate, int symbolRate) {
  const double sps = static_cast<double>(sampleRate) / static_cast<double>(symbolRate);
  constexpr int ntaps = RRC::NTAPS;
  constexpr double beta = 0.5f;
  std::vector<float> taps(ntaps + 1, 0.0f);
  for (int i = 0; i < ntaps; i++) {
    int t = i - (ntaps / 2);
    double z = t / sps;
    double r = 1.0 / sps;
    if (t == 0) {
      taps[i] = r * (1.0f + (4 * beta / M_PI) - beta);
      continue;
    }
    double tmp = 4 * beta * z;
    tmp = 1 - tmp * tmp;
    if (fabs(tmp * tmp) < 1e-5) {
      double t1 = (1 + 2 / M_PI);
      double t2 = sinf(M_PI / (4 * beta));
      double t3 = (1 - 2 / M_PI);
      double t4 = cosf(M_PI / (4 * beta));
      taps[i] = r * beta / sqrtf(2.0f) * ((t1 * t2) + (t3 * t4));
      continue;
    }
    double t1 = sinf(M_PI * z * (1 - beta));
    double t2 = cosf(M_PI * z * (1 + beta));
    double t3 = 4 * beta * z;
    double t4 = 1 / (M_PI * z * (1 - (16 * beta * beta * z * z)));
    taps[i] = r * t4 * (t1 + t2 * t3);
  }
  double sum = 0.0;
  for (int i = 0; i < ntaps; i++) {
    sum += taps[i];
  }
  for (int i = 0; i < ntaps; i++) {
    taps[i] /= sum;
  }
  taps[ntaps] = 0.0f;
  return taps;
}

static bool testRrcCase(
    int decimation,
    int sampleRate,
    int symbolRate,
    const std::vector<size_t>& blockSizes,
    uint64_t seed) {
  auto taps = referenceRrcTaps(sampleRate, symbolRate);
  RRC rrc(decimation, sampleRate, symbolRate);
  auto qIn = std::make_shared<Queue<Samples>>(2);
  auto qOut = std::make_shared<Queue<Samples>>(2);

  Samples refHist(RRC::NTAPS, std::complex<float>(0.0f, 0.0f));
  uint64_t rng = seed;

  for (size_t b = 0; b < blockSizes.size(); b++) {
    const size_t n = blockSizes[b];
    Samples blk(n);
    for (size_t i = 0; i < n; i++) {
      blk[i] = std::complex<float>(randSigned(rng), randSigned(rng));
    }

    Samples refBuf = refHist;
    refBuf.insert(refBuf.end(), blk.begin(), blk.end());
    const size_t nout = n / static_cast<size_t>(decimation);
    Samples refOut(nout);
    for (size_t i = 0; i < nout; i++) {
      double ar = 0.0;
      double ai = 0.0;
      const size_t base = i * static_cast<size_t>(decimation);
      for (size_t j = 0; j < RRC::NTAPS + 1; j++) {
        ar += static_cast<double>(refBuf[base + j].real()) * static_cast<double>(taps[j]);
        ai += static_cast<double>(refBuf[base + j].imag()) * static_cast<double>(taps[j]);
      }
      refOut[i] = std::complex<float>(static_cast<float>(ar), static_cast<float>(ai));
    }
    refHist.assign(refBuf.end() - RRC::NTAPS, refBuf.end());

    auto in = qIn->popForWrite();
    *in = blk;
    qIn->pushWrite(std::move(in));
    rrc.work(qIn, qOut);
    auto out = qOut->popForRead();

    if (out->size() != nout) {
      std::fprintf(stderr, "FAIL RRC dec=%d block=%zu size %zu != %zu\n",
                   decimation, b, out->size(), nout);
      return false;
    }

    float maxErr = 0.0f;
    for (size_t i = 0; i < nout; i++) {
      float er = fabsf((*out)[i].real() - refOut[i].real());
      float ei = fabsf((*out)[i].imag() - refOut[i].imag());
      float e = er > ei ? er : ei;
      if (e > maxErr) maxErr = e;
    }
    qOut->pushRead(std::move(out));

    // Double-precision tolerance covers SSE2, scalar, and NEON vmla paths.
    if (maxErr > 1e-5f) {
      std::fprintf(stderr, "FAIL RRC dec=%d block=%zu (n=%zu) maxErr=%g\n",
                   decimation, b, n, maxErr);
      return false;
    }
  }
  return true;
}

} // namespace

int main() {
  // Cover short blocks (<= 256), boundary threshold (256, 257), bulk SSE2 8x/4x,
  // non-multiple-of-8/4 scalar tails, and multi-block delay-line continuity.
  if (!testRrcCase(1, 3000000, 927000, {1, 7, 31, 32, 33, 128, 256, 257, 263, 264, 265, 1029}, 0x101ULL)) {
    return 1;
  }
  if (!testRrcCase(2, 2400000, 293883, {2, 16, 30, 32, 128, 256, 258, 262, 1026}, 0x202ULL)) {
    return 1;
  }
  if (!testRrcCase(3, 3000000, 293883, {3, 30, 33, 99, 258, 303}, 0x303ULL)) {
    return 1;
  }
  if (!testRrcCase(4, 3000000, 293883, {4, 28, 32, 128, 256, 260, 516}, 0x404ULL)) {
    return 1;
  }
  std::printf("PASS: rrc_test\n");
  return 0;
}
