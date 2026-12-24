#pragma once

#include "PointCloudScene.h"
#include "../../CGLib/Graphics/Core/Image.h"
#include "../../CGLib/Math/Core/Vector3d.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace Phantom::Volume { class MediumScene; }

namespace Phantom::RayTracer {

// An equirectangular HDR panorama (row 0 = zenith, u = atan2(z, x) / 2pi + 0.5, the same mapping the viewport's environment
// uses) that replaces the gradient sky: rays that leave the scene return its radiance times `intensity`, so it lights the
// scene through indirect bounces and is what the camera sees behind it when `background` is set (otherwise the camera sees
// the gradient and only the bounces see the panorama).
struct RtEnvironment {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;   // width * height * 3, linear
    double intensity = 1.0;
    bool background = true;
    bool valid() const { return width > 0 && height > 0 && rgb.size() >= static_cast<size_t>(width) * height * 3; }
};

struct RenderSettings {
    int width = 256;
    int height = 256;
    int samplesPerPixel = 12;
    int maxDepth = 8;
    std::uint32_t randomSeed = 20260413u;
    bool quiet = false;  // no progress / timing output (interactive viewports render many small passes)
    // Optional controls of a long render (the caller owns the objects; they must outlive the call).
    const std::atomic<bool>* cancel = nullptr;  // set to true to stop early: render() then returns false
    std::atomic<int>* progressRows = nullptr;   // number of finished image rows
    const RtEnvironment* environment = nullptr; // optional panorama sky for triangle-scene renders (the caller owns it)
    const Volume::MediumScene* medium = nullptr; // immutable density snapshot; explicit lights are installed by the caller
    std::atomic<bool>* invalidDielectric = nullptr; // set when a ray encounters unsupported dielectric geometry
    float mediumAmbient = 0; // constant isotropic environment source (single scattering approximation)
};

struct RtCameraSpec {
    double lookFrom[3] = {278.0, 278.0, -800.0};
    double lookAt[3]   = {278.0, 278.0,    0.0};
    double up[3]       = {  0.0,   1.0,    0.0};
    double fovDeg      = 40.0;
};

// Texture image data passed alongside triangles. pixels is always RGBA 8-bit.
struct RtTexture {
    std::vector<std::uint8_t> pixels;
    int width    = 0;
    int height   = 0;
    int channels = 4;
};

// A light imported from a glTF KHR_lights_punctual node (see GltfSceneBuilder::buildFromGltf()).
// Spot lights are not modeled -- their cone falls back to an omnidirectional Point light.
// `intensity` is expected to already be converted into the path tracer's unitless radiance
// scale by the caller (GltfSceneBuilder divides the glTF photometric intensity by the same
// 683 lm/W luminous-efficacy constant Universe's Rendering/GltfRenderer.cpp uses, so a scene
// lit by the same glTF file receives comparable light energy in both renderers).
struct RtLight {
    enum class Type { Directional, Point, Spot, Area };
    Type   type         = Type::Directional;
    double position[3]  = {0.0, 0.0, 0.0};   // Point / Spot
    double direction[3] = {0.0, -1.0, 0.0};  // Directional / Spot: direction the light travels
    double color[3]     = {1.0, 1.0, 1.0};
    double intensity    = 1.0;
    // Spot only: cone half-angles in radians. Full intensity inside innerAngle, smoothstep to zero at outerAngle.
    double innerAngle   = 0.6;
    double outerAngle   = 0.7853981634;
    // Area only: a one-sided rectangle centred on `position`, emitting along `direction`. halfU / halfV are the half-width /
    // half-height axes in world space. `intensity` is the point-light-equivalent intensity (a point on the rectangle emits
    // intensity * cos(angle to the direction) / distance^2); the light is sampled at one random point per shading.
    double halfU[3]     = {0.5, 0.0, 0.0};
    double halfV[3]     = {0.0, 0.0, 0.5};
};

struct RtTriangle {
    double v0[3]       = {0.0, 0.0, 0.0};
    double v1[3]       = {0.0, 0.0, 0.0};
    double v2[3]       = {0.0, 0.0, 0.0};
    double albedo[3]   = {0.8, 0.8, 0.8};
    double metallic    = 0.0;
    double roughness   = 0.5;
    double emission[3] = {0.0, 0.0, 0.0};

    // Per-vertex UV coordinates (texture space)
    double uv0[2] = {0.0, 0.0};
    double uv1[2] = {0.0, 0.0};
    double uv2[2] = {0.0, 0.0};

    // Vertex normals for smooth shading; all zero = the face normal.
    double n0[3]       = {0.0, 0.0, 0.0};
    double n1[3]       = {0.0, 0.0, 0.0};
    double n2[3]       = {0.0, 0.0, 0.0};
    double normalScale = 1.0; // multiplies X and Y of the normal map (tangent space, +Y towards the top of the image)

    // Indices into the RtTexture array passed to render(). -1 = no texture.
    int baseColorTextureIndex         = -1;
    int metallicRoughnessTextureIndex = -1;
    int normalTextureIndex            = -1;
    int emissiveTextureIndex          = -1;

    double transmission = 0.0;
    double ior = 1.5;
    double attenuation[3] = {1.0, 1.0, 1.0};
    double attenuationDistance = 0.0; // zero disables absorption
    bool thinSurface = false;
};

struct SceneRenderResult {
    bool        ok = false;
    std::string outputPath;
    std::string error;
};

// ---------------------------------------------------------------------------
// PathTracer — class-based ray tracer API
// ---------------------------------------------------------------------------
class PathTracer {
public:
    explicit PathTracer(const RenderSettings& settings = {});

    void                 setSettings(const RenderSettings& settings);
    const RenderSettings& getSettings() const;

    // Render Cornell Box with default camera
    bool render(Graphics::Imageuc& output) const;

    // Render Cornell Box with custom camera
    bool render(const RtCameraSpec& cam, Graphics::Imageuc& output) const;

    // Render a triangle scene (e.g. from glTF)
    bool render(const std::vector<RtTriangle>& triangles,
                const RtCameraSpec& cam,
                Graphics::Imageuc& output) const;

    // Render a triangle scene with texture data
    bool render(const std::vector<RtTriangle>& triangles,
                const RtCameraSpec& cam,
                Graphics::Imageuc& output,
                const std::vector<RtTexture>& textures) const;

    // Render a triangle scene with texture data and explicit (KHR_lights_punctual) lights.
    // Lights are evaluated via next-event estimation against each surface's diffuse lobe only
    // (see PbrMaterial::directLightBRDF() in PathTracer.cpp) -- indirect/GI lighting and
    // emissive-triangle lighting are unaffected and still work exactly as before.
    bool render(const std::vector<RtTriangle>& triangles,
                const RtCameraSpec& cam,
                Graphics::Imageuc& output,
                const std::vector<RtTexture>& textures,
                const std::vector<RtLight>& lights) const;

    // The same, plus point clouds: every point is an analytic sphere (an ellipsoid under a non-uniform scale) found through a BVH over
    // the points, never expanded into triangles. Point clouds are objects of the scene like the triangles: lights, shadows, reflections
    // and occlusion between points and meshes all apply. Empty clouds are skipped.
    bool render(const std::vector<RtTriangle>& triangles,
                const RtCameraSpec& cam,
                Graphics::Imageuc& output,
                const std::vector<RtTexture>& textures,
                const std::vector<RtLight>& lights,
                const std::vector<RtPointCloud>& pointClouds) const;

    // Load and render a .cscene JSON file
    SceneRenderResult renderScene(const std::string& scenePath,
                                  Graphics::Imageuc& output) const;

private:
    RenderSettings settings_;
};

// ---------------------------------------------------------------------------
// Legacy free functions (deprecated — prefer PathTracer class)
// ---------------------------------------------------------------------------
[[deprecated("Use PathTracer::render() instead")]]
bool renderCornellBox(const RenderSettings& settings, Graphics::Imageuc& output);

[[deprecated("Use PathTracer::render(cam, output) instead")]]
bool renderCornellBoxWithCamera(const RenderSettings& settings,
                                const RtCameraSpec& cam,
                                Graphics::Imageuc& output);

[[deprecated("Use PathTracer::render(triangles, cam, output) instead")]]
bool renderTriangleScene(const std::vector<RtTriangle>& triangles,
                         const RtCameraSpec& cam,
                         const RenderSettings& settings,
                         Graphics::Imageuc& output);

[[deprecated("Use PathTracer::renderScene() instead")]]
SceneRenderResult renderScene(const std::string& scenePath, Graphics::Imageuc& output);

} // namespace Phantom::RayTracer
