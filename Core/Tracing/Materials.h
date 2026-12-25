#pragma once
// Surface materials: Lambertian, diffuse light and the metallic-roughness PBR material. Internal to RayTracerCore.
#include "Hittable.h"
#include "Texture.h"

namespace Phantom::RayTracer::Tracing {

class Material {
public:
    virtual ~Material() = default;

    virtual bool scatter(const Ray& rayIn, const HitRecord& record, Vec3& attenuation, Ray& scattered, Random& random) const = 0;

    virtual Vec3 emitted(double /*u*/, double /*v*/) const { return Vec3(0.0, 0.0, 0.0); }

    // BRDF value (not importance-sampled) used to evaluate explicit RtLight sources via next-
    // event estimation. Default: no direct-light response (Cornell Box materials rely solely on
    // emissive DiffuseLight quads, unaffected by RtLight). PbrMaterial overrides this with its
    // diffuse (Lambertian) lobe only -- the specular lobe is still handled by the existing
    // importance-sampled indirect path in scatter(), so it is intentionally excluded here to
    // avoid double counting.
    virtual Vec3 directLightBRDF(const HitRecord&, const Vec3&) const { return Vec3(0.0); }
    virtual const GlassMedium* glassMedium() const { return nullptr; }
};

class Lambertian : public Material {
public:
    explicit Lambertian(const Vec3& albedo)
        : m_albedo(albedo) {}

    bool scatter(const Ray&,
        const HitRecord& record,
        Vec3& attenuation,
        Ray& scattered,
        Random& random) const override
    {
        Vec3 direction = randomOnHemisphere(record.normal, random);
        if (Math::getLengthSquared(direction) < 1e-10) {
            direction = record.normal;
        }

        scattered = Ray{ record.position, direction };
        attenuation = m_albedo;
        return true;
    }

private:
    Vec3 m_albedo;
};

class DiffuseLight : public Material {
public:
    explicit DiffuseLight(const Vec3& emit)
        : m_emit(emit) {}

    bool scatter(const Ray&, const HitRecord&, Vec3&, Ray&, Random&) const override
    {
        return false;
    }

    Vec3 emitted(double, double) const override
    {
        return m_emit;
    }

private:
    Vec3 m_emit;
};

// ---------------------------------------------------------------------------
// PbrMaterial — Cook-Torrance metallic-roughness (simplified path tracer form)
// ---------------------------------------------------------------------------
// Unpolarized dielectric Fresnel. The refraction test handles total internal reflection.
inline double dielectricFresnel(double cosIncident, double cosTransmitted, double eta)
{
    if (eta == 1.0) return 0.0;
    const double s = (eta * cosIncident - cosTransmitted) / (eta * cosIncident + cosTransmitted);
    const double p = (cosIncident - eta * cosTransmitted) / (cosIncident + eta * cosTransmitted);
    return 0.5 * (s * s + p * p);
}

inline Vec3 schlickFresnelVec(double cosTheta, const Vec3& f0)
{
    const double s = std::pow(1.0 - cosTheta, 5.0);
    return f0 + (Vec3(1.0) - f0) * s;
}

// Sample a direction perturbed around `mirror` by roughness (simplified GGX cone)
inline Vec3 sampleGGX(const Vec3& mirror, double roughness, Random& random)
{
    if (roughness < 1e-4) return mirror;
    const double alpha = roughness * roughness;
    // rejection-sample a half-vector from GGX using polar coordinates
    while (true) {
        const double xi1 = random.next01();
        const double xi2 = random.next01();
        const double cosTheta2 = (1.0 - xi1) / (1.0 + (alpha * alpha - 1.0) * xi1);
        const double cosTheta = std::sqrt(std::max(0.0, cosTheta2));
        const double sinTheta = std::sqrt(std::max(0.0, 1.0 - cosTheta2));
        const double phi = 2.0 * kPi * xi2;

        // Build local frame around mirror direction
        Vec3 up = std::fabs(mirror.y) < 0.999 ? Vec3(0, 1, 0) : Vec3(1, 0, 0);
        const Vec3 tangent = glm::normalize(glm::cross(up, mirror));
        const Vec3 bitangent = glm::cross(mirror, tangent);

        const Vec3 h = glm::normalize(
            sinTheta * std::cos(phi) * tangent +
            sinTheta * std::sin(phi) * bitangent +
            cosTheta * mirror);

        const Vec3 scattered = glm::reflect(-mirror, h);
        if (glm::dot(scattered, mirror) >= 0.0) return glm::normalize(scattered);
    }
}

class PbrMaterial : public Material {
public:
    PbrMaterial(
        const Vec3& albedo,
        double metallic,
        double roughness,
        const Vec3& emission,
        double transmission,
        double ior,
        std::shared_ptr<Texture> baseColorTex  = nullptr,
        std::shared_ptr<Texture> metalRoughTex = nullptr,
        std::shared_ptr<Texture> emissiveTex   = nullptr,
        const Vec3& attenuationColor = Vec3(1.0), double attenuationDistance = 0.0,
        bool thinSurface = false)
        : m_albedo(albedo)
        , m_metallic(metallic)
        , m_roughness(roughness)
        , m_emission(emission)
        , m_transmission(transmission)
        , m_ior(ior)
        , m_glass{attenuationColor, attenuationDistance}
        , m_thinSurface(thinSurface)
        , m_baseColorTex(std::move(baseColorTex))
        , m_metalRoughTex(std::move(metalRoughTex))
        , m_emissiveTex(std::move(emissiveTex))
    {}

    Vec3 emitted(double u, double v) const override
    {
        if (m_emissiveTex)
            return srgbToLinear(m_emissiveTex->sample(u, v)) * m_emission;
        return m_emission;
    }

    const GlassMedium* glassMedium() const override
    {
        return m_transmission > 0.0 && !m_thinSurface ? &m_glass : nullptr;
    }

    Vec3 directLightBRDF(const HitRecord& record, const Vec3& wo) const override
    {
        const Vec3 effectiveAlbedo = record.hasColor ? record.color : m_baseColorTex
            ? srgbToLinear(m_baseColorTex->sample(record.u, record.v))
            : m_albedo;
        double effectiveMetallic = m_metallic;
        if (m_metalRoughTex) {
            effectiveMetallic = m_metalRoughTex->sample(record.u, record.v).z; // B channel
        }
        // Lambertian diffuse lobe only (see base-class doc comment) -- metals have no diffuse term.
        const Vec3 f0 = Vec3(0.04) * (1.0 - effectiveMetallic) + effectiveAlbedo * effectiveMetallic;
        const Vec3 fresnel = schlickFresnelVec(std::max(0.0, glm::dot(wo, record.normal)), f0);
        return effectiveAlbedo * (Vec3(1.0) - fresnel) *
            ((1.0 - effectiveMetallic) * (1.0 - m_transmission) / kPi);
    }

    bool scatter(const Ray& rayIn,
        const HitRecord& record,
        Vec3& attenuation,
        Ray& scattered,
        Random& random) const override
    {
        // Resolve texture-overridden material properties
        const Vec3 effectiveAlbedo = record.hasColor ? record.color : m_baseColorTex
            ? srgbToLinear(m_baseColorTex->sample(record.u, record.v))
            : m_albedo;

        double effectiveRoughness = m_roughness;
        double effectiveMetallic  = m_metallic;
        if (m_metalRoughTex) {
            const Vec3 mr    = m_metalRoughTex->sample(record.u, record.v); // linear
            effectiveRoughness = mr.y; // G channel
            effectiveMetallic  = mr.z; // B channel
        }

        const Vec3 n = record.normal;
        const Vec3 wo = -glm::normalize(rayIn.direction);
        const double cosTheta = std::max(0.0, glm::dot(wo, n));

        // Choose the dielectric and opaque lobes by their material weights.
        // On the dielectric lobe the Fresnel probabilities are already the energy fractions.
        if (m_transmission > 0.0 && random.next01() < m_transmission) {
            const double eta = m_thinSurface || record.frontFace ? 1.0 / m_ior : m_ior;
            const Vec3 refracted = glm::refract(-wo, n, eta);
            const bool totalReflection = glm::dot(refracted, refracted) == 0.0;
            double fresnel = totalReflection ? 1.0
                : dielectricFresnel(cosTheta, std::abs(glm::dot(refracted, n)), eta);
            // Sum the internal reflections of an infinitesimally thin parallel plate.
            if (m_thinSurface) fresnel = 2.0 * fresnel / (1.0 + fresnel);

            attenuation = Vec3(1.0);
            if (totalReflection || random.next01() < fresnel) {
                scattered = {record.position, glm::reflect(-wo, n), rayIn.glass};
            } else if (m_thinSurface) {
                scattered = {record.position, -wo, rayIn.glass};
            } else {
                // A diffuse path that refracts on towards a sampled emitter is already counted by NEE (shadowRayThroughGlass), so it keeps the flag.
                scattered = {record.position, refracted, record.frontFace ? &m_glass : nullptr, rayIn.diffuseBounce};
            }
            return true;
        }

        // Schlick Fresnel F0: metal=albedo, dielectric=0.04
        const Vec3 f0 = Vec3(0.04) * (1.0 - effectiveMetallic) + effectiveAlbedo * effectiveMetallic;
        const Vec3 F = schlickFresnelVec(cosTheta, f0);
        const double fLum = 0.2126 * F.x + 0.7152 * F.y + 0.0722 * F.z;

        const double pReflect  = fLum;

        const double rng = random.next01();

        if (rng < pReflect) {
            // --- Specular reflection (GGX) ---
            const Vec3 mirror = glm::reflect(-wo, n);
            const Vec3 dir = sampleGGX(mirror, effectiveRoughness, random);
            if (glm::dot(dir, n) <= 0.0) return false;
            scattered = Ray{ record.position, dir, rayIn.glass };
            attenuation = F / pReflect;
            return true;
        }
        else {
            if (effectiveMetallic >= 1.0 - 1e-4) return false;
            const Vec3 direction = n + randomUnitVector(random);
            const Vec3 dir = glm::dot(direction, direction) > 1e-12 ? glm::normalize(direction) : n;
            scattered = Ray{ record.position, dir, rayIn.glass, true };
            const double pDiffuse = 1.0 - pReflect;
            if (pDiffuse < 1e-6) return false;
            attenuation = effectiveAlbedo * (1.0 - effectiveMetallic) * (Vec3(1.0) - F) / pDiffuse;
            return true;
        }
    }

private:
    Vec3   m_albedo;
    double m_metallic     = 0.0;
    double m_roughness    = 0.5;
    Vec3   m_emission     = Vec3(0.0);
    double m_transmission = 0.0;
    double m_ior          = 1.5;
    GlassMedium m_glass;
    bool m_thinSurface;
    std::shared_ptr<Texture> m_baseColorTex;
    std::shared_ptr<Texture> m_metalRoughTex;
    std::shared_ptr<Texture> m_emissiveTex;
};

} // namespace Phantom::RayTracer::Tracing
