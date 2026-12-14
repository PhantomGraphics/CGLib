#include "SubsurfaceScattering.h"
#include <algorithm>
#include <cmath>

namespace Phantom::Effects::PostProcess {
namespace {
using Math::Vector3df;
bool finite(const Vector3df& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
}
bool validateSubsurfaceParams(const SubsurfaceParams& p, const SubsurfaceProjection& projection) {
    return finite(p.radius) && p.radius.x >= 0.f && p.radius.y >= 0.f && p.radius.z >= 0.f &&
        std::isfinite(p.strength) && p.strength >= 0.f && p.strength <= 1.f &&
        std::isfinite(p.depthTolerance) && p.depthTolerance >= 0.f &&
        std::isfinite(p.minimumNormalDot) && p.minimumNormalDot >= 0.f && p.minimumNormalDot <= 1.f &&
        p.maxRadiusPixels >= 1 && p.maxRadiusPixels <= 128 &&
        std::isfinite(projection.scaleX) && projection.scaleX > 0.f &&
        std::isfinite(projection.scaleY) && projection.scaleY > 0.f;
}
bool scatterSubsurface(std::vector<Vector3df>& output, std::span<const SubsurfacePixel> pixels,
                       uint32_t width, uint32_t height, const SubsurfaceParams& p, const SubsurfaceProjection& projection) {
    if (!width || !height || width > 16384 || height > 16384 ||
        pixels.size() != size_t(width)*height || !validateSubsurfaceParams(p,projection)) return false;
    std::vector<Vector3df> normals; normals.reserve(pixels.size());
    for (const auto& v : pixels) {
        float norm = glm::length(v.normal);
        if (!finite(v.diffuse) || !finite(v.specular) || !finite(v.normal) || !std::isfinite(norm) ||
            !std::isfinite(v.depth) || v.depth < 0.f || !std::isfinite(v.mask) || v.mask < 0.f || v.mask > 1.f ||
            (v.mask > 0.f && v.region && (norm < 1.e-6f || v.depth <= 0.f))) return false;
        normals.push_back(norm > 1.e-6f ? v.normal/norm : Vector3df(0.f));
    }
    std::vector<Vector3df> first(pixels.size()), second(pixels.size());
    auto pass = [&](bool horizontal) {
        for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
            size_t index = size_t(y)*width+x;
            const auto& center = pixels[index];
            auto source = [&](size_t i) { return horizontal ? pixels[i].diffuse : first[i]; };
            Vector3df filtered = source(index);
            if (p.strength > 0.f && center.mask > 0.f && center.region) {
                double projectionScale = 0.5*double(horizontal ? width : height)*(horizontal ? projection.scaleX : projection.scaleY);
                if (!projection.orthographic) projectionScale /= center.depth;
                // Cap sigma before conversion; huge finite world radii cannot overflow.
                Vector3df sigma;
                for (int c = 0; c < 3; ++c) sigma[c] = static_cast<float>(std::min(double(p.maxRadiusPixels),double(p.radius[c])*projectionScale));
                int radius = std::min(p.maxRadiusPixels,static_cast<int>(std::ceil(3.f*std::max({sigma.x,sigma.y,sigma.z}))));
                Vector3df sum(0.f), weights(0.f);
                for (int offset = -radius; offset <= radius; ++offset) {
                    int sx = int(x)+(horizontal ? offset : 0), sy = int(y)+(horizontal ? 0 : offset);
                    if (sx < 0 || sy < 0 || sx >= int(width) || sy >= int(height)) continue;
                    size_t other = size_t(sy)*width+size_t(sx);
                    const auto& sample = pixels[other];
                    if (sample.region != center.region || sample.mask <= 0.f || sample.depth <= 0.f ||
                        std::abs(sample.depth-center.depth) > p.depthTolerance ||
                        glm::dot(normals[other],normals[index]) < p.minimumNormalDot) continue;
                    for (int c = 0; c < 3; ++c) {
                        float weight = sigma[c] < 1.e-6f ? (offset == 0 ? 1.f : 0.f)
                            : std::exp(-0.5f*float(offset*offset)/(sigma[c]*sigma[c]));
                        weight *= sample.mask;
                        sum[c] += source(other)[c]*weight; weights[c] += weight;
                    }
                }
                for (int c = 0; c < 3; ++c) if (weights[c] > 0.f) filtered[c] = sum[c]/weights[c];
            }
            if (horizontal) first[index] = filtered;
            else {
                const float blend = center.region ? p.strength*center.mask : 0.f;
                second[index] = glm::mix(center.diffuse,filtered,blend)+center.specular;
            }
        }
    };
    pass(true); pass(false);
    for (const auto& color : second) if (!finite(color)) return false;
    output = std::move(second);
    return true;
}
} // namespace Phantom::Effects::PostProcess
