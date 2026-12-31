#pragma once
#include <array>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <optional>
namespace Phantom::Math::Noise {
namespace detail {
class SplitMix32 {
public:
    explicit SplitMix32(uint32_t seed) : state_(seed) {}

    uint32_t next() {
        state_ += 0x9E3779B9u;
        uint32_t z = state_;
        z = (z ^ (z >> 16)) * 0x21F0AAADu;
        z = (z ^ (z >> 15)) * 0x735A2D97u;
        return z ^ (z >> 15);
    }

private:
    uint32_t state_;
};

} // namespace detail

// --- Seeded 2D gradient noise -------------------------------------------------
// Classic Perlin-style value in roughly [-1, 1]. The seed selects the
// permutation via a Fisher-Yates shuffle; a plain coordinate offset is
// deliberately avoided (plan section 3.1).
class PerlinNoise {
public:
    explicit PerlinNoise(uint32_t seed) {
        std::array<uint8_t, 256> p{};
        for (int i = 0; i < 256; ++i) {
            p[static_cast<size_t>(i)] = static_cast<uint8_t>(i);
        }
        detail::SplitMix32 rng(seed);
        for (int i = 255; i > 0; --i) {
            const uint32_t j = rng.next() % static_cast<uint32_t>(i + 1);
            const uint8_t tmp = p[static_cast<size_t>(i)];
            p[static_cast<size_t>(i)] = p[j];
            p[j] = tmp;
        }
        for (size_t i = 0; i < 256; ++i) {
            perm_[i] = perm_[i + 256] = p[i];
        }
    }

private:
    float sample(float x, float y) const {
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const int xi = static_cast<int>(fx) & 255;
        const int yi = static_cast<int>(fy) & 255;
        return blend(xi, xi + 1, yi, yi + 1, x - fx, y - fy);
    }
    // The cell between lattice columns x0, x1 and rows y0, y1 (all in 0..256).
    float blend(int xi, int xj, int yi, int yj, float xf, float yf) const {

        const float u = fade(xf);
        const float v = fade(yf);

        const int aa = perm_[static_cast<size_t>(perm_[static_cast<size_t>(xi)] + yi)];
        const int ab = perm_[static_cast<size_t>(perm_[static_cast<size_t>(xi)] + yj)];
        const int ba = perm_[static_cast<size_t>(perm_[static_cast<size_t>(xj)] + yi)];
        const int bb = perm_[static_cast<size_t>(perm_[static_cast<size_t>(xj)] + yj)];

        const float x1 = lerp(grad(aa, xf, yf), grad(ba, xf - 1.0f, yf), u);
        const float x2 = lerp(grad(ab, xf, yf - 1.0f), grad(bb, xf - 1.0f, yf - 1.0f), u);
        return lerp(x1, x2, v);
    }

public:
    static bool validCoordinate(float x) { return std::isfinite(x) && double(x) >= -2147483646.0 && double(x) <= 2147483645.0; }
    std::optional<float> sample2D(float x, float y) const {
        if (!validCoordinate(x) || !validCoordinate(y)) return std::nullopt;
        return sample(x,y);
    }
    // Noise that repeats every periodX, periodY lattice cells, so a period-sized square tiles without seams.
    std::optional<float> samplePeriodic2D(float x, float y, long long periodX, long long periodY) const {
        if (!validCoordinate(x) || !validCoordinate(y) || periodX < 1 || periodY < 1) return std::nullopt;
        const float fx = std::floor(x), fy = std::floor(y);
        auto wrap = [](float cell, long long period) {
            const long long i = static_cast<long long>(cell) % period;
            return i < 0 ? i + period : i;
        };
        const long long i = wrap(fx, periodX), j = wrap(fy, periodY);
        auto index = [](long long v) { return static_cast<int>(v & 255); };
        return blend(index(i), index((i + 1) % periodX), index(j), index((j + 1) % periodY), x - fx, y - fy);
    }
    std::optional<float> sample3D(float x, float y, float z) const {
        if (!validCoordinate(x) || !validCoordinate(y) || !validCoordinate(z)) return std::nullopt;
        int X=int(std::floor(x))&255, Y=int(std::floor(y))&255, Z=int(std::floor(z))&255;
        x-=std::floor(x); y-=std::floor(y); z-=std::floor(z);
        auto g=[](int h,float x,float y,float z) { h &= 15; float u=h<8?x:y, v=h<4?y:((h==12||h==14)?x:z); return ((h&1)?-u:u)+((h&2)?-v:v); };
        auto at=[&](int i,int j,int k) { return perm_[perm_[perm_[i]+j]+k]; };
        float u=fade(x),v=fade(y),w=fade(z);
        float planes[2];
        for(int k=0;k<2;++k) planes[k]=lerp(lerp(g(at(X,Y,Z+k),x,y,z-k),g(at(X+1,Y,Z+k),x-1,y,z-k),u),lerp(g(at(X,Y+1,Z+k),x,y-1,z-k),g(at(X+1,Y+1,Z+k),x-1,y-1,z-k),u),v);
        return lerp(planes[0],planes[1],w);
    }
private:
    static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
    static float lerp(float a, float b, float t) { return a + t * (b - a); }
    static float grad(int hash, float x, float y) {
        switch (hash & 7) {
            case 0: return x + y;
            case 1: return -x + y;
            case 2: return x - y;
            case 3: return -x - y;
            case 4: return x;
            case 5: return -x;
            case 6: return y;
            default: return -y;
        }
    }

    std::array<uint8_t, 512> perm_{};
};

}
// Compatibility: existing consumers also receive fractal composition.
#include "FractalNoise.h"
