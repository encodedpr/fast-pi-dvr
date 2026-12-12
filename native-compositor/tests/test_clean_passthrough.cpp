/* Owned codec contracts and deterministic moving-frame measurements. No services. */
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
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace fixture {
using Clock=std::chrono::steady_clock;
struct Timing { double wall=0,cpu=0; };
static unsigned decode_calls,encode_calls;
static bool fail_decode;
static unsigned fail_encode;
static std::vector<Timing> decodes,encodes;
static double thread_cpu_ms() {
#ifdef _WIN32
    FILETIME created,exited,kernel,user;
    if(!GetThreadTimes(GetCurrentThread(),&created,&exited,&kernel,&user))return 0;
    ULARGE_INTEGER k{},u{};k.LowPart=kernel.dwLowDateTime;k.HighPart=kernel.dwHighDateTime;
    u.LowPart=user.dwLowDateTime;u.HighPart=user.dwHighDateTime;
    return (k.QuadPart+u.QuadPart)/10000.0;
#else
    struct timespec value{};
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&value))return 0;
    return value.tv_sec*1000.0+value.tv_nsec/1000000.0;
#endif
}
static Timing elapsed(Clock::time_point start,double cpu) {
    return {std::chrono::duration<double,std::milli>(Clock::now()-start).count(),thread_cpu_ms()-cpu};
}
static void reset() {decode_calls=encode_calls=0;fail_decode=false;fail_encode=0;decodes.clear();encodes.clear();}
}
extern "C" void video_motion(VideoMotion *state,const uint8_t *,uint8_t *mask,const int[4]) {
    std::memset(mask,0,320*180);state->initialized=1;
    for(int y=55;y<75;y++)for(int x=55;x<75;x++)mask[y*320+x]=255;
}
extern "C" void video_mask_labels(uint8_t *,int,int,int) {}
namespace cv {
Mat fixture_imdecode(InputArray data,int flags) {
    fixture::decode_calls++;const auto start=fixture::Clock::now();const auto cpu=fixture::thread_cpu_ms();
    auto image=fixture::fail_decode ? Mat{}:imdecode(data,flags);
    fixture::decodes.push_back(fixture::elapsed(start,cpu));return image;
}
bool fixture_imencode(const String &extension,InputArray image,std::vector<uchar> &bytes,const std::vector<int> &params) {
    fixture::encode_calls++;const auto start=fixture::Clock::now();const auto cpu=fixture::thread_cpu_ms();
    const auto result=(fixture::fail_encode && fixture::encode_calls==fixture::fail_encode)
        ? false:imencode(extension,image,bytes,params);
    fixture::encodes.push_back(fixture::elapsed(start,cpu));return result;
}
}
#define imdecode fixture_imdecode
#define imencode fixture_imencode
#ifndef CLEAN_PASSTHROUGH_NATIVE_SOURCE
#define CLEAN_PASSTHROUGH_NATIVE_SOURCE "rendering/native_cv.cpp"
#endif
#include CLEAN_PASSTHROUGH_NATIVE_SOURCE
#undef imdecode
#undef imencode
#include "rendering/image_overlay.cpp"

namespace {
std::string folder,settings;
using Bytes=std::vector<unsigned char>;
void config(bool motion=false,bool terrain=false,bool enabled=false) {
    std::ofstream out(settings);
    out<<"enabled="<<(enabled?"on":"off")<<"\nmotion_overlay_enabled="<<(motion?"on":"off")
       <<"\nsegmentation_enabled="<<(terrain?"on":"off")<<"\nupdate_rate_hz=10\n";
}
void clear_overlays() {std::lock_guard<std::mutex> lock(guard);items.clear();styles.clear();scene=Scene{};}
cv::Mat picture(unsigned frame) {
    cv::Mat image(1080,1920,CV_8UC3);
    for(int y=0;y<image.rows;y++)for(int x=0;x<image.cols;x++)
        image.at<cv::Vec3b>(y,x)=cv::Vec3b((x/3+y/5)%256,(y/3+x/11)%256,(x/7+y/7)%256);
    cv::rectangle(image,cv::Rect(70+static_cast<int>(frame%12)*119,180+static_cast<int>(frame%5)*71,250,190),
                  cv::Scalar(25,180,240),-1);
    cv::putText(image,"MOVING CAMERA FIXTURE "+std::to_string(frame),{90,100},cv::FONT_HERSHEY_SIMPLEX,
                1.2,{240,240,240},2,cv::LINE_AA);
    return image;
}
Bytes jpeg(unsigned frame=0,bool progressive=false) {
    Bytes data;cv::imencode(".jpg",picture(frame),data,
        {cv::IMWRITE_JPEG_QUALITY,92,cv::IMWRITE_JPEG_PROGRESSIVE,progressive});return data;
}
void put_overlay(const Bytes &jpg) {
    gchar *encoded=g_base64_encode(jpg.data(),jpg.size());
    const auto body="{\"id\":\"fixture-studio\",\"jpeg\":\""+std::string(encoded)+
        "\",\"x\":0,\"y\":0,\"z\":-1000,\"opacity\":1,\"duration\":0}";
    g_free(encoded);char error[160];
    g_assert_cmpint(image_overlay_apply(body.data(),body.size(),0,error,sizeof error),==,200);
}
struct Result {
    unsigned char *display=nullptr,*clean=nullptr;
    size_t display_len=0,clean_len=0;
    ~Result() {free(display);free(clean);}
};
int render(void *renderer,const Bytes &raw,Result &result,const unsigned char *labels=nullptr,
           const double *boxes=nullptr,size_t count=0,bool clean=true) {
    return video_render_pair(renderer,raw.data(),raw.size(),labels,1,boxes,count,
        &result.display,&result.display_len,clean?&result.clean:nullptr,clean?&result.clean_len:nullptr);
}
Bytes expected_clean(const Bytes &raw) {
    const auto decoded=cv::imdecode(raw,cv::IMREAD_COLOR);Bytes expected;
    cv::imencode(".jpg",decoded,expected,{cv::IMWRITE_JPEG_QUALITY,85});return expected;
}
void clean_copy_removes_one_encode() {
    config();clear_overlays();const auto raw=jpeg();void *renderer=video_renderer_new();Result result;
    fixture::reset();g_assert_cmpint(render(renderer,raw,result),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,1);
    g_assert_cmpmem(result.clean,result.clean_len,raw.data(),raw.size());
    g_assert_true(result.clean!=raw.data());g_assert_true(result.clean!=result.display);
    video_renderer_free(renderer);
}
void display_and_clean_remain_independent() {
    config();clear_overlays();const auto raw=jpeg();const auto overlay=jpeg(7);put_overlay(overlay);
    void *renderer=video_renderer_new();video_renderer_caption(renderer,"CAPTION BELOW STUDIO");
    Result with_clean,without_clean;
    g_assert_cmpint(render(renderer,raw,without_clean,nullptr,nullptr,0,false),==,0);
    fixture::reset();g_assert_cmpint(render(renderer,raw,with_clean),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,0);
    g_assert_cmpmem(with_clean.clean,with_clean.clean_len,raw.data(),raw.size());
    g_assert_cmpmem(with_clean.display,with_clean.display_len,overlay.data(),overlay.size());
    g_assert_cmpmem(with_clean.display,with_clean.display_len,without_clean.display,without_clean.display_len);
    g_assert_true(with_clean.clean!=with_clean.display);g_assert_true(with_clean.clean!=raw.data());
    video_renderer_free(renderer);clear_overlays();
}
void sampling_enabled_can_copy_unannotated_clean() {
    config(false,false,true);clear_overlays();const auto raw=jpeg();void *renderer=video_renderer_new();Result result;
    fixture::reset();g_assert_cmpint(render(renderer,raw,result),==,0);
    g_assert_cmpuint(fixture::encode_calls,==,1);g_assert_cmpmem(result.clean,result.clean_len,raw.data(),raw.size());
    video_renderer_free(renderer);
}
void annotations_keep_clean_encode() {
    const auto raw=jpeg();const double box[]={.65,.1,.85,.4,.90};
    std::vector<unsigned char> labels(4*960*540,10);
    for(int y=120;y<240;y++)for(int x=120;x<240;x++)labels[y*960+x]=13;
    for(unsigned kind=0;kind<3;kind++) {
        config(kind==0,kind==1);clear_overlays();void *renderer=video_renderer_new();Result result;
        fixture::reset();g_assert_cmpint(render(renderer,raw,result,kind==1?labels.data():nullptr,
            kind==2?box:nullptr,kind==2?1:0),==,0);
        g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,2);
        const auto expected=expected_clean(raw);
        g_assert_true(result.clean_len!=expected.size() || std::memcmp(result.clean,expected.data(),expected.size()));
        video_renderer_free(renderer);
    }
}
Bytes oversized_jpeg(const Bytes &base) {
    const unsigned char marker[]={0xff,0xdb};
    const auto start=std::search(base.begin(),base.end(),std::begin(marker),std::end(marker));
    g_assert_true(start!=base.end());const size_t length=2+(static_cast<unsigned>(start[2])<<8)+start[3];
    const Bytes table(start,start+length);const size_t header=4+(static_cast<unsigned>(base[4])<<8)+base[5];
    Bytes result;result.reserve(4u*1024*1024+base.size());result.insert(result.end(),base.begin(),base.begin()+header);
    while(result.size()+base.size()-header<=4u*1024*1024)result.insert(result.end(),table.begin(),table.end());
    result.insert(result.end(),base.begin()+header,base.end());return result;
}
void metadata_and_large_inputs_keep_fallback() {
    config();clear_overlays();const auto base=jpeg();
    for(unsigned kind=0;kind<5;kind++) {
        auto raw=kind==2?jpeg(0,true):kind==4?oversized_jpeg(base):base;
        if(kind==0) {
            const unsigned char comment[]={0xff,0xfe,0,9,'F','I','X','T','U','R','E'};
            raw.insert(raw.begin()+2,std::begin(comment),std::end(comment));
        } else if(kind==1) {
            const unsigned char exif[]={0xff,0xe1,0,34,'E','x','i','f',0,0,'I','I',42,0,8,0,0,0,
                1,0,0x12,1,3,0,1,0,0,0,3,0,0,0,0,0,0,0};
            raw.insert(raw.begin()+2,std::begin(exif),std::end(exif));
        } else if(kind==3)raw[12]=255;
        g_assert_false(reusable_profile_jpeg(raw.data(),raw.size()));
        void *renderer=video_renderer_new();Result result;fixture::reset();
        g_assert_cmpint(render(renderer,raw,result),==,0);
        g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,2);
        const auto expected=expected_clean(raw);
        g_assert_cmpmem(result.clean,result.clean_len,expected.data(),expected.size());video_renderer_free(renderer);
    }
}
void bare_baseline_can_copy() {
    config();clear_overlays();auto raw=jpeg();
    g_assert_cmpint(raw[2],==,0xff);g_assert_cmpint(raw[3],==,0xe0);g_assert_cmpint((raw[4]<<8)|raw[5],==,16);
    raw.erase(raw.begin()+2,raw.begin()+20);void *renderer=video_renderer_new();Result result;
    fixture::reset();g_assert_cmpint(render(renderer,raw,result),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,1);
    g_assert_cmpmem(result.clean,result.clean_len,raw.data(),raw.size());video_renderer_free(renderer);
}
void failed_decode_never_copies() {
    config();clear_overlays();const auto raw=jpeg();void *renderer=video_renderer_new();Result result;
    fixture::reset();fixture::fail_decode=true;g_assert_cmpint(render(renderer,raw,result),==,-1);
    fixture::fail_decode=false;g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,0);
    g_assert_null(result.display);g_assert_null(result.clean);g_assert_cmpuint(result.clean_len,==,0);
    video_renderer_free(renderer);
}
void optional_clean_encode_failure_keeps_display() {
    config();clear_overlays();auto raw=jpeg();const unsigned char comment[]={0xff,0xfe,0,3,'X'};
    raw.insert(raw.begin()+2,std::begin(comment),std::end(comment));
    void *renderer=video_renderer_new();Result result;fixture::reset();fixture::fail_encode=1;
    g_assert_cmpint(render(renderer,raw,result),==,0);fixture::fail_encode=0;
    g_assert_nonnull(result.display);g_assert_null(result.clean);g_assert_cmpuint(result.clean_len,==,0);
    g_assert_cmpuint(fixture::encode_calls,==,2);video_renderer_free(renderer);
}
double median(std::vector<double> values) {
    if(values.empty())return 0;
    std::sort(values.begin(),values.end());const auto n=values.size();
    return n%2 ? values[n/2]:(values[n/2-1]+values[n/2])/2;
}
double mean(const std::vector<double> &values) {
    double total=0;for(const auto value:values)total+=value;
    return values.empty()?0:total/values.size();
}
void benchmark() {
    config();clear_overlays();constexpr unsigned frames=12,trials=3;
    std::vector<Bytes> raw,overlay;
    for(unsigned n=0;n<frames;n++){raw.push_back(jpeg(n));overlay.push_back(jpeg((n+5)%frames));}
    // Warm codecs and allocator with the same source/overlay form before measurement.
    void *renderer=video_renderer_new();
    for(unsigned n=0;n<2;n++){put_overlay(overlay[n]);Result value;g_assert_cmpint(render(renderer,raw[n],value),==,0);}
    std::vector<double> total_wall,total_cpu,decode_wall,decode_cpu,clean_wall,clean_cpu,display_wall,display_cpu;
    unsigned copied=0,forwarded=0,encoded=0;size_t raw_bytes=0;
    for(unsigned pass=0;pass<trials;pass++)for(unsigned n=0;n<frames;n++) {
        put_overlay(overlay[n]);fixture::reset();Result value;
        const auto start=fixture::Clock::now();const auto cpu=fixture::thread_cpu_ms();
        g_assert_cmpint(render(renderer,raw[n],value),==,0);const auto total=fixture::elapsed(start,cpu);
        g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,<=,2);
        const bool copy=value.clean_len==raw[n].size() && !std::memcmp(value.clean,raw[n].data(),raw[n].size());
        const bool forward=value.display_len==overlay[n].size() && !std::memcmp(value.display,overlay[n].data(),overlay[n].size());
        const auto dec=fixture::decodes.front();
        const auto disp=fixture::encodes.empty() || forward?fixture::Timing{}:fixture::encodes.back();
        const auto clean=fixture::encode_calls==2 || (forward && fixture::encode_calls==1)?fixture::encodes.front():fixture::Timing{};
        if(fixture::encode_calls<2)g_assert_true(copy);
        if(fixture::encode_calls==0)g_assert_true(forward);
        copied+=copy;forwarded+=forward;encoded+=fixture::encode_calls;raw_bytes+=raw[n].size();
        total_wall.push_back(total.wall);total_cpu.push_back(total.cpu);decode_wall.push_back(dec.wall);decode_cpu.push_back(dec.cpu);
        clean_wall.push_back(clean.wall);clean_cpu.push_back(clean.cpu);display_wall.push_back(disp.wall);display_cpu.push_back(disp.cpu);
    }
    std::printf("{\"case\":\"moving1080-clean-and-studio-display\",\"frames\":%u,\"source_frames\":%u,"
        "\"quality\":85,\"decoded_frames\":%u,\"encoded_frames\":%u,\"clean_copies\":%u,\"forwarded_final_frames\":%u,\"mean_source_bytes\":%.1f,"
        "\"median_ms\":{\"render_wall\":%.6f,\"render_thread_cpu\":%.6f,\"decode_wall\":%.6f,\"decode_thread_cpu\":%.6f,"
        "\"clean_encode_wall\":%.6f,\"clean_encode_thread_cpu\":%.6f,\"display_encode_wall\":%.6f,\"display_encode_thread_cpu\":%.6f},"
        "\"mean_thread_cpu_ms\":{\"render\":%.6f,\"decode\":%.6f,\"clean_encode\":%.6f,\"display_encode\":%.6f},"
        "\"notes\":\"Fixed deterministic moving source and moving opaque Studio bitmap; input generation and bitmap decode excluded; clean copy overhead included in render residual; Windows thread CPU accounting may be quantized\"}\n",
        frames*trials,frames,frames*trials,encoded,copied,forwarded,static_cast<double>(raw_bytes)/(frames*trials),
        median(total_wall),median(total_cpu),median(decode_wall),median(decode_cpu),median(clean_wall),median(clean_cpu),median(display_wall),median(display_cpu),
        mean(total_cpu),mean(decode_cpu),mean(clean_cpu),mean(display_cpu));
    video_renderer_free(renderer);clear_overlays();
}
}
int main(int argc,char **argv) {
    char *temporary=g_dir_make_tmp("clean-passthrough-XXXXXX",nullptr);g_assert_nonnull(temporary);
    folder=temporary;g_free(temporary);settings=folder+"/settings.conf";
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    int result=0;
    if(argc==2 && !std::strcmp(argv[1],"--benchmark-json"))benchmark();
    else {
        g_test_init(&argc,&argv,nullptr);
        g_test_add_func("/clean/copy-one-encode",clean_copy_removes_one_encode);
        g_test_add_func("/clean/display-caption-studio-independence",display_and_clean_remain_independent);
        g_test_add_func("/clean/sampling-without-visible-annotations",sampling_enabled_can_copy_unannotated_clean);
        g_test_add_func("/clean/visible-annotation-fallbacks",annotations_keep_clean_encode);
        g_test_add_func("/clean/metadata-progressive-large-fallbacks",metadata_and_large_inputs_keep_fallback);
        g_test_add_func("/clean/bare-baseline-copy",bare_baseline_can_copy);
        g_test_add_func("/clean/decoder-failure-no-copy",failed_decode_never_copies);
        g_test_add_func("/clean/optional-encode-failure",optional_clean_encode_failure_keeps_display);
        result=g_test_run();
    }
    std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
