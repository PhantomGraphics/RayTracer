#pragma once
// Rays, hit records and the containers of hittable objects. Internal to RayTracerCore.
#include "Sampling.h"
#include "CGLib/Space/Core/BVH.h"

namespace Phantom::RayTracer::Tracing {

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

} // namespace Phantom::RayTracer::Tracing
