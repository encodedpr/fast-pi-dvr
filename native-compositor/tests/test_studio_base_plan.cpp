#include "rendering/studio_base.h"
#include "rendering/image_overlay.h"
#include <glib.h>
#include <opencv2/imgcodecs.hpp>
#include <json-c/json.h>
#include <cstring>
#include <string>
#include <stdexcept>

namespace {
bool admitted=true, fail_canvas=false;
bool reject_canvas=false;
unsigned retired=0, canvases=0;
unsigned used_slots=0;
std::vector<unsigned char> canvas_bytes;
const char *instance="0123456789abcdef0123456789abcdef";
const char *owner="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
std::string encode(const cv::Mat &pixels,const char *format) {
    std::vector<uchar> bytes;
    cv::imencode(format,pixels,bytes,{cv::IMWRITE_JPEG_QUALITY,90});
    gchar *base64=g_base64_encode(bytes.data(),bytes.size());
    std::string result(base64);g_free(base64);return result;
}
std::string apply(unsigned gen=1,unsigned revision=0,unsigned profile=0,
                  const std::string &plates="[]") {
    return std::string("{\"api\":\"studio-base-v1\",\"op\":\"apply\",\"instance\":\"")+instance+
      "\",\"owner\":\""+owner+"\",\"generation\":\""+std::to_string(gen)+
      "\",\"expected_revision\":\""+std::to_string(revision)+
      "\",\"capture_epoch\":\"7\",\"profile\":"+std::to_string(profile)+
      ",\"lease_ms\":500,\"plates\":"+plates+"}";
}
StudioBaseRequest *prepare(const std::string &body,bool valid=true) {
    StudioBaseRequest *request=nullptr;char error[256]{};
    const int result=studio_base_prepare(body.data(),body.size(),&request,error,sizeof error);
    if(valid) {g_assert_cmpint(result,==,200);g_assert_nonnull(request);}
    else {g_assert_cmpint(result,>=,400);g_assert_null(request);}
    return request;
}
int commit(StudioBaseRequest *request,double now=10,uint64_t epoch=7,bool available=true) {
    char error[256]{};return studio_base_commit(request,now,epoch,available,error,sizeof error);
}
std::string exit_request(unsigned gen,unsigned revision,const std::string &fallback="") {
    return std::string("{\"api\":\"studio-base-v1\",\"op\":\"exit\",\"instance\":\"")+instance+
      "\",\"owner\":\""+owner+"\",\"generation\":\""+std::to_string(gen)+
      "\",\"expected_revision\":\""+std::to_string(revision)+"\""+
      (fallback.empty()?"":",\"fallback\":{\"jpeg\":\""+fallback+"\",\"ttl_ms\":500}")+"}";
}
std::string plate(const cv::Mat &pixels,int x=0,int y=0,unsigned id=0) {
    char suffix[21];g_snprintf(suffix,sizeof suffix,"%020x",id);
    return std::string("{\"id\":\"studio-nb-")+suffix+"\",\"x\":"+std::to_string(x)+
      ",\"y\":"+std::to_string(y)+",\"width\":"+std::to_string(pixels.cols)+
      ",\"height\":"+std::to_string(pixels.rows)+",\"png\":\""+encode(pixels,".png")+"\"}";
}
void reset() {admitted=true;fail_canvas=reject_canvas=false;retired=canvases=used_slots=0;canvas_bytes.clear();studio_base_initialize(instance);}
void lease_replay() {
    reset();auto *r=prepare(apply());g_assert_cmpint(commit(r),==,200);
    g_assert_cmpuint(studio_base_revision(),==,1);g_assert_cmpuint(studio_base_demand(10.4),==,1);
    g_assert_cmpint(commit(r,10.4),==,409);g_assert_cmpuint(studio_base_demand(10.6),==,0);
    studio_base_expire(10.6);g_assert_cmpuint(studio_base_revision(),==,2);
    g_assert_cmpint(commit(r,10.7),==,409);studio_base_request_free(r);
}
void cas_epoch_admission() {
    reset();auto *r=prepare(apply());g_assert_cmpint(commit(r,10,8),==,409);
    g_assert_cmpint(commit(r,10,7,false),==,503);admitted=false;g_assert_cmpint(commit(r),==,409);
    admitted=true;g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    r=prepare(apply(2,0));g_assert_cmpint(commit(r),==,409);studio_base_request_free(r);
    r=prepare(apply(2,1));g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    auto other=apply(3,2);other.replace(other.find(owner),32,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    r=prepare(other);g_assert_cmpint(commit(r),==,409);studio_base_request_free(r);
}
void strict_bounds() {
    reset();prepare(apply(1,0,8),false);
    auto body=apply();body.replace(body.find("\"7\""),3,"\"07\"");prepare(body,false);
    body=apply();body.insert(1,"\"op\":\"apply\",");prepare(body,false);
    body=apply();body.insert(1,"\"unknown\":0,");prepare(body,false);
    const cv::Mat rgb(2,2,CV_8UC3,cv::Scalar(2,3,4));
    prepare(apply(1,0,0,"[{\"id\":\"studio-nb-0123456789abcdef0123\",\"x\":0,\"y\":0,\"width\":2,\"height\":2,\"png\":\""+encode(rgb,".png")+"\"}]"),false);
    prepare(std::string(STUDIO_BASE_MAX_BODY+1,' '),false);
}
void profiles_snapshots_pixels() {
    reset();cv::Mat rgba(1,2,CV_8UC4);rgba.at<cv::Vec4b>(0,0)={5,80,200,128};rgba.at<cv::Vec4b>(0,1)={10,20,30,255};
    const auto plates="[{\"id\":\"studio-nb-0123456789abcdef0123\",\"x\":-1,\"y\":0,\"width\":2,\"height\":1,\"png\":\""+encode(rgba,".png")+"\"}]";
    for(unsigned profile=0;profile<8;profile++) {
        auto *r=prepare(apply(profile+1,profile,profile,plates));g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
        auto *snapshot=studio_base_acquire(10,7);g_assert_nonnull(snapshot);
        g_assert_cmpuint(studio_base_demand(10),==,1u<<profile);
        g_assert_cmpuint(studio_base_snapshot_profile(snapshot),==,profile);
        cv::Mat image(1080,1920,CV_8UC3,cv::Scalar(1,2,3));studio_base_draw(image,snapshot);
        g_assert_cmpuint(image.at<cv::Vec3b>(0,0)[0],==,10);
        g_assert_true(studio_base_snapshot_current(snapshot,10,7));
        g_assert_false(studio_base_snapshot_current(snapshot,10,8));studio_base_release(snapshot);
    }
    auto *snapshot=studio_base_acquire(10,7);studio_base_invalidate("test");
    g_assert_false(studio_base_snapshot_current(snapshot,10,7));studio_base_release(snapshot);
    g_assert_cmpuint(studio_base_revision(),==,9);
}
void exit_fallback_atomicity() {
    reset();auto *r=prepare(apply());g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    const auto jpeg=encode(cv::Mat(1080,1920,CV_8UC3,cv::Scalar(15,70,130)),".jpg");
    r=prepare(exit_request(2,1,jpeg));
    auto *snapshot=studio_base_acquire(10,7);fail_canvas=true;
    g_assert_cmpint(commit(r),==,413);g_assert_cmpuint(studio_base_revision(),==,1);
    g_assert_true(studio_base_snapshot_current(snapshot,10,7));g_assert_cmpuint(canvases,==,0);
    fail_canvas=false;reject_canvas=true;g_assert_cmpint(commit(r),==,409);
    g_assert_cmpuint(studio_base_revision(),==,1);g_assert_true(studio_base_snapshot_current(snapshot,10,7));
    reject_canvas=false;g_assert_cmpint(commit(r,10,99,false),==,200);
    g_assert_cmpuint(canvases,==,1);g_assert_false(canvas_bytes.empty());
    g_assert_cmpuint(studio_base_revision(),==,2);g_assert_cmpuint(studio_base_demand(10),==,0);
    g_assert_false(studio_base_snapshot_current(snapshot,10,7));studio_base_release(snapshot);
    g_assert_cmpint(commit(r),==,409);studio_base_request_free(r);
    char *state=studio_base_state(10);json_object *object=json_tokener_parse(state);g_free(state);
    json_object *value=nullptr;g_assert_true(json_object_object_get_ex(object,"owner",&value));
    g_assert_cmpstr(json_object_get_string(value),==,owner);
    g_assert_true(json_object_object_get_ex(object,"generation",&value));g_assert_cmpstr(json_object_get_string(value),==,"2");
    json_object_put(object);
    r=prepare(apply(2,2));g_assert_cmpint(commit(r),==,409);studio_base_request_free(r);
    r=prepare(apply(3,2));g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    r=prepare(exit_request(4,3));g_assert_cmpint(commit(r,10,99,false),==,200);studio_base_request_free(r);
    g_assert_cmpuint(canvases,==,1);
}
void aba_and_lru() {
    reset();auto *r=prepare(apply());g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    r=prepare(exit_request(2,1));g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    auto body=apply(1,2);body.replace(body.find(owner),32,"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    r=prepare(body);g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
    studio_base_expire(11);g_assert_cmpuint(studio_base_revision(),==,4);
    r=prepare(apply(3,0));g_assert_cmpint(commit(r,11),==,409);studio_base_request_free(r);
    r=prepare(apply(2,4));g_assert_cmpint(commit(r,11),==,409);studio_base_request_free(r);
    for(unsigned i=0;i<40;i++) {
        body=apply(1,4+i);char unique[33];g_snprintf(unique,sizeof unique,"%032x",i+1);
        body.replace(body.find(owner),32,unique);r=prepare(body);
        g_assert_cmpint(commit(r,12+i),==,200);studio_base_request_free(r);
    }
    r=prepare(apply(1,0));g_assert_cmpint(commit(r,60),==,409);studio_base_request_free(r);
}
void rgba_order_clipping() {
    reset();cv::Mat a(2,3,CV_8UC4,cv::Scalar(5,80,200,128));
    cv::Mat b(1,2,CV_8UC4,cv::Scalar(200,20,10,77));
    auto *r=prepare(apply(1,0,0,"["+plate(a,-1,1079)+","+plate(b,0,1079,1)+"]"));
    g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);auto *snapshot=studio_base_acquire(10,7);
    cv::Mat image(1080,1920,CV_8UC3,cv::Scalar(11,22,33));studio_base_draw(image,snapshot);
    for(int c=0;c<3;c++) {
        const unsigned first=(a.at<cv::Vec4b>(0,1)[c]*128u+image.at<cv::Vec3b>(1078,0)[c]*127u+127u)/255u;
        const unsigned expected=(b.at<cv::Vec4b>(0,0)[c]*77u+first*178u+127u)/255u;
        g_assert_cmpuint(image.at<cv::Vec3b>(1079,0)[c],==,expected);
    }
    g_assert_cmpuint(image.at<cv::Vec3b>(1079,2)[0],==,11);studio_base_release(snapshot);
}
void malformed_plates_and_budget() {
    reset();cv::Mat p(1,1,CV_8UC4,cv::Scalar(1,2,3,4));const auto valid=plate(p);
    auto body=apply(1,0,0,"["+valid+","+valid+"]");prepare(body,false);
    body=apply(1,0,0,"["+valid+"]");auto at=body.find("\"width\":1");body.replace(at,9,"\"width\":2");prepare(body,false);
    body=apply(1,0,0,"["+valid+"]");at=body.find("\"png\":\"")+7;body[at+20]=body[at+20]=='A'?'B':'A';prepare(body,false);
    std::string many="[";for(unsigned i=0;i<9;i++){if(i)many+=",";many+=plate(p,0,0,i);}many+="]";
    prepare(apply(1,0,0,many),false);
    cv::Mat large(1080,1920,CV_8UC4,cv::Scalar(1,2,3,4));
    prepare(apply(1,0,0,"["+plate(large)+","+plate(p,0,0,1)+"]"),false);
    used_slots=8;auto *r=prepare(apply(1,0,0,"["+valid+"]"));g_assert_cmpint(commit(r),==,409);
    g_assert_cmpuint(retired,==,0);studio_base_request_free(r);
    used_slots=7;r=prepare(apply(1,0,0,"["+valid+"]"));g_assert_cmpint(commit(r),==,200);studio_base_request_free(r);
}
void fallback_quality_and_metadata() {
    reset();cv::Mat rgb(1080,1920,CV_8UC3,cv::Scalar(10,80,90));std::vector<uchar> bytes;
    for(int quality:{85,89,91,95}) {
        cv::imencode(".jpg",rgb,bytes,{cv::IMWRITE_JPEG_QUALITY,quality});
        gchar *base64=g_base64_encode(bytes.data(),bytes.size());prepare(exit_request(1,0,base64),false);g_free(base64);
    }
    cv::imencode(".jpg",rgb,bytes,{cv::IMWRITE_JPEG_QUALITY,90});
    bytes.insert(bytes.begin()+2,{255,225,0,8,'E','x','i','f',0,0});
    gchar *base64=g_base64_encode(bytes.data(),bytes.size());prepare(exit_request(1,0,base64),false);g_free(base64);
    prepare(exit_request(1,0,encode(cv::Mat(10,10,CV_8UC3),".jpg")),false);
}
void status_capabilities_and_inactive_barrier() {
    reset();studio_base_invalidate("legacy canvas updated");g_assert_cmpuint(studio_base_revision(),==,1);
    char *text=studio_base_state(10);json_object *state=json_tokener_parse(text);g_free(text);
    json_object *error=nullptr,*caps=nullptr,*admission=nullptr,*value=nullptr;
    g_assert_true(json_object_object_get_ex(state,"error",&error));g_assert_null(error);
    g_assert_true(json_object_object_get_ex(state,"capabilities",&caps));
    for(const auto &field:std::initializer_list<std::pair<const char*,int>>{
        {"width",1920},{"height",1080},{"quality",90},{"subsampling",2},{"max_output_bytes",524288},
        {"max_plates",8},{"max_body_bytes",786432},{"max_plate_png_bytes",131072},
        {"max_total_plate_pixels",2073600},{"lease_min_ms",500},{"lease_max_ms",3000}}) {
        g_assert_true(json_object_object_get_ex(caps,field.first,&value));g_assert_cmpint(json_object_get_int(value),==,field.second);
    }
    g_assert_true(json_object_object_get_ex(state,"admission",&admission));
    g_assert_true(json_object_object_get_ex(admission,"max_slots",&value));g_assert_cmpint(json_object_get_int(value),==,8);
    g_assert_true(json_object_object_get_ex(admission,"available",&value));g_assert_true(json_object_get_boolean(value));
    json_object_put(state);
    auto *r=prepare(apply(1,0));g_assert_cmpint(commit(r),==,409);studio_base_request_free(r);
}
void uncertain_first_apply_exit_fence() {
    reset();
    /* An apply can finish preparing after its caller has abandoned it. Publish
     * the higher-generation exit while still inactive to fence that old work. */
    auto *old_apply=prepare(apply(1,0));
    const auto jpeg=encode(cv::Mat(1080,1920,CV_8UC3,cv::Scalar(8,66,140)),".jpg");
    auto *fence=prepare(exit_request(2,0,jpeg));
    g_assert_cmpint(commit(fence,10,99,false),==,200);
    studio_base_request_free(fence);
    g_assert_cmpuint(studio_base_revision(),==,1);
    g_assert_cmpuint(studio_base_demand(10),==,0);
    g_assert_null(studio_base_acquire(10,7));
    g_assert_cmpuint(canvases,==,1);g_assert_cmpuint(retired,==,0);
    const auto fallback=canvas_bytes;
    char *text=studio_base_state(10);json_object *state=json_tokener_parse(text);g_free(text);
    json_object *value=nullptr;
    g_assert_true(json_object_object_get_ex(state,"active",&value));g_assert_false(json_object_get_boolean(value));
    g_assert_true(json_object_object_get_ex(state,"owner",&value));g_assert_cmpstr(json_object_get_string(value),==,owner);
    g_assert_true(json_object_object_get_ex(state,"generation",&value));g_assert_cmpstr(json_object_get_string(value),==,"2");
    json_object_put(state);
    g_assert_cmpint(commit(old_apply),==,409);
    g_assert_cmpuint(studio_base_revision(),==,1);g_assert_null(studio_base_acquire(10,7));
    g_assert_true(canvas_bytes==fallback);g_assert_cmpuint(canvases,==,1);g_assert_cmpuint(retired,==,0);
    /* Even if a delayed client refreshes only its revision, generation one
     * cannot cross the accepted exit watermark. */
    auto *old_generation=prepare(apply(1,1));g_assert_cmpint(commit(old_generation),==,409);
    studio_base_request_free(old_generation);
    studio_base_initialize("fedcba9876543210fedcba9876543210");
    g_assert_cmpint(commit(old_apply),==,409);g_assert_null(studio_base_acquire(10,7));
    g_assert_true(canvas_bytes==fallback);g_assert_cmpuint(canvases,==,1);
    studio_base_request_free(old_apply);
}
}
ImageOverlayBaseAdmission image_overlay_base_admission(unsigned,double) {
    /* Readback here proves the module does not hold its private mutex while
     * consulting the independent generic-overlay subsystem. */
    (void)studio_base_revision();return {used_slots,admitted?0u:1u,admitted};
}
void image_overlay_retire_studio_canvas() {retired++;}
void image_overlay_commit_studio_canvas(const cv::Mat &,const unsigned char *bytes,size_t length,double,double) {
    if(fail_canvas)throw std::bad_alloc();
    if(reject_canvas)throw std::runtime_error("mock full map");
    (void)studio_base_revision();canvas_bytes.assign(bytes,bytes+length);
    canvases++;
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,nullptr);
    g_test_add_func("/studio-base/lease-replay",lease_replay);
    g_test_add_func("/studio-base/cas-epoch-admission",cas_epoch_admission);
    g_test_add_func("/studio-base/strict-bounds",strict_bounds);
    g_test_add_func("/studio-base/profiles-snapshots-pixels",profiles_snapshots_pixels);
    g_test_add_func("/studio-base/exit-fallback-atomicity",exit_fallback_atomicity);
    g_test_add_func("/studio-base/aba-lru",aba_and_lru);
    g_test_add_func("/studio-base/rgba-order-clipping",rgba_order_clipping);
    g_test_add_func("/studio-base/malformed-plates-budget",malformed_plates_and_budget);
    g_test_add_func("/studio-base/fallback-quality-metadata",fallback_quality_and_metadata);
    g_test_add_func("/studio-base/status-capabilities-inactive-barrier",status_capabilities_and_inactive_barrier);
    g_test_add_func("/studio-base/uncertain-first-apply-exit-fence",uncertain_first_apply_exit_fence);
    return g_test_run();
}
