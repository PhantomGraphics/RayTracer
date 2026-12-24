#pragma once

#include "../Core/PathTracer.h"

#include <optional>
#include <string>
#include <vector>

// Reads a .cscene JSON file into plain data. This is the only part of RayTracerCore that knows about JSON; PathTracer
// turns the description into its own materials and primitives.
namespace Phantom::RayTracer::SceneIO {

using Vec3 = Math::Vector3dd;

struct MaterialDescription {
    enum class Type { Lambertian, DiffuseLight, Pbr };
    std::string name;
    Type   type         = Type::Lambertian;
    Vec3   color        = Vec3(0.8);  // albedo, or the emitted radiance of a DiffuseLight
    // Pbr only
    double metallic     = 0.0;
    double roughness    = 0.5;
    Vec3   emission     = Vec3(0.0);
    double transmission = 0.0;
    double ior          = 1.5;
};

struct ObjectDescription {
    enum class Type { Quad, Sphere, Box };
    Type        type = Type::Quad;
    std::string material;  // empty or unknown names are resolved by the renderer
    Vec3        a = Vec3(0.0);  // Quad: q, Sphere: center, Box: min
    Vec3        b = Vec3(0.0);  // Quad: u, Box: max
    Vec3        c = Vec3(0.0);  // Quad: v
    double      radius = 0.0;   // Sphere
};

struct SceneDescription {
    RenderSettings                   settings;
    std::string                      outputPath = "output.png";
    Vec3                             background = Vec3(0.0);
    RtCameraSpec                     camera;
    std::vector<MaterialDescription> materials;  // file order; a later entry replaces an earlier one of the same name
    std::vector<ObjectDescription>   objects;    // file order
};

// Returns nullopt when the file cannot be opened or is not valid JSON. Unknown material and object types are skipped.
std::optional<SceneDescription> loadScene(const std::string& path);

} // namespace Phantom::RayTracer::SceneIO
