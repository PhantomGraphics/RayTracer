#include "pch.h"
#include "PathTracer.h"
#include "../SceneIO/SceneLoader.h"
#include "CGLib/Volume/Core/MediumScene.h"

#include "../../CGLib/Math/Core/Vector3d.h"
#include "../../CGLib/Space/Core/BVH.h"
#include <array>

namespace Phantom::RayTracer {

using Vec3 = Math::Vector3dd;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

std::atomic<bool> g_quiet{false};  // set by the textured/lit scene render from RenderSettings::quiet

void reportProgress(const int y, const int height, int& nextPercent)
{
    if (g_quiet.load()) return;
    const int donePercent = static_cast<int>((100.0 * static_cast<double>(y + 1)) / static_cast<double>(height));
    if (donePercent >= nextPercent) {
        std::cout << "  " << nextPercent << "%" << std::endl;
        nextPercent += 10;
    }
}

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

double clamp01(const double x)
{
    if (x < 0.0) return 0.0;
    if (x > 1.0) return 1.0;
    return x;
}

Vec3 randomInUnitSphere(Random& random)
{
    while (true) {
        const Vec3 p(random.nextSigned(), random.nextSigned(), random.nextSigned());
        if (Math::getLengthSquared(p) < 1.0) {
            return p;
        }
    }
}

Vec3 randomUnitVector(Random& random)
{
    return glm::normalize(randomInUnitSphere(random));
}

Vec3 randomOnHemisphere(const Vec3& normal, Random& random)
{
    Vec3 dir = randomUnitVector(random);
    if (glm::dot(dir, normal) < 0.0) {
        dir = -dir;
    }
    return dir;
}

struct GlassMedium {
    Vec3 attenuationColor;
    double attenuationDistance;

    Vec3 transmittance(double distance) const
    {
        if (attenuationDistance <= 0.0 || distance <= 0.0) return Vec3(1.0);
        return glm::pow(attenuationColor, Vec3(distance / attenuationDistance));
    }
};

struct Ray {
    Vec3 origin;
    Vec3 direction;

    const GlassMedium* glass = nullptr;
    bool diffuseBounce = false;

    Vec3 at(const double t) const { return origin + direction * t; }
};

class Material;

struct HitRecord {
    Vec3 position;
    Vec3 normal;
    std::shared_ptr<Material> material;
    double t = 0.0;
    bool frontFace = true;
    bool sampledEmitter = false;
    double u = 0.0; // texture coordinate
    double v = 0.0; // texture coordinate
    // A point of a point cloud carries its own albedo (linear): when set, it replaces the material's base colour and texture.
    bool hasColor = false;
    Vec3 color = Vec3(1.0);

    void setFaceNormal(const Ray& ray, const Vec3& outwardNormal)
    {
        frontFace = glm::dot(ray.direction, outwardNormal) < 0.0;
        normal = frontFace ? outwardNormal : -outwardNormal;
    }
};

class Hittable {
public:
    virtual ~Hittable() = default;
    virtual bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const = 0;
    virtual Math::Box3df getAABB() const = 0;
};

class HittableList : public Hittable {
public:
    void add(std::shared_ptr<Hittable> object)
    {
        m_objects.push_back(std::move(object));
    }

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const override
    {
        HitRecord temp;
        bool hasHit = false;
        double closestSoFar = tMax;

        for (const auto& object : m_objects) {
            if (object->hit(ray, tMin, closestSoFar, temp)) {
                hasHit = true;
                closestSoFar = temp.t;
                record = temp;
            }
        }

        return hasHit;
    }

    Math::Box3df getAABB() const override
    {
        auto box = Math::Box3df::createDegeneratedBox();
        for (const auto& obj : m_objects) {
            box.add(obj->getAABB());
        }
        return box;
    }

    const std::vector<std::shared_ptr<Hittable>>& objects() const { return m_objects; }

private:
    std::vector<std::shared_ptr<Hittable>> m_objects;
};

// BVH-accelerated hittable list using Phantom::Space::BVH
class BvhHittableList : public Hittable {
public:
    explicit BvhHittableList(const std::vector<std::shared_ptr<Hittable>>& objects)
        : m_objects(objects)
    {
        m_bvhObjects.reserve(objects.size());
        m_bvhPtrs.reserve(objects.size());
        for (int i = 0; i < (int)objects.size(); ++i) {
            m_bvhObjects.push_back(
                std::make_unique<Space::BVHObject>(i, objects[i]->getAABB()));
            m_bvhPtrs.push_back(m_bvhObjects.back().get());
        }
        if (!m_bvhPtrs.empty()) {
            m_bvh = std::make_unique<Space::BVH>(m_bvhPtrs, 4);
        }
    }

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const override
    {
        if (!m_bvh) return false;

        const Math::Vector3df o(
            (float)ray.origin.x, (float)ray.origin.y, (float)ray.origin.z);
        const Math::Vector3df d(
            (float)ray.direction.x, (float)ray.direction.y, (float)ray.direction.z);

        // hit() is const and may run on several render threads: each thread reuses its own candidate
        // buffer, so a ray costs no allocation once the buffer has grown.
        thread_local std::vector<Space::BVHObject*> candidates;
        m_bvh->queryRay(o, d, candidates, (float)tMin, (float)tMax);

        HitRecord temp;
        bool hasHit = false;
        double closestSoFar = tMax;
        for (const auto* bvhObj : candidates) {
            if (m_objects[bvhObj->id]->hit(ray, tMin, closestSoFar, temp)) {
                hasHit = true;
                closestSoFar = temp.t;
                record = temp;
            }
        }
        return hasHit;
    }

    Math::Box3df getAABB() const override
    {
        auto box = Math::Box3df::createDegeneratedBox();
        for (const auto& obj : m_objects) {
            box.add(obj->getAABB());
        }
        return box;
    }

private:
    std::vector<std::shared_ptr<Hittable>>              m_objects;
    std::vector<std::unique_ptr<Space::BVHObject>>      m_bvhObjects;
    std::vector<Space::BVHObject*>                      m_bvhPtrs;
    std::unique_ptr<Space::BVH>                         m_bvh;
};

class Quad : public Hittable {
public:
    Quad(const Vec3& q,
        const Vec3& u,
        const Vec3& v,
        std::shared_ptr<Material> material)
        : m_q(q), m_u(u), m_v(v), m_material(std::move(material))
    {
        m_normal = glm::normalize(glm::cross(m_u, m_v));
        m_d = glm::dot(m_normal, m_q);
        m_w = glm::cross(m_u, m_v);
        const double denom = glm::dot(m_w, m_w);
        m_w /= denom;
    }

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const override
    {
        const double denom = glm::dot(m_normal, ray.direction);
        if (std::fabs(denom) < 1e-9) {
            return false;
        }

        const double t = (m_d - glm::dot(m_normal, ray.origin)) / denom;
        if (t < tMin || t > tMax) {
            return false;
        }

        const Vec3 p = ray.at(t);
        const Vec3 planarHitptVector = p - m_q;
        const double alpha = glm::dot(m_w, glm::cross(planarHitptVector, m_v));
        const double beta = glm::dot(m_w, glm::cross(m_u, planarHitptVector));

        if (alpha < 0.0 || alpha > 1.0 || beta < 0.0 || beta > 1.0) {
            return false;
        }

        record.t = t;
        record.position = p;
        record.material = m_material;
        record.setFaceNormal(ray, m_normal);
        return true;
    }

    Math::Box3df getAABB() const override
    {
        const Vec3 corners[4] = { m_q, m_q + m_u, m_q + m_v, m_q + m_u + m_v };
        auto box = Math::Box3df::createDegeneratedBox();
        for (const auto& c : corners) {
            box.add(Math::Vector3df((float)c.x, (float)c.y, (float)c.z));
        }
        // Pad to avoid zero-thickness AABB for axis-aligned quads
        constexpr float kEps = 1e-3f;
        box.add(box.getMin() - Math::Vector3df(kEps, kEps, kEps));
        box.add(box.getMax() + Math::Vector3df(kEps, kEps, kEps));
        return box;
    }

private:
    Vec3 m_q;
    Vec3 m_u;
    Vec3 m_v;
    Vec3 m_w;
    Vec3 m_normal;
    std::shared_ptr<Material> m_material;
    double m_d = 0.0;
};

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

class Camera {
public:
    Camera(const Vec3& lookFrom,
        const Vec3& lookAt,
        const Vec3& vup,
        const double vfovDeg,
        const double aspectRatio)
        : m_origin(lookFrom)
    {
        const double theta = vfovDeg * kPi / 180.0;
        const double h = std::tan(theta / 2.0);
        const double viewportHeight = 2.0 * h;
        const double viewportWidth = aspectRatio * viewportHeight;

        const Vec3 w = glm::normalize(lookFrom - lookAt);
        const Vec3 u = glm::normalize(glm::cross(vup, w));
        const Vec3 v = glm::cross(w, u);

        m_horizontal = viewportWidth * u;
        m_vertical = viewportHeight * v;
        m_lowerLeft = m_origin - m_horizontal * 0.5 - m_vertical * 0.5 - w;
    }

    Ray getRay(const double s, const double t) const
    {
        return Ray{ m_origin, glm::normalize(m_lowerLeft + s * m_horizontal + t * m_vertical - m_origin) };
    }

private:
    Vec3 m_origin;
    Vec3 m_lowerLeft;
    Vec3 m_horizontal;
    Vec3 m_vertical;
};

// ---------------------------------------------------------------------------
// Triangle — Möller–Trumbore ray–triangle intersection
// ---------------------------------------------------------------------------
class Texture;

// What shading takes from a triangle beyond its face: vertex normals and a tangent-space normal map. A flat triangle has none.
struct SurfaceDetail {
    Vec3 n0, n1, n2;                 // unit vertex normals
    Vec3 tangent, bitangent;         // directions of increasing u and v; used with a normal map only
    std::shared_ptr<Texture> normalMap;
    double normalScale = 1.0;

    Vec3 shadingNormal(double w0, double w1, double w2, double u, double v) const;   // defined after Texture
};

class Triangle : public Hittable {
public:
    Triangle(const Vec3& v0, const Vec3& v1, const Vec3& v2,
             std::shared_ptr<Material> mat,
             glm::dvec2 uv0 = {0.0, 0.0},
             glm::dvec2 uv1 = {0.0, 0.0},
             glm::dvec2 uv2 = {0.0, 0.0}, bool sampledEmitter = false,
             std::shared_ptr<const SurfaceDetail> detail = nullptr)
        : m_v0(v0), m_v1(v1), m_v2(v2), m_mat(std::move(mat))
        , m_uv0(uv0), m_uv1(uv1), m_uv2(uv2), m_sampledEmitter(sampledEmitter), m_detail(std::move(detail))
    {
        m_normal = glm::normalize(glm::cross(v1 - v0, v2 - v0));
    }

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& rec) const override
    {
        const Vec3   e1 = m_v1 - m_v0;
        const Vec3   e2 = m_v2 - m_v0;
        const Vec3   h  = glm::cross(ray.direction, e2);
        const double a  = glm::dot(e1, h);
        if (std::fabs(a) < 1e-9) return false;

        const double  f      = 1.0 / a;
        const Vec3    s      = ray.origin - m_v0;
        const double  u_bary = f * glm::dot(s, h);
        if (u_bary < 0.0 || u_bary > 1.0) return false;

        const Vec3   q      = glm::cross(s, e1);
        const double v_bary = f * glm::dot(ray.direction, q);
        if (v_bary < 0.0 || u_bary + v_bary > 1.0) return false;

        const double t = f * glm::dot(e2, q);
        if (t < tMin || t > tMax) return false;

        // Barycentric UV interpolation: w = 1 - u_bary - v_bary
        const double w = 1.0 - u_bary - v_bary;
        rec.u = w * m_uv0.x + u_bary * m_uv1.x + v_bary * m_uv2.x;
        rec.v = w * m_uv0.y + u_bary * m_uv1.y + v_bary * m_uv2.y;

        rec.t        = t;
        rec.position = ray.at(t);
        rec.material = m_mat;
        rec.hasColor = false;
        rec.sampledEmitter = m_sampledEmitter;
        rec.setFaceNormal(ray, m_normal);
        if (m_detail) {
            // The face decides which side was hit; the shading normal must stay on that side and face the ray.
            Vec3 shading = m_detail->shadingNormal(w, u_bary, v_bary, rec.u, rec.v);
            if (!rec.frontFace) shading = -shading;
            if (glm::dot(shading, ray.direction) < 0.0) rec.normal = shading;
        }
        return true;
    }

    Math::Box3df getAABB() const override
    {
        auto box = Math::Box3df::createDegeneratedBox();
        for (const Vec3& v : {m_v0, m_v1, m_v2})
            box.add(Math::Vector3df((float)v.x, (float)v.y, (float)v.z));
        constexpr float kEps = 1e-4f;
        box.add(box.getMin() - Math::Vector3df(kEps, kEps, kEps));
        box.add(box.getMax() + Math::Vector3df(kEps, kEps, kEps));
        return box;
    }

private:
    Vec3 m_v0, m_v1, m_v2, m_normal;
    std::shared_ptr<const SurfaceDetail> m_detail;
    std::shared_ptr<Material> m_mat;
    glm::dvec2 m_uv0, m_uv1, m_uv2;
    bool m_sampledEmitter;
};

// ---------------------------------------------------------------------------
// Sky gradient background for glTF scene rendering
// ---------------------------------------------------------------------------
static Vec3 gradientSky(const Vec3& dir);

// Radiance of the panorama in direction `dir` (bilinear, wrapping around the horizon).
static Vec3 environmentSky(const RtEnvironment& env, const Vec3& dir)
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

static Vec3 gradientSky(const Vec3& dir)
{
    const double t = 0.5 * (glm::normalize(dir).y + 1.0);
    return Vec3(1.0) * (1.0 - t) + Vec3(0.5, 0.7, 1.0) * t;
}

// Next-event estimation against explicit RtLight sources: casts one shadow ray per light from
// Shadow ray that passes through solid glass. Returns false when something else blocks it; otherwise `transmittance` is what the glass lets
// through: Beer-Lambert absorption over the distance travelled inside each shell, and a flat 4% reflection loss per boundary (n = 1.5 at normal
// incidence). The ray is not bent: this is the usual approximation that lets a lamp inside a lens light its surroundings, and it undercounts
// what refraction would focus or scatter. Nested glass is not supported anyway.
static bool shadowRayThroughGlass(const Hittable& world, Vec3 origin, const Vec3& direction, double maxDistance, Vec3& transmittance)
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
static Vec3 sampleDirectLighting(const HitRecord& record, const Hittable& world,
                                  const std::vector<RtLight>& lights, Random& random,
                                  const Volume::MediumScene* medium=nullptr,const std::atomic<bool>* cancel=nullptr,std::atomic<bool>* incomplete=nullptr)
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

struct MeshEmitter {
    Vec3 vertex, edgeU, edgeV, normal;
    glm::dvec2 uv0, uv1, uv2;
    std::shared_ptr<Material> material;
    double cumulativeArea;
};

static Vec3 sampleMeshLighting(const HitRecord& record, const Hittable& world,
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
static Vec3 traceGltf(const Ray& ray, const Hittable& world, int depth, Random& random,
                       const std::vector<RtLight>& lights, const std::vector<MeshEmitter>& emitters,
                       const RenderSettings& settings, std::atomic<bool>& incomplete,
                       std::atomic<bool>& invalidDielectric, bool primary = true)
{
    if (depth <= 0 || invalidDielectric.load(std::memory_order_relaxed)) return Vec3(0.0);

    HitRecord record;
    // A ray that entered a shell within 1e-4 of an edge leaves through the side face closer than that. Skipping that hit would let the ray carry on inside
    // the shell's medium past the surface (and later be reported as an open shell), so rays in glass use a minimum distance only above rounding error.
    const bool hit = world.hit(ray, ray.glass ? 1e-9 : 1e-4, kInfinity, record);
    const GlassMedium* boundary = hit ? record.material->glassMedium() : nullptr;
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

// ---------------------------------------------------------------------------
// Sphere
// ---------------------------------------------------------------------------
class Sphere : public Hittable {
public:
    Sphere(const Vec3& center, double radius, std::shared_ptr<Material> material)
        : m_center(center), m_radius(radius), m_material(std::move(material)) {}

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const override
    {
        const Vec3 oc = ray.origin - m_center;
        const double a = glm::dot(ray.direction, ray.direction);
        const double halfB = glm::dot(oc, ray.direction);
        const double c = glm::dot(oc, oc) - m_radius * m_radius;
        const double discriminant = halfB * halfB - a * c;
        if (discriminant < 0.0) return false;

        const double sqrtD = std::sqrt(discriminant);
        double root = (-halfB - sqrtD) / a;
        if (root < tMin || root > tMax) {
            root = (-halfB + sqrtD) / a;
            if (root < tMin || root > tMax) return false;
        }

        record.t = root;
        record.position = ray.at(root);
        const Vec3 outwardNormal = (record.position - m_center) / m_radius;
        record.setFaceNormal(ray, outwardNormal);
        record.material = m_material;
        return true;
    }

    Math::Box3df getAABB() const override
    {
        const float r = (float)m_radius;
        const Math::Vector3df c((float)m_center.x, (float)m_center.y, (float)m_center.z);
        return Math::Box3df(c - Math::Vector3df(r, r, r), c + Math::Vector3df(r, r, r));
    }

private:
    Vec3   m_center;
    double m_radius;
    std::shared_ptr<Material> m_material;
};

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
static Vec3 srgbToLinear(const Vec3& c)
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

Vec3 SurfaceDetail::shadingNormal(double w0, double w1, double w2, double u, double v) const
{
    Vec3 n = glm::normalize(w0 * n0 + w1 * n1 + w2 * n2);
    if (!normalMap) return n;
    const Vec3 t = tangent - n * glm::dot(n, tangent);
    if (glm::dot(t, t) < 1e-20) return n;
    const Vec3 x = glm::normalize(t);
    const Vec3 y = glm::dot(glm::cross(n, x), bitangent) < 0.0 ? -glm::cross(n, x) : glm::cross(n, x);
    const Vec3 m = normalMap->sample(u, v) * 2.0 - Vec3(1.0);
    const Vec3 mapped = x * (m.x * normalScale) + y * (m.y * normalScale) + n * m.z;
    return glm::dot(mapped, mapped) > 1e-12 ? glm::normalize(mapped) : n;
}

// ---------------------------------------------------------------------------
// PbrMaterial — Cook-Torrance metallic-roughness (simplified path tracer form)
// ---------------------------------------------------------------------------
// Unpolarized dielectric Fresnel. The refraction test handles total internal reflection.
double dielectricFresnel(double cosIncident, double cosTransmitted, double eta)
{
    if (eta == 1.0) return 0.0;
    const double s = (eta * cosIncident - cosTransmitted) / (eta * cosIncident + cosTransmitted);
    const double p = (cosIncident - eta * cosTransmitted) / (cosIncident + eta * cosTransmitted);
    return 0.5 * (s * s + p * p);
}

Vec3 schlickFresnelVec(double cosTheta, const Vec3& f0)
{
    const double s = std::pow(1.0 - cosTheta, 5.0);
    return f0 + (Vec3(1.0) - f0) * s;
}

// Sample a direction perturbed around `mirror` by roughness (simplified GGX cone)
Vec3 sampleGGX(const Vec3& mirror, double roughness, Random& random)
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

// ---------------------------------------------------------------------------
// PointCloudHittable -- one RtPointCloud as an object of the scene. The rays are taken into the cloud's local space (the direction is
// transformed but not normalised, so t is the same in both spaces) and intersected with the sphere of each point through the cloud's
// BVH; the normal comes back through the inverse transpose, which makes a non-uniform scale an exact ellipsoid.
// ---------------------------------------------------------------------------
class PointCloudHittable : public Hittable {
public:
    PointCloudHittable(const RtPointCloud& cloud, std::shared_ptr<Material> material)
        : m_cloud(cloud), m_material(std::move(material))
    {
        glm::dmat4 model(1.0);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) model[c][r] = cloud.modelToWorld[c * 4 + r];
        m_model = model;
        m_inverse = glm::inverse(model);
        m_normalMatrix = glm::transpose(glm::dmat3(m_inverse));
        m_tint = Vec3(cloud.tint[0], cloud.tint[1], cloud.tint[2]);
        m_uniform = Vec3(cloud.uniformColor[0], cloud.uniformColor[1], cloud.uniformColor[2]);
    }

    bool hit(const Ray& ray, double tMin, double tMax, HitRecord& record) const override
    {
        const RtPointCloudData& data = *m_cloud.data;
        const glm::dvec4 o4 = m_inverse * glm::dvec4(ray.origin, 1.0);
        const Vec3 o(o4.x, o4.y, o4.z);
        const Vec3 d = glm::dmat3(m_inverse) * ray.direction;
        PointBvh::Hit h;
        if (!data.bvh().closestHit(data.positions(), data.radii(), &o.x, &d.x, tMin, tMax, m_cloud.radiusScale, h)) return false;

        const float* p = data.positions() + 3 * static_cast<size_t>(h.index);
        const double r = static_cast<double>(data.radii()[h.index]) * m_cloud.radiusScale;
        const Vec3 local = o + d * h.t;
        const Vec3 outward = glm::normalize(m_normalMatrix * ((local - Vec3(p[0], p[1], p[2])) / r));

        record.t = h.t;
        record.position = ray.at(h.t);
        record.setFaceNormal(ray, outward);
        record.material = m_material;
        record.u = 0.0;
        record.v = 0.0;
        record.hasColor = true;
        record.sampledEmitter = false;
        if (m_cloud.useUniformColor) record.color = m_uniform * m_tint;
        else if (data.colors()) {
            const float* c = data.colors() + 3 * static_cast<size_t>(h.index);
            record.color = Vec3(c[0], c[1], c[2]) * m_tint;
        } else record.color = m_tint;
        return true;
    }

    Math::Box3df getAABB() const override
    {
        const PointBvh& bvh = m_cloud.data->bvh();
        const float widen = m_cloud.radiusScale > 1.0 ? static_cast<float>((m_cloud.radiusScale - 1.0) * bvh.maxRadius()) : 0.f;
        auto box = Math::Box3df::createDegeneratedBox();
        for (int corner = 0; corner < 8; ++corner) {
            const glm::dvec4 local((corner & 1 ? bvh.boundsMax()[0] + widen : bvh.boundsMin()[0] - widen),
                                   (corner & 2 ? bvh.boundsMax()[1] + widen : bvh.boundsMin()[1] - widen),
                                   (corner & 4 ? bvh.boundsMax()[2] + widen : bvh.boundsMin()[2] - widen), 1.0);
            const glm::dvec4 w = m_model * local;
            box.add(Math::Vector3df(static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)));
        }
        constexpr float kEps = 1e-4f;
        box.add(box.getMin() - Math::Vector3df(kEps, kEps, kEps));
        box.add(box.getMax() + Math::Vector3df(kEps, kEps, kEps));
        return box;
    }

private:
    RtPointCloud m_cloud;
    std::shared_ptr<Material> m_material;
    glm::dmat4 m_model{ 1.0 }, m_inverse{ 1.0 };
    glm::dmat3 m_normalMatrix{ 1.0 };
    Vec3 m_tint{ 1.0 }, m_uniform{ 0.8 };
};

// ---------------------------------------------------------------------------
// SceneDescription (SceneIO/SceneLoader) → renderable objects
// ---------------------------------------------------------------------------
// Forward declaration (defined later in this file)
void addAxisAlignedBox(HittableList& scene, const Vec3& a, const Vec3& b,
    const std::shared_ptr<Material>& material);

std::shared_ptr<Material> makeMaterial(const SceneIO::MaterialDescription& m)
{
    switch (m.type) {
    case SceneIO::MaterialDescription::Type::Lambertian:
        return std::make_shared<Lambertian>(m.color);
    case SceneIO::MaterialDescription::Type::DiffuseLight:
        return std::make_shared<DiffuseLight>(m.color);
    default:
        return std::make_shared<PbrMaterial>(m.color, m.metallic, m.roughness, m.emission, m.transmission, m.ior);
    }
}

HittableList buildSceneWorld(const SceneIO::SceneDescription& scene)
{
    std::map<std::string, std::shared_ptr<Material>> matMap;
    for (const auto& m : scene.materials) {
        matMap[m.name] = makeMaterial(m);
    }

    auto getMat = [&](const std::string& name) -> std::shared_ptr<Material> {
        auto it = matMap.find(name);
        if (it != matMap.end()) return it->second;
        return std::make_shared<Lambertian>(Vec3(0.8, 0.0, 0.8)); // magenta = missing
    };

    HittableList world;
    for (const auto& object : scene.objects) {
        const auto mat = getMat(object.material);
        switch (object.type) {
        case SceneIO::ObjectDescription::Type::Quad:
            world.add(std::make_shared<Quad>(object.a, object.b, object.c, mat));
            break;
        case SceneIO::ObjectDescription::Type::Sphere:
            world.add(std::make_shared<Sphere>(object.a, object.radius, mat));
            break;
        case SceneIO::ObjectDescription::Type::Box:
            addAxisAlignedBox(world, object.a, object.b, mat);
            break;
        }
    }
    return world;
}

void addAxisAlignedBox(HittableList& scene,
    const Vec3& a,
    const Vec3& b,
    const std::shared_ptr<Material>& material)
{
    const Vec3 min(std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z));
    const Vec3 max(std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z));

    const Vec3 dx(max.x - min.x, 0.0, 0.0);
    const Vec3 dy(0.0, max.y - min.y, 0.0);
    const Vec3 dz(0.0, 0.0, max.z - min.z);

    scene.add(std::make_shared<Quad>(Vec3(min.x, min.y, max.z), dx, dy, material));
    scene.add(std::make_shared<Quad>(Vec3(max.x, min.y, min.z), -dz, dy, material));
    scene.add(std::make_shared<Quad>(Vec3(max.x, min.y, max.z), -dx, dy, material));
    scene.add(std::make_shared<Quad>(Vec3(min.x, min.y, min.z), dz, dy, material));
    scene.add(std::make_shared<Quad>(Vec3(min.x, max.y, max.z), dx, -dz, material));
    scene.add(std::make_shared<Quad>(Vec3(min.x, min.y, min.z), dx, dz, material));
}

Vec3 trace(const Ray& ray, const Hittable& world, int depth, Random& random,
    const Vec3& background = Vec3(0.0))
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

HittableList buildCornellBox()
{
    HittableList scene;

    const auto red = std::make_shared<Lambertian>(Vec3(0.65, 0.05, 0.05));
    const auto white = std::make_shared<Lambertian>(Vec3(0.73, 0.73, 0.73));
    const auto green = std::make_shared<Lambertian>(Vec3(0.12, 0.45, 0.15));
    const auto light = std::make_shared<DiffuseLight>(Vec3(15.0, 15.0, 15.0));

    scene.add(std::make_shared<Quad>(Vec3(555.0, 0.0, 0.0), Vec3(0.0, 555.0, 0.0), Vec3(0.0, 0.0, 555.0), green));
    scene.add(std::make_shared<Quad>(Vec3(0.0, 0.0, 555.0), Vec3(0.0, 555.0, 0.0), Vec3(0.0, 0.0, -555.0), red));

    scene.add(std::make_shared<Quad>(Vec3(343.0, 554.0, 332.0), Vec3(-130.0, 0.0, 0.0), Vec3(0.0, 0.0, -105.0), light));

    scene.add(std::make_shared<Quad>(Vec3(0.0, 0.0, 0.0), Vec3(555.0, 0.0, 0.0), Vec3(0.0, 0.0, 555.0), white));
    scene.add(std::make_shared<Quad>(Vec3(555.0, 555.0, 555.0), Vec3(-555.0, 0.0, 0.0), Vec3(0.0, 0.0, -555.0), white));
    scene.add(std::make_shared<Quad>(Vec3(0.0, 0.0, 555.0), Vec3(555.0, 0.0, 0.0), Vec3(0.0, 555.0, 0.0), white));

    addAxisAlignedBox(scene, Vec3(130.0, 0.0, 65.0), Vec3(295.0, 165.0, 230.0), white);
    addAxisAlignedBox(scene, Vec3(265.0, 0.0, 295.0), Vec3(430.0, 330.0, 460.0), white);

    return scene;
}

Graphics::ColorRGBAuc toRGBA(const Vec3& color, const int samplesPerPixel)
{
    const double scale = 1.0 / static_cast<double>(samplesPerPixel);
    const double r = std::sqrt(clamp01(color.x * scale));
    const double g = std::sqrt(clamp01(color.y * scale));
    const double b = std::sqrt(clamp01(color.z * scale));

    return Graphics::ColorRGBAuc(
        static_cast<unsigned char>(255.999 * r),
        static_cast<unsigned char>(255.999 * g),
        static_cast<unsigned char>(255.999 * b),
        static_cast<unsigned char>(255));
}

// Distributes rows of the image across worker threads. 'traceRay' is invoked as
// traceRay(ray, random) -> Vec3 for a single sample; world/camera/textures it closes
// over are read-only for the duration of the render, and each thread owns a private
// Random stream, so concurrent output.setColor() calls (disjoint pixels, pre-sized
// buffer) are safe without further synchronization.
template <typename TraceRayFn>
void renderRowsParallel(Graphics::Imageuc& output, const Camera& camera,
                         int width, int height, int spp, std::uint32_t baseSeed,
                         TraceRayFn&& traceRay,
                         const std::atomic<bool>* cancel = nullptr, std::atomic<int>* progressRows = nullptr)
{
    output = Graphics::Imageuc(width, height);

    unsigned int numThreads = std::thread::hardware_concurrency();
    numThreads = std::max(1u, std::min(numThreads == 0 ? 4u : numThreads,
                                        static_cast<unsigned int>(height)));

    std::atomic<int> nextRow{0};
    std::atomic<int> rowsDone{0};
    std::mutex progressMutex;
    int nextPercent = 10;

    std::vector<std::thread> pool;
    pool.reserve(numThreads);
    for (unsigned int t = 0; t < numThreads; ++t) {
        pool.emplace_back([&, t]() {
            Random random(baseSeed + static_cast<std::uint32_t>(t) * 0x9E3779B1u + 1u);
            int y;
            while ((y = nextRow.fetch_add(1)) < height) {
                if (cancel && cancel->load()) break;
                for (int x = 0; x < width; ++x) {
                    if (cancel && cancel->load(std::memory_order_relaxed)) return;
                    Vec3 color(0.0);
                    for (int s = 0; s < spp; ++s) {
                        if (cancel && cancel->load(std::memory_order_relaxed)) return;
                        const double u = (static_cast<double>(x) + random.next01()) / static_cast<double>(width  - 1);
                        const double v = (static_cast<double>(y) + random.next01()) / static_cast<double>(height - 1);
                        color += traceRay(camera.getRay(u, 1.0 - v), random);
                    }
                    output.setColor(x, y, toRGBA(color, spp));
                }
                const int done = ++rowsDone;
                if (progressRows) progressRows->fetch_add(1);
                std::lock_guard<std::mutex> lock(progressMutex);
                reportProgress(done - 1, height, nextPercent);
            }
        });
    }
    for (auto& th : pool) th.join();
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Legacy free function implementations
// ---------------------------------------------------------------------------

bool renderCornellBox(const RenderSettings& settings, Graphics::Imageuc& output)
{
    if (settings.width <= 0 || settings.height <= 0 || settings.samplesPerPixel <= 0 || settings.maxDepth <= 0) {
        return false;
    }

    const auto start = std::chrono::steady_clock::now();

    std::cout << "Rendering Cornell Box: "
              << settings.width << "x" << settings.height
              << ", spp=" << settings.samplesPerPixel
              << ", depth=" << settings.maxDepth << std::endl;

    const HittableList flatWorld = buildCornellBox();
    const BvhHittableList world(flatWorld.objects());
    const Camera camera(
        Vec3(278.0, 278.0, -800.0),
        Vec3(278.0, 278.0, 0.0),
        Vec3(0.0, 1.0, 0.0),
        40.0,
        static_cast<double>(settings.width) / static_cast<double>(settings.height));

    renderRowsParallel(output, camera, settings.width, settings.height,
                        settings.samplesPerPixel, settings.randomSeed,
                        [&](const Ray& ray, Random& random) {
                            return trace(ray, world, settings.maxDepth, random);
                        });

    const auto end = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    std::cout << "Render complete in " << (elapsedMs / 1000.0) << " sec" << std::endl;

    return true;
}

SceneRenderResult renderScene(const std::string& scenePath, Graphics::Imageuc& output)
{
    const auto data = SceneIO::loadScene(scenePath);
    if (!data) {
        return { false, "", "Failed to load scene: " + scenePath };
    }

    const RenderSettings& s = data->settings;
    if (s.width <= 0 || s.height <= 0 || s.samplesPerPixel <= 0 || s.maxDepth <= 0) {
        return { false, "", "Invalid render settings in scene file." };
    }

    const auto start = std::chrono::steady_clock::now();

    std::cout << "Rendering scene: "
              << s.width << "x" << s.height
              << ", spp=" << s.samplesPerPixel
              << ", depth=" << s.maxDepth << std::endl;

    const BvhHittableList world(buildSceneWorld(*data).objects());
    const RtCameraSpec& cam = data->camera;
    const Camera camera(
        Vec3(cam.lookFrom[0], cam.lookFrom[1], cam.lookFrom[2]),
        Vec3(cam.lookAt[0], cam.lookAt[1], cam.lookAt[2]),
        Vec3(cam.up[0], cam.up[1], cam.up[2]),
        cam.fovDeg,
        static_cast<double>(s.width) / static_cast<double>(s.height));

    renderRowsParallel(output, camera, s.width, s.height,
                        s.samplesPerPixel, s.randomSeed,
                        [&](const Ray& ray, Random& random) {
                            return trace(ray, world, s.maxDepth, random, data->background);
                        });

    const auto end = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    std::cout << "Render complete in " << (elapsedMs / 1000.0) << " sec" << std::endl;

    return { true, data->outputPath, "" };
}

bool renderCornellBoxWithCamera(const RenderSettings& settings,
                                const RtCameraSpec& cam,
                                Graphics::Imageuc& output)
{
    if (settings.width <= 0 || settings.height <= 0 ||
        settings.samplesPerPixel <= 0 || settings.maxDepth <= 0)
        return false;

    const HittableList flatWorld = buildCornellBox();
    const BvhHittableList world(flatWorld.objects());
    const Camera camera(
        Vec3(cam.lookFrom[0], cam.lookFrom[1], cam.lookFrom[2]),
        Vec3(cam.lookAt[0],   cam.lookAt[1],   cam.lookAt[2]),
        Vec3(cam.up[0],       cam.up[1],        cam.up[2]),
        cam.fovDeg,
        static_cast<double>(settings.width) / static_cast<double>(settings.height));

    renderRowsParallel(output, camera, settings.width, settings.height,
                        settings.samplesPerPixel, settings.randomSeed,
                        [&](const Ray& ray, Random& random) {
                            return trace(ray, world, settings.maxDepth, random);
                        });
    return true;
}

static bool renderTriangleSceneWithTextures(
    const std::vector<RtTriangle>& triangles,
    const RtCameraSpec&            cam,
    const RenderSettings&          settings,
    Graphics::Imageuc&             output,
    const std::vector<RtTexture>&  textures,
    const std::vector<RtLight>&    lights,
    const std::vector<RtPointCloud>& pointClouds = {})
{
    if (settings.width <= 0 || settings.height <= 0 ||
        settings.samplesPerPixel <= 0 || settings.maxDepth <= 0)
        return false;

    // Wrap each RtTexture in an ImageTexture — non-owning pointers; 'textures' must outlive this call
    std::vector<std::shared_ptr<Texture>> texObjs;
    texObjs.reserve(textures.size());
    for (const auto& t : textures)
        texObjs.push_back(std::make_shared<ImageTexture>(&t));

    auto getTex = [&](int idx) -> std::shared_ptr<Texture> {
        if (idx < 0 || idx >= static_cast<int>(texObjs.size())) return nullptr;
        return texObjs[idx];
    };

    g_quiet.store(settings.quiet);
    const auto start = std::chrono::steady_clock::now();
    if (!settings.quiet)
    std::cout << "Rendering glTF scene (" << triangles.size() << " triangles, "
              << textures.size() << " textures): "
              << settings.width << "x" << settings.height
              << ", spp=" << settings.samplesPerPixel
              << ", depth=" << settings.maxDepth << std::endl;

    HittableList flat;
    std::vector<MeshEmitter> emitters;
    double totalArea = 0.0;
    std::map<std::array<double, 17>, std::shared_ptr<Material>> materials;
    for (const auto& tri : triangles) {
        const Vec3 v0(tri.v0[0], tri.v0[1], tri.v0[2]);
        const Vec3 v1(tri.v1[0], tri.v1[1], tri.v1[2]);
        const Vec3 v2(tri.v2[0], tri.v2[1], tri.v2[2]);
        const Vec3 emission(tri.emission[0], tri.emission[1], tri.emission[2]);
        const glm::dvec2 uv0(tri.uv0[0], tri.uv0[1]);
        const glm::dvec2 uv1(tri.uv1[0], tri.uv1[1]);
        const glm::dvec2 uv2(tri.uv2[0], tri.uv2[1]);
        // Triangles of one opaque material share it: a mesh has far fewer materials than triangles. Glass keeps one each,
        // as the medium of a boundary is told apart by its address.
        std::shared_ptr<Material>* shared = nullptr;
        if (tri.transmission <= 0.0)
            shared = &materials[{tri.albedo[0], tri.albedo[1], tri.albedo[2], tri.metallic, tri.roughness,
                tri.emission[0], tri.emission[1], tri.emission[2], tri.ior,
                double(tri.baseColorTextureIndex), double(tri.metallicRoughnessTextureIndex), double(tri.emissiveTextureIndex),
                tri.attenuation[0], tri.attenuation[1], tri.attenuation[2], tri.attenuationDistance, double(tri.thinSurface)}];
        std::shared_ptr<Material> mat = shared ? *shared : nullptr;
        if (!mat) {
            mat = std::make_shared<PbrMaterial>(
                Vec3(tri.albedo[0], tri.albedo[1], tri.albedo[2]), tri.metallic, tri.roughness, emission,
                tri.transmission, tri.ior, getTex(tri.baseColorTextureIndex),
                getTex(tri.metallicRoughnessTextureIndex), getTex(tri.emissiveTextureIndex),
                Vec3(tri.attenuation[0], tri.attenuation[1], tri.attenuation[2]),
                tri.attenuationDistance, tri.thinSurface);
            if (shared) *shared = mat;
        }
        const Vec3 cross = glm::cross(v1 - v0, v2 - v0);
        const double twiceArea = glm::length(cross);
        const bool sampledEmitter = twiceArea > 0.0 && glm::any(glm::greaterThan(emission, Vec3(0.0)));
        if (sampledEmitter) {
            totalArea += 0.5 * twiceArea;
            emitters.push_back({v0, v1 - v0, v2 - v0, cross / twiceArea, uv0, uv1, uv2, mat, totalArea});
        }
        std::shared_ptr<SurfaceDetail> detail;
        const Vec3 n0(tri.n0[0], tri.n0[1], tri.n0[2]), n1(tri.n1[0], tri.n1[1], tri.n1[2]), n2(tri.n2[0], tri.n2[1], tri.n2[2]);
        const bool smooth = glm::dot(n0, n0) > 0.0 && glm::dot(n1, n1) > 0.0 && glm::dot(n2, n2) > 0.0;
        const auto normalMap = getTex(tri.normalTextureIndex);
        if (twiceArea > 0.0 && (smooth || normalMap)) {
            const Vec3 face = cross / twiceArea;
            detail = std::make_shared<SurfaceDetail>();
            detail->n0 = smooth ? glm::normalize(n0) : face;
            detail->n1 = smooth ? glm::normalize(n1) : face;
            detail->n2 = smooth ? glm::normalize(n2) : face;
            const glm::dvec2 d1 = uv1 - uv0, d2 = uv2 - uv0;
            const double det = d1.x * d2.y - d2.x * d1.y;
            if (normalMap && std::abs(det) > 1e-20) {
                detail->tangent   = ((v1 - v0) * d2.y - (v2 - v0) * d1.y) / det;
                detail->bitangent = ((v2 - v0) * d1.x - (v1 - v0) * d2.x) / det;
                detail->normalMap = normalMap;
                detail->normalScale = tri.normalScale;
            }
        }
        flat.add(std::make_shared<Triangle>(v0, v1, v2, std::move(mat), uv0, uv1, uv2, sampledEmitter, std::move(detail)));
    }

    // Point clouds are objects of the same scene: one hittable each, the points themselves behind the cloud's own BVH.
    for (const auto& cloud : pointClouds) {
        if (!cloud.data || cloud.data->count() == 0) continue;
        auto mat = std::make_shared<PbrMaterial>(Vec3(1.0), cloud.metallic, cloud.roughness, Vec3(0.0), 0.0, 1.5);
        flat.add(std::make_shared<PointCloudHittable>(cloud, std::move(mat)));
    }
    if (!pointClouds.empty() && !settings.quiet) {
        size_t points = 0;
        for (const auto& cloud : pointClouds) if (cloud.data) points += cloud.data->count();
        std::cout << "  + " << pointClouds.size() << " point cloud(s), " << points << " points (analytic spheres)" << std::endl;
    }

    const BvhHittableList world(flat.objects());
    const Camera camera(
        Vec3(cam.lookFrom[0], cam.lookFrom[1], cam.lookFrom[2]),
        Vec3(cam.lookAt[0],   cam.lookAt[1],   cam.lookAt[2]),
        Vec3(cam.up[0],       cam.up[1],        cam.up[2]),
        cam.fovDeg,
        static_cast<double>(settings.width) / settings.height);

    std::atomic<bool> incomplete{false};
    std::atomic<bool> invalidDielectric{false};
    std::string mediumError;
    Volume::MediumMarch mediumMarch;mediumMarch.ambient=settings.mediumAmbient;
    if(settings.medium&&!settings.medium->validate(mediumMarch,mediumError))return false;
    renderRowsParallel(output, camera, settings.width, settings.height,
                        settings.samplesPerPixel, settings.randomSeed,
                        [&](const Ray& ray, Random& random) {
                            return traceGltf(ray, world, settings.maxDepth, random, lights, emitters, settings, incomplete, invalidDielectric);
                        },
                        settings.cancel, settings.progressRows);
    if (invalidDielectric.load()) {
        if (settings.invalidDielectric) settings.invalidDielectric->store(true);
        else std::cerr << "Nested glass and open or reversed solid glass are unsupported. "
            "Use closed shells with outward-facing normals or thin surfaces for single sheets.\n";
        return false;
    }
    if (incomplete.load() || (settings.cancel && settings.cancel->load())) return false;

    const auto end = std::chrono::steady_clock::now();
    if (!settings.quiet)
        std::cout << "Render complete in "
              << (std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count() / 1000.0)
              << " sec" << std::endl;
    return true;
}

bool renderTriangleScene(const std::vector<RtTriangle>& triangles,
                         const RtCameraSpec&            cam,
                         const RenderSettings&          settings,
                         Graphics::Imageuc&             output)
{
    return renderTriangleSceneWithTextures(triangles, cam, settings, output, {}, {});
}

// ---------------------------------------------------------------------------
// PathTracer class method implementations
// Suppress C4996: class methods intentionally delegate to the free functions
// in the same translation unit — not external deprecated API.
// ---------------------------------------------------------------------------
#pragma warning(push)
#pragma warning(disable: 4996)

PathTracer::PathTracer(const RenderSettings& settings)
    : settings_(settings) {}

void PathTracer::setSettings(const RenderSettings& settings)
{
    settings_ = settings;
}

const RenderSettings& PathTracer::getSettings() const
{
    return settings_;
}

bool PathTracer::render(Graphics::Imageuc& output) const
{
    return renderCornellBox(settings_, output);
}

bool PathTracer::render(const RtCameraSpec& cam, Graphics::Imageuc& output) const
{
    return renderCornellBoxWithCamera(settings_, cam, output);
}

bool PathTracer::render(const std::vector<RtTriangle>& triangles,
                        const RtCameraSpec& cam,
                        Graphics::Imageuc& output) const
{
    return renderTriangleSceneWithTextures(triangles, cam, settings_, output, {}, {});
}

bool PathTracer::render(const std::vector<RtTriangle>& triangles,
                        const RtCameraSpec& cam,
                        Graphics::Imageuc& output,
                        const std::vector<RtTexture>& textures) const
{
    return renderTriangleSceneWithTextures(triangles, cam, settings_, output, textures, {});
}

bool PathTracer::render(const std::vector<RtTriangle>& triangles,
                        const RtCameraSpec& cam,
                        Graphics::Imageuc& output,
                        const std::vector<RtTexture>& textures,
                        const std::vector<RtLight>& lights) const
{
    return renderTriangleSceneWithTextures(triangles, cam, settings_, output, textures, lights);
}

bool PathTracer::render(const std::vector<RtTriangle>& triangles,
                        const RtCameraSpec& cam,
                        Graphics::Imageuc& output,
                        const std::vector<RtTexture>& textures,
                        const std::vector<RtLight>& lights,
                        const std::vector<RtPointCloud>& pointClouds) const
{
    return renderTriangleSceneWithTextures(triangles, cam, settings_, output, textures, lights, pointClouds);
}

SceneRenderResult PathTracer::renderScene(const std::string& scenePath,
                                          Graphics::Imageuc& output) const
{
    // Use fully qualified name to call the free function, not the member function
    return ::Phantom::RayTracer::renderScene(scenePath, output);
}

#pragma warning(pop)

} // namespace Phantom::RayTracer
