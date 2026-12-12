/* Owned synthetic JPEG-forwarding regression; no services or camera inputs. */
#include "sources/video_input.h"
#include "rendering/image_overlay.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
#ifndef FORWARD_CANDIDATE
#define FORWARD_CANDIDATE 1
#endif
static unsigned encodes,decodes,fail_encode;
static double encode_ms,decode_ms,draw_ms,encode_cpu_ms,decode_cpu_ms,draw_cpu_ms;
static double thread_cpu_ms() {
#ifdef _WIN32
    FILETIME created,ended,kernel,user;
    if(!GetThreadTimes(GetCurrentThread(),&created,&ended,&kernel,&user))return -1;
    ULARGE_INTEGER k,u;k.LowPart=kernel.dwLowDateTime;k.HighPart=kernel.dwHighDateTime;u.LowPart=user.dwLowDateTime;u.HighPart=user.dwHighDateTime;
    return (double(k.QuadPart)+double(u.QuadPart))/10000.;
#else
    struct timespec value{};if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&value))return -1;
    return value.tv_sec*1000.+value.tv_nsec/1e6;
#endif
}
using Clock=std::chrono::steady_clock;
static double elapsed(Clock::time_point start) {return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
extern "C" void video_motion(VideoMotion *state,const uint8_t *,uint8_t *mask,const int[4]) {
    std::memset(mask,0,320*180);state->initialized=1;
}
extern "C" void video_mask_labels(uint8_t *,int,int,int) {}
namespace cv {
bool fixture_imencode(const String &extension,InputArray image,std::vector<uchar> &bytes,const std::vector<int> &params) {
    const auto start=Clock::now();const auto cpu=thread_cpu_ms();++encodes;
    const bool result=encodes!=fail_encode && imencode(extension,image,bytes,params);
    encode_ms+=elapsed(start);encode_cpu_ms+=thread_cpu_ms()-cpu;return result;
}
Mat fixture_imdecode(InputArray input,int flags) {const auto start=Clock::now();const auto cpu=thread_cpu_ms();++decodes;auto out=imdecode(input,flags);decode_ms+=elapsed(start);decode_cpu_ms+=thread_cpu_ms()-cpu;return out;}
}
void fixture_overlay_draw(cv::Mat &image,double now);
#define imencode fixture_imencode
#define imdecode fixture_imdecode
#define image_overlay_draw fixture_overlay_draw
#include "rendering/native_cv.cpp"
#undef imencode
#undef imdecode
#undef image_overlay_draw
#include "rendering/image_overlay.cpp"
void fixture_overlay_draw(cv::Mat &image,double now) {const auto start=Clock::now();const auto cpu=thread_cpu_ms();image_overlay_draw(image,now);draw_ms+=elapsed(start);draw_cpu_ms+=thread_cpu_ms()-cpu;}
namespace {
std::string folder,settings;
void config() {std::ofstream f(settings);f<<"enabled=off\nmotion_overlay_enabled=off\nsegmentation_enabled=off\n";}
void clear() {std::lock_guard<std::mutex> lock(guard);items.clear();styles.clear();scene=Scene{};}
std::vector<unsigned char> jpeg(int frame=0,bool progressive=false,int width=1920,int height=1080) {
    cv::Mat picture(height,width,CV_8UC3);
    for(int y=0;y<height;y++)for(int x=0;x<width;x++)
        picture.at<cv::Vec3b>(y,x)=cv::Vec3b((x+frame*13)%256,(y+frame*7)%256,(x+y+frame*5)%256);
    cv::rectangle(picture,{frame*43%std::max(1,width-64),height/3,64,48},{30,240,70},-1);
    std::vector<unsigned char> bytes;cv::imencode(".jpg",picture,bytes,{cv::IMWRITE_JPEG_QUALITY,90,cv::IMWRITE_JPEG_PROGRESSIVE,progressive});return bytes;
}
std::string body(const std::vector<unsigned char> &bytes,const char *field="jpeg",int x=0,double opacity=1,const char *text="") {
    gchar *b64=g_base64_encode(bytes.data(),bytes.size());
    std::string value="{\"id\":\"studio-objects\",\"x\":"+std::to_string(x)+",\"y\":0,\"z\":-1000,\"opacity\":"+std::to_string(opacity)+",\"duration\":0,\"text\":\""+text+"\",\""+field+"\":\""+b64+"\"}";
    g_free(b64);return value;
}
void install(const std::string &value,double now=1,int status=200) {char error[128];g_assert_cmpint(image_overlay_apply(value.c_str(),value.size(),now,error,sizeof error),==,status);}
void reset_counts() {encodes=decodes=fail_encode=0;encode_ms=decode_ms=draw_ms=encode_cpu_ms=decode_cpu_ms=draw_cpu_ms=0;}
[[maybe_unused]] std::vector<unsigned char> normal_display(const std::vector<unsigned char> &raw,const char *caption="") {
    auto image=cv::imdecode(raw,cv::IMREAD_COLOR);
    if(*caption) {cv::putText(image,caption,{24,image.rows-28},cv::FONT_HERSHEY_SIMPLEX,.85,{0,0,0},4,cv::LINE_AA);cv::putText(image,caption,{24,image.rows-28},cv::FONT_HERSHEY_SIMPLEX,.85,{255,255,255},2,cv::LINE_AA);}
    image_overlay_draw(image,g_get_monotonic_time()/1e6);
    std::vector<unsigned char> out;cv::imencode(".jpg",image,out,{cv::IMWRITE_JPEG_QUALITY,85});return out;
}
void native_identity_and_raw_validation() {
    config();clear();const auto raw=jpeg(1),overlay=jpeg(7);install(body(overlay));
    void *renderer=video_renderer_new();video_renderer_caption(renderer,"HIDDEN NATIVE CAPTION");
    unsigned char *out=nullptr;size_t n=0;reset_counts();
    g_assert_cmpint(video_render(renderer,raw.data(),raw.size(),nullptr,0,nullptr,0,&out,&n),==,0);
    g_assert_cmpuint(decodes,==,1);g_assert_cmpuint(encodes,==,0);
    g_assert_cmpmem(out,n,overlay.data(),overlay.size());
    const auto decoded=cv::imdecode(cv::Mat(1,(int)n,CV_8U,out),cv::IMREAD_COLOR);
    const auto expected=cv::imdecode(overlay,cv::IMREAD_COLOR);
    g_assert_cmpint(cv::norm(decoded,expected,cv::NORM_INF),==,0);free(out);
    const unsigned char invalid[]={0xff,0xd8,0xff,0xd9};out=nullptr;n=0;reset_counts();
    g_assert_cmpint(video_render(renderer,invalid,sizeof invalid,nullptr,0,nullptr,0,&out,&n),==,-1);g_assert_null(out);g_assert_cmpuint(n,==,0);
    video_renderer_free(renderer);
}
#if FORWARD_CANDIDATE
void helper_ownership_and_snapshot() {
    clear();const auto overlay=jpeg(2);install(body(overlay));unsigned char *a=nullptr,*b=nullptr;size_t an=0,bn=0;
    g_assert_true(image_overlay_copy_full_jpeg(2,&a,&an));g_assert_true(image_overlay_copy_full_jpeg(2,&b,&bn));g_assert_true(a!=b);
    install("{\"id\":\"studio-objects\",\"remove\":true}");
    g_assert_cmpmem(a,an,overlay.data(),overlay.size());g_assert_cmpmem(b,bn,overlay.data(),overlay.size());free(a);free(b);
    g_assert_false(image_overlay_copy_full_jpeg(3,&a,&an));g_assert_null(a);g_assert_cmpuint(an,==,0);
}
void concurrent_replace_remove_snapshot() {
    clear();const auto a=jpeg(2),b=jpeg(5);const auto abody=body(a),bbody=body(b);install(abody);
    std::thread writer([&](){for(unsigned i=0;i<24;i++){install(i%2?abody:bbody);if(i%3==0)install("{\"id\":\"studio-objects\",\"remove\":true}");}});
    for(unsigned i=0;i<120;i++) {unsigned char *p=nullptr;size_t n=0;if(image_overlay_copy_full_jpeg(2,&p,&n)){const bool same_a=n==a.size() && !std::memcmp(p,a.data(),n);const bool same_b=n==b.size() && !std::memcmp(p,b.data(),n);g_assert_true(same_a || same_b);free(p);}else {g_assert_null(p);g_assert_cmpuint(n,==,0);}}
    writer.join();
}
void geometry_style_scene_and_expiry() {
    const auto overlay=jpeg(3),raw=jpeg(1);std::vector<unsigned char> png;cv::imencode(".png",cv::Mat(1080,1920,CV_8UC3,cv::Scalar(12,60,120)),png);
    std::vector<std::string> invalid={body(overlay,"jpeg",1),body(overlay,"jpeg",0,.5),body(overlay,"jpeg",0,1,"TEXT"),body(jpeg(0,false,960,540)),body(png,"png")};
    for(const auto &value:invalid) {clear();install(value);unsigned char *p=nullptr;size_t n=0;g_assert_false(image_overlay_copy_full_jpeg(2,&p,&n));void *r=video_renderer_new();const auto expected=normal_display(raw);reset_counts();g_assert_cmpint(video_render(r,raw.data(),raw.size(),nullptr,0,nullptr,0,&p,&n),==,0);g_assert_cmpuint(encodes,==,1);g_assert_cmpmem(p,n,expected.data(),expected.size());free(p);video_renderer_free(r);}
    clear();install(body(overlay));install("{\"id\":\"extra\",\"x\":10,\"y\":10,\"text\":\"HIGHER\",\"z\":50,\"duration\":0}");unsigned char *p=nullptr;size_t n=0;
    g_assert_false(image_overlay_copy_full_jpeg(2,&p,&n));install("{\"scene\":{\"mode\":\"mosaic\",\"only\":[\"studio-objects\"]}}");g_assert_true(image_overlay_copy_full_jpeg(2,&p,&n));free(p);
    install("{\"scene\":{\"mode\":\"ha-focus\",\"only\":[\"studio-objects\"]}}");g_assert_false(image_overlay_copy_full_jpeg(2,&p,&n));
    clear();install(body(overlay));install("{\"style\":{\"id\":\"studio-objects\",\"z\":0,\"opacity\":0.2}}");g_assert_false(image_overlay_copy_full_jpeg(2,&p,&n));install("{\"style\":{\"id\":\"studio-objects\",\"reset\":true}}");g_assert_true(image_overlay_copy_full_jpeg(2,&p,&n));free(p);
    auto expires=body(overlay);const auto at=expires.find("\"duration\":0");expires.replace(at,std::strlen("\"duration\":0"),"\"duration\":1");clear();install(expires,10);g_assert_false(image_overlay_copy_full_jpeg(11,&p,&n));
}
void metadata_and_progressive_fallback() {
    config();const auto raw=jpeg(1),base=jpeg(4);
    for(int variant=0;variant<4;variant++) {
        auto overlay=base;
        if(variant==0) {const unsigned char exif[]={0xff,0xe1,0,34,'E','x','i','f',0,0,'I','I',42,0,8,0,0,0,1,0,0x12,1,3,0,1,0,0,0,3,0,0,0,0,0,0,0};overlay.insert(overlay.begin()+2,std::begin(exif),std::end(exif));}
        else {const unsigned char marker=variant==1?0xfe:variant==2?0xe2:0xee;const std::string text="PRIVATE-METADATA-NOT-FOR-FORWARDING";std::vector<unsigned char> segment{0xff,marker,0,(unsigned char)(text.size()+2)};segment.insert(segment.end(),text.begin(),text.end());overlay.insert(overlay.begin()+2,segment.begin(),segment.end());}
        clear();install(body(overlay));const auto expected=normal_display(raw);void *r=video_renderer_new();unsigned char *out=nullptr;size_t n=0;reset_counts();g_assert_cmpint(video_render(r,raw.data(),raw.size(),nullptr,0,nullptr,0,&out,&n),==,0);g_assert_cmpuint(encodes,==,1);g_assert_cmpmem(out,n,expected.data(),expected.size());free(out);video_renderer_free(r);
    }
    clear();install(body(jpeg(0,true)),1,400);
}
void clean_profiles_and_failure_independence() {
    config();clear();const auto raw=jpeg(1),overlay=jpeg(6);install(body(overlay));void *r=video_renderer_new();
    unsigned char *out=nullptr,*clean=nullptr,*profiles[8]={};size_t n=0,cn=0,sizes[8]={};const double box[]={.1,.1,.3,.5,.99};reset_counts();
    g_assert_cmpint(video_render_profiles(r,raw.data(),raw.size(),nullptr,0,box,1,&out,&n,&clean,&cn,17,profiles,sizes),==,0);
    g_assert_cmpmem(out,n,overlay.data(),overlay.size());g_assert_nonnull(clean);g_assert_nonnull(profiles[0]);g_assert_nonnull(profiles[4]);g_assert_cmpmem(profiles[0],sizes[0],raw.data(),raw.size());
    g_assert_true(cn!=overlay.size() || std::memcmp(clean,overlay.data(),cn)!=0);free(out);free(clean);for(auto p:profiles)free(p);
    reset_counts();fail_encode=1;out=clean=nullptr;n=cn=0;g_assert_cmpint(video_render_pair(r,raw.data(),raw.size(),nullptr,0,box,1,&out,&n,&clean,&cn),==,0);g_assert_nonnull(out);g_assert_null(clean);g_assert_cmpuint(cn,==,0);g_assert_cmpmem(out,n,overlay.data(),overlay.size());free(out);video_renderer_free(r);fail_encode=0;
}
#endif
int benchmark() {
    config();clear();std::vector<std::vector<unsigned char>> raw,overlay;
    for(int i=0;i<8;i++){raw.push_back(jpeg(i));overlay.push_back(jpeg(20+i));}
    void *r=video_renderer_new();double total=0,cpu_total=0,decode_total=0,encode_total=0,draw_total=0,decode_cpu=0,encode_cpu=0,draw_cpu=0;unsigned calls=0;
    for(int i=0;i<64;i++) {install(body(overlay[(size_t)i%8]));unsigned char *out=nullptr,*clean=nullptr;size_t n=0,cn=0;reset_counts();const auto start=Clock::now();const auto cpu=thread_cpu_ms();g_assert_cmpint(video_render_pair(r,raw[(size_t)i%8].data(),raw[(size_t)i%8].size(),nullptr,0,nullptr,0,&out,&n,&clean,&cn),==,0);total+=elapsed(start);cpu_total+=thread_cpu_ms()-cpu;decode_total+=decode_ms;encode_total+=encode_ms;draw_total+=draw_ms;decode_cpu+=decode_cpu_ms;encode_cpu+=encode_cpu_ms;draw_cpu+=draw_cpu_ms;calls+=encodes;free(out);free(clean);}
    video_renderer_free(r);std::printf("{\"frames\":64,\"full_opaque_jpeg\":true,\"analytics_requested\":true,\"mean_render_ms\":%.6f,\"mean_decode_ms\":%.6f,\"mean_encode_ms\":%.6f,\"mean_draw_ms\":%.6f,\"mean_thread_cpu_ms\":%.6f,\"mean_decode_cpu_ms\":%.6f,\"mean_encode_cpu_ms\":%.6f,\"mean_draw_cpu_ms\":%.6f,\"encode_calls\":%u}\n",total/64,decode_total/64,encode_total/64,draw_total/64,cpu_total/64,decode_cpu/64,encode_cpu/64,draw_cpu/64,calls);return 0;
}
}
int main(int argc,char **argv) {
    const bool bench=argc==2 && std::string(argv[1])=="--benchmark-json";
    if(!bench)g_test_init(&argc,&argv,nullptr);
    char *temp=g_dir_make_tmp("forward-jpeg-XXXXXX",nullptr);g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    int result=0;
    if(bench)result=benchmark();else {
        g_test_add_func("/forward/full-jpeg-no-final-encode",native_identity_and_raw_validation);
#if FORWARD_CANDIDATE
        g_test_add_func("/forward/owned-snapshot",helper_ownership_and_snapshot);
        g_test_add_func("/forward/concurrent-replace-remove-snapshot",concurrent_replace_remove_snapshot);
        g_test_add_func("/forward/geometry-style-scene-expiry",geometry_style_scene_and_expiry);
        g_test_add_func("/forward/metadata-progressive-fallback",metadata_and_progressive_fallback);
        g_test_add_func("/forward/clean-profile-failure-independence",clean_profiles_and_failure_independence);
#endif
        result=g_test_run();
    }
    std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
