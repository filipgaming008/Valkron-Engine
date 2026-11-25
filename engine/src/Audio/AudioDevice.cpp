#include "vlk/Audio/AudioDevice.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <miniaudio.h>

#include <atomic>
#include <unordered_map>

namespace vlk {

namespace {

/// Headless no-op warning (once per process): fired by calls that would
/// touch the backend while the device is not initialized.
void warnHeadlessNoOp() {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true))
        VLK_LOG_WARN("AudioDevice: device not initialized; audio call ignored (headless?)");
}

/// Relative clip paths resolve against the asset root; paths that stay
/// relative (no base configured) are anchored to the working directory so
/// playback always receives an absolute path.
std::filesystem::path resolveClipPath(const std::filesystem::path& path) {
    if (path.is_absolute())
        return path.lexically_normal();

    std::filesystem::path resolved = fs::Paths::assetPath(path.generic_string());
    if (resolved.is_relative()) {
        std::error_code ec;
        std::filesystem::path absolute = std::filesystem::absolute(resolved, ec);
        if (!ec)
            resolved = absolute;
    }
    return resolved.lexically_normal();
}

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct AudioDevice::Impl {
    ma_engine engine{};
    bool engineActive = false;
    float masterVolume = 1.0f;

    // Clip registry (usable headless: nothing here touches the backend).
    std::unordered_map<std::string, uint32_t> clipIdByPath; // normalized input path -> id
    std::unordered_map<uint32_t, std::string> clipPathById; // id -> resolved absolute path
    uint32_t nextClipId = 1;                                // 0 stays the invalid id

    // Active playback instances; the sound is uninitted before erasure.
    std::unordered_map<AudioHandle, std::unique_ptr<ma_sound>> voices;
    AudioHandle nextHandle = 1; // 0 stays the invalid handle

    ma_sound* findVoice(AudioHandle handle) const {
        auto it = voices.find(handle);
        return it == voices.end() ? nullptr : it->second.get();
    }

    void stopVoice(ma_sound* sound) {
        ma_sound_stop(sound);
        ma_sound_uninit(sound);
    }
};

AudioDevice::AudioDevice()
    : impl_(std::make_unique<Impl>()) {}

AudioDevice::~AudioDevice() {
    shutdown();
}

bool AudioDevice::init() {
    if (impl_->engineActive) {
        VLK_LOG_WARN("AudioDevice::init called on an already initialized device");
        return true;
    }

    const ma_result result = ma_engine_init(nullptr, &impl_->engine);
    if (result != MA_SUCCESS) {
        VLK_LOG_WARN("AudioDevice: ma_engine_init failed ({}) — running headless (no audio output)",
                     static_cast<int>(result));
        return false;
    }

    impl_->engineActive = true;
    ma_engine_set_volume(&impl_->engine, impl_->masterVolume);
    sInstance_ = this;
    VLK_LOG_INFO("Audio device initialized ({} Hz, {} channels)",
                 ma_engine_get_sample_rate(&impl_->engine),
                 ma_engine_get_channels(&impl_->engine));
    return true;
}

void AudioDevice::shutdown() {
    if (!impl_)
        return;

    if (sInstance_ == this)
        sInstance_ = nullptr;

    // Free every voice before tearing down the engine.
    for (auto& [handle, voice] : impl_->voices)
        impl_->stopVoice(voice.get());
    impl_->voices.clear();

    if (impl_->engineActive) {
        ma_engine_uninit(&impl_->engine);
        impl_->engineActive = false;
    }
}

bool AudioDevice::isInitialized() const {
    return impl_ != nullptr && impl_->engineActive;
}

uint32_t AudioDevice::registerClip(const std::filesystem::path& path) {
    if (path.empty()) {
        VLK_LOG_WARN("AudioDevice::registerClip: empty path ignored");
        return 0;
    }

    const std::string key = path.lexically_normal().generic_string();
    if (auto it = impl_->clipIdByPath.find(key); it != impl_->clipIdByPath.end())
        return it->second;

    const std::filesystem::path resolved = resolveClipPath(path);
    const uint32_t clipId = impl_->nextClipId++;
    impl_->clipIdByPath.emplace(key, clipId);
    impl_->clipPathById.emplace(clipId, resolved.string());
    VLK_LOG_INFO("AudioDevice: clip {} registered ('{}' -> '{}')", clipId, key, resolved.string());
    return clipId;
}

bool AudioDevice::hasClip(uint32_t clipId) const {
    return impl_ != nullptr && impl_->clipPathById.contains(clipId);
}

AudioHandle AudioDevice::play(uint32_t clipId, const AudioSourceDesc& desc) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return kInvalidAudioHandle;
    }

    auto clipIt = impl_->clipPathById.find(clipId);
    if (clipIt == impl_->clipPathById.end()) {
        VLK_LOG_WARN("AudioDevice::play: unknown clip id {}", clipId);
        return kInvalidAudioHandle;
    }
    const std::string& filePath = clipIt->second;

    // Flags 0 = miniaudio's documented default (synchronous load, dynamic
    // decode); there is no MA_SOUND_FLAG_DEFAULT constant in 0.11.
    constexpr ma_uint32 kSoundFlags = 0;
    auto sound = std::make_unique<ma_sound>();
    const ma_result result = ma_sound_init_from_file(&impl_->engine, filePath.c_str(),
                                                     kSoundFlags, nullptr, nullptr,
                                                     sound.get());
    if (result != MA_SUCCESS) {
        VLK_LOG_WARN("AudioDevice::play: failed to open '{}' ({})", filePath,
                     static_cast<int>(result));
        return kInvalidAudioHandle;
    }

    ma_sound_set_volume(sound.get(), desc.volume);
    ma_sound_set_looping(sound.get(), desc.loop ? MA_TRUE : MA_FALSE);
    ma_sound_set_pitch(sound.get(), desc.pitch);
    if (ma_sound_start(sound.get()) != MA_SUCCESS) {
        impl_->stopVoice(sound.get());
        VLK_LOG_WARN("AudioDevice::play: failed to start '{}'", filePath);
        return kInvalidAudioHandle;
    }

    const AudioHandle handle = impl_->nextHandle++;
    impl_->voices.emplace(handle, std::move(sound));
    return handle;
}

void AudioDevice::stop(AudioHandle handle) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    auto it = impl_->voices.find(handle);
    if (it == impl_->voices.end())
        return;
    impl_->stopVoice(it->second.get());
    impl_->voices.erase(it);
}

void AudioDevice::stopAll() {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    for (auto& [handle, voice] : impl_->voices)
        impl_->stopVoice(voice.get());
    impl_->voices.clear();
}

void AudioDevice::setVolume(AudioHandle handle, float volume) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    if (ma_sound* sound = impl_->findVoice(handle))
        ma_sound_set_volume(sound, volume);
}

void AudioDevice::setLooping(AudioHandle handle, bool loop) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    if (ma_sound* sound = impl_->findVoice(handle))
        ma_sound_set_looping(sound, loop ? MA_TRUE : MA_FALSE);
}

void AudioDevice::setPitch(AudioHandle handle, float pitch) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    if (ma_sound* sound = impl_->findVoice(handle))
        ma_sound_set_pitch(sound, pitch);
}

void AudioDevice::setMasterVolume(float volume) {
    if (!impl_->engineActive) {
        warnHeadlessNoOp();
        return;
    }
    impl_->masterVolume = volume;
    ma_engine_set_volume(&impl_->engine, volume);
}

float AudioDevice::masterVolume() const {
    return impl_ ? impl_->masterVolume : 1.0f;
}

} // namespace vlk
