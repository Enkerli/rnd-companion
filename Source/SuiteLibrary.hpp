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
 * when set: the tests use these, and so can anyone who keeps the library
 * somewhere else.)
 *
 * The mirror (docs/LIBRARY_SPEC.md §8): the library can be kept in step with a
 * second folder that some sync carries between devices, the suite's iCloud
 * folder. Each side gets the items it lacks, both ways; nothing is replaced or
 * deleted. On a Mac the plugins find the iCloud folder themselves, once an
 * iPad app has made it (~/Library/Mobile Documents/iCloud~com~enkerli~mtilt/
 * Documents/Library); an iPad app hands it over with setMirrorDir()
 * (SuiteLibraryCloud.mm); ENKERLI_LIBRARY_MIRROR_DIR names any folder, on any
 * platform. Listing and saving mirror; a file named .no-mirror in the library
 * folder turns it off on that device. Items marked local-only (takes, choice
 * logs, learned styles: "localOnly": true) never go into the mirror.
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
#include <cstdio>
#include <cstdlib>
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
    if (! fs::is_directory(dir, ec)) { error = "couldn't make " + dir.string(); return false; }
    const fs::path path = dir / name;
    if (fs::exists(path, ec)) { error = "the library already has " + name; return false; }
    std::FILE* f = std::fopen(path.string().c_str(), "wbx"); // x: fail if it appeared meanwhile
    if (f == nullptr) { error = "couldn't write " + path.string(); return false; }
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool closed = std::fclose(f) == 0;
    if (! ok || ! closed)
    {
        fs::remove(path, ec);
        error = "couldn't write " + path.string();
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
 * Whether an item's text marks it local-only ("localOnly": true in its
 * facets, docs/LIBRARY_SPEC.md §4): takes, choice logs and learned styles stay
 * on the device that made them, so the mirror never carries them. Read
 * loosely, so that any "localOnly": true in the file counts: a wrong yes only
 * keeps an item at home.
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
 * many. With `keepLocalOnly`, items marked local-only are left where they are
 * (the mirror, both ways).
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
        if (! safeFileName(name) || ! it->is_regular_file(fileEc) || fs::exists(dir / name, fileEc)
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

/** The library folder (it may not exist yet). Empty when no home can be found. */
inline fs::path libraryDir()
{
    if (! libraryDirSlot().empty())
        return libraryDirSlot();
    const std::string over = env("ENKERLI_LIBRARY_DIR");
    if (! over.empty())
        return fs::path(over);
    const fs::path dir = platformLibraryDir();
    bringInEarlierItems(dir);
    return dir;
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
 * Takes out of the mirror the local-only items this device also has: copies
 * an earlier build put there, before local-only items were kept home. One
 * that only the mirror has is left for the device that made it, which has the
 * item too and takes it out the same way. Returns how many it took out.
 */
inline int takeLocalOnlyOutOfMirror(const fs::path& mirrorItems, const fs::path& items)
{
    std::error_code ec;
    if (! fs::is_directory(mirrorItems, ec) || fs::equivalent(mirrorItems, items, ec))
        return 0;
    std::vector<fs::path> out;
    for (fs::directory_iterator it(mirrorItems, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        std::error_code fileEc;
        if (! safeFileName(name) || ! it->is_regular_file(fileEc) || ! fs::exists(items / name, fileEc)
            || isOnlyInTheCloud(it->path()))
            continue;
        std::string here;
        if (readWholeFile(items / name, here) && isLocalOnlyText(here))
            out.push_back(it->path());
    }
    int taken = 0;
    for (const auto& file : out)
    {
        std::error_code removeEc;
        if (fs::remove(file, removeEc))
            ++taken;
    }
    return taken;
}

/**
 * Brings the library and the mirror folder in step: each gets the items it
 * lacks, except local-only ones (takes, choice logs, learned styles), which
 * never go into the mirror nor come out of it. Nothing else is replaced or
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
    takeLocalOnlyOutOfMirror(mirror / "items", dir / "items");
    const int in = copyNewItemsInto(mirror / "items", dir / "items", true);
    return in + copyNewItemsInto(dir / "items", mirror / "items", true);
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
        if (safeFileName(name) && it->is_regular_file(ec))
            out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

inline bool readItem(const std::string& name, std::string& text, std::string& error)
{
    if (! safeFileName(name)) { error = "not a library file name"; return false; }
    const fs::path path = itemsDir() / name;
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) { error = "couldn't open " + path.string(); return false; }
    text.clear();
    char buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
        text.append(buf, n);
    const bool ok = ! std::ferror(f);
    std::fclose(f);
    if (! ok) error = "couldn't read " + path.string();
    return ok;
}

/** Writes a new item file. Never replaces one: an existing name is an error. */
inline bool writeNewItem(const std::string& name, const std::string& text, std::string& error)
{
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

} // namespace suitelib
} // namespace enkerli

#endif
