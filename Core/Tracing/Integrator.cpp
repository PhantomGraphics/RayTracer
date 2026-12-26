#include "../pch.h"
#include "Integrator.h"
#include "CGLib/Volume/Core/MediumScene.h"

namespace Phantom::RayTracer::Tracing {

// ---------------------------------------------------------------------------
// Sky gradient background for glTF scene rendering
// ---------------------------------------------------------------------------

// Radiance of the panorama in direction `dir` (bilinear, wrapping around the horizon).
Vec3 environmentSky(const RtEnvironment& env, const Vec3& dir)
{
    const Vec3 d = glm::normalize(dir);
    const double kPi = 3.14159265358979323846;
    const double u = std::atan2(d.z, d.x) / (2.0 * kPi) + 0.5;
    const double v = 0.5 - std::asin(std::clamp(d.y, -1.0, 1.0)) / kPi;
    const double fx = u * env.width - 0.5, fy = std::clamp(v * env.height - 0.5, 0.0, env.height - 1.0);
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const double tx = fx - x0, ty = fy - y0;
    auto texel = [&](int x, int y) {
        x = ((x % env.width) + env.width) % env.width;
        y = std::clamp(y, 0, env.height - 1);
        const float* p = &env.rgb[(static_cast<size_t>(y) * env.width + x) * 3];
        return Vec3(p[0], p[1], p[2]);
    };
    const Vec3 top = texel(x0, y0) * (1.0 - tx) + texel(x0 + 1, y0) * tx;
    const Vec3 bottom = texel(x0, y0 + 1) * (1.0 - tx) + texel(x0 + 1, y0 + 1) * tx;
    return (top * (1.0 - ty) + bottom * ty) * env.intensity;
}

Vec3 gradientSky(const Vec3& dir)
{
    const double t = 0.5 * (glm::normalize(dir).y + 1.0);
    return Vec3(1.0) * (1.0 - t) + Vec3(0.5, 0.7, 1.0) * t;
}

// Next-event estimation against explicit RtLight sources: casts one shadow ray per light from
// Shadow ray that passes through solid glass. Returns false when something else blocks it; otherwise `transmittance` is what the glass lets
// through: Beer-Lambert absorption over the distance travelled inside each shell, and a flat 4% reflection loss per boundary (n = 1.5 at normal
// incidence). The ray is not bent: this is the usual approximation that lets a lamp inside a lens light its surroundings, and it undercounts
// what refraction would focus or scatter. Nested glass is not supported anyway.
bool shadowRayThroughGlass(const Hittable& world, Vec3 origin, const Vec3& direction, double maxDistance, Vec3& transmittance)
{
    transmittance = Vec3(1.0);
    double entryDistance = -1.0;
    double travelled = 0.0;
    for (int step = 0; step < 16; ++step) {
        HitRecord hitRecord;
        if (!world.hit({origin, direction}, 1e-4, maxDistance - travelled, hitRecord)) return true;
        const GlassMedium* glass = hitRecord.material ? hitRecord.material->glassMedium() : nullptr;
        if (!glass) return false;
        travelled += hitRecord.t;
        transmittance *= 0.96;
        if (hitRecord.frontFace) entryDistance = travelled;
        else if (entryDistance >= 0.0) { transmittance *= glass->transmittance(travelled - entryDistance); entryDistance = -1.0; }
        origin = hitRecord.position;
    }
    return false;
}

// the hit point and returns the sum of unoccluded contributions (BRDF is applied by the caller).
// Directional lights are treated as infinitely far (no distance falloff, shadow ray unbounded);
// point lights get inverse-square falloff and a shadow ray clipped to the light's distance.
Vec3 sampleDirectLighting(const HitRecord& record, const Hittable& world,
                                  const std::vector<RtLight>& lights, Random& random,
                                  const Volume::MediumScene* medium,const std::atomic<bool>* cancel,std::atomic<bool>* incomplete)
{
    Vec3 sum(0.0);
    for (const auto& light : lights) {
        Vec3   toLight;
        double maxDist = kInfinity;
        double falloff = 1.0;

        if (light.type == RtLight::Type::Area) {
            const Vec3 u(light.halfU[0], light.halfU[1], light.halfU[2]), v(light.halfV[0], light.halfV[1], light.halfV[2]);
            const Vec3 sample = Vec3(light.position[0], light.position[1], light.position[2]) + u * random.nextSigned() + v * random.nextSigned();
            const Vec3 delta = sample - record.position;
            const double distSq = Math::getLengthSquared(delta);
            if (distSq < 1e-12) continue;
            maxDist = std::sqrt(distSq);
            toLight = delta / maxDist;
            const double emit = glm::dot(glm::normalize(Vec3(light.direction[0], light.direction[1], light.direction[2])), -toLight);
            if (emit <= 0.0) continue;   // behind the emitter
            falloff = emit / std::max(distSq, 1e-6);
        } else if (light.type == RtLight::Type::Point || light.type == RtLight::Type::Spot) {
            const Vec3 lightPos(light.position[0], light.position[1], light.position[2]);
            const Vec3 delta = lightPos - record.position;
            const double distSq = Math::getLengthSquared(delta);
            if (distSq < 1e-12) continue;
            maxDist  = std::sqrt(distSq);
            toLight  = delta / maxDist;
            falloff  = 1.0 / std::max(distSq, 1e-6);
            if (light.type == RtLight::Type::Spot) {
                // Angle between the cone axis and the direction from the light to the surface.
                const Vec3 axis = glm::normalize(Vec3(light.direction[0], light.direction[1], light.direction[2]));
                const double cosAngle = glm::dot(axis, -toLight);
                const double cosOuter = std::cos(light.outerAngle), cosInner = std::cos(std::min(light.innerAngle, light.outerAngle));
                if (cosAngle <= cosOuter) continue;
                const double t = cosInner > cosOuter ? std::clamp((cosAngle - cosOuter) / (cosInner - cosOuter), 0.0, 1.0) : 1.0;
                falloff *= t * t * (3.0 - 2.0 * t);
            }
        } else {
            toLight = -glm::normalize(Vec3(light.direction[0], light.direction[1], light.direction[2]));
        }

        const double ndotl = glm::dot(record.normal, toLight);
        if (ndotl <= 0.0) continue;

        Vec3 glassPass(1.0);
        if (!shadowRayThroughGlass(world, record.position, toLight, maxDist - 1e-3, glassPass)) continue; // occluded

        const Vec3 lightColor(light.color[0], light.color[1], light.color[2]);
        float transmission=1;
        if(medium){bool capped=false;transmission=medium->transmission({Math::Vector4df(record.position,float(std::min(maxDist,1e30))),Math::Vector4df(toLight,0)},Volume::MediumMarch{},capped,cancel);if(capped&&incomplete)incomplete->store(true);}
        sum += lightColor * glassPass * (light.intensity * falloff * ndotl * transmission);
    }
    return sum;
}


Vec3 sampleMeshLighting(const HitRecord& record, const Hittable& world,
    const std::vector<MeshEmitter>& emitters, Random& random, const GlassMedium* glass,
    const Volume::MediumScene* medium, const std::atomic<bool>* cancel, std::atomic<bool>* incomplete)
{
    const double totalArea = emitters.back().cumulativeArea;
    const double target = totalArea * random.next01();
    const auto it = std::upper_bound(emitters.begin(), emitters.end(), target,
        [](double area, const MeshEmitter& emitter) { return area < emitter.cumulativeArea; });
    const auto& light = it == emitters.end() ? emitters.back() : *it;

    const double root = std::sqrt(random.next01());
    const double v = root * random.next01();
    const double u = root - v;
    const Vec3 delta = light.vertex + u * light.edgeU + v * light.edgeV - record.position;
    const double distanceSquared = glm::dot(delta, delta);
    if (distanceSquared <= 1e-8) return Vec3(0.0);
    const double distance = std::sqrt(distanceSquared);
    const Vec3 direction = delta / distance;
    const double cosSurface = glm::dot(record.normal, direction);
    // Emission is visible from both sides, including when reached by a camera ray.
    const double cosLight = std::abs(glm::dot(light.normal, direction));
    if (cosSurface <= 0.0 || cosLight <= 0.0) return Vec3(0.0);

    Vec3 glassPass(1.0);
    if (!shadowRayThroughGlass(world, record.position, direction, distance - 1e-4, glassPass)) return Vec3(0.0);
    const auto uv = (1.0 - root) * light.uv0 + u * light.uv1 + v * light.uv2;
    Vec3 radiance = light.material->emitted(uv.x, uv.y) * glassPass;
    if (glass) radiance *= glass->transmittance(distance);
    if (medium) {
        bool capped = false;
        radiance *= medium->transmission({Math::Vector4df(record.position, float(distance)),
            Math::Vector4df(direction, 0)}, Volume::MediumMarch{}, capped, cancel);
        if (capped && incomplete) incomplete->store(true);
    }
    return radiance * (totalArea * cosSurface * cosLight / distanceSquared);
}

// `env` (may be null) replaces the gradient sky; `primary` marks a camera ray, which sees the panorama only when env->background.
Vec3 traceGltf(const Ray& ray, const Hittable& world, int depth, Random& random,
                       const std::vector<RtLight>& lights, const std::vector<MeshEmitter>& emitters,
                       const RenderSettings& settings, std::atomic<bool>& incomplete,
                       std::atomic<bool>& invalidDielectric, bool primary)
{
    if (depth <= 0 || invalidDielectric.load(std::memory_order_relaxed)) return Vec3(0.0);

    HitRecord record;
    // A ray that entered a shell within 1e-4 of an edge leaves through the side face closer than that. Skipping that hit would let the ray carry on inside
    // the shell's medium past the surface (and later be reported as an open shell), so rays in glass use a minimum distance only above rounding error.
    const bool hit = world.hit(ray, ray.glass ? 1e-9 : 1e-4, kInfinity, record);
    const GlassMedium* boundary = hit ? record.material->glassMedium() : nullptr;
    // The same skip outside glass: a surface poking through a shell scatters rays from just outside it, and the 1e-4 minimum jumps over the way back in,
    // so the first boundary seen is the far one from behind. Look again in the skipped range before calling the shell open.
    if (!ray.glass && boundary && !record.frontFace && !primary) {
        HitRecord skipped;
        if (world.hit(ray, 1e-9, record.t, skipped)) {
            record = skipped;
            boundary = record.material->glassMedium();
        }
    }
    const GlassMedium* glass = ray.glass;
    if ((glass && (!hit || (boundary && record.frontFace))) ||
        (!glass && boundary && !record.frontFace && !primary)) {
        invalidDielectric.store(true);
        return Vec3(0.0);
    }
    // A camera ray can start inside a single dielectric shell.
    if (!glass && boundary && !record.frontFace) glass = boundary;

    const auto* env = settings.environment;
    const auto* medium = settings.medium;
    const double length = glm::length(ray.direction);
    Vec3 scatter(0);
    float transmission = 1;
    if (medium) {
        Volume::MediumMarch march;
        march.ambient = settings.mediumAmbient;
        auto result = medium->integrate(
            {Math::Vector4df(ray.origin, float(hit ? record.t * length : 1e30)), Math::Vector4df(ray.direction / length, 0)}, march,
            [&](const Math::Vector3df& o, const Math::Vector3df& d, float distance) {
                HitRecord shadow;
                return world.hit({Vec3(o), Vec3(d)}, 1e-4, double(distance) - 1e-4, shadow);
            }, settings.cancel);
        scatter = Vec3(result.radianceTransmittance);
        transmission = result.radianceTransmittance.w;
        if (result.status.y != 0) incomplete.store(true);
    }
    if (!hit) {
        const Vec3 sky = env && env->valid() && (!primary || env->background)
            ? environmentSky(*env, ray.direction) : gradientSky(ray.direction);
        return scatter + double(transmission) * sky;
    }

    // Mesh NEE owns the diffuse-to-emitter paths. Camera and specular paths still see emission.
    Vec3 radiance = ray.diffuseBounce && record.sampledEmitter
        ? Vec3(0.0) : record.material->emitted(record.u, record.v);
    const Vec3 brdf = record.material->directLightBRDF(record, -ray.direction / length);
    if (glm::any(glm::greaterThan(brdf, Vec3(0.0)))) {
        if (!lights.empty())
            radiance += brdf * sampleDirectLighting(record, world, lights, random, medium, settings.cancel, &incomplete);
        if (!emitters.empty())
            radiance += brdf * sampleMeshLighting(record, world, emitters, random, glass, medium, settings.cancel, &incomplete);
    }

    Ray scattered;
    Vec3 attenuation;
    Ray incident = ray;
    incident.glass = glass;
    if (record.material->scatter(incident, record, attenuation, scattered, random))
        radiance += attenuation * traceGltf(scattered, world, depth - 1, random,
            lights, emitters, settings, incomplete, invalidDielectric, false);
    if (glass) radiance *= glass->transmittance(record.t * length);
    return scatter + double(transmission) * radiance;
}

Vec3 trace(const Ray& ray, const Hittable& world, int depth, Random& random,
    const Vec3& background)
{
    if (depth <= 0) {
        return Vec3(0.0, 0.0, 0.0);
    }

    HitRecord record;
    if (!world.hit(ray, 1e-4, kInfinity, record)) {
        return background;
    }

    const Vec3 emitted = record.material->emitted(record.u, record.v);

    Ray scattered;
    Vec3 attenuation;
    if (!record.material->scatter(ray, record, attenuation, scattered, random)) {
        return emitted;
    }

    const Vec3 indirect = trace(scattered, world, depth - 1, random, background);
    return emitted + Vec3(attenuation.x * indirect.x, attenuation.y * indirect.y, attenuation.z * indirect.z);
}

} // namespace Phantom::RayTracer::Tracing
