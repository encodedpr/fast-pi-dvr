// OpenCV's supported codec, resize, typeface and contour interfaces use C++.
// The coordinator and pixel-level motion processing call this adapter through C.
#include "sources/video_input.h"
#include "sources/jpeg_size.h"
#include "image_overlay.h"
#include "studio_base.h"
#include <glib.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#if CV_VERSION_MAJOR >= 5
#include <opencv2/geometry.hpp>
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <fstream>
#include <string>
#include <stdexcept>
#include <vector>

namespace {
using cv::Mat;
const char *const names[]={
 "bird","ground animal","curb","fence","guard rail","barrier","wall","bike lane",
 "crosswalk","curb cut","sky","pedestrian area","rail track","road","service lane",
 "sidewalk","bridge","building","tunnel","person","bicyclist","motorcyclist",
 "other rider","crosswalk marking","lane marking","mountain","sand","parking",
 "snow","terrain","vegetation","water","banner","bench","bike rack","billboard",
 "catch basin","camera","fire hydrant","junction box","mailbox","manhole",
 "phone booth","pothole","street light","pole","sign frame","utility pole",
 "traffic light","sign back","traffic sign","trash can","bicycle","boat","bus",
 "car","caravan","motorcycle","rail vehicle","other vehicle","trailer","truck",
 "slow vehicle","camera mount","own vehicle"};
constexpr size_t classes=sizeof names/sizeof names[0];
const char *motion_settings_path() {
    const char *path=std::getenv("VIDEO_COMPOSER_SETTINGS");
    return path && *path ? path : "settings.conf";
}
struct MotionSettings {
    bool enabled=true;
    bool motion_overlay_enabled=true;
    bool segmentation_enabled=false;
    std::array<int,4> sensitivity{5,5,5,5};
    int update_rate_hz=10;
};
MotionSettings read_motion_settings() {
    MotionSettings settings;
    int shared_sensitivity=5;
    std::array<bool,4> quadrant_sensitivity{};
    std::ifstream input(motion_settings_path());
    std::string line;
    while(std::getline(input,line)) {
        auto split=line.find('=');
        if(split==std::string::npos) continue;
        const auto key=line.substr(0,split);
        auto value=line.substr(split+1);
        while(!value.empty() && value.back()=='\r') value.pop_back();
        if(key=="enabled") {
            if(value=="on") settings.enabled=true;
            else if(value=="off") settings.enabled=false;
        } else if(key=="motion_overlay_enabled") {
            settings.motion_overlay_enabled=value=="on";
        } else if(key=="segmentation_enabled") {
            settings.segmentation_enabled=value=="on";
        } else if(key=="sensitivity") {
            char *end=nullptr;
            long parsed=std::strtol(value.c_str(),&end,10);
            if(end!=value.c_str() && !*end && parsed>=1 && parsed<=10)
                shared_sensitivity=static_cast<int>(parsed);
        } else if(key=="update_rate_hz") {
            char *end=nullptr;
            long parsed=std::strtol(value.c_str(),&end,10);
            if(end!=value.c_str() && !*end && parsed>=1 && parsed<=10)
                settings.update_rate_hz=static_cast<int>(parsed);
        }
        for(int q=0;q<4;q++) if(key=="sensitivity_q"+std::to_string(q+1)) {
            char *end=nullptr;
            long parsed=std::strtol(value.c_str(),&end,10);
            if(end!=value.c_str() && !*end && parsed>=0 && parsed<=10) {
                settings.sensitivity[q]=static_cast<int>(parsed);
                quadrant_sensitivity[q]=true;
            }
            break;
        }
    }
    for(int q=0;q<4;q++)
        if(!quadrant_sensitivity[q]) settings.sensitivity[q]=shared_sensitivity;
    return settings;
}
struct Geometry { Mat edge; std::vector<std::pair<int,cv::Point>> titles; };
struct ProfileJPEG {
    Mat pixels;
    std::vector<unsigned char> bytes;
    uint64_t raw_epoch=0;
};
// Only demanded profiles retain one private rendered image and its JPEG85.
// Eight slots are bounded to about 80 MiB; larger JPEGs still encode normally.
constexpr size_t profile_jpeg_cache_limit=4*1024*1024;
struct Renderer {
    std::string caption;
    VideoMotion motion{};
    Mat motion_mask=Mat::zeros(180,320,CV_8U);
    std::chrono::steady_clock::time_point motion_updated{};
    bool motion_sampled=false;
    bool motion_was_enabled=false;
    std::array<Geometry,4> maps;
    bool mapped=false;
    uint64_t generation=0;
    std::array<ProfileJPEG,8> profile_jpegs;
    VideoProfileJpegStats profile_stats{};
    std::vector<unsigned char> profile_source;
    uint64_t profile_raw_epoch=0;
};

void release_unused_profile_source(Renderer &state) {
    for(const auto &entry:state.profile_jpegs)if(!entry.bytes.empty())return;
    state.profile_source=std::vector<unsigned char>{};
    state.profile_raw_epoch=0;
}

bool same_profile_pixels(const Mat &left,const Mat &right) {
    if(left.empty() || left.size()!=right.size() || left.type()!=right.type())return false;
    const size_t row_bytes=static_cast<size_t>(right.cols)*right.elemSize();
    if(left.isContinuous() && right.isContinuous())
        return std::memcmp(left.data,right.data,row_bytes*right.rows)==0;
    for(int y=0;y<right.rows;y++)
        if(std::memcmp(left.ptr(y),right.ptr(y),row_bytes))return false;
    return true;
}

bool composite_jpeg(const unsigned char *jpg,size_t size) {
    return video_jpeg_size(jpg,size,1920,1080);
}
bool reusable_profile_jpeg(const unsigned char *jpg,size_t size) {
    // Decode still validates the frame before this shortcut is used. Keep the
    // original only for a complete, conventional baseline YCbCr stream, with
    // or without its optional JFIF APP0 segment.
    // EXIF/comments, ICC/Adobe transforms, progressive scans and unusual
    // component layouts retain the existing decode/re-encode semantics.
    // Studio's bounded MJPEG reader accepts at most 4 MiB per frame. Larger
    // native inputs keep their existing quality-85 re-encode before transport.
    if(!jpg || size<4 || size>4u*1024*1024 || jpg[0]!=0xff || jpg[1]!=0xd8)return false;
    size_t pos=2;bool jfif=false,frame=false;
    while(pos<size) {
        if(jpg[pos++]!=0xff)return false;
        while(pos<size && jpg[pos]==0xff)pos++;
        if(pos>=size)return false;
        const unsigned marker=jpg[pos++];
        if(size-pos<2)return false;
        const size_t length=(static_cast<unsigned>(jpg[pos])<<8)|jpg[pos+1];
        if(length<2 || length>size-pos)return false;
        const auto *data=jpg+pos+2;
        if(marker==0xe0) {
            if(jfif || length!=16 || std::memcmp(data,"JFIF\0",5) || data[5]!=1 || data[6]>2 || data[7]>2 ||
               !(data[8] || data[9]) || data[8]!=data[10] || data[9]!=data[11] || data[12] || data[13])return false;
            jfif=true;
        } else if(marker==0xc0) {
            if(frame || length!=17 || data[0]!=8 || data[5]!=3 ||
               data[6]!=1 || data[9]!=2 || data[12]!=3)return false;
            frame=true;
        } else if(marker==0xda) {
            if(!frame || length!=12 || data[0]!=3 || data[1]!=1 ||
               data[3]!=2 || data[5]!=3 || data[7]!=0 || data[8]!=63 || data[9]!=0)return false;
            pos+=length;
            while(pos<size) {
                if(jpg[pos++]!=0xff)continue;
                while(pos<size && jpg[pos]==0xff)pos++;
                if(pos>=size)return false;
                const unsigned scan=jpg[pos++];
                if(scan==0 || (scan>=0xd0 && scan<=0xd7))continue;
                return scan==0xd9 && pos==size;
            }
            return false;
        } else if(marker!=0xc4 && marker!=0xdb && marker!=0xdd)return false;
        pos+=length;
    }
    return false;
}
Mat decode(const unsigned char *jpg,size_t size,int mode) {
    if(!composite_jpeg(jpg,size)) throw std::runtime_error("invalid composite JPEG");
    Mat data(1,static_cast<int>(size),CV_8U,const_cast<unsigned char*>(jpg));
    Mat image=cv::imdecode(data,mode);
    if(image.rows!=1080||image.cols!=1920) throw std::runtime_error("invalid decoded dimensions");
    return image;
}
Mat direct_view(const unsigned char *p,int w,int h) {
    if(!p || w<=0||w>4096||h<=0||h>2160) throw std::runtime_error("invalid direct frame");
    return Mat(h,w,CV_8UC3,const_cast<unsigned char*>(p));
}
cv::Rect quadrant(int i,int w,int h) { return {i%2*(w/2),i/2*(h/2),w/2,h/2}; }
int encode(const Mat &image,int quality,unsigned char **out,size_t *len) {
    std::vector<unsigned char> data;
    if(!cv::imencode(".jpg",image,data,{cv::IMWRITE_JPEG_QUALITY,quality})) return -1;
    auto *p=static_cast<unsigned char*>(malloc(data.size()));
    if(!p) return -1;
    memcpy(p,data.data(),data.size()); *out=p; *len=data.size(); return 0;
}
int pack_profile_rgb(const Mat &image,unsigned char **out,size_t *len) {
    if(image.rows!=VIDEO_PROFILE_RGB_HEIGHT || image.cols!=VIDEO_PROFILE_RGB_WIDTH ||
       image.type()!=CV_8UC3)return -1;
    auto *data=static_cast<unsigned char*>(malloc(VIDEO_PROFILE_RGB_BYTES));
    if(!data)return -1;
    try {
        Mat packed(image.rows,image.cols,CV_8UC3,data,VIDEO_PROFILE_RGB_STRIDE);
        cv::cvtColor(image,packed,cv::COLOR_BGR2RGB);
        *out=data;*len=VIDEO_PROFILE_RGB_BYTES;return 0;
    } catch(const std::exception &) {free(data);return -1;}
}

Geometry geometry(const uint8_t *map, int camera) {
    const int w=960,h=540;
    Mat labels(h,w,CV_8U,const_cast<uint8_t*>(map));
    Geometry g; g.edge=Mat::zeros(h,w,CV_8U);
    Mat hidden=Mat::zeros(h,w,CV_8U);
    struct Region { double area; int type; std::vector<cv::Point> shape; };
    std::vector<Region> regions;
    std::array<bool,256> present{};
    for(int i=0;i<w*h;++i) present[map[i]]=true;
    for(size_t id=0;id<present.size();++id) if(present[id]) {
        if(id>=classes) throw std::runtime_error("invalid semantic class");
        if(id==10) continue;
        Mat binary=labels==static_cast<int>(id);
        if(id>=19 && id<=22) {cv::bitwise_or(hidden,binary,hidden); continue;}
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(binary,contours,cv::RETR_EXTERNAL,cv::CHAIN_APPROX_SIMPLE);
        for(size_t k=0;k<contours.size();k++) {
            double area=cv::contourArea(contours[k]);
            if(area<200) continue;
            cv::drawContours(g.edge,contours,static_cast<int>(k),cv::Scalar(255),1);
            if(area>=w*h*.001) regions.push_back({area,static_cast<int>(id),std::move(contours[k])});
        }
    }
    video_mask_labels(g.edge.data,w,h,camera);
    cv::dilate(hidden,hidden,cv::Mat());
    g.edge.setTo(0,hidden);
    std::stable_sort(regions.begin(),regions.end(),[](const auto &a,const auto &b){return a.area>b.area;});
    std::array<bool,classes> seen{};
    std::vector<cv::Rect> occupied;
    for(const auto &r:regions) {
        if(seen[r.type]) continue;
        auto bounds=cv::boundingRect(r.shape);
        cv::Point center(bounds.x+bounds.width/2,bounds.y+bounds.height/2);
        if(cv::pointPolygonTest(r.shape,center,false)<0) center=r.shape.front();
        cv::Point pos(std::clamp(center.x,4,w-110),std::clamp(center.y,h*27/270+18,h*243/270-4));
        int baseline;
        int width=cv::getTextSize(names[r.type],cv::FONT_HERSHEY_SIMPLEX,.55,1,&baseline).width;
        cv::Rect box(pos.x,pos.y-16,width,20);
        if(std::any_of(occupied.begin(),occupied.end(),[&](auto &o){return !(o&box).empty();})) continue;
        g.titles.push_back({r.type,pos}); seen[r.type]=true; occupied.push_back(box);
    }
    return g;
}
}

extern "C" int video_scene_views(const unsigned char *jpeg,size_t len,const unsigned char *direct,
                                  int dw,int dh,unsigned char *out) {
    // Make one low-resolution comparison view for each independent camera quadrant.
    try {
        if(!out) return -1;
        Mat image=decode(jpeg,len,cv::IMREAD_GRAYSCALE);
        for(int i=0;i<4;i++) {
            Mat source=image(quadrant(i,image.cols,image.rows));
            if(i==3 && direct) {
                Mat gray; cv::cvtColor(direct_view(direct,dw,dh),gray,cv::COLOR_BGR2GRAY); source=gray;
            }
            Mat resized(90,160,CV_8U,out+i*160*90);
            cv::resize(source,resized,resized.size(),0,0,cv::INTER_AREA);
            resized(cv::Rect(0,0,21,9))=0;
            resized(cv::Rect(132,0,26,9))=0;
            resized(cv::Rect(63,81,31,9))=0;
            if(i==2) resized(cv::Rect(0,80,38,10))=0;
        }
        return 0;
    } catch(const std::exception &) {return -1;}
}
extern "C" int video_inference_jpeg(const unsigned char *jpg,size_t len,const unsigned char *direct,
                                     int dw,int dh,unsigned char **out,size_t *outlen) {
    *out=nullptr; *outlen=0;
    try {
        Mat image=decode(jpg,len,cv::IMREAD_COLOR),tile=image(quadrant(3,1920,1080));
        cv::resize(direct_view(direct,dw,dh),tile,tile.size());
        return encode(image,90,out,outlen);
    } catch(const std::exception &) {return -1;}
}
extern "C" void *video_renderer_new(void) {
    try {cv::setNumThreads(1); return new Renderer();} catch(const std::exception &) {return nullptr;}
}
extern "C" void video_renderer_free(void *p) {delete static_cast<Renderer*>(p);}
extern "C" void video_renderer_caption(void *p,const char *text) {
    static_cast<Renderer*>(p)->caption=text;
}
extern "C" void video_renderer_reset(void *p) {
    if(p) {
        auto &state=*static_cast<Renderer*>(p);
        state.motion.initialized=0;
        state.motion_mask.setTo(0);
        state.motion_sampled=false;
        state.motion_was_enabled=false;
        state.profile_jpegs={};
        release_unused_profile_source(state);
    }
}
extern "C" void video_renderer_profile_jpeg_stats(void *p,VideoProfileJpegStats *out) {
    if(!out)return;
    *out={};
    if(!p)return;
    const auto &state=*static_cast<Renderer*>(p);
    *out=state.profile_stats;
    out->retained_bytes+=state.profile_source.capacity();
    for(const auto &entry:state.profile_jpegs)
        out->retained_bytes+=entry.bytes.capacity()+entry.pixels.step[0]*entry.pixels.rows;
}
extern "C" int video_motion_jpeg(VideoMotion *state,const unsigned char *jpeg,size_t len,
                                   const int sensitivity[4],int detected[4]) {
    // Downsample each raw quadrant before running the C motion detector.
    try {
        if(!state || !jpeg || !sensitivity || !detected) return -1;
        Mat image=decode(jpeg,len,cv::IMREAD_COLOR),small(180,320,CV_8UC3);
        for(int i=0;i<4;i++)
            cv::resize(image(quadrant(i,1920,1080)),small(quadrant(i,320,180)),
                       {160,90},0,0,cv::INTER_AREA);
        uint8_t mask[320*180];
        video_motion(state,small.data,mask,sensitivity);
        for(int i=0;i<4;i++) {
            const auto area=quadrant(i,320,180);
            detected[i]=0;
            for(int y=area.y;y<area.y+area.height && !detected[i];y++)
                for(int x=area.x;x<area.x+area.width;x++) if(mask[y*320+x]) {
                    detected[i]=1;break;
                }
        }
        return 0;
    } catch(const std::exception &) {return -1;}
}
static int render_profiles_impl(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **analytics,size_t *analytics_len,
                              unsigned requested,unsigned char **profiles,size_t *profile_lens,
                              unsigned rgb_requested,unsigned char **rgb_profiles,size_t *rgb_lens,
                              const StudioBaseSnapshot *base) {
    if(!out || !outlen)return -1;
    *out=nullptr; *outlen=0;
    if(analytics)*analytics=nullptr;
    if(analytics_len)*analytics_len=0;
    if((analytics==nullptr)!=(analytics_len==nullptr) || analytics==out || analytics_len==outlen)return -1;
    if(requested>255 || ((profiles==nullptr)!=(profile_lens==nullptr)) || (requested && !profiles))return -1;
    if(rgb_requested>255 || ((rgb_profiles==nullptr)!=(rgb_lens==nullptr)) ||
       (rgb_requested && !rgb_profiles) || (profiles && profiles==rgb_profiles) ||
       (profile_lens && profile_lens==rgb_lens))return -1;
    if(profiles)for(unsigned i=0;i<8;i++){profiles[i]=nullptr;profile_lens[i]=0;}
    if(rgb_profiles)for(unsigned i=0;i<8;i++){rgb_profiles[i]=nullptr;rgb_lens[i]=0;}
    const unsigned all_requested=requested|rgb_requested;
    const unsigned base_profile=base?studio_base_snapshot_profile(base):0;
    if(base && base_profile>7)return -1;
    const unsigned analysis_requested=all_requested|(base?(1u<<base_profile):0);
    unsigned char *clean=nullptr;size_t clean_len=0;
    try {
        if(!p || count>400 || (count&&!boxes)) return -1;
        for(size_t i=0;i<count;i++) {
            const auto b=boxes+5*i;
            if(!(b[0]>=0 && b[0]<b[2] && b[2]<=1 && b[1]>=0 && b[1]<b[3] && b[3]<=1 && b[4]>=NANODET_MIN_SCORE && b[4]<=1))return -1;
        }
        auto &state=*static_cast<Renderer*>(p);
        Mat image=decode(jpg,len,cv::IMREAD_COLOR);
        for(unsigned i=0;i<8;i++)if(!(requested&(1u<<i)))state.profile_jpegs[i]=ProfileJPEG{};
        release_unused_profile_source(state);
        bool same_profile_source=len<=profile_jpeg_cache_limit && state.profile_source.size()==len &&
            std::memcmp(state.profile_source.data(),jpg,len)==0;
        const auto settings=read_motion_settings();
        const bool motion_needed=settings.enabled || settings.motion_overlay_enabled || (analysis_requested & 0xaa);
        if(!motion_needed) {
            state.motion.initialized=0;
            state.motion_mask.setTo(0);
            state.motion_sampled=false;
            state.motion_was_enabled=false;
        } else {
            if(!state.motion_was_enabled) {
                state.motion.initialized=0;
                state.motion_mask.setTo(0);
                state.motion_sampled=false;
                state.motion_was_enabled=true;
            }
            const auto sampled_at=std::chrono::steady_clock::now();
            const auto interval=std::chrono::duration<double>(1.0/settings.update_rate_hz);
            if(!state.motion_sampled || sampled_at-state.motion_updated>=interval) {
                Mat small(180,320,CV_8UC3);
                for(int i=0;i<4;i++)
                    cv::resize(image(quadrant(i,1920,1080)),small(quadrant(i,320,180)),
                               {160,90},0,0,cv::INTER_AREA);
                video_motion(&state.motion,small.data,state.motion_mask.data,
                             settings.sensitivity.data());
                state.motion_updated=sampled_at;
                state.motion_sampled=true;
            }
        }
        // Rebuild contour geometry only when a new scene map arrives; reuse it on live frames.
        const bool show_segmentation=settings.segmentation_enabled || (analysis_requested & 0xcc);
        if(show_segmentation && labels && (!state.mapped || generation!=state.generation)) {
            std::array<Geometry,4> maps;
            for(int i=0;i<4;i++) maps[i]=geometry(labels+i*540*960,i);
            state.maps=std::move(maps); state.generation=generation; state.mapped=true;
        }
        auto annotate=[&](Mat &canvas,unsigned flags) {
        for(int i=0;i<4;i++) {
            Mat tile=canvas(quadrant(i,1920,1080));
            if((flags&2) && labels) {
                const auto &g=state.maps[i];
                tile.setTo(cv::Scalar(255,220,0),g.edge);
                for(auto &title:g.titles) {
                    cv::putText(tile,names[title.first],title.second,cv::FONT_HERSHEY_SIMPLEX,.55,{0,0,0},3,cv::LINE_AA);
                    cv::putText(tile,names[title.first],title.second,cv::FONT_HERSHEY_SIMPLEX,.55,{255,255,255},1,cv::LINE_AA);
                }
            }
            if(flags&1) {
                Mat mask=state.motion_mask(quadrant(i,320,180));
                std::vector<std::vector<cv::Point>> contours;
                cv::findContours(mask,contours,cv::RETR_EXTERNAL,cv::CHAIN_APPROX_SIMPLE);
                // Draw through the centers of detector cells at display resolution.
                const int scale=tile.cols/mask.cols;
                for(auto &contour:contours) for(auto &point:contour)
                    point=point*scale+cv::Point(scale/2,scale/2);
                cv::drawContours(tile,contours,-1,cv::Scalar(56,64,190),2,cv::LINE_AA);
            }
        }
        if(flags&4)for(size_t i=0;i<count;i++) {
            auto b=boxes+5*i;
            const int x=static_cast<int>(b[0]*1920), y=static_cast<int>(b[1]*1080);
            cv::rectangle(canvas,{x,y},{static_cast<int>(b[2]*1920)-1,static_cast<int>(b[3]*1080)-1},{0,220,255},3);
            cv::putText(canvas,"PERSON",{x+3,std::max(18,y-4)},cv::FONT_HERSHEY_SIMPLEX,.65,{0,220,255},2,cv::LINE_AA);
        }
        };
        // Profiles share one decode, motion sample and terrain geometry cache.
        // Optional profile encodes fail independently of the normal display.
        for(unsigned i=0;i<8;i++)if(all_requested&(1u<<i)) {
            const bool jpeg_wanted=(requested&(1u<<i))!=0;
            const bool raw_jpeg=jpeg_wanted && i==0 && reusable_profile_jpeg(jpg,len);
            try {
                if(raw_jpeg) {
                    state.profile_jpegs[i]=ProfileJPEG{};
                    auto *copy=static_cast<unsigned char*>(malloc(len));
                    if(copy) {memcpy(copy,jpg,len);profiles[i]=copy;profile_lens[i]=len;}
                    if(!(rgb_requested&(1u<<i)))continue;
                }
                Mat variant=image.clone();annotate(variant,i);
                if(rgb_requested&(1u<<i))pack_profile_rgb(variant,&rgb_profiles[i],&rgb_lens[i]);
                if(!jpeg_wanted || raw_jpeg)continue;
                auto &cached=state.profile_jpegs[i];
                // Overlay-only redraws still validate/decode and run actual
                // annotation. Reuse only after every rendered pixel matches;
                // motion, terrain and people changes therefore need no key.
                if(same_profile_source && cached.raw_epoch==state.profile_raw_epoch &&
                   !cached.bytes.empty() && same_profile_pixels(cached.pixels,variant)) {
                    auto *copy=static_cast<unsigned char*>(malloc(cached.bytes.size()));
                    if(copy) {
                        memcpy(copy,cached.bytes.data(),cached.bytes.size());
                        profiles[i]=copy;profile_lens[i]=cached.bytes.size();
                        state.profile_stats.hits++;
                        continue;
                    }
                }
                state.profile_stats.misses++;
                state.profile_stats.encodes++;
                if(encode(variant,85,&profiles[i],&profile_lens[i])!=0) {
                    free(profiles[i]);profiles[i]=nullptr;profile_lens[i]=0;
                } else {
                    // Retain the fresh private variant without another pixel
                    // copy. Cache allocation failure must not discard output.
                    try {
                        ProfileJPEG replacement;
                        if(len<=profile_jpeg_cache_limit && profile_lens[i]<=profile_jpeg_cache_limit) {
                            replacement.pixels=variant;
                            replacement.bytes.assign(profiles[i],profiles[i]+profile_lens[i]);
                            if(!same_profile_source) {
                                // A changed compressed frame cannot reuse a
                                // profile's old source identity. Avoid its full
                                // pixel scan; keep exactly one bounded raw key.
                                std::vector<unsigned char> source(jpg,jpg+len);
                                state.profile_source=std::move(source);
                                if(++state.profile_raw_epoch==0) {
                                    state.profile_jpegs={};
                                    state.profile_raw_epoch=1;
                                }
                                same_profile_source=true;
                            }
                            replacement.raw_epoch=state.profile_raw_epoch;
                        }
                        cached=std::move(replacement);
                    } catch(const std::exception &) {}
                }
            } catch(const std::exception &) {
                if(profiles && !raw_jpeg){free(profiles[i]);profiles[i]=nullptr;profile_lens[i]=0;}
            }
        }
        release_unused_profile_source(state);
        const unsigned global=(settings.motion_overlay_enabled?1u:0u) | (settings.segmentation_enabled?2u:0u) | 4u;
        if(base) {
            // Explicit base annotations precede global/caption/scene rendering.
            // Other demand-only consumers still receive their own legacy data.
            if(analytics) {
                Mat inherited=image.clone();annotate(inherited,global);
                if(encode(inherited,85,&clean,&clean_len)!=0){free(clean);clean=nullptr;clean_len=0;}
            }
            annotate(image,base_profile);
            studio_base_draw(image,base);
            const int result=encode(image,90,out,outlen);
            if(result==0 && *outlen>STUDIO_BASE_MAX_JPEG) {
                free(*out);*out=nullptr;*outlen=0;free(clean);return -2;
            }
            if(result==0 && analytics){*analytics=clean;*analytics_len=clean_len;clean=nullptr;}
            free(clean);return result;
        }
        annotate(image,global);
        auto clean_encode=[&]() {
            if(analytics)try {
                // Decode above has already validated this camera frame. When
                // annotation is disabled, retain the same conservative original
                // JPEG contract as profile 0 instead of adding a lossy encode.
                if(!settings.motion_overlay_enabled && !settings.segmentation_enabled &&
                   count==0 && reusable_profile_jpeg(jpg,len)) {
                    clean=static_cast<unsigned char*>(malloc(len));
                    if(clean){memcpy(clean,jpg,len);clean_len=len;}
                } else if(encode(image,85,&clean,&clean_len)!=0){free(clean);clean=nullptr;clean_len=0;}
            } catch(const std::exception &){free(clean);clean=nullptr;clean_len=0;}
        };
        // Clean camera output excludes captions and Studio layers on both OSes.
        clean_encode();
        unsigned char *forwarded=nullptr;size_t forwarded_len=0;
        if(image_overlay_copy_full_jpeg(g_get_monotonic_time()/1e6,&forwarded,&forwarded_len)) {
            // A sole opaque full-canvas JPEG already is the display picture.
            // Preserve the same conventional-stream/metadata rules as profile0;
            // raw validation and all requested clean/profile work happened above.
            if(reusable_profile_jpeg(forwarded,forwarded_len)) {
                *out=forwarded;*outlen=forwarded_len;
                if(analytics){*analytics=clean;*analytics_len=clean_len;clean=nullptr;}
                free(clean);return 0;
            }
            free(forwarded);
        }
        if(!state.caption.empty()) {
            cv::putText(image,state.caption,{24,image.rows-28},cv::FONT_HERSHEY_SIMPLEX,.85,{0,0,0},4,cv::LINE_AA);
            cv::putText(image,state.caption,{24,image.rows-28},cv::FONT_HERSHEY_SIMPLEX,.85,{255,255,255},2,cv::LINE_AA);
        }
        image_overlay_draw(image,g_get_monotonic_time()/1e6);
        const int result=encode(image,85,out,outlen);
        if(result==0 && analytics){*analytics=clean;*analytics_len=clean_len;clean=nullptr;}
        free(clean);
        if(result && profiles)for(unsigned i=0;i<8;i++){free(profiles[i]);profiles[i]=nullptr;profile_lens[i]=0;}
        if(result && rgb_profiles)for(unsigned i=0;i<8;i++){free(rgb_profiles[i]);rgb_profiles[i]=nullptr;rgb_lens[i]=0;}
        return result;
    } catch(const std::exception &) {
        free(clean);
        if(profiles)for(unsigned i=0;i<8;i++){free(profiles[i]);profiles[i]=nullptr;profile_lens[i]=0;}
        if(rgb_profiles)for(unsigned i=0;i<8;i++){free(rgb_profiles[i]);rgb_profiles[i]=nullptr;rgb_lens[i]=0;}
        return -1;
    }
}
extern "C" int video_render_profiles_base(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **analytics,size_t *analytics_len,
                              unsigned requested,unsigned char **profiles,size_t *profile_lens,
                              unsigned rgb_requested,unsigned char **rgb_profiles,size_t *rgb_lens,
                              const StudioBaseSnapshot *base) {
    return render_profiles_impl(p,jpg,len,labels,generation,boxes,count,out,outlen,
        analytics,analytics_len,requested,profiles,profile_lens,rgb_requested,rgb_profiles,rgb_lens,base);
}
extern "C" int video_render_profiles_rgb(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **analytics,size_t *analytics_len,
                              unsigned requested,unsigned char **profiles,size_t *profile_lens,
                              unsigned rgb_requested,unsigned char **rgb_profiles,size_t *rgb_lens) {
    return render_profiles_impl(p,jpg,len,labels,generation,boxes,count,out,outlen,
        analytics,analytics_len,requested,profiles,profile_lens,rgb_requested,rgb_profiles,rgb_lens,nullptr);
}
extern "C" int video_render_profiles(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **analytics,size_t *analytics_len,
                              unsigned requested,unsigned char **profiles,size_t *profile_lens) {
    return video_render_profiles_rgb(p,jpg,len,labels,generation,boxes,count,out,outlen,
        analytics,analytics_len,requested,profiles,profile_lens,0,nullptr,nullptr);
}
extern "C" int video_render_pair(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **analytics,size_t *analytics_len) {
    return video_render_profiles(p,jpg,len,labels,generation,boxes,count,out,outlen,
                                 analytics,analytics_len,0,nullptr,nullptr);
}
extern "C" int video_render(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen) {
    return video_render_pair(p,jpg,len,labels,generation,boxes,count,out,outlen,nullptr,nullptr);
}
extern "C" int video_unavailable(unsigned char **out,size_t *len) {
    *out=nullptr; *len=0;
    try {
        Mat blank=Mat::zeros(1080,1920,CV_8UC3);
        cv::putText(blank,"Camera feed unavailable",{80,120},cv::FONT_HERSHEY_SIMPLEX,1.2,{200,200,200},2);
        image_overlay_draw(blank,g_get_monotonic_time()/1e6);
        return encode(blank,95,out,len);
    } catch(const std::exception &) {return -1;}
}
