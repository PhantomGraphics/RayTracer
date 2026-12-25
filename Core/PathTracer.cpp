#include "pch.h"
#include "PathTracer.h"
#include "Tracing/Integrator.h"
#include "Tracing/Scenes.h"
#include "CGLib/Volume/Core/MediumScene.h"

#include <array>

namespace Phantom::RayTracer {

using namespace Tracing;

namespace {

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
