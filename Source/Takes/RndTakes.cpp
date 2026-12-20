#include "RndTakes.h"

#include "../Protocol/RndProtocol.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <random>
#include <set>

namespace rndtake
{
namespace fs = std::filesystem;

namespace
{
// ── A small JSON writer ──────────────────────────────────────────────────────
// Objects keep the order their keys were added in, so take.json reads in the
// order LIBRARY_SPEC §8 lists the fields. Writing only: nothing here parses.
struct Json
{
    enum class Kind { null, boolean, number, integer, string, array, object };
    Kind kind = Kind::null;
    bool b = false;
    double d = 0;
    long long i = 0;
    std::string s;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;

    Json() = default;
    Json (bool v) : kind (Kind::boolean), b (v) {}
    Json (int v) : kind (Kind::integer), i (v) {}
    Json (long long v) : kind (Kind::integer), i (v) {}
    Json (double v) : kind (Kind::number), d (v) {}
    Json (const char* v) : kind (Kind::string), s (v) {}
    Json (std::string v) : kind (Kind::string), s (std::move (v)) {}

    static Json object() { Json j; j.kind = Kind::object; return j; }
    static Json array()  { Json j; j.kind = Kind::array;  return j; }

    Json& set (const std::string& key, Json value) { fields.emplace_back (key, std::move (value)); return *this; }
    Json& add (Json value) { items.push_back (std::move (value)); return *this; }

    void write (std::string& out, int indent, int depth) const
    {
        const auto newline = [&] (int level)
        {
            out += '\n';
            out.append (static_cast<std::size_t> (indent * level), ' ');
        };
        switch (kind)
        {
            case Kind::null:    out += "null"; break;
            case Kind::boolean: out += b ? "true" : "false"; break;
            case Kind::integer: out += std::to_string (i); break;
            case Kind::number:
            {
                if (! std::isfinite (d)) { out += "0"; break; }
                char buf[32];
                std::snprintf (buf, sizeof (buf), "%.10g", d);
                out += buf;
                break;
            }
            case Kind::string:  quote (out, s); break;
            case Kind::array:
                if (items.empty()) { out += "[]"; break; }
                out += '[';
                for (std::size_t n = 0; n < items.size(); ++n)
                {
                    if (n > 0) out += ',';
                    newline (depth + 1);
                    items[n].write (out, indent, depth + 1);
                }
                newline (depth);
                out += ']';
                break;
            case Kind::object:
                if (fields.empty()) { out += "{}"; break; }
                out += '{';
                for (std::size_t n = 0; n < fields.size(); ++n)
                {
                    if (n > 0) out += ',';
                    newline (depth + 1);
                    quote (out, fields[n].first);
                    out += ": ";
                    fields[n].second.write (out, indent, depth + 1);
                }
                newline (depth);
                out += '}';
                break;
        }
    }

    std::string text() const { std::string out; write (out, 2, 0); out += '\n'; return out; }

    static void quote (std::string& out, const std::string& v)
    {
        out += '"';
        for (const unsigned char c : v)
        {
            switch (c)
            {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20)
                    {
                        char buf[8];
                        std::snprintf (buf, sizeof (buf), "\\u%04x", c);
                        out += buf;
                    }
                    else
                        out += static_cast<char> (c);   // UTF-8 passes through
            }
        }
        out += '"';
    }
};

double secondsBetween (std::int64_t a, std::int64_t b) { return static_cast<double> (b - a) / 1.0e9; }
double rounded (double v, double step) { return std::round (v / step) * step; }

// 120 BPM, 960 ticks a quarter: 1920 ticks a second. The RND reports a tempo,
// but PROTOCOL.md's capture had a note grid that does not divide evenly into
// it, so the file does not claim one: its times are right in seconds, and a
// DAW that imports it places it by those seconds at 120.
constexpr int kTicksPerQuarter = 960;
constexpr double kTicksPerSecond = 1920.0;

std::string nowIso()
{
    const std::time_t t = std::time (nullptr);
    std::tm tm {};
#if defined(_WIN32)
    gmtime_s (&tm, &t);
#else
    gmtime_r (&t, &tm);
#endif
    char buf[32];
    std::strftime (buf, sizeof (buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::string nowStamp()
{
    const std::time_t t = std::time (nullptr);
    std::tm tm {};
#if defined(_WIN32)
    localtime_s (&tm, &t);
#else
    localtime_r (&t, &tm);
#endif
    char buf[32];
    std::strftime (buf, sizeof (buf), "%Y-%m-%d %H-%M-%S", &tm);
    return buf;
}

std::string uuid()
{
    std::random_device rd;
    std::mt19937_64 gen ((static_cast<std::uint64_t> (rd()) << 32) ^ rd() ^ static_cast<std::uint64_t> (steadyNanos()));
    std::uint8_t b[16];
    for (int k = 0; k < 16; k += 8)
    {
        const auto v = gen();
        for (int j = 0; j < 8; ++j) b[k + j] = static_cast<std::uint8_t> (v >> (8 * j));
    }
    b[6] = static_cast<std::uint8_t> ((b[6] & 0x0F) | 0x40);   // version 4
    b[8] = static_cast<std::uint8_t> ((b[8] & 0x3F) | 0x80);   // variant
    char out[40];
    std::snprintf (out, sizeof (out), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                   b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return out;
}

std::string id8 (const std::string& id)
{
    std::string s;
    for (char c : id) if (c != '-' && s.size() < 8) s += c;
    return s;
}

bool writeFile (const fs::path& path, const std::string& bytes)
{
    std::ofstream f (path, std::ios::binary);
    f.write (bytes.data(), static_cast<std::streamsize> (bytes.size()));
    return static_cast<bool> (f);
}

// ── MIDI file bytes ──────────────────────────────────────────────────────────
void u32 (std::vector<std::uint8_t>& o, std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) o.push_back (static_cast<std::uint8_t> (v >> s)); }
void u16 (std::vector<std::uint8_t>& o, std::uint16_t v) { o.push_back (static_cast<std::uint8_t> (v >> 8)); o.push_back (static_cast<std::uint8_t> (v)); }
void vlq (std::vector<std::uint8_t>& o, std::uint32_t v)
{
    std::uint8_t buf[5]; int n = 0;
    buf[n++] = static_cast<std::uint8_t> (v & 0x7F);
    while ((v >>= 7) != 0) buf[n++] = static_cast<std::uint8_t> (0x80 | (v & 0x7F));
    while (n > 0) o.push_back (buf[--n]);
}

struct TrackEvent { std::uint32_t tick; int order; std::vector<std::uint8_t> bytes; };   // bytes: status.. or FF type len data

void meta (std::vector<TrackEvent>& t, std::uint32_t tick, std::uint8_t type, const std::string& text, int order = 0)
{
    std::vector<std::uint8_t> b { 0xFF, type };
    std::vector<std::uint8_t> len; vlq (len, static_cast<std::uint32_t> (text.size()));
    b.insert (b.end(), len.begin(), len.end());
    b.insert (b.end(), text.begin(), text.end());
    t.push_back ({ tick, order, std::move (b) });
}

void chunk (std::vector<std::uint8_t>& file, std::vector<TrackEvent> events)
{
    std::stable_sort (events.begin(), events.end(), [] (const TrackEvent& a, const TrackEvent& b)
                      { return a.tick != b.tick ? a.tick < b.tick : a.order < b.order; });
    std::vector<std::uint8_t> body;
    std::uint32_t at = 0;
    for (const auto& e : events)
    {
        vlq (body, e.tick - at);
        at = e.tick;
        body.insert (body.end(), e.bytes.begin(), e.bytes.end());
    }
    body.insert (body.end(), { 0x00, 0xFF, 0x2F, 0x00 });   // end of track
    file.insert (file.end(), { 'M', 'T', 'r', 'k' });
    u32 (file, static_cast<std::uint32_t> (body.size()));
    file.insert (file.end(), body.begin(), body.end());
}

std::uint32_t tickAt (const Stretch& s, std::int64_t ns)
{
    const double t = std::max (0.0, secondsBetween (s.start, ns)) * kTicksPerSecond;
    return static_cast<std::uint32_t> (std::llround (t));
}

/// The channels that played a note in the stretch, in order.
std::vector<int> channelsWithNotes (const std::vector<Event>& events, const Stretch& s)
{
    std::set<int> ch;
    for (const auto& e : events)
        if (e.ns >= s.start && e.ns < s.end && e.isNoteOn())
            ch.insert (e.channel());
    return { ch.begin(), ch.end() };
}

/// The seed playing as the stretch starts, then each change inside it, with
/// its time in seconds from the take's start.
std::vector<std::pair<double, std::uint32_t>> seedsIn (const Request& r, const Stretch& s)
{
    std::vector<std::pair<double, std::uint32_t>> out;
    std::optional<std::uint32_t> first;
    for (const auto& sa : r.seeds)
        if (sa.ns <= s.start) first = sa.seed;
    if (! first && r.device.seed)
    {
        // No change in memory before the start: the device was on the seed it
        // is on now, unless a change inside the take says otherwise.
        bool changedInside = false;
        for (const auto& sa : r.seeds) if (sa.ns > s.start && sa.ns < s.end) changedInside = true;
        if (! changedInside) first = r.device.seed;
    }
    if (first) out.emplace_back (0.0, *first);
    for (const auto& sa : r.seeds)
        if (sa.ns > s.start && sa.ns < s.end && (out.empty() || out.back().second != sa.seed))
            out.emplace_back (secondsBetween (s.start, sa.ns), sa.seed);
    return out;
}

std::string trackName (const Request& r, int channel, const std::vector<std::pair<double, std::uint32_t>>& seeds)
{
    std::string name = "Track " + std::to_string (channel);
    // An engine name belongs to the seed the device described, so it is only
    // put beside a track when the whole take is that one seed.
    if (seeds.size() == 1 && r.device.seed == seeds.front().second)
        for (const auto& [track, engine] : r.device.engines)
            if (track + 1 == channel && ! engine.empty())
                name += " (" + engine + ")";
    return name;
}
}  // namespace

std::string seedText (std::uint32_t seed) { return rnd::formatSeed (seed); }

//==============================================================================
// The RND's sound

namespace
{
std::int16_t s16 (float v) noexcept
{
    const float c = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    return static_cast<std::int16_t> (std::lround (c * 32767.0f));
}
}

void AudioMemory::prepare (double sampleRate)
{
    rate = sampleRate > 0.0 ? sampleRate : 0.0;
    frames = rate > 0.0 ? static_cast<std::size_t> (rate * kSeconds) : 0;
    ring.assign (frames * 2, 0);
    written.store (0, std::memory_order_release);
    anchorCount.store (0, std::memory_order_release);
}

void AudioMemory::push (std::int64_t blockNs, const float* const* channels, int numChannels, int numFrames) noexcept
{
    if (! ready() || channels == nullptr || numChannels < 1 || numFrames <= 0 || channels[0] == nullptr)
        return;
    const float* left = channels[0];
    const float* right = numChannels > 1 && channels[1] != nullptr ? channels[1] : left;
    const auto w = written.load (std::memory_order_relaxed);
    const auto ac = anchorCount.load (std::memory_order_relaxed);
    if (ac == 0 || w - anchors[static_cast<std::size_t> ((ac - 1) % kAnchors)].frame >= static_cast<std::uint64_t> (rate))
    {
        anchors[static_cast<std::size_t> (ac % kAnchors)] = { w, blockNs };
        anchorCount.store (ac + 1, std::memory_order_release);
    }
    for (int i = 0; i < numFrames; ++i)
    {
        const auto at = static_cast<std::size_t> ((w + static_cast<std::uint64_t> (i)) % frames) * 2;
        ring[at] = s16 (left[i]);
        ring[at + 1] = s16 (right[i]);
    }
    written.store (w + static_cast<std::uint64_t> (numFrames), std::memory_order_release);
}

AudioMemory::Clip AudioMemory::between (std::int64_t fromNs, std::int64_t toNs) const
{
    Clip c;
    c.sampleRate = rate;
    if (! ready() || toNs <= fromNs)
        return c;
    const auto want = static_cast<std::size_t> (std::llround (static_cast<double> (toNs - fromNs) * rate / 1.0e9));
    c.frames.assign (want * 2, 0);
    const auto w = written.load (std::memory_order_acquire);
    const auto ac = anchorCount.load (std::memory_order_acquire);
    if (w == 0 || ac == 0)
        return c;

    // The anchor nearest the start: the device's clock and the shared one drift apart a little over minutes.
    Anchor best = anchors[static_cast<std::size_t> ((ac - 1) % kAnchors)];
    for (std::uint64_t k = ac > static_cast<std::uint64_t> (kAnchors) ? ac - kAnchors : 0; k < ac; ++k)
    {
        const auto& a = anchors[static_cast<std::size_t> (k % kAnchors)];
        if (std::llabs (a.ns - fromNs) < std::llabs (best.ns - fromNs)) best = a;
    }
    const auto first = static_cast<std::int64_t> (best.frame)
                     + static_cast<std::int64_t> (std::llround (static_cast<double> (fromNs - best.ns) * rate / 1.0e9));
    const auto oldest = static_cast<std::int64_t> (w > frames ? w - frames : 0);
    std::int64_t lo = -1, hi = -1;   // the frames copied, [lo, hi)
    for (std::size_t i = 0; i < want; ++i)
    {
        const auto f = first + static_cast<std::int64_t> (i);
        if (f < oldest || f >= static_cast<std::int64_t> (w)) continue;
        const auto at = static_cast<std::size_t> (f % static_cast<std::int64_t> (frames)) * 2;
        c.frames[i * 2] = ring[at];
        c.frames[i * 2 + 1] = ring[at + 1];
        if (lo < 0) lo = f;
        hi = f + 1;
    }
    if (lo < 0)
        return c;
    // The writer may have gone round over the oldest of them while they were copied: those are left silent.
    const auto now = written.load (std::memory_order_acquire);
    const auto safe = static_cast<std::int64_t> (now > frames ? now - frames : 0);
    for (auto f = lo; f < std::min (hi, safe); ++f)
    {
        const auto i = static_cast<std::size_t> (f - first);
        c.frames[i * 2] = c.frames[i * 2 + 1] = 0;
    }
    c.heard = static_cast<std::size_t> (hi - std::max (lo, safe) > 0 ? hi - std::max (lo, safe) : 0);
    return c;
}

std::vector<std::uint8_t> wavFile (const AudioMemory::Clip& clip)
{
    const auto bytes = static_cast<std::uint32_t> (clip.frames.size() * 2);
    const auto sr = static_cast<std::uint32_t> (std::lround (clip.sampleRate));
    std::vector<std::uint8_t> o;
    o.reserve (44 + bytes);
    const auto tag = [&o] (const char* t) { o.insert (o.end(), t, t + 4); };
    const auto le32 = [&o] (std::uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back (static_cast<std::uint8_t> (v >> (8 * i))); };
    const auto le16 = [&o] (std::uint16_t v) { o.push_back (static_cast<std::uint8_t> (v)); o.push_back (static_cast<std::uint8_t> (v >> 8)); };
    tag ("RIFF"); le32 (36 + bytes); tag ("WAVE");
    tag ("fmt "); le32 (16); le16 (1); le16 (2); le32 (sr); le32 (sr * 4); le16 (4); le16 (16);
    tag ("data"); le32 (bytes);
    for (const auto v : clip.frames) le16 (static_cast<std::uint16_t> (v));
    return o;
}

std::vector<Event> NoteMemory::since (std::int64_t fromNs) const
{
    const auto end = count.load (std::memory_order_acquire);
    const auto first = end > static_cast<std::uint64_t> (kEvents) ? end - kEvents : 0;
    std::vector<Event> out;
    std::vector<std::uint64_t> index;
    out.reserve (static_cast<std::size_t> (end - first));
    for (auto n = first; n < end; ++n)
    {
        const auto& e = ring[static_cast<std::size_t> (n % kEvents)];
        if (e.ns >= fromNs) { out.push_back (e); index.push_back (n); }
    }
    // Whatever the writer reached meanwhile has overwritten the oldest slots:
    // drop those rather than keep a half-written event.
    const auto after = count.load (std::memory_order_acquire);
    if (after > static_cast<std::uint64_t> (kEvents))
    {
        const auto safe = after - kEvents;
        std::size_t k = 0;
        while (k < index.size() && index[k] < safe) ++k;
        out.erase (out.begin(), out.begin() + static_cast<long> (k));
    }
    return out;
}

Stretch chooseStretch (const std::vector<Event>& events, const std::vector<SeedAt>& seeds, std::int64_t nowNs)
{
    Stretch s;
    const std::int64_t oldest = nowNs - NoteMemory::kReachNs;
    std::int64_t from = oldest;
    s.reach = "everything";
    for (const auto& sa : seeds)
        if (sa.ns > from && sa.ns <= nowNs) { from = sa.ns; s.reach = "since-change"; }

    std::int64_t firstNote = -1, lastEvent = -1;
    for (const auto& e : events)
    {
        if (e.ns < from || e.ns > nowNs) continue;
        if (e.isNoteOn() && firstNote < 0) firstNote = e.ns;
        if (firstNote >= 0) lastEvent = e.ns;
    }
    if (firstNote < 0)
    {
        s.why = s.reach == "since-change" ? "No notes from the RND since its seed changed."
                                          : "No notes from the RND yet.";
        return s;
    }
    // A quarter second before the first note, not before the change; two
    // seconds after the last thing heard (a note-off, a controller), not past now.
    s.start = std::max (from, firstNote - 250'000'000);
    s.end = std::min (nowNs, lastEvent + 2'000'000'000);
    if (s.end - s.start < 100'000'000) s.end = s.start + 100'000'000;
    s.ok = true;
    return s;
}

std::vector<std::uint8_t> midiFile (const Request& r, const Stretch& s)
{
    const auto channels = channelsWithNotes (r.events, s);
    const auto seeds = seedsIn (r, s);

    std::vector<std::uint8_t> file { 'M', 'T', 'h', 'd' };
    u32 (file, 6);
    u16 (file, 1);
    u16 (file, static_cast<std::uint16_t> (1 + channels.size()));
    u16 (file, kTicksPerQuarter);

    // Track 0: tempo, then a marker per seed (meta 0x06, LIBRARY_SPEC §8 `markers`).
    {
        std::vector<TrackEvent> t;
        t.push_back ({ 0, 0, { 0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20 } });   // 500000 us a quarter: 120 BPM
        meta (t, 0, 0x03, "RND Companion take", 1);
        for (const auto& [at, seed] : seeds)
            meta (t, static_cast<std::uint32_t> (std::llround (at * kTicksPerSecond)), 0x06, "RND seed " + seedText (seed), 2);
        chunk (file, std::move (t));
    }

    for (const int ch : channels)
    {
        std::vector<TrackEvent> t;
        meta (t, 0, 0x03, trackName (r, ch, seeds));
        int order = 1;
        std::set<int> held;
        for (const auto& e : r.events)
        {
            if (e.ns < s.start || e.ns >= s.end || e.channel() != ch) continue;
            const int kind = e.bytes[0] & 0xF0;
            // A note-off whose note-on came before the take started belongs to
            // the take before this one: leave it out, rather than start on a release.
            const bool off = kind == 0x80 || (kind == 0x90 && e.size == 3 && e.bytes[2] == 0);
            if (off && held.count (e.bytes[1]) == 0) continue;
            if (kind == 0x90 && ! off) held.insert (e.bytes[1]);
            if (off) held.erase (e.bytes[1]);
            t.push_back ({ tickAt (s, e.ns), order++, std::vector<std::uint8_t> (e.bytes, e.bytes + e.size) });
        }
        // A note still sounding at the end of the take ends with it, so the file never holds a stuck note.
        const auto endTick = tickAt (s, s.end);
        for (const int note : held)
            t.push_back ({ endTick, order++, { static_cast<std::uint8_t> (0x80 | (ch - 1)), static_cast<std::uint8_t> (note), 0 } });
        chunk (file, std::move (t));
    }
    return file;
}

fs::path defaultTakesRoot()
{
    // The suite's takes folder: <Music>/MTILT/Takes, or Takes/ in the folder
    // the musicker moved the library to (LIBRARY_SPEC §10).
    return enkerli::suitelib::takesDir();
}

Kept keep (const Request& r, const fs::path& takesRoot)
{
    Kept k;
    const auto s = chooseStretch (r.events, r.seeds, r.nowNs);
    if (! s.ok) { k.error = s.why; return k; }
    if (takesRoot.empty()) { k.error = "There is no Music folder to keep takes in."; return k; }

    const auto channels = channelsWithNotes (r.events, s);
    const auto seeds = seedsIn (r, s);
    const std::string when = r.whenIso.empty() ? nowIso() : r.whenIso;
    const std::string stamp = r.folderStamp.empty() ? nowStamp() : r.folderStamp;
    const std::string seedName = seeds.empty() ? std::string() : seedText (seeds.front().second).substr (2);
    const std::string title = seeds.empty() ? "RND take" : "RND " + seedName;

    // The take's folder. Keeping again never writes over a take: a new folder each time.
    std::error_code ec;
    const fs::path pieceDir = takesRoot / "RND Companion";
    fs::create_directories (pieceDir, ec);
    fs::path dir = pieceDir / (stamp + " " + title);
    for (int n = 2; fs::exists (dir, ec) && n < 100; ++n)
        dir = pieceDir / (stamp + " " + title + " " + std::to_string (n));
    if (! fs::create_directory (dir, ec)) { k.error = "Could not make " + dir.string(); return k; }
    k.folder = dir;

    // take.mid
    const auto mid = midiFile (r, s);
    if (! writeFile (dir / "take.mid", std::string (mid.begin(), mid.end())))
    {
        k.error = "Could not write " + (dir / "take.mid").string();
        return k;
    }

    // rnd.wav: the RND's own sound over the same stretch, when its audio input was open.
    const bool hasAudio = r.audio && r.audio->heard > 0 && r.audio->sampleRate > 0.0;
    if (hasAudio)
    {
        const auto wav = wavFile (*r.audio);
        if (! writeFile (dir / "rnd.wav", std::string (wav.begin(), wav.end())))
        {
            k.error = "Could not write " + (dir / "rnd.wav").string();
            return k;
        }
        k.audio = true;
    }

    // state/rnd.json: the seed, and only what the device reported about it.
    const bool hasState = ! seeds.empty();
    if (hasState)
    {
        auto st = Json::object();
        st.set ("format", "rnd-companion-take-state").set ("formatVersion", 1);
        st.set ("seed", seedText (seeds.front().second));
        if (seeds.size() > 1)
        {
            auto list = Json::array();
            for (const auto& [at, seed] : seeds)
                list.add (Json::object().set ("at", rounded (at, 0.001)).set ("seed", seedText (seed)));
            st.set ("seeds", list);
        }
        // What the device reported belongs to the seed it is on now: written
        // only when that is the seed the take ends on.
        if (r.device.seed && *r.device.seed == seeds.back().second)
        {
            auto rep = Json::object();
            rep.set ("seed", seedText (*r.device.seed));
            if (r.device.tempoBpm) rep.set ("tempoBpm", *r.device.tempoBpm);
            if (r.device.tonic) rep.set ("tonic", rnd::tonicName (*r.device.tonic));
            if (r.device.scaleIndex) rep.set ("scale", rnd::scaleName (*r.device.scaleIndex));
            if (! r.device.engines.empty())
            {
                auto list = Json::array();
                for (const auto& [track, engine] : r.device.engines)
                    list.add (Json::object().set ("track", track + 1).set ("engine", engine));
                rep.set ("engines", list);
            }
            st.set ("reported", rep);
            if (r.device.mutedTracks)
            {
                auto list = Json::array();
                for (int t : *r.device.mutedTracks) list.add (t + 1);
                st.set ("mutedTracks", list);
            }
        }
        st.set ("notesFrom", r.source);
        fs::create_directory (dir / "state", ec);
        if (! writeFile (dir / "state" / "rnd.json", st.text()))
        {
            k.error = "Could not write " + (dir / "state" / "rnd.json").string();
            return k;
        }
    }

    // take.json
    int notes = 0;
    for (const auto& e : r.events)
        if (e.ns >= s.start && e.ns < s.end && e.isNoteOn()) ++notes;
    const double seconds = rounded (secondsBetween (s.start, s.end), 0.001);

    auto lanes = Json::array();
    for (std::size_t n = 0; n < channels.size(); ++n)
        lanes.add (Json::object().set ("id", "track-" + std::to_string (channels[n])).set ("kind", "notes")
                       .set ("name", trackName (r, channels[n], seeds)).set ("track", static_cast<int> (n + 1)));
    if (hasAudio)   // the take's clock: what the RND played, as it sounded
        lanes.add (Json::object().set ("id", "rnd-audio").set ("kind", "audio").set ("name", "RND (its own sound)")
                       .set ("file", "rnd.wav").set ("role", "main"));
    if (! seeds.empty())
    {
        lanes.add (Json::object().set ("id", "seeds").set ("kind", "markers").set ("name", "Seeds").set ("track", 0));
        lanes.add (Json::object().set ("id", "rnd").set ("kind", "seed").set ("name", "RND seed " + seedText (seeds.front().second))
                       .set ("file", "state/rnd.json"));
    }

    auto take = Json::object();
    take.set ("format", "mtilt-take").set ("formatVersion", 1).set ("piece", "rnd-companion")
        .set ("title", title).set ("when", when).set ("seconds", seconds)
        .set ("keep", Json::object().set ("reach", s.reach))
        .set ("files", Json::object().set ("midi", "take.mid"))
        .set ("lanes", lanes);
    k.takeJson = take.text();
    if (! writeFile (dir / "take.json", k.takeJson)) { k.error = "Could not write " + (dir / "take.json").string(); return k; }
    k.ok = true;
    k.seconds = seconds;
    k.notes = notes;
    k.tracks = static_cast<int> (channels.size());

    // The library item: kind clip, format mtilt-take, take.json inline (LIBRARY_SPEC §8).
    {
        std::string laneKinds;
        for (const char* kind : { "notes", "audio", "markers", "seed" })
        {
            const std::string kd (kind);
            const bool has = kd == "notes" ? ! channels.empty() : kd == "audio" ? hasAudio : ! seeds.empty();
            if (has) laneKinds += (laneKinds.empty() ? "" : ",") + std::string (kind);
        }
        auto facets = Json::object();
        facets.set ("piece", "rnd-companion").set ("seconds", rounded (seconds, 0.1)).set ("notes", notes)
            .set ("lanes", laneKinds).set ("keep", s.reach);
        if (! seeds.empty()) facets.set ("seed", seedText (seeds.front().second));
        facets.set ("tracks", static_cast<int> (channels.size()));
        if (hasAudio) facets.set ("audio", true);
        facets.set ("localOnly", true);   // your own playing: kept here, never published by the library

        auto generator = Json::object().set ("app", "rnd-companion");
        if (! r.version.empty()) generator.set ("version", r.version);
        const std::string id = uuid();
        auto item = Json::object();
        item.set ("envelope", "enkerli-library-item").set ("envelopeVersion", 1).set ("id", id)
            .set ("kind", "clip").set ("format", "mtilt-take").set ("formatVersion", 1)
            .set ("title", title + ", " + stamp.substr (0, 10) + " " + stamp.substr (11, 5).replace (2, 1, ":"))
            .set ("creator", "user").set ("app", "rnd-companion").set ("savedAt", nowIso())
            .set ("provenance", Json::object().set ("license", "NOASSERTION").set ("generator", generator))
            .set ("facets", facets)
            .set ("tags", Json::array().add ("take").add ("rnd"))
            .set ("payload", Json::object()
                // "~/…", not the account name: items travel (iCloud, a zip, a bug report). Audit 2026-12-13, finding 2.
                .set ("folder", enkerli::suitelib::folderForItem (dir)).set ("take", take));
        std::string compactStamp = stamp;
        std::replace (compactStamp.begin(), compactStamp.end(), ' ', '-');
        const std::string name = "rnd-take-" + compactStamp + "-" + id8 (id) + ".json";
        std::string why;
        if (enkerli::suitelib::writeNewItem (name, item.text(), why)) k.item = name;
        else k.itemError = why;
    }

    // The keep call (LIBRARY_SPEC §8.1), so a piece with its own memory of sound adds it to this take.
    {
        const auto lib = enkerli::suitelib::libraryDir();
        if (lib.empty()) k.callError = "no home folder to keep the library in";
        else
        {
            const fs::path calls = lib / "calls";
            fs::create_directories (calls, ec);
            // Calls are kept a day: whoever writes one clears the older ones.
            const auto dayAgo = fs::file_time_type::clock::now() - std::chrono::hours (24);
            for (const auto& f : fs::directory_iterator (calls, ec))
            {
                const auto n = f.path().filename().string();
                if (n.rfind ("keep-", 0) == 0 && f.path().extension() == ".json" && f.last_write_time (ec) < dayAgo)
                    fs::remove (f.path(), ec);
            }
            const std::string id = uuid();
            auto call = Json::object();
            call.set ("format", "mtilt-keep-call").set ("formatVersion", 1).set ("id", id).set ("piece", "rnd-companion")
                .set ("when", when).set ("take", dir.string()).set ("clock", "steady")
                .set ("start", static_cast<long long> (s.start)).set ("end", static_cast<long long> (s.end));
            std::string compactStamp = stamp;
            std::replace (compactStamp.begin(), compactStamp.end(), ' ', '-');
            const std::string name = "keep-" + compactStamp + "-" + id8 (id) + ".json";
            // Written beside, then renamed: a reader never sees half a call.
            const fs::path tmp = calls / ("." + name + ".tmp"), final = calls / name;
            if (writeFile (tmp, call.text()) && (fs::rename (tmp, final, ec), ! ec)) k.call = id;
            else { fs::remove (tmp, ec); k.callError = "could not write " + final.string(); }
        }
    }
    return k;
}

}  // namespace rndtake
