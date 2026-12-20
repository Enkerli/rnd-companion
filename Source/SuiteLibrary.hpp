/*
 * The suite library folder, on disk (docs/LIBRARY_SPEC.md §3, "Desktop
 * plugins"). Every piece of the suite shares one folder:
 *
 *   macOS    ~/Library/Application Support/MTILT/Library
 *   Linux    $XDG_DATA_HOME/mtilt/library, else ~/.local/share/mtilt/library
 *   Windows  %APPDATA%\MTILT\Library
 *   iPad     <shared container>/Library/Application Support/MTILT/Library,
 *            once the shell calls setSharedContainer() with its App Group
 *            folder; until then, the app's own sandbox (the macOS path under
 *            its own HOME), so each app and its AUv3 keep separate folders.
 *
 * Before the suite was MTILT Suite, the folder was Enkerli/Library (Linux:
 * enkerli/library) in the same places. The first time a default folder is
 * used, the items of the earlier folder beside it are copied in, and a note
 * (.copied-from-enkerli) keeps that from happening again; the earlier folder
 * is left as it was.
 *
 * (A folder set in code with setLibraryDir() wins; then ENKERLI_LIBRARY_DIR,
 * when set: the tests use these. On a computer the musicker can move the
 * library and the takes elsewhere, an external drive say: see "A location
 * the musicker chose" below, and moveLibraryTo().)
 *
 * The mirror (docs/LIBRARY_SPEC.md §8): the library can be kept in step with a
 * second folder that some sync carries between devices, the suite's iCloud
 * folder. Each side gets the items it lacks, both ways; nothing is replaced or
 * deleted. On a Mac the plugins find the iCloud folder themselves, once an
 * iPad app has made it (~/Library/Mobile Documents/iCloud~com~enkerli~mtilt/
 * Documents/Library); an iPad app hands it over with setMirrorDir()
 * (SuiteLibraryCloud.mm); ENKERLI_LIBRARY_MIRROR_DIR names any folder, on any
 * platform. Listing and saving mirror; a file named .no-mirror in the library
 * folder turns it off on that device. Every item goes into the mirror, the
 * private ones too (takes, choice logs, learned styles: "localOnly": true):
 * the iCloud folder is the musicker's own storage, so the flag guards what
 * leaves their devices (a shared zip, an export), not what syncs between them.
 *
 * This is the one source for the whole suite: plain C++17 and
 * std::filesystem, no framework. The DPF shells include it from here; each
 * JUCE plugin repo carries a byte-identical copy as Source/SuiteLibrary.hpp
 * (tools/library-copies.test.mjs checks that). The cases every copy must
 * agree on, with the pages' TypeScript, are in vectors.json beside it.
 *
 * Items live one per file in items/, each a library envelope with its payload
 * inline. One file per item means two plugins saving at the same moment can't
 * overwrite each other, and a save never replaces an item: a file that already
 * exists is refused. The page picks the file name (name + start of the id).
 *
 * No real-time use: the page's messages arrive on the UI or message thread.
 */
#ifndef ENKERLI_SUITE_LIBRARY_HPP_INCLUDED
#define ENKERLI_SUITE_LIBRARY_HPP_INCLUDED

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#if defined(__APPLE__)
 #include <TargetConditionals.h>
 #include <sys/stat.h>
#endif

namespace enkerli {
namespace suitelib {

namespace fs = std::filesystem;

inline std::string env(const char* name)
{
    const char* v = std::getenv(name);
    return v != nullptr ? std::string(v) : std::string();
}

/** A folder set in code (a test, or a shell that keeps the library elsewhere); empty when none. */
inline fs::path& libraryDirSlot()
{
    static fs::path slot;
    return slot;
}

/**
 * Keeps the library in this folder instead, ahead of everything else
 * (ENKERLI_LIBRARY_DIR included): for tests, and for a shell that lets the
 * musicker choose. An empty path goes back to the usual rules.
 */
inline void setLibraryDir(const fs::path& dir) { libraryDirSlot() = dir; }

/** The shared container set by the shell (an iPad App Group folder); empty when none. */
inline fs::path& sharedContainerSlot()
{
    static fs::path slot;
    return slot;
}

/**
 * Where an iPad (or Mac) shell's App Group container is, as
 * containerURLForSecurityApplicationGroupIdentifier gives it. Call once at
 * start-up, before the first read or write; an empty path goes back to the
 * default. The standalone and its AUv3 then share one library.
 */
inline void setSharedContainer(const fs::path& container) { sharedContainerSlot() = container; }

/** A plain file name the page may use: letters, digits, '.', '-', '_', ending in .json, no leading dot. */
inline bool safeFileName(const std::string& name)
{
    if (name.size() < 6 || name.size() > 120 || name[0] == '.')
        return false;
    if (name.compare(name.size() - 5, 5, ".json") != 0)
        return false;
    for (char c : name)
        if (! ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    return name.find("..") == std::string::npos;
}

/**
 * The library folder by the platform's rules (or in the shared container),
 * not counting a folder set in code or ENKERLI_LIBRARY_DIR. `earlier` gives
 * the folder the suite used before it was MTILT Suite.
 */
inline fs::path platformLibraryDir(bool earlier = false)
{
    const char* const name = earlier ? "Enkerli" : "MTILT";
    const fs::path& shared = sharedContainerSlot();
    if (! shared.empty())
        return shared / "Library" / "Application Support" / name / "Library";
#if defined(_WIN32)
    const std::string appdata = env("APPDATA");
    return appdata.empty() ? fs::path() : fs::path(appdata) / name / "Library";
#elif defined(__APPLE__)
    const std::string home = env("HOME");
    return home.empty() ? fs::path() : fs::path(home) / "Library" / "Application Support" / name / "Library";
#else
    const char* const lower = earlier ? "enkerli" : "mtilt";
    const std::string xdg = env("XDG_DATA_HOME");
    if (! xdg.empty() && fs::path(xdg).is_absolute())
        return fs::path(xdg) / lower / "library";
    const std::string home = env("HOME");
    return home.empty() ? fs::path() : fs::path(home) / ".local" / "share" / lower / "library";
#endif
}

/** Writes a new item file into this items/ folder. Never replaces one. */
inline bool writeNewItemIn(const fs::path& dir, const std::string& name, const std::string& text, std::string& error)
{
    if (! safeFileName(name)) { error = "not a library file name"; return false; }
    if (dir.empty()) { error = "no home folder to keep the library in"; return false; }
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (! fs::is_directory(dir, ec)) { error = "couldn't make the library's items folder"; return false; }
    const fs::path path = dir / name;
    if (fs::exists(path, ec)) { error = "the library already has " + name; return false; }
    std::FILE* f = std::fopen(path.string().c_str(), "wbx"); // x: fail if it appeared meanwhile
    if (f == nullptr) { error = "couldn't write " + name; return false; }
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool closed = std::fclose(f) == 0;
    if (! ok || ! closed)
    {
        fs::remove(path, ec);
        error = "couldn't write " + name;
        return false;
    }
    return true;
}

/**
 * Whether a file's contents are in the cloud and not on this device (a Mac
 * set to Optimize Mac Storage): reading it would wait for a download, so a
 * copy leaves it for later. (On an iPad such an item shows as a hidden
 * .name.icloud file instead, which is never an item name.)
 */
inline bool isOnlyInTheCloud(const fs::path& file)
{
#if defined(__APPLE__) && defined(SF_DATALESS)
    struct stat st {};
    return ::stat(file.c_str(), &st) == 0 && (st.st_flags & SF_DATALESS) != 0;
#else
    (void) file;
    return false;
#endif
}

/**
 * Whether an item's text marks it private ("localOnly": true in its facets,
 * docs/LIBRARY_SPEC.md §4): takes, choice logs and learned styles. Private
 * items sync between the musicker's own devices like any other (§9, since
 * 2026-12-14) and are what an export or a share must ask about first. Read
 * loosely, so that any "localOnly": true in the file counts: a wrong yes only
 * means asking once too often.
 */
inline bool isLocalOnlyText(const std::string& text)
{
    static const std::string key = "\"localOnly\"";
    for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + 1))
    {
        size_t i = at + key.size();
        auto skipSpace = [&] { while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) ++i; };
        skipSpace();
        if (i >= text.size() || text[i] != ':')
            continue;
        ++i;
        skipSpace();
        if (text.compare(i, 4, "true") == 0)
            return true;
    }
    return false;
}

/**
 * The largest item file the library reads or copies. Items are JSON with
 * their payload inline; the largest the suite writes today (a Consort
 * arrangement, a take's lanes) are well under 1 MB, so this is room to grow,
 * not a budget. It is here because, before it (security audit 2026-12-13,
 * finding 9), a file of any size dropped in items/ was read whole into memory
 * by every plugin that listed the library, and copied into iCloud.
 */
constexpr std::uintmax_t maxItemBytes = 16u * 1024u * 1024u;

/**
 * Whether this directory entry is an item file the library may read: a real
 * file, not a link, and no larger than maxItemBytes. A link named like an item
 * used to be followed, so it could pull any file the musicker can read into
 * the library and on into the mirror (same finding). Links are skipped, as
 * copyNewTree already did for moves.
 */
inline bool isReadableItemFile(const fs::directory_entry& entry)
{
    std::error_code ec;
    if (entry.is_symlink(ec) || ec || ! entry.is_regular_file(ec) || ec)
        return false;
    const std::uintmax_t size = entry.file_size(ec);
    return ! ec && size <= maxItemBytes;
}

/** A whole file's text, or false when it can't be read. */
inline bool readWholeFile(const fs::path& file, std::string& text)
{
    std::FILE* f = std::fopen(file.string().c_str(), "rb");
    if (f == nullptr)
        return false;
    char buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
        text.append(buf, n);
    const bool ok = ! std::ferror(f);
    std::fclose(f);
    return ok;
}

/**
 * Copies the items of `otherItems` that `dir` doesn't have yet. Returns how
 * many. With `keepLocalOnly`, items marked private are left where they are
 * (nothing passes it since private items sync too; kept for a caller that
 * must copy only what may be shared).
 */
inline int copyNewItemsInto(const fs::path& otherItems, const fs::path& dir, bool keepLocalOnly = false)
{
    std::error_code ec;
    if (otherItems.empty() || dir.empty() || ! fs::is_directory(otherItems, ec)
        || fs::equivalent(otherItems, dir, ec))
        return 0;
    int copied = 0;
    for (fs::directory_iterator it(otherItems, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        std::error_code fileEc;
        if (! safeFileName(name) || ! isReadableItemFile(*it) || fs::exists(dir / name, fileEc)
            || isOnlyInTheCloud(it->path()))
            continue;
        std::string text, error;
        if (! readWholeFile(it->path(), text) || (keepLocalOnly && isLocalOnlyText(text)))
            continue;
        if (writeNewItemIn(dir, name, text, error))
            ++copied;
    }
    return copied;
}

/**
 * Once per default folder: when it has no .copied-from-enkerli note yet and
 * the earlier folder beside it has items, copies those in and leaves the note.
 * The earlier folder stays as it was. Checked once per folder in a process.
 */
inline void bringInEarlierItems(const fs::path& dir)
{
    static std::mutex lock;
    static fs::path checked;
    const std::lock_guard<std::mutex> hold(lock);
    if (dir.empty() || dir == checked)
        return;
    checked = dir;
    const fs::path earlier = platformLibraryDir(true);
    std::error_code ec;
    if (earlier.empty() || ! fs::is_directory(earlier / "items", ec) || fs::exists(dir / ".copied-from-enkerli", ec))
        return;
    copyNewItemsInto(earlier / "items", dir / "items");
    std::FILE* note = std::fopen((dir / ".copied-from-enkerli").string().c_str(), "wb");
    if (note != nullptr)
    {
        const std::string why = "The items of " + earlier.string() + " were copied here once, when the suite became MTILT Suite.\n";
        std::fwrite(why.data(), 1, why.size(), note);
        std::fclose(note);
    }
}

/*
 * A location the musicker chose (docs/LIBRARY_SPEC.md §10). On a computer the
 * library and the takes can live in one folder elsewhere, an external drive
 * say, since takes saved on every Keep add up. Every plugin and app runs in
 * its own process, often in several hosts at once, so the choice can't live in
 * any one of them: it is a one-line file, library-location, beside the
 * default library folder (~/Library/Application Support/MTILT/library-location
 * on a Mac), naming the chosen folder. That folder holds Library/ (items/
 * inside, as usual), Takes/, and a marker file, .mtilt-library, written when
 * the library was moved there.
 *
 * The marker is how a drive that isn't plugged in is told apart from an empty
 * folder. Without it, the plugins would make a fresh, empty library at the
 * path (or fail to, under /Volumes) and the musicker would see nothing.
 * Instead, while the chosen folder is away, the library and the takes fall
 * back to the default places, which still hold everything up to the move
 * (a move copies and never deletes), and a note there (.waiting-for-chosen)
 * says that something was saved meanwhile. The next time the chosen folder is
 * there, what was saved meanwhile is copied over, adding and never replacing.
 *
 * An iPad has no choice to make: its library is the App Group folder, and
 * with a shared container set none of this applies.
 */
inline const char* locationFileName() { return "library-location"; }
inline const char* markerFileName() { return ".mtilt-library"; }
inline const char* waitingNoteName() { return ".waiting-for-chosen"; }

/** The pointer file, beside the default library folder; empty on an iPad (a shared container) or with no home. */
inline fs::path locationFile()
{
    if (! sharedContainerSlot().empty())
        return {};
    const fs::path dir = platformLibraryDir();
    return dir.empty() ? fs::path() : dir.parent_path() / locationFileName();
}

/** The folder named in the pointer file, or empty when there is none (or it names something unusable). */
inline fs::path chosenFolder()
{
    const fs::path file = locationFile();
    std::string text;
    if (file.empty() || ! readWholeFile(file, text))
        return {};
    const size_t end = text.find_first_of("\r\n");
    const fs::path chosen(end == std::string::npos ? text : text.substr(0, end));
    return chosen.is_absolute() ? chosen : fs::path();
}

/** Whether a folder is a library someone moved there: its marker is there. */
inline bool isChosenFolderHere(const fs::path& chosen)
{
    std::error_code ec;
    return ! chosen.empty() && fs::is_regular_file(chosen / markerFileName(), ec);
}

/** Where takes go by the platform's rules: <Music>/MTILT/Takes (an iPad app: <Documents>/MTILT/Takes). */
inline fs::path platformTakesDir()
{
#if defined(_WIN32)
    const std::string profile = env("USERPROFILE");
    return profile.empty() ? fs::path() : fs::path(profile) / "Music" / "MTILT" / "Takes";
#else
    const std::string home = env("HOME");
    if (home.empty())
        return {};
  #if defined(__APPLE__) && TARGET_OS_IPHONE
    return fs::path(home) / "Documents" / "MTILT" / "Takes";
  #else
    return fs::path(home) / "Music" / "MTILT" / "Takes";
  #endif
#endif
}

/** Leaves the note that something was saved in a default place while the chosen folder was away. */
inline void noteSavedWhileAway()
{
    const fs::path dir = platformLibraryDir();
    std::error_code ec;
    if (dir.empty() || fs::exists(dir / waitingNoteName(), ec))
        return;
    fs::create_directories(dir, ec);
    if (std::FILE* note = std::fopen((dir / waitingNoteName()).string().c_str(), "wb"))
    {
        const std::string why = "Saved here while the chosen library folder was away; copied there when it is back.\n";
        std::fwrite(why.data(), 1, why.size(), note);
        std::fclose(note);
    }
}

/**
 * Copies every file under `from` that `to` lacks, keeping the folder layout.
 * Never replaces a file. Skips links and files that are only in the cloud.
 * Returns how many files it copied; `failed` counts the ones it couldn't.
 */
inline int copyNewTree(const fs::path& from, const fs::path& to, int& failed)
{
    std::error_code ec;
    if (from.empty() || to.empty() || ! fs::is_directory(from, ec) || fs::equivalent(from, to, ec))
        return 0;
    int copied = 0;
    for (fs::recursive_directory_iterator it(from, fs::directory_options::none, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::error_code fileEc;
        if (it->is_symlink(fileEc))
        {
            if (it->is_directory(fileEc)) it.disable_recursion_pending();
            continue;
        }
        const fs::path target = to / fs::relative(it->path(), from, fileEc);
        if (fileEc) { ++failed; continue; }
        if (it->is_directory(fileEc))
        {
            fs::create_directories(target, fileEc);
            if (fileEc) ++failed;
            continue;
        }
        if (! it->is_regular_file(fileEc) || it->path().filename() == ".moved-to" || fs::exists(target, fileEc)
            || isOnlyInTheCloud(it->path()))
            continue; // a .moved-to note belongs to the folder it is in, not to the copy
        fs::create_directories(target.parent_path(), fileEc);
        if (fs::copy_file(it->path(), target, fs::copy_options::skip_existing, fileEc) && ! fileEc)
            ++copied;
        else
            ++failed;
    }
    if (ec) ++failed;
    return copied;
}

/**
 * With the chosen folder back, copies over what was saved in the default
 * places while it was away, then takes the note down (unless something failed).
 */
inline void catchUpChosenFolder(const fs::path& chosen)
{
    static std::mutex lock;
    const std::lock_guard<std::mutex> hold(lock);
    const fs::path dir = platformLibraryDir();
    std::error_code ec;
    if (dir.empty() || ! fs::exists(dir / waitingNoteName(), ec))
        return;
    int failed = 0;
    copyNewTree(dir / "items", chosen / "Library" / "items", failed);
    copyNewTree(platformTakesDir(), chosen / "Takes", failed);
    if (failed == 0)
        fs::remove(dir / waitingNoteName(), ec);
}

/**
 * Where a location chosen on this computer puts the library, if one is chosen
 * and its folder is here: <chosen>/Library. Empty otherwise.
 */
inline fs::path chosenLibraryDir()
{
    const fs::path chosen = chosenFolder();
    if (! isChosenFolderHere(chosen))
        return {};
    catchUpChosenFolder(chosen);
    return chosen / "Library";
}

/** Whether a location is chosen whose folder isn't here now (a drive that isn't plugged in). */
inline bool isChosenFolderAway()
{
    const fs::path chosen = chosenFolder();
    return ! chosen.empty() && ! isChosenFolderHere(chosen);
}

/**
 * The library folder (it may not exist yet). Empty when no home can be found.
 * In order: a folder set in code, ENKERLI_LIBRARY_DIR, the iPad's shared
 * container, a location chosen on this computer (when its folder is here),
 * the platform's default.
 */
inline fs::path libraryDir()
{
    if (! libraryDirSlot().empty())
        return libraryDirSlot();
    const std::string over = env("ENKERLI_LIBRARY_DIR");
    if (! over.empty())
        return fs::path(over);
    const fs::path chosen = chosenLibraryDir();
    if (! chosen.empty())
        return chosen;
    const fs::path dir = platformLibraryDir();
    bringInEarlierItems(dir);
    return dir;
}

/**
 * The takes folder (it may not exist yet): each piece keeps its takes in
 * <this>/<Piece>/. ENKERLI_TAKES_DIR, then on the iPad the suite's App Group
 * (<shared container>/Takes, once the shell called setSharedContainer(), so
 * the Take Player and every other suite app see each other's takes, as they
 * do the library), then a location chosen on this computer (when its folder
 * is here), then <Music>/MTILT/Takes. Call it right before writing a take:
 * when the chosen folder is away it notes that the take will need copying
 * over once it is back.
 */
inline fs::path takesDir()
{
    const std::string over = env("ENKERLI_TAKES_DIR");
    if (! over.empty())
        return fs::path(over);
    if (! sharedContainerSlot().empty())
    {
        // Takes this app kept in its own folder before it joined the group go over once per run, none replaced.
        const fs::path shared = sharedContainerSlot() / "Takes";
        static std::mutex once;
        static fs::path copiedInto;
        const std::lock_guard<std::mutex> hold(once);
        if (copiedInto != shared)
        {
            copiedInto = shared;
            int failed = 0;
            copyNewTree(platformTakesDir(), shared, failed);
        }
        return shared;
    }
    {
        const fs::path chosen = chosenFolder();
        if (isChosenFolderHere(chosen))
        {
            catchUpChosenFolder(chosen);
            return chosen / "Takes";
        }
        if (! chosen.empty())
            noteSavedWhileAway();
    }
    return platformTakesDir();
}

inline fs::path itemsDir() { const fs::path d = libraryDir(); return d.empty() ? d : d / "items"; }

/** The mirror folder set in code (an iPad app's iCloud folder), behind a lock: it is set from another thread. */
inline std::mutex& mirrorLock()
{
    static std::mutex lock;
    return lock;
}
inline fs::path& mirrorDirSlot()
{
    static fs::path slot;
    return slot;
}

/**
 * The folder to keep the library in step with (a library folder: the items are
 * in its items/): an iPad app's iCloud folder, once it has found it. An empty
 * path turns it off again.
 */
inline void setMirrorDir(const fs::path& dir)
{
    const std::lock_guard<std::mutex> hold(mirrorLock());
    mirrorDirSlot() = dir;
}

/** The suite's iCloud container, as a Mac names its folder under ~/Library/Mobile Documents. */
inline const char* iCloudFolderName() { return "iCloud~com~enkerli~mtilt"; }

/**
 * The mirror folder, if there is one: one set in code, else
 * ENKERLI_LIBRARY_MIRROR_DIR, else on a Mac the suite's iCloud folder when an
 * iPad app has made it and the library is in its usual place. Empty when none.
 */
inline fs::path mirrorDir()
{
    {
        const std::lock_guard<std::mutex> hold(mirrorLock());
        if (! mirrorDirSlot().empty())
            return mirrorDirSlot();
    }
    const std::string over = env("ENKERLI_LIBRARY_MIRROR_DIR");
    if (! over.empty())
        return fs::path(over);
#if defined(__APPLE__) && ! TARGET_OS_IPHONE
    if (libraryDirSlot().empty() && sharedContainerSlot().empty() && env("ENKERLI_LIBRARY_DIR").empty())
    {
        const std::string home = env("HOME");
        std::error_code ec;
        const fs::path container = home.empty() ? fs::path() : fs::path(home) / "Library" / "Mobile Documents" / iCloudFolderName();
        if (! container.empty() && fs::is_directory(container, ec))
            return container / "Documents" / "Library";
    }
#endif
    return {};
}

/**
 * Brings the library and the mirror folder in step: each gets the items it
 * lacks, private ones included. Nothing is replaced or
 * deleted (an item deleted on one side comes back from the other; delete it
 * in both). Off when there is no mirror folder, or a .no-mirror file in the
 * library folder. Returns how many items it copied.
 */
inline int mirrorNow()
{
    static std::mutex busy;
    const std::lock_guard<std::mutex> hold(busy);
    const fs::path mirror = mirrorDir();
    const fs::path dir = libraryDir();
    std::error_code ec;
    if (mirror.empty() || dir.empty() || fs::exists(dir / ".no-mirror", ec))
        return 0;
    // Until 2026-12-14 private items were kept out of the mirror (and copies of
    // them taken out of it). Alex chose to sync everything through their own
    // iCloud instead, so both of those are gone: nothing here deletes.
    const int in = copyNewItemsInto(mirror / "items", dir / "items");
    return in + copyNewItemsInto(dir / "items", mirror / "items");
}

/** The .json files in items/, sorted by name (after mirroring). Empty when the folder isn't there. */
inline std::vector<std::string> listItemFiles()
{
    mirrorNow();
    std::vector<std::string> out;
    const fs::path dir = itemsDir();
    std::error_code ec;
    if (dir.empty() || ! fs::is_directory(dir, ec))
        return out;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        if (safeFileName(name) && isReadableItemFile(*it))
            out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

inline bool readItem(const std::string& name, std::string& text, std::string& error)
{
    if (! safeFileName(name)) { error = "not a library file name"; return false; }
    const fs::path path = itemsDir() / name;
    // Messages name the item, never the full path: they end up in bug reports
    // and the path carries the musicker's account name (audit finding 9).
    std::error_code linkEc;
    if (fs::exists(fs::symlink_status(path, linkEc)) && ! isReadableItemFile(fs::directory_entry(path, linkEc)))
    { error = name + " is a link or larger than the library reads"; return false; }
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) { error = "couldn't open " + name; return false; }
    text.clear();
    char buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
        text.append(buf, n);
    const bool ok = ! std::ferror(f);
    std::fclose(f);
    if (! ok) error = "couldn't read " + name;
    return ok;
}

/** Writes a new item file. Never replaces one: an existing name is an error. */
inline bool writeNewItem(const std::string& name, const std::string& text, std::string& error)
{
    if (libraryDirSlot().empty() && env("ENKERLI_LIBRARY_DIR").empty() && isChosenFolderAway())
        noteSavedWhileAway(); // saved in the default folder meanwhile: copied over once the chosen one is back
    if (! writeNewItemIn(itemsDir(), name, text, error))
        return false;
    mirrorNow();
    return true;
}

/**
 * Copies into the library the items of another items/ folder that it doesn't
 * have yet: the folder an iPad app used on its own before it joined the
 * shared one. Never replaces a file; leaves the old folder as it is.
 * Returns how many items it copied.
 */
inline int copyNewItemsFrom(const fs::path& otherItems)
{
    return copyNewItemsInto(otherItems, itemsDir());
}

/**
 * The path a take's library item records as payload.folder: "~/" and the rest
 * when the folder is in the home folder, else the path as it is. The account
 * name was in every take item (/Users/<name>/Music/...), and items travel:
 * through iCloud, into a shared zip, into a bug report (security audit
 * 2026-12-13, finding 2). findTakeFolder below reads "~/" back, and looks
 * under the takes folder first anyway; the Take Player matches folders by
 * their own name. Separators are written as "/" on every platform.
 */
inline std::string folderForItem(const fs::path& folder)
{
    const std::string home = env(
#if defined(_WIN32)
        "USERPROFILE"
#else
        "HOME"
#endif
    );
    const fs::path f = folder.lexically_normal();
    if (! home.empty())
    {
        const fs::path rel = f.lexically_relative(fs::path(home).lexically_normal());
        if (! rel.empty() && rel.native()[0] != '.' && ! rel.is_absolute())
            return "~/" + rel.generic_string();
    }
    return f.string();
}

/**
 * A take folder's own files, by name. A take's files are named after its
 * folder ("<yyyy-mm-dd hh-mm-ss> <name>.json", ".mid", ".wav"…), so a file
 * that leaves its folder still says which take it is (Alex, 2026-12-20; Vane
 * writes so since then); older takes use take.json and take.mid. The
 * manifest is "<folder name>.json", else take.json; the MIDI "<folder
 * name>.mid", else take.mid. Empty when there is none.
 */
inline fs::path takeFileNamed(const fs::path& dir, const char* ext, const char* older)
{
    std::error_code ec;
    const fs::path own = dir / (dir.filename().string() + ext);
    if (! dir.filename().empty() && fs::is_regular_file(own, ec)) return own;
    const fs::path old = dir / older;
    return fs::is_regular_file(old, ec) ? old : fs::path();
}
inline fs::path takeManifest(const fs::path& dir) { return takeFileNamed(dir, ".json", "take.json"); }
inline fs::path takeMidi(const fs::path& dir) { return takeFileNamed(dir, ".mid", "take.mid"); }
/** A take folder holds a manifest or a MIDI file, by either name. */
inline bool isTakeFolder(const fs::path& dir) { return ! takeManifest(dir).empty() || ! takeMidi(dir).empty(); }

/**
 * Where a take's folder is, from the path its library item gives
 * (payload.folder). Items are never rewritten, so after a move that path still
 * names the old place. A take folder is <Piece>/<date time name>, so the same
 * two last parts under takesDir() are looked for first, then the path as
 * given ("~/" meaning the home folder). Empty when neither is there.
 */
inline fs::path findTakeFolder(const std::string& given)
{
    if (given.empty())
        return {};
    fs::path path(given);
    if (given.size() > 1 && given[0] == '~' && (given[1] == '/' || given[1] == '\\'))
    {
        const std::string home = env(
#if defined(_WIN32)
            "USERPROFILE"
#else
            "HOME"
#endif
        );
        if (home.empty()) return {};
        path = fs::path(home) / given.substr(2);
    }
    path = path.lexically_normal();
    if (path.filename().empty()) path = path.parent_path(); // a trailing separator
    std::error_code ec;
    const fs::path takes = takesDir();
    const fs::path folder = path.filename(), piece = path.parent_path().filename();
    if (! takes.empty() && ! folder.empty() && ! piece.empty() && folder != ".." && piece != "..")
    {
        const fs::path here = takes / piece / folder;
        if (fs::is_directory(here, ec))
            return here;
    }
    return path.is_absolute() && fs::is_directory(path, ec) ? path : fs::path();
}

/* ---------------------------------------------------------------------------
 * Moving the library (docs/LIBRARY_SPEC.md §10). A move copies, checks every
 * file it copied, and only then points the suite at the new place. It never
 * deletes: the old folders stay as they were, with a note saying where the
 * library went, and the musicker removes them once they have looked. A move
 * that couldn't copy or check everything changes nothing the suite reads.
 * ------------------------------------------------------------------------- */

/** What a move did, for the musicker to read. */
struct MoveReport
{
    bool ok = false;        // the suite now uses the new place
    int items = 0;          // library items copied
    int takeFiles = 0;      // take files copied
    int missing = 0;        // files that should be in the new place and aren't (a move with any is refused)
    int onlyInCloud = 0;    // of those, files iCloud had not downloaded to this computer
    int differing = 0;      // files the new place already had, with other contents: kept as they were there
    std::string error;      // why it was refused, in plain words
};

/** Whether two files hold the same bytes. */
inline bool sameBytes(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    if (fs::file_size(a, ec) != fs::file_size(b, ec) || ec)
        return false;
    std::FILE* fa = std::fopen(a.string().c_str(), "rb");
    std::FILE* fb = std::fopen(b.string().c_str(), "rb");
    bool same = fa != nullptr && fb != nullptr;
    char ba[65536], bb[65536];
    while (same)
    {
        const size_t na = std::fread(ba, 1, sizeof ba, fa), nb = std::fread(bb, 1, sizeof bb, fb);
        if (na != nb || std::memcmp(ba, bb, na) != 0) same = false;
        if (na < sizeof ba) { same = same && ! std::ferror(fa) && ! std::ferror(fb); break; }
    }
    if (fa) std::fclose(fa);
    if (fb) std::fclose(fb);
    return same;
}

/** Checks that every file under `from` is under `to` too: adds to report.missing, onlyInCloud and differing. */
inline void checkTree(const fs::path& from, const fs::path& to, MoveReport& report)
{
    std::error_code ec;
    if (from.empty() || ! fs::is_directory(from, ec))
        return;
    for (fs::recursive_directory_iterator it(from, fs::directory_options::none, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::error_code fileEc;
        if (it->is_symlink(fileEc))
        {
            if (it->is_directory(fileEc)) it.disable_recursion_pending();
            continue;
        }
        if (! it->is_regular_file(fileEc) || it->path().filename() == ".moved-to")
            continue;
        const fs::path target = to / fs::relative(it->path(), from, fileEc);
        if (fileEc || ! fs::is_regular_file(target, fileEc))
        {
            ++report.missing;
            if (isOnlyInTheCloud(it->path())) ++report.onlyInCloud;
        }
        else if (! sameBytes(it->path(), target))
            ++report.differing;
    }
    if (ec) ++report.missing;
}

/** Writes a small text file whole, by way of a temporary one, so a reader never sees half of it. */
inline bool writeFileWhole(const fs::path& file, const std::string& text)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path part = file.parent_path() / (file.filename().string() + ".part");
    std::FILE* f = std::fopen(part.string().c_str(), "wb");
    if (f == nullptr)
        return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || ! ok) { fs::remove(part, ec); return false; }
    fs::rename(part, file, ec);
    if (ec) { fs::remove(part, ec); return false; }
    return true;
}

/** Whether one path is the other or inside it. */
inline bool isWithin(const fs::path& inner, const fs::path& outer)
{
    const fs::path a = inner.lexically_normal(), b = outer.lexically_normal();
    auto ai = a.begin();
    for (auto bi = b.begin(); bi != b.end(); ++bi, ++ai)
    {
        if (bi->empty()) continue; // a trailing separator
        if (ai == a.end() || *ai != *bi) return false;
    }
    return true;
}

/** Why the library's place can't be chosen here, or empty when it can. */
inline std::string whyNoChoice()
{
    if (! libraryDirSlot().empty()) return "the library's folder is set by the app itself";
    if (! env("ENKERLI_LIBRARY_DIR").empty()) return "ENKERLI_LIBRARY_DIR sets the library's folder on this computer";
    if (! env("ENKERLI_TAKES_DIR").empty()) return "ENKERLI_TAKES_DIR sets the takes folder on this computer";
    if (! sharedContainerSlot().empty()) return "on an iPad the library stays in the suite's shared folder";
    if (locationFile().empty()) return "no home folder was found";
    return {};
}

/** Copies the library and takes from one place to another, then checks every file. Changes no setting. */
inline void copyAndCheck(const fs::path& fromLibrary, const fs::path& fromTakes,
                         const fs::path& toLibrary, const fs::path& toTakes, MoveReport& report)
{
    int failed = 0;
    report.items += copyNewTree(fromLibrary / "items", toLibrary / "items", failed);
    report.takeFiles += copyNewTree(fromTakes, toTakes, failed);
    checkTree(fromLibrary / "items", toLibrary / "items", report);
    checkTree(fromTakes, toTakes, report);
}

/** Leaves a note in an old folder saying where the library went and that the folder may be removed. */
inline void leaveMovedNote(const fs::path& oldDir, const fs::path& newDir)
{
    std::error_code ec;
    if (oldDir.empty() || ! fs::is_directory(oldDir, ec))
        return;
    writeFileWhole(oldDir / ".moved-to",
                   newDir.string() + "\nThe suite now keeps this here. Everything in this folder was copied there and checked;"
                   " this copy is left for you to remove once you have looked.\n");
}

/**
 * Moves the library and the takes into `target`, a folder that is empty, not
 * there yet (its parent must be), or one a library was moved to before (then
 * the two are joined, adding and never replacing). Afterwards the suite keeps
 * <target>/Library and <target>/Takes. The old folders are left as they were.
 */
inline MoveReport moveLibraryTo(const fs::path& target)
{
    MoveReport report;
    report.error = whyNoChoice();
    if (! report.error.empty()) return report;
    if (target.empty() || ! target.is_absolute()) { report.error = "the new place must be a full path"; return report; }
    const fs::path chosen = chosenFolder();
    if (! chosen.empty() && ! isChosenFolderHere(chosen))
    { report.error = "the library is in " + chosen.string() + ", which isn't here now: connect it first"; return report; }
    const fs::path fromLibrary = libraryDir(), fromTakes = takesDir();
    if (! chosen.empty() && fs::path(target).lexically_normal() == fs::path(chosen).lexically_normal())
    { report.error = "the library is already there"; return report; }
    if (isWithin(target, fromLibrary) || isWithin(fromLibrary, target) || isWithin(target, fromTakes) || isWithin(fromTakes, target))
    { report.error = "the new place can't be inside the library or the takes, nor hold them"; return report; }
    std::error_code ec;
    if (! fs::is_directory(target.parent_path(), ec))
    { report.error = target.parent_path().string() + " isn't here (a drive that isn't connected?)"; return report; }
    if (fs::exists(target, ec) && ! isChosenFolderHere(target))
    {
        if (! fs::is_directory(target, ec)) { report.error = target.string() + " is a file"; return report; }
        if (! fs::is_empty(target, ec)) { report.error = "pick an empty folder, or one the library was moved to before (a new folder inside it will do)"; return report; }
    }
    fs::create_directories(target / "Library" / "items", ec);
    fs::create_directories(target / "Takes", ec);
    if (ec || ! writeFileWhole(target / markerFileName(), "MTILT Suite library: Library/ holds the items, Takes/ the takes.\n"))
    { report.error = "couldn't write in " + target.string(); return report; }

    copyAndCheck(fromLibrary, fromTakes, target / "Library", target / "Takes", report);
    if (report.missing > 0)
    {
        report.error = std::to_string(report.missing) + " files couldn't be copied"
                     + (report.onlyInCloud > 0 ? " (" + std::to_string(report.onlyInCloud) + " are in iCloud only: download them first)" : std::string())
                     + "; nothing changed, and what was copied can be removed";
        return report;
    }
    if (! writeFileWhole(locationFile(), target.string() + "\n"))
    { report.error = "couldn't write " + locationFile().string() + "; nothing changed"; return report; }
    // A plugin may have saved while the copy ran: one more pass, adding only.
    int late = 0;
    report.items += copyNewTree(fromLibrary / "items", target / "Library" / "items", late);
    report.takeFiles += copyNewTree(fromTakes, target / "Takes", late);
    leaveMovedNote(fromLibrary, target / "Library");
    leaveMovedNote(fromTakes, target / "Takes");
    report.ok = true;
    return report;
}

/**
 * Brings a library moved elsewhere back to the default places (the library
 * folder and <Music>/MTILT/Takes), joining what is there, and forgets the
 * chosen location. The chosen folder is left as it was.
 */
inline MoveReport moveLibraryHome()
{
    MoveReport report;
    report.error = whyNoChoice();
    if (! report.error.empty()) return report;
    const fs::path chosen = chosenFolder();
    if (chosen.empty()) { report.error = "the library is already in its usual place"; return report; }
    std::error_code ec;
    if (! isChosenFolderHere(chosen))
    {
        report.error = "the library is in " + chosen.string() + ", which isn't here now: connect it first";
        return report;
    }
    const fs::path toLibrary = platformLibraryDir(), toTakes = platformTakesDir();
    if (toLibrary.empty() || toTakes.empty()) { report.error = "no home folder was found"; return report; }
    catchUpChosenFolder(chosen);
    copyAndCheck(chosen / "Library", chosen / "Takes", toLibrary, toTakes, report);
    if (report.missing > 0)
    {
        report.error = std::to_string(report.missing) + " files couldn't be copied; nothing changed";
        return report;
    }
    fs::remove(locationFile(), ec);
    if (ec || fs::exists(locationFile(), ec)) { report.error = "couldn't remove " + locationFile().string(); return report; }
    int late = 0;
    report.items += copyNewTree(chosen / "Library" / "items", toLibrary / "items", late);
    report.takeFiles += copyNewTree(chosen / "Takes", toTakes, late);
    fs::remove(toLibrary / ".moved-to", ec);
    fs::remove(toTakes / ".moved-to", ec);
    leaveMovedNote(chosen, toLibrary);
    report.ok = true;
    return report;
}

} // namespace suitelib
} // namespace enkerli

#endif
