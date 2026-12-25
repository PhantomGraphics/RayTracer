#pragma once
// Light transport: the sky, next-event estimation and the path integrators. Internal to RayTracerCore.
#include "Shapes.h"

namespace Phantom::RayTracer::Tracing {

struct MeshEmitter {
    Vec3 vertex, edgeU, edgeV, normal;
    glm::dvec2 uv0, uv1, uv2;
    std::shared_ptr<Material> material;
    double cumulativeArea;
};

Vec3 environmentSky(const RtEnvironment& env, const Vec3& dir);

Vec3 gradientSky(const Vec3& dir);

bool shadowRayThroughGlass(const Hittable& world, Vec3 origin, const Vec3& direction, double maxDistance, Vec3& transmittance);

Vec3 sampleDirectLighting(const HitRecord& record, const Hittable& world,
                                  const std::vector<RtLight>& lights, Random& random,
                                  const Volume::MediumScene* medium=nullptr,const std::atomic<bool>* cancel=nullptr,std::atomic<bool>* incomplete=nullptr);

Vec3 sampleMeshLighting(const HitRecord& record, const Hittable& world,
    const std::vector<MeshEmitter>& emitters, Random& random, const GlassMedium* glass,
    const Volume::MediumScene* medium, const std::atomic<bool>* cancel, std::atomic<bool>* incomplete);

Vec3 traceGltf(const Ray& ray, const Hittable& world, int depth, Random& random,
                       const std::vector<RtLight>& lights, const std::vector<MeshEmitter>& emitters,
                       const RenderSettings& settings, std::atomic<bool>& incomplete,
                       std::atomic<bool>& invalidDielectric, bool primary = true);

Vec3 trace(const Ray& ray, const Hittable& world, int depth, Random& random,
    const Vec3& background = Vec3(0.0));

} // namespace Phantom::RayTracer::Tracing
