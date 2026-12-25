#include "FileWatcher.h"

#include <algorithm>
#include <set>
#include <system_error>
#include <utility>

namespace chisel::editor {
namespace fs = std::filesystem;

// Not relative, so that it has a parent_path() and stays the same file if the program
// changes its folder.
static fs::path absolutePath(const fs::path& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    return (ec ? path : absolute).lexically_normal();
}

FileWatcher::FileWatcher(const fs::path& script, Callback onChange)
    : m_script(absolutePath(script)), m_onChange(std::move(onChange)) {
    setFiles({}, Time::max());
}

FileWatcher::Version FileWatcher::versionOf(const fs::path& file) {
    std::error_code ec;
    Version version;
    version.time = fs::last_write_time(file, ec);
    if (ec)
        return {};
    version.size = fs::file_size(file, ec);
    if (ec)
        version.size = 0;
    return version;
}

// The folder itself, or if there's none, the nearest one above it that exists.
static fs::path existingFolder(fs::path folder) {
    std::error_code ec;
    while (!fs::is_directory(folder, ec) && folder != folder.parent_path())
        folder = folder.parent_path();
    return folder;
}

void FileWatcher::setFiles(const std::vector<fs::path>& files, Time readAt) {
    std::set<fs::path> paths{m_script};
    for (const auto& file : files)
        paths.insert(absolutePath(file));

    // The files that are new here are only looked at once their folders are watched, so
    // that no change is missed.
    auto known = std::exchange(m_files, {});
    for (const auto& path : paths)
        m_files.emplace(path, Version{});
    watchFolders();
    for (auto& [path, version] : m_files) {
        if (const auto old = known.find(path); old != known.end())
            version = old->second;
        else if (const Version now = versionOf(path); now.time <= readAt)
            version = now;
    }
}

void FileWatcher::watchFolders() {
    // The old ones are watched for as long as this takes.
    auto folders = std::make_unique<FolderWatcher>();
    std::map<fs::path, bool> added;
    const auto add = [&](const fs::path& folder) {
        const auto [it, isNew] = added.try_emplace(folder, false);
        if (isNew)
            it->second = folders->add(folder);
        return it->second;
    };
    m_watching = true;
    m_missingFolders.clear();
    for (const auto& [path, version] : m_files) {
        const fs::path folder = path.parent_path();
        const fs::path existing = existingFolder(folder);
        bool watched = add(existing);
        if (existing != folder) { // it could be created there
            m_missingFolders.emplace(folder, existing);
            watched = false;
        }
        std::error_code ec;
        if (const fs::path target = fs::canonical(path, ec); !ec) // behind a symbolic link
            watched = add(target.parent_path()) && watched;
        // No reason for a warning if there's no file: libraries are looked for in several
        // folders.
        if (!watched && (path == m_script || versionOf(path) != Version{}))
            m_watching = false;
    }
    m_folders = std::move(folders);
    m_check = true;
}

void FileWatcher::poll() {
    const bool hasEvents = m_folders->hasEvents();
    if (!hasEvents && !m_check)
        return;
    m_check = false;
    // A folder that is deleted isn't watched any more, even if it's created again, so any
    // event is a reason to start anew. So is a missing folder that was created just before
    // the one above it was watched.
    if (hasEvents ||
        std::any_of(m_missingFolders.begin(), m_missingFolders.end(), [](const auto& missing) {
            return existingFolder(missing.first) != missing.second;
        }))
        watchFolders();
    bool changed = false;
    for (auto& [path, known] : m_files) {
        // A deleted file is ignored: many programs save by replacing the old one.
        const Version version = versionOf(path);
        if (version != Version{} && version != known) {
            known = version;
            changed = true;
        }
    }
    if (changed)
        m_onChange();
}

} // namespace chisel::editor
