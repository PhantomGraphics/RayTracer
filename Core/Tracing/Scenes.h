#pragma once
// Builds the renderable world of a scene description and of the built-in Cornell box. Internal to RayTracerCore.
#include "Shapes.h"
#include "../../SceneIO/SceneLoader.h"

namespace Phantom::RayTracer::Tracing {

HittableList buildSceneWorld(const SceneIO::SceneDescription& scene);
HittableList buildCornellBox();

} // namespace Phantom::RayTracer::Tracing
