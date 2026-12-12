/* Reuse the owned codec fixture; no sockets or installed components. */
#define main profile_cache_contract_main
#include "test_profile_jpeg_cache.cpp"
#undef main

#ifndef VIDEO_PROFILE_JPEG_STATS_API
struct VideoProfileJpegStats {
    uint64_t hits,misses,encodes,retained_bytes;
};
static void video_renderer_profile_jpeg_stats(void *,VideoProfileJpegStats *out) {
    if(out)*out={};
}
#endif

namespace {
void numeric_counters_follow_actual_work_and_release() {
    config();const auto raw=jpeg();overlay(jpeg(7));
    void *renderer=video_renderer_new();Result first,second;
    VideoProfileJpegStats stats{};
    g_assert_cmpint(render(renderer,raw,first),==,0);
    video_renderer_profile_jpeg_stats(renderer,&stats);
    g_assert_cmpuint(stats.hits,==,0);
    g_assert_cmpuint(stats.misses,==,1);
    g_assert_cmpuint(stats.encodes,==,1);
    g_assert_cmpuint(stats.retained_bytes,>=,1920*1080*3);
    g_assert_cmpuint(stats.retained_bytes,<=,1920*1080*3+4*1024*1024);
    g_assert_cmpint(render(renderer,raw,second),==,0);
    video_renderer_profile_jpeg_stats(renderer,&stats);
    g_assert_cmpuint(stats.hits,==,1);
    g_assert_cmpuint(stats.misses,==,1);
    g_assert_cmpuint(stats.encodes,==,1);
    video_renderer_reset(renderer);
    video_renderer_profile_jpeg_stats(renderer,&stats);
    g_assert_cmpuint(stats.retained_bytes,==,0);
    g_assert_cmpuint(stats.hits,==,1);
    g_assert_cmpuint(stats.encodes,==,1);
    video_renderer_free(renderer);
}
void invalid_and_failed_work_are_distinguished() {
    config();const auto raw=jpeg(),other=jpeg(1);overlay(jpeg(7));
    void *renderer=video_renderer_new();Result first,failed,invalid;
    g_assert_cmpint(render(renderer,raw,first),==,0);
    fixture::fail_encode=fixture::encode_calls+1;
    g_assert_cmpint(render(renderer,other,failed),==,0);
    g_assert_null(failed.profiles[1]);
    const Bytes bad={1,2,3};
    g_assert_cmpint(render(renderer,bad,invalid),==,-1);
    VideoProfileJpegStats stats{};
    video_renderer_profile_jpeg_stats(renderer,&stats);
    g_assert_cmpuint(stats.hits,==,0);
    g_assert_cmpuint(stats.misses,==,2);
    g_assert_cmpuint(stats.encodes,==,2);
    video_renderer_profile_jpeg_stats(nullptr,&stats);
    g_assert_cmpuint(stats.retained_bytes,==,0);
    video_renderer_profile_jpeg_stats(renderer,nullptr);
    video_renderer_free(renderer);
}
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,nullptr);
    char *temp=g_dir_make_tmp("profile-stats-XXXXXX",nullptr);
    g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    g_test_add_func("/profile-stats/counters-release",numeric_counters_follow_actual_work_and_release);
    g_test_add_func("/profile-stats/failed-invalid",invalid_and_failed_work_are_distinguished);
    const int result=g_test_run();std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
