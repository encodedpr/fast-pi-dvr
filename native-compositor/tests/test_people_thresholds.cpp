/* Threshold configuration without opening a model, broker or media source. */
#define main nanodet_worker_program_main
#include "workers/people/person_finder.cpp"
#undef main
#include <glib.h>
#include <glib/gstdio.h>
#include <cassert>
int main(void) {
    gchar *folder=g_dir_make_tmp("native-threshold-test-XXXXXX",nullptr);assert(folder);
    gchar *path=g_build_filename(folder,"settings.conf",nullptr);
    {
        std::ofstream file(path);
        file<<"person_sensitivity_q1=0\nperson_sensitivity_q2=1\n"
               "person_sensitivity_q3=10\nperson_sensitivity_q4=5\n";
    }
    g_setenv("VIDEO_COMPOSER_SETTINGS",path,TRUE);
    const auto values=person_score_thresholds();
    assert(values[0]==0 && std::abs(values[1]-.5)<1e-9 &&
           std::abs(values[2]-.1)<1e-9 && std::abs(values[3]-.3)<1e-9);
    g_remove(path);g_rmdir(folder);g_free(path);g_free(folder);return 0;
}
