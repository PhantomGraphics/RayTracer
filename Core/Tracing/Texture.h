#pragma once
// Textures sampled by materials. Internal to RayTracerCore.
#include "Sampling.h"
#include "../PathTracer.h"

namespace Phantom::RayTracer::Tracing {

// ---------------------------------------------------------------------------
// Texture system
// ---------------------------------------------------------------------------
class Texture {
public:
    virtual ~Texture() = default;
    virtual Vec3 sample(double u, double v) const = 0;
};

class SolidTexture : public Texture {
public:
    explicit SolidTexture(const Vec3& c) : m_color(c) {}
    Vec3 sample(double, double) const override { return m_color; }
private:
    Vec3 m_color;
};

// Approximate sRGB → linear (base color textures are typically sRGB-encoded)
inline Vec3 srgbToLinear(const Vec3& c)
{
    return Vec3(std::pow(c.x, 2.2), std::pow(c.y, 2.2), std::pow(c.z, 2.2));
}

class ImageTexture : public Texture {
public:
    explicit ImageTexture(const RtTexture* data) : m_data(data) {}

    Vec3 sample(double u, double v) const override
    {
        if (!m_data || m_data->pixels.empty() || m_data->width <= 0 || m_data->height <= 0)
            return Vec3(1.0, 0.0, 1.0); // magenta = missing texture sentinel

        // Wrap to [0, 1)
        u = std::fmod(u, 1.0); if (u < 0.0) u += 1.0;
        v = std::fmod(v, 1.0); if (v < 0.0) v += 1.0;

        // glTF UV: v=0 is top; internal convention: v=0 is bottom → flip Y
        const double px = u * (m_data->width  - 1);
        const double py = (1.0 - v) * (m_data->height - 1);

        const int x0 = static_cast<int>(px);
        const int y0 = static_cast<int>(py);
        const int x1 = std::min(x0 + 1, m_data->width  - 1);
        const int y1 = std::min(y0 + 1, m_data->height - 1);

        const double fx = px - x0;
        const double fy = py - y0;

        auto fetch = [&](int x, int y) -> Vec3 {
            const int base = (y * m_data->width + x) * m_data->channels;
            const auto* p  = m_data->pixels.data() + base;
            return Vec3(p[0] / 255.0, p[1] / 255.0, p[2] / 255.0);
        };

        // Bilinear interpolation
        const Vec3 c0 = fetch(x0, y0) * (1.0 - fx) + fetch(x1, y0) * fx;
        const Vec3 c1 = fetch(x0, y1) * (1.0 - fx) + fetch(x1, y1) * fx;
        return c0 * (1.0 - fy) + c1 * fy;
    }

private:
    const RtTexture* m_data = nullptr; // non-owning; lifetime managed by caller
};

} // namespace Phantom::RayTracer::Tracing
