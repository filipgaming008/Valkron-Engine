#include <vlk/Audio/AudioDevice.hpp>
#include <vlk/Audio/AudioSourceNode.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Serialize/Serialize.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

using namespace vlk;

// The audio device may fail to initialize in containers (no sound backend).
// Every test below is written to pass in BOTH modes: when init() succeeds
// the playback paths are exercised for real; when it fails the documented
// headless contract (no-op calls, kInvalidAudioHandle) is asserted instead.

namespace {

constexpr uint32_t kWavSampleRate = 48000;
constexpr double kWavDuration = 0.25;   // seconds
constexpr double kWavFrequency = 440.0; // Hz

void writeU16(std::ostream& out, uint16_t value) {
    const char bytes[2] = {static_cast<char>(value & 0xFFu),
                           static_cast<char>((value >> 8) & 0xFFu)};
    out.write(bytes, 2);
}

void writeU32(std::ostream& out, uint32_t value) {
    const char bytes[4] = {static_cast<char>(value & 0xFFu),
                           static_cast<char>((value >> 8) & 0xFFu),
                           static_cast<char>((value >> 16) & 0xFFu),
                           static_cast<char>((value >> 24) & 0xFFu)};
    out.write(bytes, 4);
}

/// Writes a minimal PCM 16-bit mono 48 kHz sine WAV (~44-byte header +
/// samples) to the temp directory and returns its path.
std::filesystem::path writeTestWav(const std::string& name) {
    const size_t sampleCount = static_cast<size_t>(static_cast<double>(kWavSampleRate) * kWavDuration);
    const uint32_t dataBytes = static_cast<uint32_t>(sampleCount * sizeof(int16_t));

    const std::filesystem::path file = std::filesystem::temp_directory_path() / name;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    EXPECT_TRUE(out.good()); // not ASSERT_: this helper returns a value

    out.write("RIFF", 4);
    writeU32(out, 36 + dataBytes);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    writeU32(out, 16);                 // fmt chunk size
    writeU16(out, 1);                  // PCM
    writeU16(out, 1);                  // mono
    writeU32(out, kWavSampleRate);     // sample rate
    writeU32(out, kWavSampleRate * 2); // byte rate
    writeU16(out, 2);                  // block align
    writeU16(out, 16);                 // bits per sample
    out.write("data", 4);
    writeU32(out, dataBytes);

    for (size_t i = 0; i < sampleCount; ++i) {
        const double t = static_cast<double>(i) / kWavSampleRate;
        const double sample = 0.3 * 32767.0 * std::sin(2.0 * 3.14159265358979323846 * kWavFrequency * t);
        writeU16(out, static_cast<uint16_t>(static_cast<int16_t>(sample)));
    }
    return file;
}

/// Device whose init() result depends on the environment. Shutdown happens
/// in the destructor so tests never leak an AudioDevice::get() instance.
struct DeviceAttempt {
    AudioDevice device;
    bool initialized = false;

    DeviceAttempt() { initialized = device.init(); }
    ~DeviceAttempt() { device.shutdown(); }
};

} // namespace

TEST(AudioDevice, RegisterClipCachesByPath) {
    DeviceAttempt attempt; // may or may not find a backend; both are fine

    const std::filesystem::path wav = writeTestWav("vlk_audio_test.wav");
    const uint32_t first = attempt.device.registerClip(wav);
    const uint32_t second = attempt.device.registerClip(wav);
    EXPECT_NE(first, 0u);
    EXPECT_EQ(first, second); // cache: same path -> same id
    EXPECT_TRUE(attempt.device.hasClip(first));

    EXPECT_FALSE(attempt.device.hasClip(0));
    EXPECT_FALSE(attempt.device.hasClip(9999u));

    // A different path must get a different id (absolute -> no Paths state
    // dependency; registration never touches the file).
    const uint32_t other =
        attempt.device.registerClip(std::filesystem::temp_directory_path() / "vlk_audio_other.wav");
    EXPECT_NE(other, first);
    EXPECT_TRUE(attempt.device.hasClip(other));
}

TEST(AudioDevice, PlayAndControlsAreSafe) {
    DeviceAttempt attempt;

    const std::filesystem::path wav = writeTestWav("vlk_audio_test.wav");
    const uint32_t clipId = attempt.device.registerClip(wav);
    ASSERT_NE(clipId, 0u);

    AudioSourceDesc desc;
    desc.volume = 0.5f;
    desc.loop = true;
    desc.pitch = 1.5f;

    if (!attempt.initialized) {
        // Headless contract: play reports failure, controls are no-ops.
        EXPECT_EQ(attempt.device.play(clipId, desc), kInvalidAudioHandle);
        EXPECT_EQ(attempt.device.play(9999u), kInvalidAudioHandle); // unknown clip
        EXPECT_FLOAT_EQ(attempt.device.masterVolume(), 1.0f);
    } else {
        const AudioHandle handle = attempt.device.play(clipId, desc);
        EXPECT_NE(handle, kInvalidAudioHandle);
        attempt.device.setVolume(handle, 0.25f);
        attempt.device.setLooping(handle, false);
        attempt.device.setPitch(handle, 2.0f);

        attempt.device.setMasterVolume(0.75f);
        EXPECT_FLOAT_EQ(attempt.device.masterVolume(), 0.75f);

        attempt.device.stop(handle);
        attempt.device.stop(handle); // double stop is safe

        const AudioHandle a = attempt.device.play(clipId);
        const AudioHandle b = attempt.device.play(clipId);
        EXPECT_NE(a, kInvalidAudioHandle);
        EXPECT_NE(b, kInvalidAudioHandle);
        attempt.device.stopAll(); // frees both
    }

    // Unknown/stale handles are safe with or without a device.
    attempt.device.stop(kInvalidAudioHandle);
    attempt.device.stopAll();
    attempt.device.setVolume(1u, 0.5f);
    attempt.device.setLooping(1u, true);
    attempt.device.setPitch(1u, 2.0f);
    attempt.device.setMasterVolume(0.5f);
}

TEST(AudioDevice, HeadlessDeviceWithoutInitIsSafe) {
    // Deterministic on every machine: a device that never init()ed behaves
    // exactly like a failed init in a container (no backend).
    AudioDevice device;
    EXPECT_FALSE(device.isInitialized());
    EXPECT_EQ(AudioDevice::get(), nullptr);

    // The clip registry keeps working headless.
    const std::filesystem::path wav = writeTestWav("vlk_audio_test.wav");
    const uint32_t clipId = device.registerClip(wav);
    EXPECT_NE(clipId, 0u);
    EXPECT_TRUE(device.hasClip(clipId));
    EXPECT_EQ(device.registerClip(wav), clipId);

    // Playback reports failure; every control call is a no-op.
    EXPECT_EQ(device.play(clipId), kInvalidAudioHandle);
    device.stop(clipId);
    device.stopAll();
    device.setVolume(clipId, 0.5f);
    device.setLooping(clipId, true);
    device.setPitch(clipId, 2.0f);
    device.setMasterVolume(0.5f);
    EXPECT_FLOAT_EQ(device.masterVolume(), 1.0f); // unchanged default

    // The registry survives a late init; shutdown releases the backend.
    if (device.init()) {
        EXPECT_TRUE(device.hasClip(clipId));
        const AudioHandle handle = device.play(clipId);
        if (handle != kInvalidAudioHandle)
            device.stop(handle);
        device.shutdown();
        EXPECT_FALSE(device.isInitialized());
    }
}

TEST(AudioSourceNode, SerializationRoundTrip) {
    registerNodeType<AudioSourceNode>();

    auto node = std::make_shared<AudioSourceNode>("boom");
    node->clip = "audio/test.wav";
    node->source.volume = 0.5f;
    node->source.loop = true;
    node->source.pitch = 1.5f;
    node->autoplay = true;

    SerializeNode tree;
    tree.makeObject();
    Serializer save(tree, true);
    node->vlkSerialize(save);

    auto loaded = std::static_pointer_cast<AudioSourceNode>(
        NodeTypeRegistry::get().createNode("AudioSourceNode"));
    ASSERT_NE(loaded, nullptr);
    Serializer load(tree, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->name(), "boom");
    EXPECT_EQ(loaded->clip, "audio/test.wav");
    EXPECT_FLOAT_EQ(loaded->source.volume, 0.5f);
    EXPECT_EQ(loaded->source.loop, true);
    EXPECT_FLOAT_EQ(loaded->source.pitch, 1.5f);
    EXPECT_EQ(loaded->autoplay, true);
}

TEST(AudioSourceNode, StartsWithNoDevice) {
    // No AudioDevice instance (mirrors RigidBodyNode's "no world" test):
    // start/destroy must not crash and skip the audio work.
    auto node = std::make_shared<AudioSourceNode>("sfx");
    node->clip = "audio/does_not_matter.wav";
    node->autoplay = true;

    auto root = std::make_shared<Node>("root");
    root->addChild(node);
    root->startTree();
    EXPECT_EQ(node->clipId(), 0u);
    EXPECT_EQ(node->handle(), kInvalidAudioHandle);
    root->destroyTree();
}

TEST(AudioSourceNode, StartStopWithDeviceAttempt) {
    DeviceAttempt attempt;

    const std::filesystem::path wav = writeTestWav("vlk_audio_test.wav");
    auto node = std::make_shared<AudioSourceNode>("sfx");
    node->clip = wav.string(); // absolute: no Paths state dependency
    node->source.volume = 0.5f;
    node->autoplay = true;

    auto root = std::make_shared<Node>("root");
    root->addChild(node);
    root->startTree();

    if (attempt.initialized) {
        EXPECT_NE(node->clipId(), 0u);
        EXPECT_NE(node->handle(), kInvalidAudioHandle); // decodable wav -> playing
    } else {
        EXPECT_EQ(node->clipId(), 0u); // no device -> audio skipped
        EXPECT_EQ(node->handle(), kInvalidAudioHandle);
    }

    root->destroyTree(); // stops the instance; must not crash
    if (attempt.initialized) {
        EXPECT_EQ(node->handle(), kInvalidAudioHandle);
    }
}
