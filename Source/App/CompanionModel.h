#pragma once

// Everything the companion knows and does, independent of how it reaches the
// device. The view talks to this; the plugin processor and the standalone only
// supply transports.
//
// There are two transports because the host tests said so. AUM passes SysEx to
// an AUv3 in both directions, so the host stream is real and worth using. Logic
// and Bitwig would not route our frames to the hardware at all, so a plugin that
// depends on host routing is a plugin that does not work there. Owning the port
// directly works everywhere, which is why it is the default.

#include "DeviceAudio.h"
#include "DeviceLink.h"
#include "RndCommands.h"
#include "SeedLibrary.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

class CompanionModel : private juce::Timer
{
public:
    CompanionModel();
    ~CompanionModel() override;

    /// Light is the suite's default design target; automatic follows the OS
    /// until the person chooses. Order matches the combo and the saved state.
    enum class ThemeMode
    {
        automatic,
        light,
        dark
    };

    void      setThemeMode (ThemeMode mode) { currentTheme = mode; }
    ThemeMode themeMode() const noexcept { return currentTheme; }

    enum class Transport
    {
        direct,   ///< Our own MIDI port. Works in every host, needs no routing.
        host,     ///< The host's MIDI stream. Proven in AUM; not in Logic/Bitwig.
        both
    };

    void      setTransport (Transport);
    Transport transport() const noexcept { return currentTransport; }
    static juce::String transportName (Transport);

    DeviceLink&  link()    { return deviceLink; }
    SeedLibrary& library() { return seedLibrary; }

    const rnd::DeviceStatus& status() const noexcept { return deviceStatus; }

    //==============================================================================
    void sendSeed (std::uint32_t seed);

    /// Brings the device back to the seed a saved session was on. Safe from
    /// any thread (hosts may load state off the message thread): it only
    /// records the seed, and the timer sends it once there is a way to reach
    /// the device -- at once for the host stream, or as soon as our own port
    /// opens. Skipped if the device is already on that seed.
    void restoreSeed (std::uint32_t seed) noexcept;
    void requestStatusDump();
    void sendScale (int scaleIndex);
    void sendTonic (int pitchClass);
    void sendVolume (int value, bool announce);
    void sendReverb (int value, bool announce);

    /// Per-track volume, 0 = muted. The RND gives every track its own volume,
    /// which is what makes auditioning one track of a seed possible at all.
    void sendTrackVolume (int trackIndex, int value, bool announce);

    /// Applies a whole mute set at once: every track gets full volume except
    /// the muted ones. Sent as a set rather than per toggle so the device never
    /// sits in a half-applied state.
    void applyTrackMutes (const std::vector<int>& mutedTracks, int trackCount);

    //==============================================================================
    // Takes (Source/Takes/RndTakes.h)

    /// Keeps what the device played since its seed last changed, as a take in
    /// the suite's format. Message thread; the files are written on a thread of
    /// their own, and `done` is called back on the message thread.
    void keepTake (std::function<void (const rndtake::Kept&)> done);

    /// Where takes go: the suite's takes folder (it moves with the library; on
    /// iPad, Documents/MTILT/Takes in the app's own sandbox for now).
    static juce::File takesFolder();

    /// Opens the RND if nothing is open yet and one is present. This app is
    /// for one device, so making the user hunt for it in a dropdown is asking
    /// a question with only one answer. Never steals a port the person chose:
    /// it only acts when BOTH ends are closed.
    /// Returns true when it connected something.
    bool autoConnectIfIdle();

    /// The RND's sound (DeviceAudio): opens its audio input when it isn't open
    /// yet, at most every ten seconds unless `now`. True when it is open.
    bool listenToRndSound (bool now = false);
    bool hearsRndSound() const noexcept { return deviceAudio.isOpen(); }

    /// Called by whichever transport received it. Message thread only.
    void handleMessage (const rnd::Message&);

    void log (const juce::String&);

    //==============================================================================
    // Host transport, called from processBlock on the audio thread.

    /// Pulls any queued outbound commands into the host's buffer, and hands
    /// back SysEx the host delivered. Never allocates for the common empty case.
    void processHostMidi (juce::MidiBuffer&, double sampleRate, int numSamples);

    //==============================================================================
    std::function<void()>                     onStatusChanged;
    std::function<void (const juce::String&)> onLog;

private:
    void timerCallback() override;
    void dispatch (const rndcmd::Commands&);

    DeviceLink        deviceLink;
    SeedLibrary       seedLibrary;
    rnd::DeviceStatus deviceStatus;
    Transport         currentTransport { Transport::direct };
    ThemeMode         currentTheme { ThemeMode::automatic };

    /// A seed from a loaded session, waiting for a route to the device.
    /// -1 means none. 64-bit so every 32-bit seed fits beside the sentinel.
    std::atomic<std::int64_t> pendingRestoreSeed { -1 };

    /// The device moved to a new seed: remembered for Keep, which starts a take there.
    void seedChanged (std::uint32_t seed);

    /// The device's notes as they arrived: by our own port (MIDI thread) and
    /// in the host's stream (audio thread). One writer each.
    rndtake::NoteMemory directNotes, hostNotes;
    std::vector<rndtake::SeedAt> seedChanges;          // message thread

    /// The RND's sound, from its own audio input (device thread writes, message thread reads).
    rndtake::AudioMemory deviceSound;
    DeviceAudio deviceAudio { deviceSound };
    juce::uint32 lastSoundTryMs = 0;
    std::optional<std::vector<int>> currentMutes;      // message thread; reset by a new seed

    /// Guards the auto-capture against the device's repeated status broadcasts.
    std::optional<std::uint32_t> lastAutoCapturedSeed;

    // Outbound queue for the host transport: written on the message thread,
    // drained on the audio thread.
    juce::CriticalSection    outboundLock;
    rndcmd::Commands         outbound;

    // Inbound from the audio thread, drained on the message thread.
    juce::CriticalSection                  inboundLock;
    std::vector<std::vector<std::uint8_t>> inbound;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompanionModel)
};
