#pragma once

// The RND's sound, heard straight from the device.
//
// The RND is a USB audio interface as well as a MIDI one. The companion opens
// its MIDI port itself because hosts won't route SysEx (README, "Two
// transports"); it opens the RND's audio input itself for the same reason it
// can: a MIDI plugin gets no audio from the host. What arrives goes into an
// AudioMemory, which Keep cuts a take's sound from (RndTakes.h).
//
// Input only: nothing is played out of this device, so the host keeps it as
// its interface as before. On a Mac the host app needs microphone permission
// (macOS asks once); on the iPad an AUv3 can't open a device, so this stays
// closed there and RND takes get their sound from Cushion's keep call, as
// before. Message thread, except the callback.

#include "../Takes/RndTakes.h"

#include <juce_audio_devices/juce_audio_devices.h>

class DeviceAudio : private juce::AudioIODeviceCallback
{
public:
    explicit DeviceAudio (rndtake::AudioMemory& memoryToFill) : memory (memoryToFill) {}
    ~DeviceAudio() override { close(); }

    /// Opens the input of the first audio device whose name looks like the RND's
    /// (DeviceLink::looksLikeRnd). True when it is open, now or already.
    bool openRnd();
    void close();

    bool isOpen() const noexcept { return open; }
    juce::String deviceName() const { return name; }

    /// Why the last openRnd() didn't open anything, in words for the log; empty when it did.
    juce::String whyNot() const { return why; }

private:
    void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice*) override;
    void audioDeviceStopped() override {}

    rndtake::AudioMemory& memory;
    std::unique_ptr<juce::AudioDeviceManager> manager;
    bool open = false;
    juce::String name, why;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DeviceAudio)
};
