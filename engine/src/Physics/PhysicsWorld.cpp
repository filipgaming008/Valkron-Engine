#include "vlk/Physics/PhysicsWorld.hpp"

#include "JoltLayers.hpp"

#include "vlk/Core/Log.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/RegisterTypes.h>

#include <unordered_map>

namespace vlk {

namespace {

// Jolt global state (Factory + type registration) is process-wide.
int gJoltUsers = 0;

void joltGlobalInit() {
    if (gJoltUsers++ > 0)
        return;
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
    VLK_LOG_INFO("Jolt physics types registered (v{}.{}.{})",
                 JPH_VERSION_MAJOR, JPH_VERSION_MINOR, JPH_VERSION_PATCH);
}

void joltGlobalShutdown() {
    if (--gJoltUsers > 0)
        return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

glm::vec3 toGlm(const JPH::Vec3& v) {
    return {v.GetX(), v.GetY(), v.GetZ()};
}

JPH::Vec3 toJph(const glm::vec3& v) {
    return JPH::Vec3(v.x, v.y, v.z);
}

JPH::Quat toJph(const glm::quat& q) {
    return JPH::Quat(q.x, q.y, q.z, q.w);
}

glm::quat toGlm(const JPH::Quat& q) {
    return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}

JPH::EMotionType motionTypeFor(const RigidBodyDesc& desc) {
    if (desc.isStatic())
        return JPH::EMotionType::Static;
    if (desc.kinematic)
        return JPH::EMotionType::Kinematic;
    return JPH::EMotionType::Dynamic;
}

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct PhysicsWorld::Impl {
    JPH::PhysicsSystem* system = nullptr;
    physics::LayersInterface layerInterface;
    physics::ObjectVsBroadPhaseFilterImpl objectVsBroadPhase;
    physics::ObjectLayerPairFilterImpl objectLayerPair;

    JPH::TempAllocatorImpl* tempAllocator = nullptr;
    JPH::JobSystemSingleThreaded* jobs = nullptr;

    std::unordered_map<PhysicsBodyId, JPH::BodyID> bodies;
    PhysicsBodyId nextId = 1;

    JPH::BodyID findBody(PhysicsBodyId id) const {
        auto it = bodies.find(id);
        return it == bodies.end() ? JPH::BodyID() : it->second;
    }
};

PhysicsWorld::PhysicsWorld() = default;

PhysicsWorld::~PhysicsWorld() {
    shutdown();
}

bool PhysicsWorld::init(glm::vec3 gravity, uint32_t maxBodies) {
    if (impl_) {
        VLK_LOG_WARN("PhysicsWorld::init called on an already initialized world");
        return true;
    }

    joltGlobalInit();

    impl_ = std::make_unique<Impl>();
    impl_->system = new JPH::PhysicsSystem();
    // Layer counts: reasonable defaults scaled to the body cap.
    const uint32_t maxBodyPairs = maxBodies * 8;
    const uint32_t maxContactConstraints = maxBodies * 4;
    impl_->system->Init(maxBodies, 0, maxBodyPairs, maxContactConstraints,
                        impl_->layerInterface, impl_->objectVsBroadPhase,
                        impl_->objectLayerPair);
    impl_->system->SetGravity(toJph(gravity));

    impl_->tempAllocator = new JPH::TempAllocatorImpl(16 * 1024 * 1024);
    impl_->jobs = new JPH::JobSystemSingleThreaded(JPH::cMaxPhysicsJobs);

    sInstance_ = this;
    VLK_LOG_INFO("Physics world initialized (gravity {},{},{} max bodies {})",
                 gravity.x, gravity.y, gravity.z, maxBodies);
    return true;
}

void PhysicsWorld::shutdown() {
    if (!impl_)
        return;

    if (sInstance_ == this)
        sInstance_ = nullptr;

    // Remove all remaining bodies before tearing down the system.
    JPH::BodyInterface& bodyInterface = impl_->system->GetBodyInterface();
    for (const auto& [id, bodyId] : impl_->bodies) {
        bodyInterface.RemoveBody(bodyId);
        bodyInterface.DestroyBody(bodyId);
    }
    impl_->bodies.clear();

    delete impl_->jobs;
    impl_->jobs = nullptr;
    delete impl_->tempAllocator;
    impl_->tempAllocator = nullptr;
    delete impl_->system;
    impl_->system = nullptr;
    impl_.reset();

    joltGlobalShutdown();
}

void PhysicsWorld::step(float dt) {
    if (!impl_ || dt <= 0.0f)
        return;
    const JPH::EPhysicsUpdateError result =
        impl_->system->Update(dt, 1, impl_->tempAllocator, impl_->jobs);
    if (result != JPH::EPhysicsUpdateError::None) {
        VLK_LOG_ERROR("Physics step error: {:#x}", static_cast<uint32_t>(result));
    }
}

PhysicsBodyId PhysicsWorld::createBody(const RigidBodyDesc& desc) {
    if (!impl_)
        return kInvalidPhysicsBody;

    JPH::Ref<JPH::Shape> shape;
    switch (desc.shape) {
        case RigidBodyDesc::Shape::Sphere:
            shape = new JPH::SphereShape(std::max(desc.radius, 0.001f));
            break;
        case RigidBodyDesc::Shape::Box:
        default:
            shape = new JPH::BoxShape(JPH::Vec3(
                std::max(desc.halfExtents.x, 0.001f),
                std::max(desc.halfExtents.y, 0.001f),
                std::max(desc.halfExtents.z, 0.001f)));
            break;
    }

    const JPH::EMotionType motionType = motionTypeFor(desc);
    const JPH::ObjectLayer objectLayer = desc.isStatic() ? physics::LAYER_STATIC
                                                        : physics::LAYER_MOVING;

    JPH::BodyCreationSettings settings(
        shape, JPH::RVec3(toJph(desc.position)), toJph(desc.rotation),
        motionType, objectLayer);
    settings.mAllowSleeping = false; // keeps transform sync predictable

    if (!desc.isStatic() && !desc.kinematic) {
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = desc.mass;
        settings.mLinearVelocity = toJph(desc.velocity);
    } else if (desc.kinematic) {
        // Kinematic bodies keep a mass but are moved through the API.
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = desc.mass > 0.0f ? desc.mass : 1.0f;
    }

    JPH::BodyInterface& bodyInterface = impl_->system->GetBodyInterface();
    JPH::Body* body = bodyInterface.CreateBody(settings);
    if (body == nullptr) {
        VLK_LOG_ERROR("PhysicsWorld: body creation failed (max bodies reached?)");
        return kInvalidPhysicsBody;
    }
    bodyInterface.AddBody(body->GetID(), JPH::EActivation::Activate);

    const PhysicsBodyId id = impl_->nextId++;
    impl_->bodies.emplace(id, body->GetID());
    return id;
}

void PhysicsWorld::destroyBody(PhysicsBodyId id) {
    if (!impl_)
        return;
    auto it = impl_->bodies.find(id);
    if (it == impl_->bodies.end())
        return;
    JPH::BodyInterface& bodyInterface = impl_->system->GetBodyInterface();
    bodyInterface.RemoveBody(it->second);
    bodyInterface.DestroyBody(it->second);
    impl_->bodies.erase(it);
}

bool PhysicsWorld::isBodyValid(PhysicsBodyId id) const {
    return impl_ != nullptr && impl_->bodies.contains(id);
}

void PhysicsWorld::setLinearVelocity(PhysicsBodyId id, glm::vec3 velocity) {
    if (!impl_)
        return;
    const JPH::BodyID bodyId = impl_->findBody(id);
    if (bodyId.IsInvalid())
        return;
    impl_->system->GetBodyInterface().SetLinearVelocity(bodyId, toJph(velocity));
}

glm::vec3 PhysicsWorld::linearVelocity(PhysicsBodyId id) const {
    if (!impl_)
        return {};
    const JPH::BodyID bodyId = impl_->findBody(id);
    if (bodyId.IsInvalid())
        return {};
    return toGlm(impl_->system->GetBodyInterface().GetLinearVelocity(bodyId));
}

glm::vec3 PhysicsWorld::position(PhysicsBodyId id) const {
    if (!impl_)
        return {};
    const JPH::BodyID bodyId = impl_->findBody(id);
    if (bodyId.IsInvalid())
        return {};
    return toGlm(impl_->system->GetBodyInterface().GetPosition(bodyId));
}

glm::quat PhysicsWorld::rotation(PhysicsBodyId id) const {
    if (!impl_)
        return {};
    const JPH::BodyID bodyId = impl_->findBody(id);
    if (bodyId.IsInvalid())
        return {};
    return toGlm(impl_->system->GetBodyInterface().GetRotation(bodyId));
}

void PhysicsWorld::setKinematicTransform(PhysicsBodyId id, glm::vec3 position,
                                         glm::quat rotation) {
    if (!impl_)
        return;
    const JPH::BodyID bodyId = impl_->findBody(id);
    if (bodyId.IsInvalid())
        return;
    impl_->system->GetBodyInterface().SetPositionAndRotation(
        bodyId, JPH::RVec3(toJph(position)), toJph(rotation),
        JPH::EActivation::Activate);
}

void PhysicsWorld::setBodyPose(PhysicsBodyId id, glm::vec3 position, glm::quat rotation) {
    // Same mechanism as the kinematic teleport (SetPositionAndRotation with
    // activation); the dedicated entry point exists because the play-time
    // sync (ED-6.2) teleports every motion type, not just kinematics.
    setKinematicTransform(id, position, rotation);
}

void PhysicsWorld::setGravity(glm::vec3 gravity) {
    if (!impl_)
        return;
    impl_->system->SetGravity(toJph(gravity));
}

std::optional<PhysicsWorld::RayHit> PhysicsWorld::raycast(glm::vec3 from, glm::vec3 to) const {
    if (!impl_)
        return std::nullopt;

    // RRayCast's second argument is the direction AND length of the ray.
    const JPH::RRayCast ray(toJph(from), toJph(to - from));
    JPH::RayCastResult hit;
    if (!impl_->system->GetNarrowPhaseQuery().CastRay(ray, hit))
        return std::nullopt;

    RayHit out;
    out.fraction = hit.mFraction;
    out.position = from + (to - from) * hit.mFraction;

    // Surface normal via the hit body's shape.
    JPH::BodyLockRead lock(impl_->system->GetBodyLockInterface(), hit.mBodyID);
    if (lock.Succeeded()) {
        const JPH::Body& body = lock.GetBody();
        out.normal = toGlm(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, toJph(out.position)));
    }

    // Map the Jolt body back to our handle.
    for (const auto& [id, bodyId] : impl_->bodies) {
        if (bodyId == hit.mBodyID) {
            out.bodyId = id;
            break;
        }
    }
    return out;
}

} // namespace vlk
