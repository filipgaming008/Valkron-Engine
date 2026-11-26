#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Core/EngineContext.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace vlk {

/// Playback configuration for a single sound instance.
struct VLK_API AudioSourceDesc {
    float volume = 1.0f;
    bool loop = false;
    float pitch = 1.0f;

    VLK_SERIALIZABLE_FIELDS(volume, loop, pitch)
};

/// Handle to a playing sound instance (per playing sound).
using AudioHandle = uint32_t;
inline constexpr AudioHandle kInvalidAudioHandle = 0;

/// Global audio device (application-owned; nodes reach it via get()).
///
/// One instance per application. Sound files are registered as clips by
/// asset path and played back as independent instances addressed with
/// AudioHandle handles.
///
/// Headless safety (CI/containers without an audio backend): init() may
/// return false, in which case the device runs headless — mutating calls
/// (play/stop/setters) are no-ops that warn once, while the clip registry
/// keeps working so scene setup and registration stay testable.
class VLK_API AudioDevice {
public:
    /// Application-owned instance nodes attach to via get() (null-safe:
    /// nodes skip audio when no initialized device exists, e.g. in tests).
    /// Application-owned instance (see the PhysicsWorld::get() contract);
    /// context-first, then the process instance.
    static AudioDevice* get() {
        if (sInstance_ != nullptr)
            return sInstance_;
        return currentContext() != nullptr ? currentContext()->audio : nullptr;
    }

    AudioDevice();
    ~AudioDevice();
    AudioDevice(const AudioDevice&) = delete;
    AudioDevice& operator=(const AudioDevice&) = delete;

    /// Initializes the miniaudio engine on the default output device (NULL
    /// config). Returns false when no audio backend is available; the device
    /// then stays headless (see class comment) and can be init()ed again.
    bool init();
    /// Stops every instance and releases the backend. Clip ids stay valid
    /// for the lifetime of the AudioDevice (re-init reuses them).
    void shutdown();
    bool isInitialized() const;

    /// Registers a sound by asset path (decoded lazily by miniaudio from the
    /// file when played). Returns a stable clip id; re-registering the same
    /// path returns the same id (cache). Registration never touches the file
    /// — playback reports failure later if it is missing or undecodable.
    /// Relative paths are resolved via fs::Paths::assetPath at register
    /// time. Works without an initialized device.
    uint32_t registerClip(const std::filesystem::path& path);
    bool hasClip(uint32_t clipId) const;

    /// Starts a playback instance of a registered clip. Returns
    /// kInvalidAudioHandle on failure (uninitialized device, unknown clip id,
    /// or sound creation error such as a missing/undecodable file).
    AudioHandle play(uint32_t clipId, const AudioSourceDesc& desc = {});
    /// Stops and frees the playback instance. Unknown handles are ignored.
    void stop(AudioHandle handle);
    /// Stops every playing instance.
    void stopAll();

    /// Per-instance properties; unknown handles are ignored.
    void setVolume(AudioHandle handle, float volume);
    void setLooping(AudioHandle handle, bool loop);
    void setPitch(AudioHandle handle, float pitch);

    /// Master output volume. Applies immediately when initialized.
    void setMasterVolume(float volume);
    /// Master output volume (1.0 before the first successful init()).
    float masterVolume() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    static inline AudioDevice* sInstance_ = nullptr;
};

} // namespace vlk
