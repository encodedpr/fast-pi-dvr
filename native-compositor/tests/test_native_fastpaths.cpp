/* Synthetic fast-path contracts. No service, device, or saved camera input. */
#include "sources/video_input.h"
#include "rendering/image_overlay.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
static unsigned encode_calls,round_calls;
extern "C" long __real_lround(double);
extern "C" long __wrap_lround(double value) {round_calls++;return __real_lround(value);}
extern "C" void video_motion(VideoMotion *state,const uint8_t *,uint8_t *mask,const int[4]) {
    std::memset(mask,0,320*180);state->initialized=1;
}
extern "C" void video_mask_labels(uint8_t *,int,int,int) {}
namespace cv {
bool fixture_imencode(const String &extension,InputArray image,std::vector<uchar> &bytes,const std::vector<int> &params) {
    encode_calls++;return imencode(extension,image,bytes,params);
}
}
#define imencode fixture_imencode
#include "rendering/native_cv.cpp"
#undef imencode
#include "rendering/image_overlay.cpp"
namespace {
std::string folder,settings;
std::vector<unsigned char> jpeg(bool progressive=false) {
    cv::Mat picture(1080,1920,CV_8UC3);
    for(int y=0;y<picture.rows;y++)for(int x=0;x<picture.cols;x++)
        picture.at<cv::Vec3b>(y,x)=cv::Vec3b(x%256,y%256,(x+y)%256);
    std::vector<unsigned char> bytes;
    cv::imencode(".jpg",picture,bytes,{cv::IMWRITE_JPEG_QUALITY,94,cv::IMWRITE_JPEG_PROGRESSIVE,progressive});return bytes;
}
void clear_scene() {std::lock_guard<std::mutex> lock(guard);items.clear();styles.clear();scene=Scene{};}
void profile_zero_preserves_jpeg() {
    clear_scene();const auto bytes=jpeg();void *renderer=video_renderer_new();
    video_renderer_caption(renderer,"DISPLAY ONLY");
    unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};encode_calls=0;
    g_assert_cmpint(video_render_profiles(renderer,bytes.data(),bytes.size(),nullptr,0,nullptr,0,
        &out,&len,nullptr,nullptr,1,profiles,sizes),==,0);
    g_assert_nonnull(out);g_assert_nonnull(profiles[0]);
    g_assert_true(profiles[0]!=bytes.data());g_assert_true(profiles[0]!=out);
    g_assert_cmpuint(sizes[0],==,bytes.size());g_assert_cmpmem(profiles[0],sizes[0],bytes.data(),bytes.size());
    g_assert_cmpuint(encode_calls,==,1);
    free(out);free(profiles[0]);video_renderer_free(renderer);
}
void profile_zero_bare_baseline_identity() {
    clear_scene();const auto original=jpeg();auto bytes=original;
    g_assert_cmpint(bytes[2],==,0xff);g_assert_cmpint(bytes[3],==,0xe0);
    g_assert_cmpint((bytes[4]<<8)|bytes[5],==,16);
    bytes.erase(bytes.begin()+2,bytes.begin()+20);
    const auto expected=cv::imdecode(original,cv::IMREAD_COLOR);
    const auto bare=cv::imdecode(bytes,cv::IMREAD_COLOR);
    g_assert_cmpint(cv::norm(expected,bare,cv::NORM_INF),==,0);
    void *renderer=video_renderer_new();unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};encode_calls=0;
    g_assert_cmpint(video_render_profiles(renderer,bytes.data(),bytes.size(),nullptr,0,nullptr,0,
        &out,&len,nullptr,nullptr,1,profiles,sizes),==,0);
    g_assert_nonnull(profiles[0]);g_assert_true(profiles[0]!=bytes.data());g_assert_true(profiles[0]!=out);
    g_assert_cmpuint(sizes[0],==,bytes.size());g_assert_cmpmem(profiles[0],sizes[0],bytes.data(),bytes.size());
    g_assert_cmpuint(encode_calls,==,1);
    free(out);free(profiles[0]);video_renderer_free(renderer);
}
void profile_zero_metadata_fallback() {
    clear_scene();const auto base=jpeg();
    for(int variant=0;variant<4;variant++) {
        auto bytes=variant==1?jpeg(true):base;
        if(variant==0) {
            // Valid EXIF orientation 3 (180 degrees) changes decoder semantics.
            const unsigned char exif[]={0xff,0xe1,0,34,'E','x','i','f',0,0,'I','I',42,0,8,0,0,0,
                1,0,0x12,1,3,0,1,0,0,0,3,0,0,0,0,0,0,0};
            bytes.insert(bytes.begin()+2,std::begin(exif),std::end(exif));
        } else if(variant==2) {
            const std::string metadata="PRIVATE-CAMERA-METADATA-DO-NOT-FORWARD";
            std::vector<unsigned char> comment{0xff,0xfe,0,static_cast<unsigned char>(metadata.size()+2)};
            comment.insert(comment.end(),metadata.begin(),metadata.end());
            bytes.insert(bytes.begin()+2,comment.begin(),comment.end());
        } else if(variant==3) {
            bytes[12]=255; // Unsupported future JFIF version keeps metadata-stripping fallback.
        }
        void *renderer=video_renderer_new();unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};encode_calls=0;
        g_assert_cmpint(video_render_profiles(renderer,bytes.data(),bytes.size(),nullptr,0,nullptr,0,
            &out,&len,nullptr,nullptr,1,profiles,sizes),==,0);
        g_assert_nonnull(profiles[0]);g_assert_cmpuint(encode_calls,==,2);
        const auto source=cv::imdecode(bytes,cv::IMREAD_COLOR);
        const auto result=cv::imdecode(cv::Mat(1,(int)sizes[0],CV_8U,profiles[0]),cv::IMREAD_COLOR);
        std::vector<unsigned char> expected;cv::imencode(".jpg",source,expected,{cv::IMWRITE_JPEG_QUALITY,85});
        g_assert_cmpmem(profiles[0],sizes[0],expected.data(),expected.size());
        g_assert_cmpint(result.cols,==,1920);g_assert_cmpint(result.rows,==,1080);
        free(out);free(profiles[0]);video_renderer_free(renderer);
    }
}
void profile_zero_requires_complete_canonical_stream() {
    const auto base=jpeg();g_assert_true(reusable_profile_jpeg(base.data(),base.size()));
    auto incomplete=base;incomplete.resize(incomplete.size()-2);
    g_assert_false(reusable_profile_jpeg(incomplete.data(),incomplete.size()));
    auto trailing=base;trailing.push_back(0);
    g_assert_false(reusable_profile_jpeg(trailing.data(),trailing.size()));
    auto aspect=base;g_assert_cmpint(aspect[3],==,0xe0);aspect[15]=2;
    g_assert_false(reusable_profile_jpeg(aspect.data(),aspect.size()));
    auto app=base;app[3]=0xe1;
    g_assert_false(reusable_profile_jpeg(app.data(),app.size()));
    // Repeat a valid quantization table, keeping every marker eligible. This
    // isolates the transport cap from the metadata-fallback guards above.
    const unsigned char marker[]={0xff,0xdb};
    const auto table_start=std::search(base.begin(),base.end(),std::begin(marker),std::end(marker));
    g_assert_true(table_start!=base.end());
    const size_t table_length=2+(static_cast<unsigned>(table_start[2])<<8)+table_start[3];
    const std::vector<unsigned char> table(table_start,table_start+table_length);
    const size_t header=4+(static_cast<unsigned>(base[4])<<8)+base[5];
    std::vector<unsigned char> oversized;oversized.reserve(4u*1024*1024+base.size());
    oversized.insert(oversized.end(),base.begin(),base.begin()+header);
    while(oversized.size()+base.size()-header<=4u*1024*1024)
        oversized.insert(oversized.end(),table.begin(),table.end());
    oversized.insert(oversized.end(),base.begin()+header,base.end());
    auto within_limit=oversized;within_limit.erase(within_limit.begin()+header,within_limit.begin()+header+table.size());
    g_assert_cmpuint(within_limit.size(),<=,4u*1024*1024);
    g_assert_true(reusable_profile_jpeg(within_limit.data(),within_limit.size()));
    g_assert_cmpuint(oversized.size(),>,4u*1024*1024);
    g_assert_true(composite_jpeg(oversized.data(),oversized.size()));
    g_assert_false(reusable_profile_jpeg(oversized.data(),oversized.size()));
    void *renderer=video_renderer_new();unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};encode_calls=0;
    g_assert_cmpint(video_render_profiles(renderer,oversized.data(),oversized.size(),nullptr,0,nullptr,0,
        &out,&len,nullptr,nullptr,1,profiles,sizes),==,0);
    g_assert_cmpuint(encode_calls,==,2);g_assert_nonnull(profiles[0]);
    g_assert_cmpuint(sizes[0],<=,4u*1024*1024);
    free(out);free(profiles[0]);video_renderer_free(renderer);
}
void put_bitmap(const std::string &id,const cv::Mat &picture,int x,int y,int z,double opacity=1) {
    std::vector<unsigned char> encoded;cv::imencode(".png",picture,encoded);
    gchar *base64=g_base64_encode(encoded.data(),encoded.size());
    const std::string body="{\"id\":\""+id+"\",\"png\":\""+base64+"\",\"x\":"+std::to_string(x)+
        ",\"y\":"+std::to_string(y)+",\"z\":"+std::to_string(z)+",\"opacity\":"+std::to_string(opacity)+",\"duration\":0}";
    g_free(base64);char error[100];g_assert_cmpint(image_overlay_apply(body.data(),body.size(),0,error,sizeof error),==,200);
}
cv::Mat reference(const cv::Mat &background) {
    auto result=background.clone();auto layers=items;
    std::stable_sort(layers.begin(),layers.end(),[](const Item&a,const Item&b){return a->z<b->z;});
    for(const auto &item:layers) {
        const auto rect=cv::Rect(item->x,item->y,item->bitmap.cols,item->bitmap.rows)&cv::Rect(0,0,result.cols,result.rows);
        for(int y=0;y<rect.height;y++)for(int x=0;x<rect.width;x++) {
            const auto src=item->bitmap.at<cv::Vec4b>(rect.y+y-item->y,rect.x+x-item->x);
            auto &dst=result.at<cv::Vec3b>(rect.y+y,rect.x+x);
            const unsigned alpha=static_cast<unsigned>(std::lround(src[3]*item->opacity));
            for(int c=0;c<3;c++)dst[c]=static_cast<unsigned char>((src[c]*alpha+dst[c]*(255-alpha)+127)/255);
        }
    }
    return result;
}
void opaque_draw_avoids_pixel_alpha_math() {
    clear_scene();cv::Mat bitmap(32,48,CV_8UC4,cv::Scalar(17,93,211,255));
    put_bitmap("opaque",bitmap,3,4,0);cv::Mat output(48,64,CV_8UC3,cv::Scalar(32,48,64));
    const auto expected=reference(output);round_calls=0;image_overlay_draw(output,0);
    g_assert_cmpint(cv::norm(output,expected,cv::NORM_INF),==,0);
    g_assert_cmpuint(round_calls,==,0);
}
void opaque_partial_alpha_occlusion_and_reuse() {
    for(int mode=0;mode<7;mode++) {
        clear_scene();cv::Mat lower(30,45,CV_8UC4,cv::Scalar(17,93,211,255));
        put_bitmap("lower",lower,mode==0?50:2,mode==0?36:3,0);
        cv::Mat upper(mode==5?40:20,mode==5?60:25,CV_8UC4,cv::Scalar(220,120,40,255));
        if(mode==2)for(int y=0;y<upper.rows;y++)for(int x=0;x<upper.cols;x++)upper.at<cv::Vec4b>(y,x)[3]=(x*19+y*13)%256;
        put_bitmap("upper",upper,mode==5?0:14,mode==5?0:12,1,mode==3?.37:mode==6?0:1);
        if(mode==4)put_bitmap("lower",lower,2,3,0,.6); // identical asset reused under changed opacity.
        cv::Mat output(48,64,CV_8UC3,cv::Scalar(32,48,64));const auto expected=reference(output);
        image_overlay_draw(output,0);g_assert_cmpint(cv::norm(output,expected,cv::NORM_INF),==,0);
    }
}
void benchmark_informational() {
    clear_scene();const auto bytes=jpeg();void *renderer=video_renderer_new();
    constexpr unsigned iterations=8;encode_calls=0;const auto started=g_get_monotonic_time();
    for(unsigned n=0;n<iterations;n++) {
        unsigned char *out=nullptr,*profiles[8]={};size_t len=0,sizes[8]={};
        g_assert_cmpint(video_render_profiles(renderer,bytes.data(),bytes.size(),nullptr,0,nullptr,0,
            &out,&len,nullptr,nullptr,1,profiles,sizes),==,0);
        free(out);free(profiles[0]);
    }
    g_test_message("synthetic profile0+display mean_ms=%.3f encodes=%u",(g_get_monotonic_time()-started)/1000.0/iterations,encode_calls);
    video_renderer_free(renderer);
    cv::Mat bitmap(1080,1920,CV_8UC4,cv::Scalar(17,93,211,255));put_bitmap("opaque",bitmap,0,0,0);
    cv::Mat output(1080,1920,CV_8UC3,cv::Scalar(32,48,64));round_calls=0;const auto draw_started=g_get_monotonic_time();
    for(unsigned n=0;n<iterations;n++)image_overlay_draw(output,0);
    g_test_message("synthetic opaque1080p mean_ms=%.3f alpha_rounds=%u",(g_get_monotonic_time()-draw_started)/1000.0/iterations,round_calls);
    clear_scene();
}
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,nullptr);char *temp=g_dir_make_tmp("native-fastpaths-XXXXXX",nullptr);
    g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";
    {std::ofstream stream(settings);stream<<"enabled=off\nmotion_overlay_enabled=off\nsegmentation_enabled=off\n";}
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    g_test_add_func("/fastpaths/profile-zero-byte-identity",profile_zero_preserves_jpeg);
    g_test_add_func("/fastpaths/profile-zero-bare-baseline-identity",profile_zero_bare_baseline_identity);
    g_test_add_func("/fastpaths/profile-zero-metadata-fallback",profile_zero_metadata_fallback);
    g_test_add_func("/fastpaths/profile-zero-complete-canonical-stream",profile_zero_requires_complete_canonical_stream);
    g_test_add_func("/fastpaths/opaque-no-pixel-alpha",opaque_draw_avoids_pixel_alpha_math);
    g_test_add_func("/fastpaths/occlusion-alpha-reuse",opaque_partial_alpha_occlusion_and_reuse);
    g_test_add_func("/fastpaths/benchmark-informational",benchmark_informational);
    const int status=g_test_run();std::remove(settings.c_str());g_rmdir(folder.c_str());return status;
}
