// Take tests: what Keep cuts out of the RND's note stream, and what it writes.
//
// No device and no host here. The notes are made up in the shape the hardware
// capture showed (PROTOCOL.md, "The note stream": one channel per track), so
// these check the bookkeeping, the files and the formats -- not that an RND
// sends what we expect when it plays. Nobody has kept a take from a real RND yet.

#include "../Source/Takes/RndTakes.h"
#include "SmfScanner.h"
#include "../Source/SuiteLibrary.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
    int failures = 0;
    int checks   = 0;

    void report (bool ok, const char* expression, const char* file, int line, const std::string& detail)
    {
        ++checks;
        if (ok) return;
        ++failures;
        std::printf ("FAIL %s:%d  %s\n", file, line, expression);
        if (! detail.empty()) std::printf ("     %s\n", detail.c_str());
    }

    std::string slurp (const std::filesystem::path& p)
    {
        std::ifstream f (p, std::ios::binary);
        std::stringstream s; s << f.rdbuf();
        return s.str();
    }

    constexpr std::int64_t sec = 1'000'000'000;

    rndtake::Event ev (std::int64_t ns, std::uint8_t a, std::uint8_t b, std::uint8_t c)
    {
        rndtake::Event e; e.ns = ns; e.size = 3; e.bytes[0] = a; e.bytes[1] = b; e.bytes[2] = c;
        return e;
    }

    // A note on `channel` (1-based) from t to t + len.
    void note (std::vector<rndtake::Event>& out, std::int64_t t, std::int64_t len, int channel, int pitch)
    {
        out.push_back (ev (t, static_cast<std::uint8_t> (0x90 | (channel - 1)), static_cast<std::uint8_t> (pitch), 100));
        out.push_back (ev (t + len, static_cast<std::uint8_t> (0x80 | (channel - 1)), static_cast<std::uint8_t> (pitch), 0));
    }

    std::filesystem::path scratch (const char* name)
    {
        auto p = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::remove_all (p, ec);
        std::filesystem::create_directories (p, ec);
        return p;
    }
}

#define CHECK(expr)              report ((expr), #expr, __FILE__, __LINE__, {})
#define CHECK_MSG(expr, detail)  report ((expr), #expr, __FILE__, __LINE__, (detail))

static void testMemory()
{
    static rndtake::NoteMemory memory;   // 1.2 MB: not on the stack
    const std::uint8_t on[3] { 0x90, 60, 100 }, clock[1] { 0xF8 }, sysex[3] { 0xF0, 0x6F, 0xF7 };
    memory.push (10, on, 3);
    memory.push (11, clock, 1);   // clock is not part of a take
    memory.push (12, sysex, 3);   // nor SysEx
    CHECK (memory.pushed() == 1);
    CHECK (memory.since (0).size() == 1);
    CHECK (memory.since (11).empty());

    // Past the ring's size the oldest go, and nothing older than the ring is returned.
    for (int i = 0; i < rndtake::NoteMemory::kEvents + 10; ++i)
        memory.push (100 + i, on, 3);
    const auto all = memory.since (0);
    CHECK (all.size() == static_cast<std::size_t> (rndtake::NoteMemory::kEvents));
    CHECK (all.front().ns == 100 + 10);
    memory.clear();
}

static void testStretch()
{
    using namespace rndtake;
    const std::int64_t t0 = 1000 * sec;
    std::vector<Event> e;
    note (e, t0 + 1 * sec, sec / 2, 1, 48);          // the old seed
    note (e, t0 + 20 * sec, sec / 2, 1, 50);         // after the change
    note (e, t0 + 24 * sec, sec / 2, 2, 62);
    std::vector<SeedAt> seeds { { t0 + 10 * sec, 0xaa442ce7u } };

    // Since the seed changed: from just before the first note after it, to two seconds past the last event.
    auto s = chooseStretch (e, seeds, t0 + 40 * sec);
    CHECK (s.ok);
    CHECK (s.reach == "since-change");
    CHECK (s.start == t0 + 20 * sec - sec / 4);
    CHECK (s.end == t0 + 24 * sec + sec / 2 + 2 * sec);

    // Not past now, while a note is still playing.
    s = chooseStretch (e, seeds, t0 + 25 * sec);
    CHECK (s.end == t0 + 25 * sec);

    // No change in memory: everything.
    s = chooseStretch (e, {}, t0 + 40 * sec);
    CHECK (s.ok && s.reach == "everything" && s.start == t0 + 1 * sec - sec / 4);

    // A change after the last note: nothing to keep, and it says so.
    s = chooseStretch (e, { { t0 + 30 * sec, 1u } }, t0 + 40 * sec);
    CHECK (! s.ok);
    CHECK_MSG (s.why.find ("since its seed changed") != std::string::npos, s.why);

    // Never before the change, even for the quarter second of lead.
    s = chooseStretch (e, { { t0 + 20 * sec - 1000, 1u } }, t0 + 40 * sec);
    CHECK (s.start == t0 + 20 * sec - 1000);
}

static void testKeep()
{
    using namespace rndtake;
    const auto root = scratch ("rnd-take-test");
    const auto lib = root / "library";
    enkerli::suitelib::setLibraryDir (lib);

    const std::int64_t t0 = 5000 * sec;
    Request r;
    note (r.events, t0 + 1 * sec, sec / 2, 3, 40);              // before the change: not in the take
    // A note held across the change: its note-off must not start the take's track.
    r.events.push_back (ev (t0 + 9 * sec, 0x90, 55, 90));
    r.events.push_back (ev (t0 + 12 * sec, 0x80, 55, 0));
    note (r.events, t0 + 12 * sec, sec / 2, 1, 60);
    note (r.events, t0 + 13 * sec, sec / 2, 2, 64);
    note (r.events, t0 + 14 * sec, sec / 2, 1, 67);
    r.events.push_back (ev (t0 + 15 * sec, 0x91, 72, 100));    // still held when Keep is pressed
    r.source = "direct port";
    r.seeds = { { t0 + 10 * sec, 0xaa442ce7u } };
    r.device.seed = 0xaa442ce7u;
    r.device.tempoBpm = 125;
    r.device.engines = { { 0, "FM" }, { 1, "Pluck" }, { 2, "Drum" } };
    r.device.mutedTracks = std::vector<int> { 2 };
    r.nowNs = t0 + 16 * sec;
    r.whenIso = "2026-12-14T02:30:00Z";
    r.folderStamp = "2026-12-13 21-30-00";
    r.version = "0.1.0";

    const auto k = keep (r, root / "Takes");
    CHECK_MSG (k.ok, k.error);
    CHECK (k.folder == root / "Takes" / "RND Companion" / "2026-12-13 21-30-00 RND aa442ce7");
    CHECK (k.notes == 4);    // 60, 64, 67 and the held 72; not 40, not 55
    CHECK (k.tracks == 2);

    // take.json: the format, the lanes that hold something, and nothing else.
    const auto take = slurp (k.folder / "take.json");
    CHECK (take.find ("\"format\": \"mtilt-take\"") != std::string::npos);
    CHECK (take.find ("\"piece\": \"rnd-companion\"") != std::string::npos);
    CHECK (take.find ("\"reach\": \"since-change\"") != std::string::npos);
    CHECK (take.find ("\"name\": \"Track 1 (FM)\"") != std::string::npos);
    CHECK (take.find ("\"name\": \"Track 2 (Pluck)\"") != std::string::npos);
    CHECK_MSG (take.find ("Track 3") == std::string::npos, "track 3 played only before the change");
    CHECK (take.find ("\"kind\": \"seed\"") != std::string::npos);
    CHECK (take.find ("\"file\": \"state/rnd.json\"") != std::string::npos);
    CHECK_MSG (take.find ("\"clock\"") == std::string::npos, "no clock was followed, so none is claimed");

    // The seed's state: only what the device reported, and the mutes as 1-based tracks.
    const auto state = slurp (k.folder / "state" / "rnd.json");
    CHECK (state.find ("\"seed\": \"0xaa442ce7\"") != std::string::npos);
    CHECK (state.find ("\"tempoBpm\": 125") != std::string::npos);
    CHECK_MSG (state.find ("\"tonic\"") == std::string::npos, "the device never reported a tonic");
    CHECK (state.find ("\"mutedTracks\": [\n    3\n  ]") != std::string::npos);

    // take.mid: type 1, a track for the markers and one per RND track, times in seconds at 120 BPM.
    const auto mid = rndtest::readSmf ((k.folder / "take.mid").string());
    CHECK (mid.format == 1);
    CHECK (mid.numTracks == 3);
    CHECK (mid.ticksPerQuarter == 960);
    CHECK (mid.noteOns.size() == 4);
    if (mid.noteOns.size() == 4)
    {
        // The take starts a quarter second before its first note: 0.25 s = 480 ticks.
        CHECK (mid.noteOns[0].tick == 480 && mid.noteOns[0].channel == 1 && mid.noteOns[0].note == 60);
        // (The scanner lists notes track by track: Track 1's two, then Track 2's.)
        CHECK (mid.noteOns[1].tick == 480 + 2 * 1920 && mid.noteOns[1].note == 67);
        CHECK (mid.noteOns[2].tick == 480 + 1920 && mid.noteOns[2].channel == 2);
    }
    // The held note is ended inside the file: count note-offs for 72 by hand.
    {
        const auto bytes = slurp (k.folder / "take.mid");
        CHECK_MSG (bytes.find (std::string ("\x81\x48\x00", 3)) != std::string::npos, "note-off for the held note");
        CHECK_MSG (bytes.find (std::string ("\x80\x37\x00", 3)) == std::string::npos, "no orphan note-off for 55");
        CHECK (bytes.find ("RND seed 0xaa442ce7") != std::string::npos);
    }

    // The library item and the keep call.
    CHECK_MSG (! k.item.empty(), k.itemError);
    const auto item = slurp (lib / "items" / k.item);
    CHECK (item.find ("\"format\": \"mtilt-take\"") != std::string::npos);
    CHECK (item.find ("\"kind\": \"clip\"") != std::string::npos);
    CHECK (item.find ("\"localOnly\": true") != std::string::npos);
    CHECK (item.find ("\"lanes\": \"notes,markers,seed\"") != std::string::npos);
    CHECK (item.find ("\"title\": \"RND aa442ce7, 2026-12-13 21:30\"") != std::string::npos);
    // The folder is recorded as "~/…" when it is under the home folder, so the account name stays home
    // (audit 2026-12-13, finding 2), and as it is otherwise. Run with HOME at the scratch folder's parent
    // and without, both hold.
    CHECK (item.find ("\"folder\": \"" + enkerli::suitelib::folderForItem (k.folder) + "\"") != std::string::npos);
    if (const char* home = std::getenv ("HOME"); home != nullptr && *home != 0
        && k.folder.string().rfind (std::string (home) + "/", 0) == 0)
        CHECK (item.find (std::string ("\"") + home) == std::string::npos);
    CHECK_MSG (! k.call.empty(), k.callError);
    int calls = 0;
    for (const auto& f : std::filesystem::directory_iterator (lib / "calls"))
    {
        ++calls;
        const auto text = slurp (f.path());
        CHECK (text.find ("\"format\": \"mtilt-keep-call\"") != std::string::npos);
        CHECK (text.find ("\"start\": " + std::to_string (t0 + 12 * sec - sec / 4)) != std::string::npos);
        CHECK (text.find ("\"end\": " + std::to_string (t0 + 16 * sec)) != std::string::npos);
    }
    CHECK (calls == 1);

    // Keeping again never writes over the take: a new folder.
    const auto again = keep (r, root / "Takes");
    CHECK (again.ok && again.folder != k.folder);

    // The device reported a different seed from the one the take ends on: none of its facts are written.
    r.device.seed = 0x12345678u;
    r.folderStamp = "2026-12-13 21-31-00";
    const auto other = keep (r, root / "Takes");
    const auto otherState = slurp (other.folder / "state" / "rnd.json");
    CHECK (otherState.find ("tempoBpm") == std::string::npos);
    CHECK (otherState.find ("mutedTracks") == std::string::npos);
    CHECK (slurp (other.folder / "take.json").find ("(FM)") == std::string::npos);

    enkerli::suitelib::setLibraryDir ({});
}

static void testNoSeedKnown()
{
    using namespace rndtake;
    const auto root = scratch ("rnd-take-test-noseed");
    enkerli::suitelib::setLibraryDir (root / "library");
    Request r;
    note (r.events, 10 * sec, sec, 4, 70);
    r.nowNs = 12 * sec;
    r.folderStamp = "2026-12-13 22-00-00";
    const auto k = keep (r, root / "Takes");
    CHECK_MSG (k.ok, k.error);
    const auto take = slurp (k.folder / "take.json");
    // A lane is listed only when it holds something: no seed known, no seed or markers lane.
    CHECK (take.find ("\"kind\": \"seed\"") == std::string::npos);
    CHECK (take.find ("\"kind\": \"markers\"") == std::string::npos);
    CHECK (take.find ("\"reach\": \"everything\"") != std::string::npos);
    CHECK (! std::filesystem::exists (k.folder / "state"));
    enkerli::suitelib::setLibraryDir ({});
}

static void testAudio()
{
    using namespace rndtake;
    // The memory: blocks at a known moment come back where they were, silence where it holds nothing.
    static AudioMemory memory;   // static: its anchors are a large array
    memory.prepare (1000.0);     // 1000 frames a second keeps the numbers plain
    CHECK (memory.ready());
    std::vector<float> left (100), right (100);
    const std::int64_t t0 = 7000 * sec;
    for (int b = 0; b < 30; ++b)   // three seconds, 100 frames a block, every tenth of a second
    {
        for (int i = 0; i < 100; ++i) { left[(size_t) i] = 0.5f; right[(size_t) i] = -0.25f; }
        const float* ch[] = { left.data(), right.data() };
        memory.push (t0 + b * (sec / 10), ch, 2, 100);
    }
    auto c = memory.between (t0 + sec, t0 + 2 * sec);
    CHECK (c.sampleRate == 1000.0 && c.frames.size() == 2000 && c.heard == 1000);
    CHECK (c.frames[0] == 16384 && c.frames[1] == -8192);   // 0.5 and -0.25 as 16-bit
    // Reaching past what it holds: silence after the last frame, and heard counts only what it had.
    c = memory.between (t0 + 2 * sec, t0 + 4 * sec);
    CHECK (c.frames.size() == 4000 && c.heard == 1000);
    CHECK (c.frames[2 * 999] == 16384 && c.frames[2 * 1000] == 0);
    // Before it began: silence, then the sound where it starts.
    c = memory.between (t0 - sec, t0 + sec);
    CHECK (c.heard == 1000 && c.frames[0] == 0 && c.frames[2 * 1000] == 16384);
    // One channel is heard on both sides.
    memory.prepare (1000.0);
    const float* mono[] = { left.data() };
    memory.push (t0, mono, 1, 100);
    c = memory.between (t0, t0 + sec / 10);
    CHECK (c.heard == 100 && c.frames[1] == 16384);
    // Gone round: only the newest five minutes are there.
    memory.prepare (1000.0);
    std::vector<float> block (1000, 0.1f);
    const float* one[] = { block.data() };
    for (int b = 0; b < 400; ++b) memory.push (t0 + b * sec, one, 1, 1000);   // 400 s into 300 s of memory
    CHECK (memory.between (t0 + 50 * sec, t0 + 51 * sec).heard == 0);
    CHECK (memory.between (t0 + 350 * sec, t0 + 351 * sec).heard == 1000);

    // The WAV: RIFF, 16-bit stereo at the memory's rate.
    const auto wav = wavFile (memory.between (t0 + 350 * sec, t0 + 351 * sec));
    CHECK (wav.size() == 44 + 4000 && std::string (wav.begin(), wav.begin() + 4) == "RIFF" && std::string (wav.begin() + 8, wav.begin() + 12) == "WAVE");
    CHECK (wav[22] == 2 && wav[24] == 0xe8 && wav[25] == 0x03 && wav[34] == 16);   // stereo, 1000 Hz, 16 bits

    // Keep with the RND's sound: rnd.wav, the take's main audio lane, and the item says so.
    const auto root = scratch ("rnd-take-test-audio");
    enkerli::suitelib::setLibraryDir (root / "library");
    Request r;
    note (r.events, t0 + 360 * sec, sec, 1, 60);
    r.nowNs = t0 + 362 * sec;
    r.folderStamp = "2026-12-20 10-00-00";
    const auto s = chooseStretch (r.events, r.seeds, r.nowNs);
    r.audio = memory.between (s.start, s.end);
    const auto k = keep (r, root / "Takes");
    CHECK_MSG (k.ok, k.error);
    CHECK (k.audio && std::filesystem::exists (k.folder / "rnd.wav"));
    const auto take = slurp (k.folder / "take.json");
    CHECK (take.find ("\"file\": \"rnd.wav\"") != std::string::npos && take.find ("\"role\": \"main\"") != std::string::npos);
    std::string item;
    for (const auto& f : std::filesystem::directory_iterator (root / "library" / "items")) item = slurp (f.path());
    CHECK (item.find ("\"lanes\": \"notes,audio\"") != std::string::npos && item.find ("\"audio\": true") != std::string::npos);
    // Without sound in memory for the stretch: no rnd.wav, no audio lane, as before.
    Request quiet = r;
    quiet.audio = memory.between (t0, t0 + sec);   // long gone
    quiet.folderStamp = "2026-12-20 10-01-00";
    const auto q = keep (quiet, root / "Takes");
    CHECK (q.ok && ! q.audio && ! std::filesystem::exists (q.folder / "rnd.wav"));
    CHECK (slurp (q.folder / "take.json").find ("\"kind\": \"audio\"") == std::string::npos);
    enkerli::suitelib::setLibraryDir ({});
}

int main()
{
    testMemory();
    testStretch();
    testKeep();
    testNoSeedKnown();
    testAudio();
    std::printf ("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
