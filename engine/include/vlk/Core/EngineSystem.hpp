#pragma once

#include "vlk/Core/Defines.hpp"

namespace vlk {

struct EngineContext;

/// Lifecycle contract for engine subsystems. Application composes systems in
/// an ordered list and drives them from the main loop, replacing hand-wired
/// per-system calls:
///
///     poll -> input -> queued events ->
///     fixedUpdate(fixedDt) -> update(dt) ->
///     render ticks (app + editor + UI) -> present ->
///     deferred scene/editor ops
///
/// Systems receive the frame context at construction time (or via setContext)
/// and must not retain global state — no singletons in new code.
class VLK_API EngineSystem {
public:
    virtual ~EngineSystem() = default;

    EngineSystem(const EngineSystem&) = delete;
    EngineSystem& operator=(const EngineSystem&) = delete;

    /// Stable name for logs and diagnostics.
    virtual const char* name() const = 0;

    /// Acquire resources that depend on other systems (all systems are
    /// constructed before any init() runs; init runs in registration order).
    virtual void init(const EngineContext& context) { (void)context; }
    /// Reverse registration order; must be callable without prior init.
    virtual void shutdown() {}

    /// Variable-rate tick (once per frame, clamped dt).
    virtual void update(const EngineContext& context, float dt) { (void)context; (void)dt; }
    /// Fixed-rate tick (fixedUpdateHz, zero or more times per frame).
    virtual void fixedUpdate(const EngineContext& context, float fixedDt) { (void)context; (void)fixedDt; }

protected:
    EngineSystem() = default;
};

} // namespace vlk
