#include "vlk/Audio/AudioSourceNode.hpp"

#include "vlk/Core/Log.hpp"

namespace vlk {

void AudioSourceNode::onStart() {
    AudioDevice* device = AudioDevice::get();
    if (device == nullptr) {
        VLK_LOG_WARN("AudioSourceNode '{}': no AudioDevice initialized; audio skipped",
                     name());
        clipId_ = 0;
        handle_ = kInvalidAudioHandle;
        return;
    }

    if (!clip.empty()) {
        clipId_ = device->registerClip(clip);
        if (clipId_ == 0)
            VLK_LOG_WARN("AudioSourceNode '{}': clip registration failed for '{}'",
                         name(), clip);
    }

    if (autoplay && clipId_ != 0) {
        handle_ = device->play(clipId_, source);
        if (handle_ == kInvalidAudioHandle)
            VLK_LOG_WARN("AudioSourceNode '{}': autoplay failed for clip '{}'", name(), clip);
    }
}

void AudioSourceNode::onDestroy() {
    if (handle_ != kInvalidAudioHandle) {
        if (AudioDevice* device = AudioDevice::get())
            device->stop(handle_);
        handle_ = kInvalidAudioHandle;
    }
    clipId_ = 0;
}

} // namespace vlk
