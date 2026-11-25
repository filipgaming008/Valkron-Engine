#pragma once

#include "vlk/Audio/AudioDevice.hpp"
#include "vlk/Core/Defines.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace vlk {

/// Node that owns a clip and controls its playback through the application's
/// AudioDevice (AudioDevice::get()). On start the clip is registered (cached)
/// and, with autoplay, played; on destroy the playing instance is stopped.
///
/// Scene-file properties (all optional):
///     "clip": asset-relative path, e.g. "audio/explosion.wav"
///     "volume"/"loop"/"pitch": AudioSourceDesc fields
///     "autoplay": start playing when the node starts
class VLK_API AudioSourceNode : public Node {
public:
    VLK_NODE_TYPE(AudioSourceNode, "AudioSourceNode")

    AudioSourceNode() = default;
    explicit AudioSourceNode(std::string_view name) : Node(name) {}

    /// Asset-relative clip path (e.g. "audio/explosion.wav").
    std::string clip;
    /// Per-instance playback properties.
    AudioSourceDesc source;
    /// Start playing as soon as the node starts.
    bool autoplay = false;

    void vlkSerializeProperties(Serializer& s) override {
        s.field("clip", clip);
        s.field("volume", source.volume);
        s.field("loop", source.loop);
        s.field("pitch", source.pitch);
        s.field("autoplay", autoplay);
    }

    /// Clip id assigned during start (0 when the node never started with a
    /// device or the clip is empty).
    uint32_t clipId() const { return clipId_; }
    /// Live playback handle (kInvalidAudioHandle when not playing).
    AudioHandle handle() const { return handle_; }

protected:
    void onStart() override;
    void onDestroy() override;

private:
    uint32_t clipId_ = 0;
    AudioHandle handle_ = kInvalidAudioHandle;
};

} // namespace vlk
