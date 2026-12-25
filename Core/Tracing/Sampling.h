#pragma once
// Constants, the per-thread random stream and direction sampling. Internal to RayTracerCore.
#include "../pch.h"
#include "CGLib/Math/Core/Vector3d.h"

namespace Phantom::RayTracer::Tracing {

using Vec3 = Math::Vector3dd;

constexpr double kPi = 3.14159265358979323846;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

class Random {
public:
    explicit Random(std::uint32_t seed)
        : m_engine(seed), m_dist01(0.0, 1.0), m_dist11(-1.0, 1.0) {}

    double next01() { return m_dist01(m_engine); }

    double nextSigned() { return m_dist11(m_engine); }

private:
    std::mt19937 m_engine;
    std::uniform_real_distribution<double> m_dist01;
    std::uniform_real_distribution<double> m_dist11;
};

inline double clamp01(const double x)
{
    if (x < 0.0) return 0.0;
    if (x > 1.0) return 1.0;
    return x;
}

inline Vec3 randomInUnitSphere(Random& random)
{
    while (true) {
        const Vec3 p(random.nextSigned(), random.nextSigned(), random.nextSigned());
        if (Math::getLengthSquared(p) < 1.0) {
            return p;
        }
    }
}

inline Vec3 randomUnitVector(Random& random)
{
    return glm::normalize(randomInUnitSphere(random));
}

inline Vec3 randomOnHemisphere(const Vec3& normal, Random& random)
{
    Vec3 dir = randomUnitVector(random);
    if (glm::dot(dir, normal) < 0.0) {
        dir = -dir;
    }
    return dir;
}

} // namespace Phantom::RayTracer::Tracing
