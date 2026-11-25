#pragma once

// Internal Jolt layer definitions. Kept out of the public headers so the
// public Physics API stays free of Jolt types.

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>

namespace vlk {
namespace physics {

// -- Object layers (thin, per-body classification) ---------------------------
inline constexpr JPH::ObjectLayer LAYER_STATIC = 0;
inline constexpr JPH::ObjectLayer LAYER_MOVING = 1;
inline constexpr JPH::ObjectLayer NUM_OBJECT_LAYERS = 2;

// -- Broadphase layers (coarse spatial classification) -----------------------
inline constexpr JPH::BroadPhaseLayer BP_LAYER_STATIC(0);
inline constexpr JPH::BroadPhaseLayer BP_LAYER_MOVING(1);
inline constexpr JPH::uint NUM_BP_LAYERS = 2;

/// Maps object layers onto broadphase layers.
class LayersInterface final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return NUM_BP_LAYERS; }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        switch (layer) {
            case LAYER_STATIC: return BP_LAYER_STATIC;
            case LAYER_MOVING: return BP_LAYER_MOVING;
        }
        return BP_LAYER_STATIC;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return (layer == BP_LAYER_MOVING) ? "MOVING" : "STATIC";
    }
#endif
};

/// Which object layers may collide with which broadphase layers.
class ObjectVsBroadPhaseFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer objectLayer, JPH::BroadPhaseLayer broadPhaseLayer) const override {
        switch (objectLayer) {
            case LAYER_STATIC:
                // Static geometry never needs to collide with itself.
                return broadPhaseLayer == BP_LAYER_MOVING;
            case LAYER_MOVING:
                return true; // moving vs static and moving vs moving
            default:
                return false;
        }
    }
};

/// Which object layers collide with each other.
class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        switch (a) {
            case LAYER_STATIC:
                return b == LAYER_MOVING;
            case LAYER_MOVING:
                return true;
            default:
                return false;
        }
    }
};

} // namespace physics
} // namespace vlk
