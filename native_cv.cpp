// OpenCV's supported codec, resize, typeface and contour interfaces use C++.
// The coordinator and pixel-level motion processing call this adapter through C.
#include "video_input.h"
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
            if(end!=value.c_str() && !*end && parsed>=1 && parsed<=10) {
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
struct Renderer {
    VideoMotion motion{};
    Mat motion_mask=Mat::zeros(180,320,CV_8U);
    std::chrono::steady_clock::time_point motion_updated{};
    bool motion_sampled=false;
    bool motion_was_enabled=false;
    std::array<Geometry,4> maps;
    bool mapped=false;
    uint64_t generation=0;
};

bool composite_jpeg(const unsigned char *jpg,size_t size) {
    if (!jpg || size<4 || size>12*1024*1024 || jpg[0]!=255 || jpg[1]!=216) return false;
    // Verify dimensions before asking the JPEG decoder to allocate the frame.
    for(size_t p=2;p+4<=size;) {
        if(jpg[p++]!=255) return false;
        while(p<size && jpg[p]==255) ++p;
        if(p+3>size) return false;
        int marker=jpg[p++], n=(jpg[p]<<8)|jpg[p+1];
        if(n<2 || size-p<(size_t)n || marker==0xda || marker==0xd9) return false;
        if(marker>=0xc0 && marker<=0xcf && marker!=0xc4 && marker!=0xc8 && marker!=0xcc) {
            return n>=8 && ((jpg[p+3]<<8)|jpg[p+4])==1080 && ((jpg[p+5]<<8)|jpg[p+6])==1920;
        }
        p+=n;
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
extern "C" void video_renderer_reset(void *p) {
    if(p) {
        auto &state=*static_cast<Renderer*>(p);
        state.motion.initialized=0;
        state.motion_mask.setTo(0);
        state.motion_sampled=false;
        state.motion_was_enabled=false;
    }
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
extern "C" int video_render(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *labels,uint64_t generation,const double *boxes,
                              size_t count,unsigned char **out,size_t *outlen) {
    *out=nullptr; *outlen=0;
    try {
        if(!p || count>400 || (count&&!boxes)) return -1;
        auto &state=*static_cast<Renderer*>(p);
        Mat image=decode(jpg,len,cv::IMREAD_COLOR);
        const auto settings=read_motion_settings();
        const bool motion_needed=settings.enabled || settings.motion_overlay_enabled;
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
        const bool show_segmentation=settings.segmentation_enabled;
        if(show_segmentation && labels && (!state.mapped || generation!=state.generation)) {
            std::array<Geometry,4> maps;
            for(int i=0;i<4;i++) maps[i]=geometry(labels+i*540*960,i);
            state.maps=std::move(maps); state.generation=generation; state.mapped=true;
        }
        for(int i=0;i<4;i++) {
            Mat tile=image(quadrant(i,1920,1080));
            if(show_segmentation && labels) {
                const auto &g=state.maps[i];
                tile.setTo(cv::Scalar(255,220,0),g.edge);
                for(auto &title:g.titles) {
                    cv::putText(tile,names[title.first],title.second,cv::FONT_HERSHEY_SIMPLEX,.55,{0,0,0},3,cv::LINE_AA);
                    cv::putText(tile,names[title.first],title.second,cv::FONT_HERSHEY_SIMPLEX,.55,{255,255,255},1,cv::LINE_AA);
                }
            }
            if(settings.motion_overlay_enabled) {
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
        for(size_t i=0;i<count;i++) {
            auto b=boxes+5*i;
            if(!(b[0]>=0 && b[0]<b[2] && b[2]<=1 && b[1]>=0 && b[1]<b[3] && b[3]<=1 && b[4]>=NANODET_MIN_SCORE && b[4]<=1)) return -1;
            const int x=static_cast<int>(b[0]*1920), y=static_cast<int>(b[1]*1080);
            cv::rectangle(image,{x,y},{static_cast<int>(b[2]*1920)-1,static_cast<int>(b[3]*1080)-1},{0,220,255},3);
            cv::putText(image,"PERSON",{x+3,std::max(18,y-4)},cv::FONT_HERSHEY_SIMPLEX,.65,{0,220,255},2,cv::LINE_AA);
        }
        return encode(image,85,out,outlen);
    } catch(const std::exception &) {return -1;}
}
extern "C" int video_unavailable(unsigned char **out,size_t *len) {
    *out=nullptr; *len=0;
    try {
        Mat blank=Mat::zeros(1080,1920,CV_8UC3);
        cv::putText(blank,"Camera feed unavailable",{80,120},cv::FONT_HERSHEY_SIMPLEX,1.2,{200,200,200},2);
        return encode(blank,95,out,len);
    } catch(const std::exception &) {return -1;}
}
