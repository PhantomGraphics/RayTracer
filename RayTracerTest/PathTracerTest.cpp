#include "pch.h"
#include "../Core/PathTracer.h"
#include "CGLib/Volume/Core/MediumScene.h"

TEST(PathTracer, MediumAbsorptionAndCancellation)
{
    using namespace Phantom;
    Volume::MediumScene medium;std::string error;
    Math::Matrix4df matrix(1);matrix[3]=Math::Vector4df(-.5f,-.5f,-.5f,1);
    ASSERT_TRUE(medium.add(Volume::ScalarGrid3d({1,1,1},1),matrix,{1,1,0,0},error));
    RayTracer::RenderSettings settings;settings.width=4;settings.height=4;settings.samplesPerPixel=1;settings.maxDepth=1;settings.quiet=true;settings.medium=&medium;
    RayTracer::RtEnvironment white;white.width=white.height=1;white.rgb={1,1,1};settings.environment=&white;
    RayTracer::RtCameraSpec camera;camera.lookFrom[0]=camera.lookFrom[1]=0;camera.lookFrom[2]=2;
    camera.lookAt[0]=camera.lookAt[1]=camera.lookAt[2]=0;camera.fovDeg=.01;
    Graphics::Imageuc image;ASSERT_TRUE(RayTracer::PathTracer(settings).render({},camera,image));
    EXPECT_NEAR(image.getValues()[0],255.999*std::exp(-.5),2);
    std::atomic<bool> cancel{true};settings.cancel=&cancel;
    EXPECT_FALSE(RayTracer::PathTracer(settings).render({},camera,image));
}

namespace {
using namespace Phantom;
using namespace Phantom::RayTracer;

RtTriangle glassFace(double z, bool positiveNormal)
{
    RtTriangle face;
    face.v0[0] = -100.0;
    face.v0[1] = -100.0;
    face.v1[0] = 100.0;
    face.v1[1] = -100.0;
    face.v2[1] = 100.0;
    face.v0[2] = face.v1[2] = face.v2[2] = z;
    if (!positiveNormal) {
        std::swap(face.v1[0], face.v2[0]);
        std::swap(face.v1[1], face.v2[1]);
    }
    face.transmission = 1.0;
    face.albedo[0] = face.albedo[1] = face.albedo[2] = 0.0;
    return face;
}

struct GlassFixture {
    RtEnvironment furnace{1, 1, {1, 1, 1}};
    RenderSettings settings;
    RtCameraSpec camera;

    GlassFixture()
    {
        settings.width = settings.height = 4;
        settings.samplesPerPixel = 2048;
        settings.maxDepth = 12;
        settings.environment = &furnace;
        settings.quiet = true;
        camera.lookFrom[0] = camera.lookFrom[1] = 0.0;
        camera.lookFrom[2] = 3.0;
        camera.lookAt[0] = camera.lookAt[1] = camera.lookAt[2] = 0.0;
        camera.fovDeg = 0.01;
    }
};
}

TEST(PathTracer, ThinGlassInWhiteFurnace)
{
    GlassFixture fixture;
    auto face = glassFace(0.0, true);
    face.thinSurface = true;
    face.attenuation[0] = 0.0;
    face.attenuationDistance = 1.0;
    Graphics::Imageuc image;
    ASSERT_TRUE(PathTracer(fixture.settings).render({face}, fixture.camera, image));
    EXPECT_GE(image.getValues()[0], 254);
}

TEST(PathTracer, SolidGlassInWhiteFurnace)
{
    GlassFixture fixture;
    Graphics::Imageuc image;
    ASSERT_TRUE(PathTracer(fixture.settings).render(
        {glassFace(1.0, true), glassFace(0.0, false)}, fixture.camera, image));
    EXPECT_GE(image.getValues()[0], 254);
}

TEST(PathTracer, IndexMatchedGlassAbsorbsByTravelDistance)
{
    GlassFixture fixture;
    fixture.settings.samplesPerPixel = 4;
    fixture.camera.lookAt[0] = 2.25; // cos(incidence) = 0.8
    const auto renderSlab = [&](double thickness) {
        auto front = glassFace(1.0, true);
        auto back = glassFace(1.0 - thickness, false);
        for (auto* face : {&front, &back}) {
            face->ior = 1.0;
            face->attenuation[0] = 0.5;
            face->attenuation[2] = 0.0;
            face->attenuationDistance = 1.0;
        }
        Graphics::Imageuc image;
        if (!PathTracer(fixture.settings).render({front, back}, fixture.camera, image)) {
            ADD_FAILURE() << "Glass slab failed to render";
            return 0.0;
        }
        EXPECT_GE(image.getValues()[1], 254);
        EXPECT_EQ(image.getValues()[2], 0);
        const double encoded = image.getValues()[0] / 255.0;
        return encoded * encoded;
    };
    const double once = renderSlab(1.0);
    EXPECT_NEAR(once, std::pow(0.5, 1.0 / 0.8), 0.01);
    EXPECT_NEAR(renderSlab(2.0), once * once, 0.01);
}

TEST(PathTracer, TotalInternalReflectionAboveCriticalAngle)
{
    GlassFixture fixture;
    fixture.settings.maxDepth = 2;
    fixture.camera.lookFrom[2] = 0.0;
    fixture.camera.lookAt[2] = 1.0;
    const auto front = glassFace(1.0, true);
    const auto back = glassFace(-1.0, false);
    Graphics::Imageuc image;

    // tan(30 degrees) is below the critical angle (about 41.8 degrees for IOR 1.5).
    fixture.camera.lookAt[0] = 0.57735;
    ASSERT_TRUE(PathTracer(fixture.settings).render({front, back}, fixture.camera, image));
    EXPECT_GT(image.getValues()[0], 220);

    fixture.camera.lookAt[0] = 1.0;
    ASSERT_TRUE(PathTracer(fixture.settings).render({front, back}, fixture.camera, image));
    EXPECT_EQ(image.getValues()[0], 0);
}

TEST(PathTracer, NestedSolidGlassReportsDiagnostic)
{
    GlassFixture fixture;
    fixture.settings.samplesPerPixel = 1;
    std::atomic<bool> invalid{false};
    fixture.settings.invalidDielectric = &invalid;
    auto outer = glassFace(1.0, true);
    auto inner = glassFace(0.5, true);
    outer.ior = inner.ior = 1.0;
    Graphics::Imageuc image;
    EXPECT_FALSE(PathTracer(fixture.settings).render({outer, inner}, fixture.camera, image));
    EXPECT_TRUE(invalid.load());
}

// ---------------------------------------------------------------------------
// Group 1: Struct default values
// ---------------------------------------------------------------------------

TEST(RenderSettingsTest, DefaultValues)
{
    Phantom::RayTracer::RenderSettings s;
    EXPECT_EQ(s.width,          256);
    EXPECT_EQ(s.height,         256);
    EXPECT_EQ(s.samplesPerPixel, 12);
    EXPECT_EQ(s.maxDepth,         8);
}

TEST(RtCameraSpecTest, DefaultValues)
{
    Phantom::RayTracer::RtCameraSpec cam;
    EXPECT_DOUBLE_EQ(cam.lookFrom[0], 278.0);
    EXPECT_DOUBLE_EQ(cam.lookFrom[1], 278.0);
    EXPECT_DOUBLE_EQ(cam.lookFrom[2], -800.0);
    EXPECT_DOUBLE_EQ(cam.lookAt[0],  278.0);
    EXPECT_DOUBLE_EQ(cam.lookAt[1],  278.0);
    EXPECT_DOUBLE_EQ(cam.lookAt[2],    0.0);
    EXPECT_DOUBLE_EQ(cam.up[1],        1.0);
    EXPECT_DOUBLE_EQ(cam.fovDeg,      40.0);
}

TEST(RtTextureTest, DefaultValues)
{
    Phantom::RayTracer::RtTexture tex;
    EXPECT_EQ(tex.width,    0);
    EXPECT_EQ(tex.height,   0);
    EXPECT_EQ(tex.channels, 4);
    EXPECT_TRUE(tex.pixels.empty());
}

TEST(RtTextureTest, PixelStorage)
{
    Phantom::RayTracer::RtTexture tex;
    tex.width    = 2;
    tex.height   = 2;
    tex.channels = 4;
    // 2x2: red, green, blue, yellow
    tex.pixels = {
        255, 0,   0,   255,
        0,   255, 0,   255,
        0,   0,   255, 255,
        255, 255, 0,   255
    };
    EXPECT_EQ(tex.pixels.size(), 16u);
    EXPECT_EQ(tex.pixels[0], 255); // R of pixel (0,0)
    EXPECT_EQ(tex.pixels[4], 0);   // R of pixel (1,0)
}

TEST(RtTriangleTest, DefaultValues)
{
    Phantom::RayTracer::RtTriangle tri;
    EXPECT_DOUBLE_EQ(tri.albedo[0],  0.8);
    EXPECT_DOUBLE_EQ(tri.albedo[1],  0.8);
    EXPECT_DOUBLE_EQ(tri.albedo[2],  0.8);
    EXPECT_DOUBLE_EQ(tri.metallic,   0.0);
    EXPECT_DOUBLE_EQ(tri.roughness,  0.5);
    EXPECT_DOUBLE_EQ(tri.emission[0], 0.0);
}

TEST(RtTriangleTest, UVDefaultValues)
{
    Phantom::RayTracer::RtTriangle tri;
    EXPECT_DOUBLE_EQ(tri.uv0[0], 0.0);
    EXPECT_DOUBLE_EQ(tri.uv0[1], 0.0);
    EXPECT_DOUBLE_EQ(tri.uv1[0], 0.0);
    EXPECT_DOUBLE_EQ(tri.uv1[1], 0.0);
    EXPECT_DOUBLE_EQ(tri.uv2[0], 0.0);
    EXPECT_DOUBLE_EQ(tri.uv2[1], 0.0);
    EXPECT_EQ(tri.baseColorTextureIndex,         -1);
    EXPECT_EQ(tri.metallicRoughnessTextureIndex, -1);
    EXPECT_EQ(tri.normalTextureIndex,            -1);
    EXPECT_EQ(tri.emissiveTextureIndex,          -1);
}

// ---------------------------------------------------------------------------
// Group 2: PathTracer class construction and settings
// ---------------------------------------------------------------------------

TEST(PathTracerTest, ConstructWithDefaultSettings)
{
    Phantom::RayTracer::PathTracer tracer;
    const auto& s = tracer.getSettings();
    EXPECT_EQ(s.width,  256);
    EXPECT_EQ(s.height, 256);
}

TEST(PathTracerTest, ConstructWithCustomSettings)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 128;
    settings.height         = 64;
    settings.samplesPerPixel = 4;
    settings.maxDepth       = 3;

    Phantom::RayTracer::PathTracer tracer(settings);
    const auto& s = tracer.getSettings();
    EXPECT_EQ(s.width,           128);
    EXPECT_EQ(s.height,           64);
    EXPECT_EQ(s.samplesPerPixel,   4);
    EXPECT_EQ(s.maxDepth,          3);
}

TEST(PathTracerTest, SetAndGetSettings)
{
    Phantom::RayTracer::PathTracer tracer;

    Phantom::RayTracer::RenderSettings settings;
    settings.width  = 512;
    settings.height = 512;
    tracer.setSettings(settings);

    EXPECT_EQ(tracer.getSettings().width,  512);
    EXPECT_EQ(tracer.getSettings().height, 512);
}

// ---------------------------------------------------------------------------
// Group 3: Rendering (low resolution for speed)
// ---------------------------------------------------------------------------
/*
TEST(PathTracerTest, RenderCornellBoxSmall)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 32;
    settings.height         = 32;
    settings.samplesPerPixel = 1;
    settings.maxDepth       = 2;

    Phantom::RayTracer::PathTracer tracer(settings);
    Phantom::Graphics::Imageuc output;
    const bool ok = tracer.render(output);

    EXPECT_TRUE(ok);
    EXPECT_EQ(output.getWidth(),  32);
    EXPECT_EQ(output.getHeight(), 32);
}

TEST(PathTracerTest, RenderCornellBoxWithCamera)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 32;
    settings.height         = 32;
    settings.samplesPerPixel = 1;
    settings.maxDepth       = 2;

    Phantom::RayTracer::RtCameraSpec cam;
    // default camera spec (Cornell Box view)

    Phantom::RayTracer::PathTracer tracer(settings);
    Phantom::Graphics::Imageuc output;
    const bool ok = tracer.render(cam, output);

    EXPECT_TRUE(ok);
    EXPECT_EQ(output.getWidth(),  32);
    EXPECT_EQ(output.getHeight(), 32);
}
*/
TEST(PathTracerTest, RenderSingleTriangle)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 16;
    settings.height         = 16;
    settings.samplesPerPixel = 1;
    settings.maxDepth       = 2;

    Phantom::RayTracer::RtTriangle tri;
    tri.v0[0] = -100.0; tri.v0[1] = -100.0; tri.v0[2] = 0.0;
    tri.v1[0] =  100.0; tri.v1[1] = -100.0; tri.v1[2] = 0.0;
    tri.v2[0] =    0.0; tri.v2[1] =  100.0; tri.v2[2] = 0.0;
    tri.albedo[0] = 1.0; tri.albedo[1] = 0.5; tri.albedo[2] = 0.0;

    Phantom::RayTracer::RtCameraSpec cam;
    cam.lookFrom[0] = 0.0; cam.lookFrom[1] = 0.0; cam.lookFrom[2] = -500.0;
    cam.lookAt[0]   = 0.0; cam.lookAt[1]   = 0.0; cam.lookAt[2]   =    0.0;
    cam.up[0] = 0.0; cam.up[1] = 1.0; cam.up[2] = 0.0;
    cam.fovDeg = 45.0;

    Phantom::RayTracer::PathTracer tracer(settings);
    Phantom::Graphics::Imageuc output;
    const bool ok = tracer.render({tri}, cam, output);

    EXPECT_TRUE(ok);
    EXPECT_EQ(output.getWidth(),  16);
    EXPECT_EQ(output.getHeight(), 16);
}

TEST(PathTracerTest, RenderEmptyTriangleScene)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 16;
    settings.height         = 16;
    settings.samplesPerPixel = 1;
    settings.maxDepth       = 2;

    Phantom::RayTracer::RtCameraSpec cam;
    Phantom::RayTracer::PathTracer tracer(settings);
    Phantom::Graphics::Imageuc output;

    // Empty triangle list should not crash and should produce a sky image
    const bool ok = tracer.render({}, cam, output);

    EXPECT_TRUE(ok);
    EXPECT_EQ(output.getWidth(),  16);
    EXPECT_EQ(output.getHeight(), 16);
}

TEST(PathTracerTest, RenderWithTexturesDoesNotCrash)
{
    Phantom::RayTracer::RenderSettings settings;
    settings.width          = 8;
    settings.height         = 8;
    settings.samplesPerPixel = 1;
    settings.maxDepth       = 2;

    Phantom::RayTracer::RtTriangle tri;
    tri.v0[0] = -1.0; tri.v0[1] = -1.0; tri.v0[2] = 0.0;
    tri.v1[0] =  1.0; tri.v1[1] = -1.0; tri.v1[2] = 0.0;
    tri.v2[0] =  0.0; tri.v2[1] =  1.0; tri.v2[2] = 0.0;
    tri.uv0[0] = 0.0; tri.uv0[1] = 0.0;
    tri.uv1[0] = 1.0; tri.uv1[1] = 0.0;
    tri.uv2[0] = 0.5; tri.uv2[1] = 1.0;
    tri.baseColorTextureIndex = 0;

    Phantom::RayTracer::RtTexture tex;
    tex.width = 2; tex.height = 2; tex.channels = 4;
    tex.pixels = { 255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,0,255 };

    Phantom::RayTracer::RtCameraSpec cam;
    cam.lookFrom[0] = 0.0; cam.lookFrom[1] = 0.0; cam.lookFrom[2] = -5.0;
    cam.lookAt[0]   = 0.0; cam.lookAt[1]   = 0.0; cam.lookAt[2]   =  0.0;
    cam.fovDeg = 45.0;

    Phantom::RayTracer::PathTracer tracer(settings);
    Phantom::Graphics::Imageuc output;
    const bool ok = tracer.render({tri}, cam, output, {tex});

    EXPECT_TRUE(ok);
    EXPECT_EQ(output.getWidth(),  8);
    EXPECT_EQ(output.getHeight(), 8);
}

TEST(PathTracerTest, InvalidSettingsReturnFalse)
{
    Phantom::RayTracer::RenderSettings bad;
    bad.width          = -1;
    bad.samplesPerPixel = 0;

    Phantom::RayTracer::PathTracer tracer(bad);
    Phantom::Graphics::Imageuc output;
    EXPECT_FALSE(tracer.render(output));
}

// ---------------------------------------------------------------------------
// Group 4: renderScene file I/O
// (Working directory is set to $(SolutionDir)RayTracer\ via post-build copy)
// ---------------------------------------------------------------------------

/*
TEST(PathTracerTest, RenderSceneValidFile)
{
    Phantom::RayTracer::PathTracer tracer;
    Phantom::Graphics::Imageuc output;

    // cornell_box.cscene is copied to the output directory by post-build event
    const auto result = tracer.renderScene("cornell_box.cscene", output);
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.outputPath.empty());
}
*/

TEST(PathTracerTest, RenderSceneInvalidPath)
{
    Phantom::RayTracer::PathTracer tracer;
    Phantom::Graphics::Imageuc output;

    const auto result = tracer.renderScene("nonexistent_scene.cscene", output);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
}

// ---------------------------------------------------------------------------
// Test runner entry point
// ---------------------------------------------------------------------------

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

// A lamp on the far side of a glass slab must still light a diffuse floor: shadow rays pass through solid glass (shadowRayThroughGlass).
TEST(PathTracer, EmitterBehindClearGlassStillLightsDiffuseSurface)
{
    GlassFixture fixture;
    RtEnvironment black{1, 1, {0, 0, 0}};
    fixture.settings.environment = &black;
    fixture.settings.samplesPerPixel = 256;
    fixture.settings.maxDepth = 4;
    auto floor = glassFace(0.0, true);
    floor.transmission = 0.0;
    floor.albedo[0] = floor.albedo[1] = floor.albedo[2] = 1.0;
    floor.roughness = 1.0;
    RtTriangle lamp;
    lamp.v0[0] = 1.0; lamp.v0[1] = -1.0; lamp.v0[2] = 2.5;
    lamp.v1[0] = 3.0; lamp.v1[1] = -1.0; lamp.v1[2] = 2.5;
    lamp.v2[0] = 2.0; lamp.v2[1] = 1.0;  lamp.v2[2] = 2.5;
    lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 20.0;
    lamp.albedo[0] = lamp.albedo[1] = lamp.albedo[2] = 0.0;
    const auto centre = [&](const std::vector<RtTriangle>& scene) {
        Graphics::Imageuc image;
        EXPECT_TRUE(PathTracer(fixture.settings).render(scene, fixture.camera, image));
        return double(image.getValues()[0]);
    };
    const double open = centre({floor, lamp});
    auto front = glassFace(1.0, true);
    auto back = glassFace(0.5, false);
    for (auto* face : {&front, &back}) face->ior = 1.0;
    const double glazed = centre({floor, lamp, front, back});
    ASSERT_GT(open, 20.0);
    EXPECT_GT(glazed, open * 0.75) << "open=" << open;
    EXPECT_LT(glazed, open * 1.05) << "open=" << open;
}

namespace {
// A closed box (12 triangles, outward normals) made of glass.
void appendGlassBox(std::vector<Phantom::RayTracer::RtTriangle>& out, const double c[3], const double h[3])
{
    using Phantom::RayTracer::RtTriangle;
    const auto corner = [&](int i, double* p) { p[0] = c[0] + ((i & 1) ? h[0] : -h[0]); p[1] = c[1] + ((i & 2) ? h[1] : -h[1]); p[2] = c[2] + ((i & 4) ? h[2] : -h[2]); };
    // Quads as corner indices, counter-clockwise seen from outside.
    const int quads[6][4] = { {0,2,3,1}, {4,5,7,6}, {0,1,5,4}, {2,6,7,3}, {0,4,6,2}, {1,3,7,5} };
    for (const auto& q : quads)
        for (int part = 0; part < 2; ++part) {
            const int t[3] = { q[0], q[part == 0 ? 1 : 2], q[part == 0 ? 2 : 3] };
            RtTriangle tri;
            corner(t[0], tri.v0); corner(t[1], tri.v1); corner(t[2], tri.v2);
            tri.transmission = 1.0; tri.ior = 1.5; tri.albedo[0] = tri.albedo[1] = tri.albedo[2] = 1.0;
            out.push_back(tri);
        }
}
}

// Many camera and bounce rays through a large thin slab must never be mistaken for nested or open glass.
TEST(PathTracer, ThinGlassSlabOverFloorRendersWithoutDielectricDiagnostic)
{
    GlassFixture fixture;
    fixture.settings.width = 160; fixture.settings.height = 90;
    fixture.settings.samplesPerPixel = 64; fixture.settings.maxDepth = 8;
    fixture.camera.lookFrom[0] = 0.0; fixture.camera.lookFrom[1] = 2.0; fixture.camera.lookFrom[2] = 6.0;
    fixture.camera.lookAt[0] = 0.0; fixture.camera.lookAt[1] = 0.8; fixture.camera.lookAt[2] = 0.0;
    fixture.camera.fovDeg = 40.0;
    std::vector<RtTriangle> scene;
    const double centre[3] = {0.0, 0.9, 0.0}, half[3] = {1.0, 0.7, 0.03};
    appendGlassBox(scene, centre, half);
    for (const bool flip : {false, true}) {
        RtTriangle floor;
        floor.v0[0] = -20; floor.v0[2] = -20; floor.v1[0] = 20; floor.v1[2] = flip ? 20 : -20; floor.v2[0] = flip ? -20 : 20; floor.v2[2] = 20;
        if (flip) { floor.v1[0] = 20; floor.v2[0] = -20; }
        floor.albedo[0] = floor.albedo[1] = floor.albedo[2] = 0.8;
        scene.push_back(floor);
    }
    Graphics::Imageuc image;
    EXPECT_TRUE(PathTracer(fixture.settings).render(scene, fixture.camera, image));
}

// An opaque or glowing part that is only partly inside a glass shell (a lamp poking through a lens) must still render.
TEST(PathTracer, PartStraddlingAGlassShellStillRenders)
{
    for (const double emission : {0.0, 4.0}) {
        GlassFixture fixture;
        fixture.settings.width = 96; fixture.settings.height = 96;
        fixture.settings.samplesPerPixel = 64; fixture.settings.maxDepth = 12;
        fixture.camera.lookFrom[0] = 1.5; fixture.camera.lookFrom[1] = 2.0; fixture.camera.lookFrom[2] = 4.0;
        fixture.camera.fovDeg = 40.0;
        std::vector<RtTriangle> scene;
        const double centre[3] = {0.0, 0.0, 0.0}, half[3] = {1.0, 0.7, 0.5};
        appendGlassBox(scene, centre, half);
        const double partCentre[3] = {0.2, 0.0, 0.5}, partHalf[3] = {0.3, 0.3, 0.3};
        const size_t first = scene.size();
        appendGlassBox(scene, partCentre, partHalf);
        for (size_t i = first; i < scene.size(); ++i) {
            scene[i].transmission = 0.0; scene[i].albedo[0] = scene[i].albedo[1] = scene[i].albedo[2] = 0.8;
            scene[i].emission[0] = scene[i].emission[1] = scene[i].emission[2] = emission;
        }
        Graphics::Imageuc image;
        EXPECT_TRUE(PathTracer(fixture.settings).render(scene, fixture.camera, image)) << "emission " << emission;
    }
}
