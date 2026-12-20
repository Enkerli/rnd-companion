#include "DeviceAudio.h"
#include "DeviceLink.h"

bool DeviceAudio::openRnd()
{
    if (open)
        return true;
    why.clear();
   #if JUCE_IOS
    why = "an iPad plugin can't open the RND's audio itself";
    return false;
   #else
    if (manager == nullptr)
        manager = std::make_unique<juce::AudioDeviceManager>();

    // Every kind of device this computer has (Core Audio; ALSA and JACK; WASAPI…), first RND input found.
    juce::String typeName, inputName;
    for (auto* type : manager->getAvailableDeviceTypes())
    {
        type->scanForDevices();
        for (const auto& n : type->getDeviceNames (true))
            if (DeviceLink::looksLikeRnd (n)) { typeName = type->getTypeName(); inputName = n; break; }
        if (inputName.isNotEmpty())
            break;
    }
    if (inputName.isEmpty())
    {
        why = "no audio input named like the RND";
        return false;
    }

    manager->setCurrentAudioDeviceType (typeName, false);
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    manager->getAudioDeviceSetup (setup);
    setup.inputDeviceName = inputName;
    setup.outputDeviceName = {};               // listen only: nothing is played out of the RND from here
    setup.useDefaultInputChannels = true;
    setup.useDefaultOutputChannels = false;
    setup.outputChannels.clear();
    const auto error = manager->setAudioDeviceSetup (setup, true);
    if (error.isNotEmpty() || manager->getCurrentAudioDevice() == nullptr)
    {
        why = error.isNotEmpty() ? error : "the RND's audio input wouldn't open";
        manager->closeAudioDevice();
        return false;
    }
    manager->addAudioCallback (this);
    name = inputName;
    open = true;
    return true;
   #endif
}

void DeviceAudio::close()
{
    if (manager != nullptr)
    {
        manager->removeAudioCallback (this);
        manager->closeAudioDevice();
    }
    open = false;
    name.clear();
}

void DeviceAudio::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    // Before the first block, and again if the device restarts at another rate.
    memory.prepare (device != nullptr ? device->getCurrentSampleRate() : 0.0);
}

void DeviceAudio::audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                                                    int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    memory.push (rndtake::steadyNanos(), inputs, numInputs, numSamples);
    for (int c = 0; c < numOutputs; ++c)
        if (outputs[c] != nullptr)
            juce::FloatVectorOperations::clear (outputs[c], numSamples);
}
