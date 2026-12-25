#if !defined(_WIN32)
#include "FileWatcher.h"

#include <sys/inotify.h>
#include <unistd.h>

namespace chisel::editor {

FolderWatcher::FolderWatcher() : m_fd(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {}

FolderWatcher::~FolderWatcher() {
    if (m_fd >= 0)
        close(m_fd);
}

bool FolderWatcher::add(const std::filesystem::path& folder) {
    return m_fd >= 0 &&
           inotify_add_watch(m_fd, folder.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE) >= 0;
}

bool FolderWatcher::hasEvents() {
    bool any = false;
    alignas(inotify_event) char buffer[4096];
    while (m_fd >= 0 && read(m_fd, buffer, sizeof(buffer)) > 0)
        any = true;
    return any;
}

} // namespace chisel::editor
#endif
