/* Real Windows sharing locks around the controls adapter's atomic persistence. */
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <windows.h>
static unsigned attempts;
static DWORD forced_error,last_failure;
static BOOL WINAPI observed_replace(LPCSTR from,LPCSTR to,DWORD flags) {
    attempts++;
    if(forced_error) {last_failure=forced_error;SetLastError(forced_error);return FALSE;}
    const BOOL result=MoveFileExA(from,to,flags);
    if(!result)last_failure=GetLastError();
    return result;
}
#define MoveFileExA observed_replace
#include "platform/windows/windows_controls.c"
#undef MoveFileExA
typedef struct {char *folder,*path,*temporary;} Fixture;
static void setup(Fixture *fixture,gconstpointer unused) {
    (void)unused;fixture->folder=g_dir_make_tmp("native-controls-lock-XXXXXX",NULL);
    g_assert_nonnull(fixture->folder);fixture->path=g_build_filename(fixture->folder,"settings.conf",NULL);
    fixture->temporary=g_strconcat(fixture->path,".controls.tmp",NULL);
    g_assert_true(g_file_set_contents(fixture->path,"mqtt_enabled=off\nmotion_overlay_enabled=off\n"
        "segmentation_enabled=off\nperson_tracker_enabled=off\n",-1,NULL));
    attempts=0;forced_error=last_failure=0;
}
static void teardown(Fixture *fixture,gconstpointer unused) {
    (void)unused;g_assert_false(g_file_test(fixture->temporary,G_FILE_TEST_EXISTS));
    g_assert_cmpint(g_remove(fixture->path),==,0);g_assert_cmpint(g_rmdir(fixture->folder),==,0);
    g_free(fixture->temporary);g_free(fixture->path);g_free(fixture->folder);
}
static HANDLE deny_delete(const char *path) {
    HANDLE reader=CreateFileA(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,
                              OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    g_assert_true(reader!=INVALID_HANDLE_VALUE);return reader;
}
static gpointer release_reader(gpointer value) {
    g_usleep(120000);g_assert_true(CloseHandle((HANDLE)value));return NULL;
}
static bool change(const char *path) {
    json_object *result=NULL;
    const bool updated=windows_motion_controls_call(path,"{\"op\":\"set\",\"id\":\"motion_contours\",\"enabled\":true}",&result);
    if(result)json_object_put(result);
    return updated;
}
static void transient_lock(Fixture *fixture,gconstpointer unused) {
    (void)unused;HANDLE reader=deny_delete(fixture->path);
    HANDLE probe=CreateFileA(fixture->path,DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                              NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    const DWORD probe_error=probe==INVALID_HANDLE_VALUE?GetLastError():0;
    if(probe!=INVALID_HANDLE_VALUE)g_assert_true(CloseHandle(probe));
    g_test_message("Held-reader DELETE probe error=%lu",(unsigned long)probe_error);
    g_assert_true(probe_error==ERROR_SHARING_VIOLATION || probe_error==ERROR_LOCK_VIOLATION);
    GThread *thread=g_thread_new("release-settings-reader",release_reader,reader);
    const gint64 started=g_get_monotonic_time();const bool updated=change(fixture->path);
    const double elapsed=(g_get_monotonic_time()-started)/1e6;g_thread_join(thread);
    g_test_message("Atomic replacement attempts=%u last_error=%lu elapsed=%.3fs",attempts,(unsigned long)last_failure,elapsed);
    g_assert_true(updated);g_assert_cmpuint(attempts,>,1);
    g_assert_true(last_failure==ERROR_SHARING_VIOLATION || last_failure==ERROR_LOCK_VIOLATION ||
                  last_failure==ERROR_ACCESS_DENIED);
    g_assert_cmpfloat(elapsed,>=,.08);g_assert_cmpfloat(elapsed,<,1.);
    char *text=NULL;g_assert_true(g_file_get_contents(fixture->path,&text,NULL,NULL));
    g_assert_nonnull(strstr(text,"motion_overlay_enabled=on\n"));
    g_assert_nonnull(strstr(text,"mqtt_enabled=off\n"));g_free(text);
}
static void persistent_lock(Fixture *fixture,gconstpointer unused) {
    (void)unused;char *before=NULL,*after=NULL;
    g_assert_true(g_file_get_contents(fixture->path,&before,NULL,NULL));HANDLE reader=deny_delete(fixture->path);
    const gint64 started=g_get_monotonic_time();const bool updated=change(fixture->path);
    const double elapsed=(g_get_monotonic_time()-started)/1e6;g_assert_true(CloseHandle(reader));
    g_assert_false(updated);g_assert_cmpfloat(elapsed,>=,.18);g_assert_cmpfloat(elapsed,<,1.);
    g_assert_true(g_file_get_contents(fixture->path,&after,NULL,NULL));g_assert_cmpstr(before,==,after);
    g_free(before);g_free(after);
}
static void other_errors_are_not_retried(Fixture *fixture,gconstpointer unused) {
    (void)unused;char *before=NULL,*after=NULL;forced_error=ERROR_ACCESS_DENIED;
    g_assert_true(g_file_get_contents(fixture->path,&before,NULL,NULL));
    const gint64 started=g_get_monotonic_time();g_assert_false(change(fixture->path));
    g_assert_cmpuint(attempts,==,1);g_assert_cmpfloat((g_get_monotonic_time()-started)/1e6,<,.15);
    g_assert_true(g_file_get_contents(fixture->path,&after,NULL,NULL));g_assert_cmpstr(before,==,after);
    g_free(before);g_free(after);
}
static void readonly_target_is_not_retried(Fixture *fixture,gconstpointer unused) {
    (void)unused;char *before=NULL,*after=NULL;
    g_assert_true(g_file_get_contents(fixture->path,&before,NULL,NULL));
    g_assert_true(SetFileAttributesA(fixture->path,FILE_ATTRIBUTE_READONLY));
    const bool updated=change(fixture->path);
    g_assert_true(SetFileAttributesA(fixture->path,FILE_ATTRIBUTE_NORMAL));
    g_assert_false(updated);g_assert_cmpuint(attempts,==,1);
    g_assert_cmpuint(last_failure,==,ERROR_ACCESS_DENIED);
    g_assert_true(g_file_get_contents(fixture->path,&after,NULL,NULL));g_assert_cmpstr(before,==,after);
    g_free(before);g_free(after);
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,NULL);
    g_test_add("/windows-replace/transient-sharing",Fixture,NULL,setup,transient_lock,teardown);
    g_test_add("/windows-replace/persistent-sharing",Fixture,NULL,setup,persistent_lock,teardown);
    g_test_add("/windows-replace/nonsharing-no-retry",Fixture,NULL,setup,other_errors_are_not_retried,teardown);
    g_test_add("/windows-replace/readonly-no-retry",Fixture,NULL,setup,readonly_target_is_not_retried,teardown);
    return g_test_run();
}
