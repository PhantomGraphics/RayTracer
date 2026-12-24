#include "SceneLoader.h"

#include "CGLib/ThirdParty/nlohmann/json.hpp"

#include <fstream>

namespace Phantom::RayTracer::SceneIO {

namespace {

using Json = nlohmann::json;

Vec3 toVec3(const Json& j)
{
    return Vec3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
}

void setCameraVector(double (&out)[3], const Json& j)
{
    const Vec3 v = toVec3(j);
    out[0] = v.x; out[1] = v.y; out[2] = v.z;
}

} // namespace

std::optional<SceneDescription> loadScene(const std::string& path)
{
    std::ifstream f(path);
    if (!f.is_open()) return std::nullopt;

    const Json root = Json::parse(f, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) return std::nullopt;

    SceneDescription data;

    // --- render settings ---
    if (root.contains("render")) {
        const auto& r = root["render"];
        if (r.contains("width"))            data.settings.width           = r["width"];
        if (r.contains("height"))           data.settings.height          = r["height"];
        if (r.contains("samples_per_pixel"))data.settings.samplesPerPixel = r["samples_per_pixel"];
        if (r.contains("max_depth"))        data.settings.maxDepth        = r["max_depth"];
        if (r.contains("seed"))             data.settings.randomSeed      = r["seed"].get<std::uint32_t>();
        if (r.contains("output"))           data.outputPath               = r["output"].get<std::string>();
    }

    // --- background ---
    if (root.contains("background")) {
        data.background = toVec3(root["background"]);
    }

    // --- materials ---
    if (root.contains("materials")) {
        for (const auto& m : root["materials"]) {
            MaterialDescription material;
            material.name = m["name"].get<std::string>();
            const std::string type = m["type"];

            if (type == "lambertian") {
                material.type  = MaterialDescription::Type::Lambertian;
                material.color = toVec3(m["albedo"]);
            }
            else if (type == "diffuse_light") {
                material.type  = MaterialDescription::Type::DiffuseLight;
                material.color = toVec3(m["emit"]);
            }
            else if (type == "pbr") {
                material.type = MaterialDescription::Type::Pbr;
                if (m.contains("albedo"))       material.color        = toVec3(m["albedo"]);
                if (m.contains("metallic"))     material.metallic     = m["metallic"].get<double>();
                if (m.contains("roughness"))    material.roughness    = m["roughness"].get<double>();
                if (m.contains("emission"))     material.emission     = toVec3(m["emission"]);
                if (m.contains("transmission")) material.transmission = m["transmission"].get<double>();
                if (m.contains("ior"))          material.ior          = m["ior"].get<double>();
            }
            else {
                continue; // unknown type — skip
            }
            data.materials.push_back(std::move(material));
        }
    }

    // --- objects ---
    if (root.contains("objects")) {
        for (const auto& obj : root["objects"]) {
            ObjectDescription object;
            const std::string type = obj["type"];
            if (obj.contains("material")) object.material = obj["material"].get<std::string>();

            if (type == "quad") {
                object.type = ObjectDescription::Type::Quad;
                object.a = toVec3(obj["q"]);
                object.b = toVec3(obj["u"]);
                object.c = toVec3(obj["v"]);
            }
            else if (type == "sphere") {
                object.type   = ObjectDescription::Type::Sphere;
                object.a      = toVec3(obj["center"]);
                object.radius = obj["radius"].get<double>();
            }
            else if (type == "box") {
                object.type = ObjectDescription::Type::Box;
                object.a = toVec3(obj["min"]);
                object.b = toVec3(obj["max"]);
            }
            else {
                continue; // unknown type — skip
            }
            data.objects.push_back(std::move(object));
        }
    }

    // --- camera --- (RtCameraSpec's defaults are the Cornell box view)
    if (root.contains("camera")) {
        const auto& c = root["camera"];
        if (c.contains("look_from")) setCameraVector(data.camera.lookFrom, c["look_from"]);
        if (c.contains("look_at"))   setCameraVector(data.camera.lookAt, c["look_at"]);
        if (c.contains("up"))        setCameraVector(data.camera.up, c["up"]);
        if (c.contains("fov"))       data.camera.fovDeg = c["fov"].get<double>();
    }

    return data;
}

} // namespace Phantom::RayTracer::SceneIO
