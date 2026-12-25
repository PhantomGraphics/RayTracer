#include "../pch.h"
#include "Scenes.h"

namespace Phantom::RayTracer::Tracing {

namespace {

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

} // namespace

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

} // namespace Phantom::RayTracer::Tracing
