#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace chisel::editor {

// ---------------------------------------------------------------------------
// FolderWatcher: tells whether something happened in any of a few folders. Used by
// FileWatcher; the implementation depends on the platform (Win32 / inotify).
// ---------------------------------------------------------------------------
class FolderWatcher {
  public:
    FolderWatcher();
    ~FolderWatcher();
    FolderWatcher(const FolderWatcher&) = delete;
    FolderWatcher& operator=(const FolderWatcher&) = delete;

    // False if the system refuses to watch the folder.
    bool add(const std::filesystem::path& folder);

    // Whether there was any event since the last call. Doesn't wait for one.
    bool hasEvents();

  private:
#if defined(_WIN32)
    std::vector<void*> m_handles;
#else
    int m_fd = -1;
#endif
};

// ---------------------------------------------------------------------------
// FileWatcher: calls onChange when a script, or any other file it needs, is modified.
// poll() has to be called regularly.
// ---------------------------------------------------------------------------
class FileWatcher {
  public:
    using Callback = std::function<void()>;
    using Time = std::filesystem::file_time_type;

    // Watches only `script` until setFiles() is called.
    FileWatcher(const std::filesystem::path& script, Callback onChange);

    // Watches these files along with the script, in place of the previous ones. Those that
    // don't exist yet count as modified when they appear. Files that weren't watched before
    // count as modified if they were written after `readAt`, when they were read.
    void setFiles(const std::vector<std::filesystem::path>& files, Time readAt);

    // False if changes to some of the files can't be detected, because the system refused
    // to watch their folder.
    bool isWatching() const { return m_watching; }

    void poll();

  private:
    // What tells one version of a file from another. All zero if there's no file.
    struct Version {
        Time time{};
        std::uintmax_t size = 0;
        bool operator==(const Version&) const = default;
    };
    static Version versionOf(const std::filesystem::path& file);

    // Watches the folders of m_files, in place of the previous ones.
    void watchFolders();

    std::filesystem::path m_script;
    Callback m_onChange;
    std::map<std::filesystem::path, Version> m_files;
    std::unique_ptr<FolderWatcher> m_folders;
    // Folders of files that don't exist, and the folder above that is watched instead.
    std::map<std::filesystem::path, std::filesystem::path> m_missingFolders;
    bool m_watching = false;
    bool m_check = false; // compare the files at the next poll(), even without an event
};

} // namespace chisel::editor
