/* Exact-pixel profile codec contracts. Owned images only; no services or models. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif
#include "sources/video_input.h"
#include "rendering/image_overlay.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace fixture {
static unsigned encode_calls,decode_calls;
static unsigned full_pixel_compares;
static unsigned fail_encode;
static int motion_offset;
static bool oversize_encode;
static bool capture_pixels=true;
static std::vector<cv::Mat> encoded_pixels;
static void reset() {
    encode_calls=decode_calls=fail_encode=full_pixel_compares=0;oversize_encode=false;encoded_pixels.clear();
}
}
extern "C" void video_motion(VideoMotion *state,const uint8_t *,uint8_t *mask,const int[4]) {
    std::memset(mask,0,320*180);state->initialized=1;
    for(int y=55;y<75;y++)for(int x=55+fixture::motion_offset;x<75+fixture::motion_offset;x++)
        mask[y*320+x]=255;
}
extern "C" void video_mask_labels(uint8_t *,int,int,int) {}
namespace cv {
Mat fixture_imdecode(InputArray data,int flags) {
    fixture::decode_calls++;return imdecode(data,flags);
}
bool fixture_imencode(const String &extension,InputArray image,std::vector<uchar> &bytes,const std::vector<int> &params) {
    fixture::encode_calls++;
    g_assert_cmpstr(extension.c_str(),==,".jpg");
    g_assert_cmpuint(params.size(),==,2);
    g_assert_cmpint(params[0],==,cv::IMWRITE_JPEG_QUALITY);g_assert_cmpint(params[1],==,85);
    if(fixture::capture_pixels)fixture::encoded_pixels.push_back(image.getMat().clone());
    if(fixture::fail_encode==fixture::encode_calls)return false;
    const bool result=imencode(extension,image,bytes,params);
    if(result && fixture::oversize_encode)bytes.resize(4u*1024*1024+1,0);
    return result;
}
}
namespace std {
static int fixture_memcmp(const void *left,const void *right,size_t bytes) {
    if(bytes>4u*1024*1024)fixture::full_pixel_compares++;
    return std::memcmp(left,right,bytes);
}
}
#define imdecode fixture_imdecode
#define imencode fixture_imencode
#define memcmp fixture_memcmp
#ifndef PROFILE_CACHE_NATIVE_SOURCE
#define PROFILE_CACHE_NATIVE_SOURCE "rendering/native_cv.cpp"
#endif
#include PROFILE_CACHE_NATIVE_SOURCE
#undef imdecode
#undef imencode
#undef memcmp
#include "rendering/image_overlay.cpp"

namespace {
using Bytes=std::vector<unsigned char>;
std::string folder,settings;
void config() {
    std::ofstream out(settings);
    out<<"enabled=off\nmotion_overlay_enabled=off\nsegmentation_enabled=off\nupdate_rate_hz=10\n";
    fixture::motion_offset=0;
}
Bytes jpeg(unsigned frame=0,bool progressive=false) {
    cv::Mat image(1080,1920,CV_8UC3,cv::Scalar(32,48,64));
    cv::rectangle(image,cv::Rect(100+static_cast<int>(frame)*37,140,250,190),cv::Scalar(70,170,230),-1);
    cv::putText(image,"OWNED PROFILE "+std::to_string(frame),{70,95},cv::FONT_HERSHEY_SIMPLEX,1.2,{240,240,240},2);
    Bytes result;g_assert_true(cv::imencode(".jpg",image,result,
        {cv::IMWRITE_JPEG_QUALITY,92,cv::IMWRITE_JPEG_PROGRESSIVE,progressive}));return result;
}
void overlay(const Bytes &jpg) {
    gchar *base64=g_base64_encode(jpg.data(),jpg.size());
    const std::string body="{\"id\":\"owned-profile-overlay\",\"jpeg\":\""+std::string(base64)+
        "\",\"x\":0,\"y\":0,\"z\":-1000,\"opacity\":1,\"duration\":0}";
    g_free(base64);char error[160];
    g_assert_cmpint(image_overlay_apply(body.data(),body.size(),0,error,sizeof error),==,200);
}
struct Result {
    unsigned char *display=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
    ~Result(){free(display);for(auto *value:profiles)free(value);}
};
int render(void *renderer,const Bytes &raw,Result &result,unsigned requested=2,
           const unsigned char *labels=nullptr,uint64_t generation=1,const double *boxes=nullptr,size_t count=0) {
    return video_render_profiles(renderer,raw.data(),raw.size(),labels,generation,boxes,count,
        &result.display,&result.len,nullptr,nullptr,requested,result.profiles,result.sizes);
}
void same_profile_pixels_encode_once() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);
    g_assert_cmpint(render(renderer,raw,second),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,2);
    g_assert_cmpuint(fixture::encode_calls,==,1);
    g_assert_cmpmem(first.profiles[1],first.sizes[1],second.profiles[1],second.sizes[1]);
    g_assert_true(first.profiles[1]!=second.profiles[1]);
    Bytes expected;g_assert_true(cv::imencode(".jpg",fixture::encoded_pixels.front(),expected,{cv::IMWRITE_JPEG_QUALITY,85}));
    g_assert_cmpmem(second.profiles[1],second.sizes[1],expected.data(),expected.size());
    video_renderer_free(renderer);
}
void changed_raw_reencodes() {
    config();const auto raw=jpeg(),changed=jpeg(1);overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second,third;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);
    g_assert_cmpint(render(renderer,changed,second),==,0);
    g_assert_cmpint(render(renderer,changed,third),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_true(first.sizes[1]!=second.sizes[1] || std::memcmp(first.profiles[1],second.profiles[1],first.sizes[1]));
    g_assert_cmpmem(second.profiles[1],second.sizes[1],third.profiles[1],third.sizes[1]);
    video_renderer_free(renderer);
}
void changed_raw_avoids_full_pixel_comparison() {
    config();const auto raw=jpeg(),changed=jpeg(1);overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,same,different;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);
    fixture::reset();g_assert_cmpint(render(renderer,raw,same),==,0);
    g_assert_cmpuint(fixture::full_pixel_compares,==,1);
    g_assert_cmpuint(fixture::encode_calls,==,0);
    fixture::reset();g_assert_cmpint(render(renderer,changed,different),==,0);
    g_assert_cmpuint(fixture::full_pixel_compares,==,0);
    g_assert_cmpuint(fixture::encode_calls,==,1);
    video_renderer_free(renderer);
}
void actual_motion_pixels_reencode() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second,third;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);
    fixture::motion_offset=7;static_cast<Renderer*>(renderer)->motion_sampled=false;
    g_assert_cmpint(render(renderer,raw,second),==,0);
    static_cast<Renderer*>(renderer)->motion_sampled=false;
    g_assert_cmpint(render(renderer,raw,third),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_true(first.sizes[1]!=second.sizes[1] || std::memcmp(first.profiles[1],second.profiles[1],first.sizes[1]));
    g_assert_cmpmem(second.profiles[1],second.sizes[1],third.profiles[1],third.sizes[1]);
    video_renderer_free(renderer);
}
void actual_terrain_pixels_reencode() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    std::vector<unsigned char> labels(4*960*540,10);
    Result first,second,third;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first,4,labels.data(),1),==,0);
    for(int y=120;y<230;y++)for(int x=120;x<280;x++)labels[y*960+x]=13;
    g_assert_cmpint(render(renderer,raw,second,4,labels.data(),2),==,0);
    g_assert_cmpint(render(renderer,raw,third,4,labels.data(),3),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_true(first.sizes[2]!=second.sizes[2] || std::memcmp(first.profiles[2],second.profiles[2],first.sizes[2]));
    g_assert_cmpmem(second.profiles[2],second.sizes[2],third.profiles[2],third.sizes[2]);
    video_renderer_free(renderer);
}
void actual_people_pixels_reencode() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    const double first_box[]={.65,.1,.85,.4,.9},second_box[]={.35,.1,.55,.4,.9};
    Result first,second,third;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first,16,nullptr,1,first_box,1),==,0);
    g_assert_cmpint(render(renderer,raw,second,16,nullptr,1,second_box,1),==,0);
    g_assert_cmpint(render(renderer,raw,third,16,nullptr,1,second_box,1),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_true(first.sizes[4]!=second.sizes[4] || std::memcmp(first.profiles[4],second.profiles[4],first.sizes[4]));
    g_assert_cmpmem(second.profiles[4],second.sizes[4],third.profiles[4],third.sizes[4]);
    video_renderer_free(renderer);
}
void reset_and_demand_end_retire_entries() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second,idle,third,fourth;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);video_renderer_reset(renderer);
    g_assert_cmpint(render(renderer,raw,second),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_cmpint(render(renderer,raw,idle,0),==,0);
    g_assert_cmpint(render(renderer,raw,third),==,0);
    g_assert_cmpint(render(renderer,raw,fourth),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,3);video_renderer_free(renderer);
}
void invalid_raw_and_boxes_are_still_rejected() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result warm,invalid,bad_box,again;fixture::reset();
    g_assert_cmpint(render(renderer,raw,warm),==,0);
    const Bytes broken={0xff,0xd8,0xff,0xd9};
    g_assert_cmpint(render(renderer,broken,invalid),==,-1);g_assert_null(invalid.profiles[1]);
    const double invalid_box[]={.8,.1,.2,.4,.9};
    g_assert_cmpint(render(renderer,raw,bad_box,2,nullptr,1,invalid_box,1),==,-1);
    g_assert_null(bad_box.profiles[1]);
    g_assert_cmpint(render(renderer,raw,again),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,1);video_renderer_free(renderer);
}
void failed_encode_preserves_previous_and_retries_new_pixels() {
    config();const auto raw=jpeg(),changed=jpeg(1);overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,failed,previous,retry,again;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first),==,0);fixture::fail_encode=2;
    g_assert_cmpint(render(renderer,changed,failed),==,0);g_assert_null(failed.profiles[1]);
    g_assert_nonnull(failed.display);
    g_assert_cmpint(render(renderer,raw,previous),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    fixture::fail_encode=0;
    g_assert_cmpint(render(renderer,changed,retry),==,0);
    g_assert_cmpint(render(renderer,changed,again),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,3);
    g_assert_cmpmem(first.profiles[1],first.sizes[1],previous.profiles[1],previous.sizes[1]);
    g_assert_cmpmem(retry.profiles[1],retry.sizes[1],again.profiles[1],again.sizes[1]);
    video_renderer_free(renderer);
}
void profiles_are_independent_and_return_owned_buffers() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    const double box[]={.65,.1,.85,.4,.9};
    Result first,second;fixture::reset();
    const unsigned requested=(1u<<1)|(1u<<4);
    g_assert_cmpint(render(renderer,raw,first,requested,nullptr,1,box,1),==,0);
    g_assert_cmpint(render(renderer,raw,second,requested,nullptr,1,box,1),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    for(unsigned index:{1u,4u}) {
        g_assert_cmpmem(first.profiles[index],first.sizes[index],second.profiles[index],second.sizes[index]);
        g_assert_true(first.profiles[index]!=second.profiles[index]);
    }
    g_assert_true(first.sizes[1]!=first.sizes[4] || std::memcmp(first.profiles[1],first.profiles[4],first.sizes[1]));
    const auto byte=second.profiles[1][100];first.profiles[1][100]^=255;
    g_assert_cmpuint(second.profiles[1][100],==,byte);video_renderer_free(renderer);
}
void oversized_encodes_return_normally_without_caching() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second;fixture::reset();fixture::oversize_encode=true;
    g_assert_cmpint(render(renderer,raw,first),==,0);
    g_assert_cmpint(render(renderer,raw,second),==,0);
    g_assert_cmpuint(first.sizes[1],==,4u*1024*1024+1);
    g_assert_cmpmem(first.profiles[1],first.sizes[1],second.profiles[1],second.sizes[1]);
    g_assert_cmpuint(fixture::encode_calls,==,2);fixture::oversize_encode=false;video_renderer_free(renderer);
}
void oversized_raw_decodes_without_cache_lookup() {
    config();const auto raw=jpeg();overlay(jpeg(7));Bytes large={0xff,0xd8};
    // Valid bounded COM segments make the camera JPEG exceed its 4MiB cache
    // allowance without changing the decoded picture or the 12MiB input limit.
    for(unsigned i=0;i<65;i++) {
        large.insert(large.end(),{0xff,0xfe,0xff,0xff});large.resize(large.size()+65533,0);
    }
    large.insert(large.end(),raw.begin()+2,raw.end());g_assert_cmpuint(large.size(),>,4u*1024*1024);
    void *renderer=video_renderer_new();Result first,second;fixture::reset();
    g_assert_cmpint(render(renderer,large,first),==,0);
    g_assert_cmpint(render(renderer,large,second),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,2);g_assert_cmpuint(fixture::encode_calls,==,2);
    g_assert_cmpuint(fixture::full_pixel_compares,==,0);
    g_assert_cmpmem(first.profiles[1],first.sizes[1],second.profiles[1],second.sizes[1]);
    Bytes reference;g_assert_true(cv::imencode(".jpg",fixture::encoded_pixels.front(),reference,{cv::IMWRITE_JPEG_QUALITY,85}));
    g_assert_cmpmem(second.profiles[1],second.sizes[1],reference.data(),reference.size());
    video_renderer_free(renderer);
}
void profile_zero_passthrough_and_progressive_fallback() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    Result first,second;fixture::reset();
    g_assert_cmpint(render(renderer,raw,first,1),==,0);
    g_assert_cmpint(render(renderer,raw,second,1),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,0);
    g_assert_cmpmem(first.profiles[0],first.sizes[0],raw.data(),raw.size());
    g_assert_true(first.profiles[0]!=raw.data());
    const auto progressive=jpeg(0,true);Result third,fourth;
    g_assert_cmpint(render(renderer,progressive,third,1),==,0);
    g_assert_cmpint(render(renderer,progressive,fourth,1),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,1);
    g_assert_cmpmem(third.profiles[0],third.sizes[0],fourth.profiles[0],fourth.sizes[0]);
    video_renderer_free(renderer);
}
double thread_cpu_ms() {
#ifdef _WIN32
    FILETIME created,exited,kernel,user;
    g_assert_true(GetThreadTimes(GetCurrentThread(),&created,&exited,&kernel,&user));
    ULARGE_INTEGER k{},u{};k.LowPart=kernel.dwLowDateTime;k.HighPart=kernel.dwHighDateTime;
    u.LowPart=user.dwLowDateTime;u.HighPart=user.dwHighDateTime;
    return (k.QuadPart+u.QuadPart)/10000.0;
#else
    struct timespec value{};g_assert_cmpint(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&value),==,0);
    return value.tv_sec*1000.0+value.tv_nsec/1000000.0;
#endif
}
struct Bench {double wall_ms,cpu_ms;unsigned encodes,decodes,full_pixel_compares;};
Bench measure(const std::vector<Bytes> &raws,const std::vector<Bytes> &expected,
              const std::vector<unsigned> &sequence,unsigned warm_index) {
    void *renderer=video_renderer_new();Result warm;
    g_assert_cmpint(render(renderer,raws[warm_index],warm),==,0);
    // Fix actual detector pixels for this codec-only comparison, without sleeps.
    static_cast<Renderer*>(renderer)->motion_updated=std::chrono::steady_clock::now()+std::chrono::hours(1);
    fixture::reset();fixture::capture_pixels=false;
    std::vector<Result> results(sequence.size());std::vector<int> status(sequence.size());
    const auto wall=std::chrono::steady_clock::now();const double cpu=thread_cpu_ms();
    for(size_t i=0;i<sequence.size();i++)status[i]=render(renderer,raws[sequence[i]],results[i]);
    const Bench measured={std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-wall).count(),
        thread_cpu_ms()-cpu,fixture::encode_calls,fixture::decode_calls,fixture::full_pixel_compares};
    for(size_t i=0;i<sequence.size();i++) {
        g_assert_cmpint(status[i],==,0);const auto &reference=expected[sequence[i]];
        g_assert_cmpmem(results[i].profiles[1],results[i].sizes[1],reference.data(),reference.size());
    }
    video_renderer_free(renderer);fixture::capture_pixels=true;return measured;
}
void benchmark_json() {
    config();overlay(jpeg(7));std::vector<Bytes> raws,expected;
    for(unsigned frame=0;frame<25;frame++) {
        // All changes are near the last rows: misses exercise almost the full
        // exact-pixel comparison rather than gaining an early mismatch shortcut.
        cv::Mat image(1080,1920,CV_8UC3);
        for(int y=0;y<1080;y++)for(int x=0;x<1920;x++)
            image.at<cv::Vec3b>(y,x)=cv::Vec3b((x/3+y/5)%256,(y/3+x/11)%256,(x/7+y/7)%256);
        cv::rectangle(image,cv::Rect(1850,1030,32,32),cv::Scalar(10+frame*7,40+frame*5,60+frame*3),-1);
        Bytes raw;g_assert_true(cv::imencode(".jpg",image,raw,{cv::IMWRITE_JPEG_QUALITY,92}));
        raws.push_back(std::move(raw));void *renderer=video_renderer_new();Result first;fixture::reset();
        g_assert_cmpint(render(renderer,raws.back(),first),==,0);
        g_assert_cmpuint(fixture::encoded_pixels.size(),==,1);
        Bytes reference;g_assert_true(cv::imencode(".jpg",fixture::encoded_pixels.front(),reference,{cv::IMWRITE_JPEG_QUALITY,85}));
        g_assert_cmpmem(first.profiles[1],first.sizes[1],reference.data(),reference.size());
        expected.push_back(std::move(reference));video_renderer_free(renderer);
    }
    std::vector<unsigned> repeat(45,0),moving,mixed;
    for(unsigned i=0;i<45;i++)moving.push_back(i%25);
    for(unsigned i=0;i<25;i++){mixed.push_back(i);if(i<20)mixed.push_back(i);}
    std::printf("{\"calls_per_scenario\":45,\"expected_quality\":85,\"all_outputs_reference_identical\":true,\"scenarios\":[");
    unsigned index=0;
    for(const auto *sequence:{&repeat,&moving,&mixed}) {
        const Bench value=measure(raws,expected,*sequence,index==0?0:24);
        const char *name=index==0?"same-pixels":index==1?"late-pixel-moving":"25raw-20repeats";
        std::printf("%s{\"name\":\"%s\",\"wall_ms\":%.6f,\"thread_cpu_ms\":%.6f,\"encodes\":%u,\"decodes\":%u,\"full_pixel_compares\":%u}",
            index?",":"",name,value.wall_ms,value.cpu_ms,value.encodes,value.decodes,value.full_pixel_compares);index++;
    }
    std::puts("]}");
}
}
int main(int argc,char **argv) {
    const bool benchmark=argc==2 && std::strcmp(argv[1],"--benchmark-json")==0;
    if(!benchmark)g_test_init(&argc,&argv,nullptr);
    char *temp=g_dir_make_tmp("profile-cache-XXXXXX",nullptr);
    g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    if(benchmark){benchmark_json();std::remove(settings.c_str());g_rmdir(folder.c_str());return 0;}
    g_test_add_func("/profile-cache/same-pixels-one-encode",same_profile_pixels_encode_once);
    g_test_add_func("/profile-cache/changed-raw",changed_raw_reencodes);
    g_test_add_func("/profile-cache/changed-raw-prefilter",changed_raw_avoids_full_pixel_comparison);
    g_test_add_func("/profile-cache/changed-motion",actual_motion_pixels_reencode);
    g_test_add_func("/profile-cache/changed-terrain",actual_terrain_pixels_reencode);
    g_test_add_func("/profile-cache/changed-people",actual_people_pixels_reencode);
    g_test_add_func("/profile-cache/reset-demand",reset_and_demand_end_retire_entries);
    g_test_add_func("/profile-cache/invalid-input",invalid_raw_and_boxes_are_still_rejected);
    g_test_add_func("/profile-cache/failure-retry",failed_encode_preserves_previous_and_retries_new_pixels);
    g_test_add_func("/profile-cache/profile-isolation",profiles_are_independent_and_return_owned_buffers);
    g_test_add_func("/profile-cache/oversized-uncached",oversized_encodes_return_normally_without_caching);
    g_test_add_func("/profile-cache/oversized-raw-uncached",oversized_raw_decodes_without_cache_lookup);
    g_test_add_func("/profile-cache/profile-zero",profile_zero_passthrough_and_progressive_fallback);
    const int result=g_test_run();std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
