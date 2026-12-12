/* Synthetic profiles regression: actual renderer and codecs, no services/devices. */
#include "sources/video_input.h"
#include "rendering/image_overlay.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#ifndef HAVE_PROFILE_API
#define HAVE_PROFILE_API 1
#endif
static int motion_calls,decode_calls,encode_calls,fail_encode;
extern "C" void video_motion(VideoMotion *state,const uint8_t *,uint8_t *mask,const int[4]) {
    motion_calls++;std::memset(mask,0,320*180);state->initialized=1;
    for(int y=55;y<75;y++)for(int x=55;x<75;x++)mask[y*320+x]=255;
}
extern "C" void video_mask_labels(uint8_t *,int,int,int) {}
namespace cv {
Mat fixture_imdecode(InputArray data,int flags) {decode_calls++;return imdecode(data,flags);}
bool fixture_imencode(const String &extension,InputArray image,std::vector<uchar> &bytes,const std::vector<int> &params) {
    encode_calls++;if(fail_encode && encode_calls==fail_encode)return false;
    return imencode(extension,image,bytes,params);
}
}
#define imdecode fixture_imdecode
#define imencode fixture_imencode
#include "rendering/native_cv.cpp"
#undef imdecode
#undef imencode
namespace {
std::string folder,settings;
const double box[]={.65,.1,.85,.4,.90};
cv::Mat decoded(const unsigned char *bytes,size_t len) {
    g_assert_nonnull(bytes);g_assert_cmpuint(len,>,100);
    return cv::imdecode(cv::Mat(1,(int)len,CV_8U,const_cast<unsigned char*>(bytes)),cv::IMREAD_COLOR);
}
std::vector<unsigned char> raw() {
    std::vector<unsigned char> bytes;cv::Mat image(1080,1920,CV_8UC3,cv::Scalar(32,48,64));
    g_assert_true(cv::imencode(".jpg",image,bytes));return bytes;
}
int colored(const cv::Mat &image,int kind) {
    cv::Mat mask;
    if(kind==1)cv::inRange(image,cv::Scalar(0,0,130),cv::Scalar(120,120,255),mask);
    if(kind==2)cv::inRange(image,cv::Scalar(150,140,0),cv::Scalar(255,255,110),mask);
    if(kind==4)cv::inRange(image,cv::Scalar(0,145,145),cv::Scalar(100,255,255),mask);
    return cv::countNonZero(mask);
}
void config() {
    std::ofstream stream(settings);
    stream<<"enabled=off\nmotion_overlay_enabled=off\nsegmentation_enabled=off\nupdate_rate_hz=10\n";
}
void zero_motion_configuration() {
    {std::ofstream stream(settings);stream<<"sensitivity_q1=0\nsensitivity_q2=5\n";}
    const auto value=read_motion_settings();
    g_assert_cmpint(value.sensitivity[0],==,0);g_assert_cmpint(value.sensitivity[1],==,5);
}
void opaque(bool show) {
    std::string body="{\"id\":\"profile-fixture\",\"remove\":true}";
    if(show) {
        cv::Mat green(1080,1920,CV_8UC4,cv::Scalar(12,170,25,255));std::vector<unsigned char> png;
        cv::imencode(".png",green,png);gchar *encoded=g_base64_encode(png.data(),png.size());
        body="{\"id\":\"profile-fixture\",\"x\":0,\"y\":0,\"duration\":0,\"png\":\""+std::string(encoded)+"\"}";g_free(encoded);
    }
    char error[160];g_assert_cmpint(image_overlay_apply(body.data(),body.size(),0,error,sizeof error),==,200);
}
int render(void *renderer,const std::vector<unsigned char> &jpg,const unsigned char *labels,
           unsigned requested,unsigned char **out,size_t *len,unsigned char **profiles,size_t *sizes) {
#if HAVE_PROFILE_API
    return video_render_profiles(renderer,jpg.data(),jpg.size(),labels,1,box,1,out,len,nullptr,nullptr,requested,profiles,sizes);
#else
    // Before behavior: a single global annotated JPEG is the only clean source,
    // so selecting individual overlays cannot produce distinct profile pixels.
    int result=video_render_pair(renderer,jpg.data(),jpg.size(),labels,1,box,1,out,len,nullptr,nullptr);
    for(unsigned i=0;i<8;i++)if(requested&(1u<<i)) {
        unsigned char *display=nullptr;size_t display_len=0;
        video_render_pair(renderer,jpg.data(),jpg.size(),labels,1,box,1,&display,&display_len,&profiles[i],&sizes[i]);
        free(display);
    }
    return result;
#endif
}
void independent_profiles() {
    config();opaque(true);void *renderer=video_renderer_new();
    video_renderer_caption(renderer,"SYNTHETIC CAPTION STAYS OUT OF PROFILES");
    std::vector<unsigned char> labels(4*960*540,10);
    for(int y=120;y<240;y++)for(int x=120;x<240;x++)labels[y*960+x]=13;
    const auto jpg=raw();unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
    decode_calls=encode_calls=motion_calls=0;
    g_assert_cmpint(render(renderer,jpg,labels.data(),255,&out,&len,profiles,sizes),==,0);
    g_assert_cmpint(decode_calls,==,1);g_assert_cmpint(motion_calls,==,1);g_assert_cmpint(encode_calls,==,8);
    const auto display=decoded(out,len);g_assert_cmpint(colored(display,4),==,0);free(out);
    for(unsigned i=0;i<8;i++) {
        const auto image=decoded(profiles[i],sizes[i]);
        for(int flag:{1,2,4}) {
            const auto pixels=colored(image,flag);
            g_test_message("profile %u flag %d pixels %d",i,flag,pixels);
            if(i&(unsigned)flag)g_assert_cmpint(pixels,>,100);else g_assert_cmpint(pixels,<,100);
        }
        auto sample=image.at<cv::Vec3b>(900,100);
        g_assert_cmpint(sample[0],<,100);g_assert_cmpint(sample[1],<,100);
        free(profiles[i]);
    }
    video_renderer_free(renderer);opaque(false);
}
void only_demanded_outputs() {
    config();opaque(false);void *renderer=video_renderer_new();const auto jpg=raw();
    unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
    decode_calls=encode_calls=motion_calls=0;
    g_assert_cmpint(render(renderer,jpg,nullptr,1,&out,&len,profiles,sizes),==,0);
    g_assert_cmpint(decode_calls,==,1);g_assert_cmpint(encode_calls,==,1);g_assert_cmpint(motion_calls,==,0);
    g_assert_nonnull(profiles[0]);free(profiles[0]);free(out);
    for(unsigned i=1;i<8;i++){g_assert_null(profiles[i]);g_assert_cmpuint(sizes[i],==,0);}
    video_renderer_free(renderer);
}
void profile_requests_preserve_global_display() {
    config();opaque(false);void *renderer=video_renderer_new();const auto jpg=raw();
    unsigned char *baseline=nullptr;size_t baseline_len=0;
    g_assert_cmpint(video_render_pair(renderer,jpg.data(),jpg.size(),nullptr,1,box,1,&baseline,&baseline_len,nullptr,nullptr),==,0);
    unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
    g_assert_cmpint(render(renderer,jpg,nullptr,255,&out,&len,profiles,sizes),==,0);
    g_assert_cmpint(cv::norm(decoded(baseline,baseline_len),decoded(out,len),cv::NORM_INF),==,0);
    free(out);free(baseline);for(auto image:profiles)free(image);video_renderer_free(renderer);
}
void optional_profile_failure_keeps_display() {
    config();opaque(true);void *renderer=video_renderer_new();const auto jpg=raw();
    unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
    encode_calls=0;fail_encode=1;
    g_assert_cmpint(render(renderer,jpg,nullptr,129,&out,&len,profiles,sizes),==,0);
    fail_encode=0;g_assert_nonnull(out);g_assert_null(profiles[7]);g_assert_cmpuint(sizes[7],==,0);
    g_assert_nonnull(profiles[0]);g_assert_cmpmem(profiles[0],sizes[0],jpg.data(),jpg.size());
    free(profiles[0]);free(out);video_renderer_free(renderer);opaque(false);
}
void clean_output_excludes_caption_on_every_platform() {
    config();opaque(false);void *renderer=video_renderer_new();const auto jpg=raw();
    unsigned char *before=nullptr,*clean_before=nullptr,*after=nullptr,*clean_after=nullptr;
    size_t before_len=0,clean_before_len=0,after_len=0,clean_after_len=0;
    g_assert_cmpint(video_render_pair(renderer,jpg.data(),jpg.size(),nullptr,1,box,1,
        &before,&before_len,&clean_before,&clean_before_len),==,0);
    video_renderer_caption(renderer,"PORTABLE CAPTION EXCLUDED FROM CLEAN CAMERA");
    g_assert_cmpint(video_render_pair(renderer,jpg.data(),jpg.size(),nullptr,1,box,1,
        &after,&after_len,&clean_after,&clean_after_len),==,0);
    g_assert_cmpint(cv::norm(decoded(before,before_len),decoded(after,after_len),cv::NORM_INF),>,0);
    g_assert_cmpint(cv::norm(decoded(clean_before,clean_before_len),decoded(clean_after,clean_after_len),cv::NORM_INF),==,0);
    free(before);free(clean_before);free(after);free(clean_after);video_renderer_free(renderer);
}
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,nullptr);char *temp=g_dir_make_tmp("native-profiles-XXXXXX",nullptr);
    g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    g_test_add_func("/profiles/independent-pixels-single-decode",independent_profiles);
    g_test_add_func("/profiles/demand-only-outputs",only_demanded_outputs);
    g_test_add_func("/profiles/optional-encode-failure-keeps-display",optional_profile_failure_keeps_display);
    g_test_add_func("/profiles/preserve-global-display",profile_requests_preserve_global_display);
    g_test_add_func("/profiles/zero-motion-configuration",zero_motion_configuration);
    g_test_add_func("/profiles/clean-caption-contract",clean_output_excludes_caption_on_every_platform);
    int result=g_test_run();std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
