#ifndef VIDEO_WINDOWS_FILE_REPLACE_H
#define VIDEO_WINDOWS_FILE_REPLACE_H
#ifdef _WIN32
#include <windows.h>
#include <glib.h>
#include <stdbool.h>

static inline bool windows_delete_sharing_blocked(const char *path) {
    HANDLE probe=CreateFileA(path,DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                              NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(probe!=INVALID_HANDLE_VALUE) {CloseHandle(probe);return false;}
    const DWORD error=GetLastError();
    return error==ERROR_SHARING_VIOLATION || error==ERROR_LOCK_VIOLATION;
}

/* Readers can briefly deny delete sharing. Retry only that atomic operation;
 * a persistent lock or any other failure leaves the destination untouched. */
static inline bool windows_replace_file(const char *temporary,const char *path) {
    const gint64 deadline=g_get_monotonic_time()+250*G_TIME_SPAN_MILLISECOND;
    bool attempted=false;
    for(;;) {
        if(attempted && g_get_monotonic_time()>=deadline)return false;
        attempted=true;
        if(MoveFileExA(temporary,path,MOVEFILE_REPLACE_EXISTING))return true;
        const DWORD error=GetLastError();
        if(g_get_monotonic_time()>=deadline)return false;
        bool sharing=error==ERROR_SHARING_VIOLATION || error==ERROR_LOCK_VIOLATION;
        // MoveFileEx can report access-denied for a delete-sharing collision.
        // A non-mutating DELETE-access probe must specifically confirm error32/33;
        // actual ACL/read-only failures remain single-attempt errors.
        if(error==ERROR_ACCESS_DENIED)sharing=windows_delete_sharing_blocked(path);
        if(!sharing)return false;
        const gint64 remaining=deadline-g_get_monotonic_time();
        if(remaining<=0)return false;
        g_usleep((gulong)MIN(remaining,5000));
    }
}
#endif
#endif
