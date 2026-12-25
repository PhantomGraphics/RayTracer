#pragma once
// Primitives: triangles (with shading normals), spheres and point clouds. Internal to RayTracerCore.
#include "Materials.h"

namespace Phantom::RayTracer::Tracing {

// ---------------------------------------------------------------------------
// Triangle — Möller–Trumbore ray–triangle intersection
// ---------------------------------------------------------------------------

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

inline Vec3 SurfaceDetail::shadingNormal(double w0, double w1, double w2, double u, double v) const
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

} // namespace Phantom::RayTracer::Tracing
