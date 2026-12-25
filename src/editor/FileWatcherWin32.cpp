#if defined(_WIN32)
#include "FileWatcher.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace chisel::editor {

FolderWatcher::FolderWatcher() = default;

FolderWatcher::~FolderWatcher() {
    for (HANDLE handle : m_handles)
        FindCloseChangeNotification(handle);
}

bool FolderWatcher::add(const std::filesystem::path& folder) {
    const HANDLE handle = FindFirstChangeNotificationW(
        folder.c_str(), FALSE,
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    m_handles.push_back(handle);
    return true;
}

bool FolderWatcher::hasEvents() {
    bool any = false;
    for (HANDLE handle : m_handles)
        if (WaitForSingleObject(handle, 0) == WAIT_OBJECT_0) {
            any = true;
            FindNextChangeNotification(handle);
        }
    return any;
}

} // namespace chisel::editor
#endif
