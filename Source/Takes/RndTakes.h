#pragma once

// Takes from the RND: what the device played, kept after it was played.
//
// The RND plays its own sequences and sends them out as ordinary notes, one
// MIDI channel per track (docs/PROTOCOL.md, "The note stream"). The companion
// already listens to the device for its seed broadcasts, so it can also
// remember the last ten minutes of those notes. Keep then writes a take in the
// suite's take format (mtilt-suite docs/LIBRARY_SPEC.md §8, `mtilt-take`):
//
//   <Music>/MTILT/Takes/RND Companion/<yyyy-mm-dd hh-mm-ss> RND <seed>/
//     take.json       the manifest: a notes lane per track that played, the
//                     seeds as markers, and the seed lane below
//     take.mid        type 1: track 0 holds the tempo and a marker per seed,
//                     then one track per RND track that played
//     state/rnd.json  the seed (and any seed it changed to), plus only what the
//                     device itself reported about it, and the tracks you muted
//
// and announces it to the suite library with one small item (kind clip,
// format mtilt-take), so the Take Player and a search find it. A take is
// kept even when the library can't be written; the result then says why.
//
// The RND's own sound: the RND is a USB audio interface too, and the companion
// opens its audio input the way it opens its MIDI port (DeviceAudio), into a
// rolling memory of its own (AudioMemory, five minutes). Keep cuts the same
// stretch from it and writes it beside take.mid as rnd.wav, the take's `main`
// audio lane, so the take carries what the RND played as you heard it, and
// the Take Player plays it, sends it to the host and draws its spectrogram.
//
// "Layered": once the take is written, Keep leaves a keep call (§8.1) for the
// same stretch on the shared clock. A piece that keeps its own memory of
// sound, such as Cushion placed on the RND's audio in a host, answers it by
// adding its sound to the same take folder (its dry and wet sound, beside
// the RND's own).
//
// How far back Keep reaches: since the seed last changed (a new seed is a new
// patch, so that is where "this" starts), trimmed to the notes, and at most
// the memory. When no change is in memory, everything still in it.
//
// Plain C++17 with no JUCE, like rnd_protocol, so Tests/TakeTests.cpp checks
// all of it without a plugin host. Nothing here runs on the audio thread
// except NoteMemory::push.

#include "../SuiteLibrary.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rndtake
{

/// The shared clock every piece on this computer times its takes on
/// (LIBRARY_SPEC §8.1): steady_clock, which on macOS and Linux counts from the
/// same start in every process.
inline std::int64_t steadyNanos()
{
    return static_cast<std::int64_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// One short MIDI message and when it arrived on the shared clock.
struct Event
{
    std::int64_t ns = 0;
    std::uint8_t size = 0;
    std::uint8_t bytes[3] {};

    int channel() const noexcept { return (bytes[0] & 0x0F) + 1; }   ///< 1-based
    bool isNoteOn() const noexcept { return size == 3 && (bytes[0] & 0xF0) == 0x90 && bytes[2] > 0; }
};

/// A rolling memory of channel messages, written by ONE thread (the direct
/// port's MIDI callback, or the audio thread for the host stream) and read by
/// another. push never allocates or locks. A read copies what is there; an
/// event the writer overwrites during the copy is the oldest one, and is
/// dropped rather than read torn (see since()).
class NoteMemory
{
public:
    static constexpr int kEvents = 1 << 16;                     // ~1.2 MB
    static constexpr std::int64_t kReachNs = 600'000'000'000;   // ten minutes

    /// Channel voice messages only (status 0x80-0xEF): notes, controllers,
    /// bend, pressure. Clock, SysEx and the rest are not part of a take.
    void push (std::int64_t ns, const std::uint8_t* bytes, int size) noexcept
    {
        if (bytes == nullptr || size < 1 || size > 3 || bytes[0] < 0x80 || bytes[0] >= 0xF0)
            return;
        const auto n = count.load (std::memory_order_relaxed);
        auto& e = ring[static_cast<std::size_t> (n % kEvents)];
        e.ns = ns;
        e.size = static_cast<std::uint8_t> (size);
        for (int i = 0; i < 3; ++i)
            e.bytes[i] = i < size ? bytes[i] : 0;
        count.store (n + 1, std::memory_order_release);
    }

    /// Every event at or after `fromNs` still in memory, oldest first.
    std::vector<Event> since (std::int64_t fromNs) const;

    std::uint64_t pushed() const noexcept { return count.load (std::memory_order_acquire); }
    void clear() noexcept { count.store (0, std::memory_order_release); }

private:
    std::array<Event, kEvents> ring {};
    std::atomic<std::uint64_t> count { 0 };
};

/// A rolling memory of sound (the RND's audio input), written by ONE thread
/// (the audio device's callback) and read by another. Stereo, 16-bit, so five
/// minutes at 48 kHz is about 58 MB, allocated only once a device opens.
/// push never allocates or locks. Each second it notes which frame arrived
/// when on the shared clock, so a stretch of the shared clock (a take) can be
/// cut out of it; a frame the writer overwrites during a read is left silent
/// rather than read torn.
class AudioMemory
{
public:
    static constexpr double kSeconds = 300.0;

    /// Before the device starts (not while it runs): makes room for kSeconds
    /// at this rate, and forgets what was there.
    void prepare (double sampleRate);
    bool ready() const noexcept { return rate > 0.0 && frames > 0; }
    double sampleRate() const noexcept { return rate; }

    /// The device's block, which began arriving at `blockNs` on the shared
    /// clock. One channel is played on both sides; more than two: the first two.
    void push (std::int64_t blockNs, const float* const* channels, int numChannels, int numFrames) noexcept;

    /// What the memory holds between two moments of the shared clock, as
    /// 16-bit stereo frames (L, R, L, R…), with silence where it holds
    /// nothing (before the memory reaches, or after the last frame).
    /// `heard` is how many frames came from the memory.
    struct Clip
    {
        double sampleRate = 0.0;
        std::vector<std::int16_t> frames;
        std::size_t heard = 0;
    };
    Clip between (std::int64_t fromNs, std::int64_t toNs) const;

private:
    struct Anchor { std::uint64_t frame = 0; std::int64_t ns = 0; };
    static constexpr int kAnchors = 1 << 13;   // one a second: more than two hours of them

    std::vector<std::int16_t> ring;            // interleaved stereo
    std::size_t frames = 0;
    double rate = 0.0;
    std::atomic<std::uint64_t> written { 0 };  // frames ever written
    std::array<Anchor, kAnchors> anchors {};
    std::atomic<std::uint64_t> anchorCount { 0 };
};

/// The take's sound as a WAV file: 16-bit PCM stereo.
std::vector<std::uint8_t> wavFile (const AudioMemory::Clip&);

/// The device moved to a seed at this moment (the shared clock).
struct SeedAt
{
    std::int64_t  ns = 0;
    std::uint32_t seed = 0;
};

/// What the device itself reported about the seed it is on as Keep is
/// pressed, and nothing else: every field the device has not reported stays
/// empty (CLAUDE.md in SwiftRndCompanion says why, and it holds here too).
struct DeviceFacts
{
    std::optional<std::uint32_t> seed;
    std::optional<int> tempoBpm;     ///< as reported; PROTOCOL.md: not proven to be the note grid's tempo
    std::optional<int> tonic;        ///< pitch class
    std::optional<int> scaleIndex;
    std::vector<std::pair<int, std::string>> engines;   ///< (track, 0-based; engine name)
    std::optional<std::vector<int>> mutedTracks;        ///< 0-based; empty optional: never set from here
};

struct Request
{
    std::vector<Event> events;       ///< from one source, oldest first
    std::string source;              ///< "direct port" or "host stream": where the notes came from
    std::vector<SeedAt> seeds;       ///< seed changes, oldest first
    DeviceFacts device;
    std::int64_t nowNs = 0;          ///< when Keep was pressed, on the shared clock
    std::string whenIso;             ///< the same moment as UTC ISO 8601; empty: now
    std::string folderStamp;         ///< "yyyy-mm-dd hh-mm-ss", local time; empty: now
    std::string version;             ///< the plugin's version, for the item's provenance
    /// The RND's own sound over the take's stretch (chooseStretch's start to
    /// end), when the companion had its audio input open; empty otherwise.
    std::optional<AudioMemory::Clip> audio;
};

/// The stretch a Keep covers, on the shared clock.
struct Stretch
{
    bool ok = false;
    std::string why;                 ///< when not ok, in words for the page
    std::int64_t start = 0, end = 0;
    std::string reach;               ///< "since-change" or "everything" (LIBRARY_SPEC §8 `keep.reach`)
};

Stretch chooseStretch (const std::vector<Event>& events, const std::vector<SeedAt>& seeds, std::int64_t nowNs);

/// The take's MIDI file, type 1, 960 ticks a quarter at 120 BPM.
std::vector<std::uint8_t> midiFile (const Request&, const Stretch&);

struct Kept
{
    bool ok = false;
    std::string error;
    std::filesystem::path folder;
    std::string takeJson;            ///< the manifest as written
    double seconds = 0;
    int notes = 0, tracks = 0;
    bool audio = false;              ///< rnd.wav was written: the take holds the RND's sound
    std::string item, itemError;     ///< the library item's file name, or why there is none
    std::string call, callError;     ///< the keep call's id, or why there is none
};

/// Writes the take under `takesRoot` (…/MTILT/Takes), then its library item
/// and its keep call. Not for the audio thread: it writes files.
Kept keep (const Request&, const std::filesystem::path& takesRoot);

/// The suite's takes folder (SuiteLibrary.hpp takesDir(): <Music>/MTILT/Takes,
/// or the moved library's Takes/). On iPad the caller passes the app's
/// Documents/MTILT/Takes, which takesDir() gives there too.
std::filesystem::path defaultTakesRoot();

/// "0x1a2b3c4d", as rnd::formatSeed writes it.
std::string seedText (std::uint32_t seed);

}  // namespace rndtake
