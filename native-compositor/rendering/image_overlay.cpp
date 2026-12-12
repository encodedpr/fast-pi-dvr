#include "image_overlay.h"
#include "studio_base.h"
#include <glib.h>
#include <json-c/json.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <stdexcept>
#include <vector>

namespace {
constexpr size_t max_body=1024*1024, max_image=512*1024, max_items=8;
struct Overlay {
    std::string id,text,png,jpeg;
    int x=0,y=0,z=0;
    double opacity=1;
    cv::Scalar color{255,255,255};
    cv::Mat bitmap,opaque_bgr;
    double expires=0;
};
using Item=std::shared_ptr<const Overlay>;
std::mutex guard;
std::vector<Item> items;
struct Scene { std::string mode="mosaic"; std::vector<std::string> only; };
Scene scene;
struct Style { int z=0; double opacity=1; };
std::map<std::string,Style> styles;
struct PublicationLock {
    GMutex *mutex;
    explicit PublicationLock(GMutex *value):mutex(value) {if(mutex)g_mutex_lock(mutex);}
    ~PublicationLock() {if(mutex)g_mutex_unlock(mutex);}
    void changed() const {if(mutex)studio_base_invalidate("legacy_overlay_mutation");}
};

void expire(double now) {
    items.erase(std::remove_if(items.begin(),items.end(),[now](const Item &item) {
        return item->expires>0 && now>=item->expires;
    }),items.end());
}
bool string_value(json_object *root,const char *key,std::string &out) {
    json_object *value=nullptr;
    if(!json_object_object_get_ex(root,key,&value) || !json_object_is_type(value,json_type_string))return false;
    out.assign(json_object_get_string(value),static_cast<size_t>(json_object_get_string_len(value)));
    return true;
}
bool integer(json_object *root,const char *key,int low,int high,int &out) {
    json_object *value=nullptr;
    if(!json_object_object_get_ex(root,key,&value) || !json_object_is_type(value,json_type_int))return false;
    const auto number=json_object_get_int64(value);
    if(number<low || number>high)return false;
    out=static_cast<int>(number);return true;
}
unsigned big_endian(const guchar *p) {
    return (static_cast<unsigned>(p[0])<<24)|(static_cast<unsigned>(p[1])<<16)|
           (static_cast<unsigned>(p[2])<<8)|p[3];
}
bool jpeg_dimensions(const guchar *bytes,size_t length,unsigned &width,unsigned &height) {
    // Bound dimensions before imdecode can allocate. Accept one baseline scan;
    // progressive, DNL, repeated SOF and trailing data are not this wire format.
    if(length<4 || bytes[0]!=0xff || bytes[1]!=0xd8)return false;
    size_t pos=2;unsigned components=0;bool found=false;
    while(pos<length) {
        if(bytes[pos++]!=0xff)return false;
        while(pos<length && bytes[pos]==0xff)pos++;
        if(pos>=length)return false;
        const unsigned marker=bytes[pos++];
        if(marker==0 || marker==0xd8 || marker==0xd9 || (marker>=0xd0 && marker<=0xd7))return false;
        if(length-pos<2)return false;
        const size_t segment=(static_cast<unsigned>(bytes[pos])<<8)|bytes[pos+1];
        if(segment<2 || segment>length-pos)return false;
        const auto *data=bytes+pos+2;
        if(marker==0xc0) {
            if(found || segment<8 || data[0]!=8)return false;
            height=(static_cast<unsigned>(data[1])<<8)|data[2];
            width=(static_cast<unsigned>(data[3])<<8)|data[4];components=data[5];
            if(!width || !height || width>1920 || height>1080 ||
               (components!=1 && components!=3) || segment!=8+3*components)return false;
            found=true;
        } else if(marker==0xda) {
            if(!found || segment!=6+2*components || data[0]!=components ||
               data[1+2*components]!=0 || data[2+2*components]!=63 || data[3+2*components]!=0)return false;
            pos+=segment;
            while(pos<length) {
                if(bytes[pos++]!=0xff)continue;
                while(pos<length && bytes[pos]==0xff)pos++;
                if(pos>=length)return false;
                const unsigned scan_marker=bytes[pos++];
                if(scan_marker==0 || (scan_marker>=0xd0 && scan_marker<=0xd7))continue;
                return scan_marker==0xd9 && pos==length;
            }
            return false;
        } else if(marker!=0xc4 && marker!=0xdb && marker!=0xdd && marker!=0xfe &&
                  !(marker>=0xe0 && marker<=0xef))return false;
        pos+=segment;
    }
    return false;
}
int bitmap(Overlay &item) {
    const bool jpeg=!item.jpeg.empty();
    const auto &encoded=jpeg?item.jpeg:item.png;
    if(encoded.empty() || encoded.size()%4)return 400;
    if(encoded.size()>4*((max_image+2)/3))return 413;
    const auto padding=encoded.back()=='=' ? (encoded.size()>1 && encoded[encoded.size()-2]=='=' ? 2U:1U):0U;
    for(size_t i=0;i<encoded.size();i++) {
        const auto ch=static_cast<unsigned char>(encoded[i]);
        if(i>=encoded.size()-padding) {if(ch!='=')return 400;}
        else if(!g_ascii_isalnum(ch) && ch!='+' && ch!='/')return 400;
    }
    gsize length=0;
    std::unique_ptr<guchar,decltype(&g_free)> bytes(g_base64_decode(encoded.c_str(),&length),&g_free);
    if(length>max_image)return 413;
    std::unique_ptr<gchar,decltype(&g_free)> canonical(g_base64_encode(bytes.get(),length),&g_free);
    if(encoded!=canonical.get())return 400;
    unsigned width=0,height=0;
    if(jpeg) {
        if(!jpeg_dimensions(bytes.get(),length,width,height))return 400;
    } else {
        const unsigned char magic[]={137,80,78,71,13,10,26,10};
        if(length<33 || std::memcmp(bytes.get(),magic,8) || big_endian(bytes.get()+8)!=13 ||
           std::memcmp(bytes.get()+12,"IHDR",4) || bytes.get()[24]!=8)return 400;
        width=big_endian(bytes.get()+16);height=big_endian(bytes.get()+20);
        if(!width || !height || width>1920 || height>1080)return 400;
    }
    cv::Mat input(1,static_cast<int>(length),CV_8U,bytes.get());
    const auto decoded=cv::imdecode(input,jpeg?(cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION):cv::IMREAD_UNCHANGED);
    if(decoded.empty() || decoded.depth()!=CV_8U || decoded.cols!=static_cast<int>(width) ||
       decoded.rows!=static_cast<int>(height))return 400;
    if(decoded.channels()==4) {
        item.bitmap=decoded;
        cv::Mat alpha;cv::extractChannel(decoded,alpha,3);
        if(cv::countNonZero(alpha!=255)==0)cv::cvtColor(decoded,item.opaque_bgr,cv::COLOR_BGRA2BGR);
    } else if(decoded.channels()==3) {
        cv::cvtColor(decoded,item.bitmap,cv::COLOR_BGR2BGRA);item.opaque_bgr=decoded;
    } else if(decoded.channels()==1) {
        cv::cvtColor(decoded,item.bitmap,cv::COLOR_GRAY2BGRA);
        cv::cvtColor(decoded,item.opaque_bgr,cv::COLOR_GRAY2BGR);
    }
    else return 400;
    return 200;
}
int apply(const char *data,size_t length,double now,GMutex *publication_mutex=nullptr) {
    if(length>max_body)return 413;
    if(!data || !length || !std::isfinite(now) || now<0)return 400;
    std::unique_ptr<json_tokener,decltype(&json_tokener_free)> parser(json_tokener_new(),&json_tokener_free);
    std::unique_ptr<json_object,decltype(&json_object_put)> root(
        json_tokener_parse_ex(parser.get(),data,static_cast<int>(length)),&json_object_put);
    auto end=json_tokener_get_parse_end(parser.get());
    while(end<length && g_ascii_isspace(data[end]))end++;
    if(json_tokener_get_error(parser.get())!=json_tokener_success || end!=length || !root ||
       !json_object_is_type(root.get(),json_type_object))return 400;
    json_object *control=nullptr;
    if(json_object_object_get_ex(root.get(),"scene",&control)) {
        if(json_object_object_length(root.get())!=1 || !json_object_is_type(control,json_type_object) ||
           json_object_object_length(control)!=2)return 400;
        Scene next;
        if(!string_value(control,"mode",next.mode) || (next.mode!="mosaic" && next.mode!="ha-focus"))return 400;
        json_object *only=nullptr;
        if(!json_object_object_get_ex(control,"only",&only) || !json_object_is_type(only,json_type_array) ||
           json_object_array_length(only)>max_items)return 400;
        for(size_t i=0;i<json_object_array_length(only);i++) {
            auto *id=json_object_array_get_idx(only,i);
            if(!json_object_is_type(id,json_type_string))return 400;
            std::string value(json_object_get_string(id),json_object_get_string_len(id));
            if(value.empty() || value.size()>32)return 400;
            for(const auto ch:value)if(!g_ascii_isalnum(ch) && ch!='_' && ch!='-')return 400;
            if(std::find(next.only.begin(),next.only.end(),value)!=next.only.end())return 400;
            next.only.push_back(value);
        }
        PublicationLock publication(publication_mutex);
        std::lock_guard<std::mutex> lock(guard);publication.changed();scene=std::move(next);return 200;
    }
    if(json_object_object_get_ex(root.get(),"style",&control)) {
        if(json_object_object_length(root.get())!=1 || !json_object_is_type(control,json_type_object))return 400;
        std::string id;Style next;
        if(!string_value(control,"id",id) || id.empty() || id.size()>32)return 400;
        for(const auto ch:id)if(!g_ascii_isalnum(ch) && ch!='_' && ch!='-')return 400;
        json_object *reset=nullptr;
        if(json_object_object_get_ex(control,"reset",&reset)) {
            if(json_object_object_length(control)!=2 || !json_object_is_type(reset,json_type_boolean) || !json_object_get_boolean(reset))return 400;
            PublicationLock publication(publication_mutex);
            std::lock_guard<std::mutex> lock(guard);
            auto replacement_items=items;auto replacement_styles=styles;replacement_styles.erase(id);
            for(auto &item:replacement_items)if(item->id==id) {
                auto replacement=std::make_shared<Overlay>(*item);replacement->z=0;replacement->opacity=1;item=replacement;break;
            }
            publication.changed();styles.swap(replacement_styles);items.swap(replacement_items);
            return 200;
        }
        if(json_object_object_length(control)!=3 || !integer(control,"z",-1000,1000,next.z))return 400;
        json_object *opacity=nullptr;
        if(!json_object_object_get_ex(control,"opacity",&opacity) ||
           (!json_object_is_type(opacity,json_type_int) && !json_object_is_type(opacity,json_type_double)))return 400;
        next.opacity=json_object_get_double(opacity);
        if(!std::isfinite(next.opacity) || next.opacity<0 || next.opacity>1)return 400;
        PublicationLock publication(publication_mutex);
        std::lock_guard<std::mutex> lock(guard);
        if(!styles.count(id) && styles.size()>=max_items)return 409;
        auto replacement_styles=styles;auto replacement_items=items;
        replacement_styles[id]=next;
        for(auto &item:replacement_items)if(item->id==id) {
            auto replacement=std::make_shared<Overlay>(*item);replacement->z=next.z;replacement->opacity=next.opacity;
            item=replacement;break;
        }
        publication.changed();styles.swap(replacement_styles);items.swap(replacement_items);
        return 200;
    }
    auto next=std::make_shared<Overlay>();
    if(!string_value(root.get(),"id",next->id) || next->id.empty() || next->id.size()>32)return 400;
    for(const auto ch:next->id)if(!g_ascii_isalnum(ch) && ch!='_' && ch!='-')return 400;
    json_object *value=nullptr;
    if(json_object_object_get_ex(root.get(),"remove",&value)) {
        if(!json_object_is_type(value,json_type_boolean) || !json_object_get_boolean(value))return 400;
        PublicationLock publication(publication_mutex);
        std::lock_guard<std::mutex> lock(guard);
        expire(now);
        publication.changed();
        items.erase(std::remove_if(items.begin(),items.end(),[&next](const Item &item) {
            return item->id==next->id;
        }),items.end());
        return 200;
    }
    if(!integer(root.get(),"x",0,1919,next->x) || !integer(root.get(),"y",0,1079,next->y))return 400;
    if(json_object_object_get_ex(root.get(),"text",&value)) {
        if(!string_value(root.get(),"text",next->text) || next->text.size()>160)return 400;
        for(const auto ch:next->text)if(static_cast<unsigned char>(ch)<32 || static_cast<unsigned char>(ch)>126)return 400;
    }
    const bool has_png=json_object_object_get_ex(root.get(),"png",&value);
    if(has_png && !string_value(root.get(),"png",next->png))return 400;
    const bool has_jpeg=json_object_object_get_ex(root.get(),"jpeg",&value);
    if(has_jpeg && (has_png || !string_value(root.get(),"jpeg",next->jpeg)))return 400;
    if(next->text.empty() && next->png.empty() && next->jpeg.empty())return 400;
    if(json_object_object_get_ex(root.get(),"z",&value) && !integer(root.get(),"z",-1000,1000,next->z))return 400;
    if(json_object_object_get_ex(root.get(),"opacity",&value)) {
        if(!json_object_is_type(value,json_type_int) && !json_object_is_type(value,json_type_double))return 400;
        next->opacity=json_object_get_double(value);
        if(!std::isfinite(next->opacity) || next->opacity<0 || next->opacity>1)return 400;
    }
    double duration=5;
    if(json_object_object_get_ex(root.get(),"duration",&value)) {
        if(!json_object_is_type(value,json_type_int) && !json_object_is_type(value,json_type_double))return 400;
        duration=json_object_get_double(value);
        if(!std::isfinite(duration) || duration<0 || duration>86400)return 400;
    }
    next->expires=duration>0 ? now+duration:0;
    if(!std::isfinite(next->expires))return 400;
    if(json_object_object_get_ex(root.get(),"color",&value)) {
        if(!json_object_is_type(value,json_type_array) || json_object_array_length(value)!=3)return 400;
        for(size_t i=0;i<3;i++) {
            auto channel=json_object_array_get_idx(value,i);
            if(!json_object_is_type(channel,json_type_int))return 400;
            const auto number=json_object_get_int64(channel);
            if(number<0 || number>255)return 400;
            next->color[2-i]=static_cast<double>(number);
        }
    }
    if(!next->png.empty() || !next->jpeg.empty()) {
        Item previous;
        {
            std::lock_guard<std::mutex> lock(guard);
            for(const auto &item:items)if(item->id==next->id && item->png==next->png && item->jpeg==next->jpeg)previous=item;
        }
        if(previous) {next->bitmap=previous->bitmap;next->opaque_bgr=previous->opaque_bgr;}
        else {const auto status=bitmap(*next);if(status!=200)return status;}
    }
    PublicationLock publication(publication_mutex);
    std::lock_guard<std::mutex> lock(guard);
    expire(now);
    const auto style=styles.find(next->id);
    if(style!=styles.end()) {next->z=style->second.z;next->opacity=style->second.opacity;}
    for(auto &item:items)if(item->id==next->id) {publication.changed();item=next;return 200;}
    if(items.size()>=max_items)return 409;
    auto replacement=items;replacement.push_back(next);
    publication.changed();items.swap(replacement);return 200;
}
struct OcclusionPlan {
    cv::Mat opaque;
    std::vector<cv::Rect> clipped;
    std::vector<size_t> visible;
    std::vector<bool> text_visible;
};
unsigned effective_alpha(unsigned alpha,double opacity) {
    return static_cast<unsigned>(std::lround(alpha*opacity));
}
cv::Rect text_bounds(const Overlay &item,int x,cv::Size output) {
    if(item.text.empty() || item.opacity==0)return {};
    int descent=0;const auto size=cv::getTextSize(item.text,cv::FONT_HERSHEY_SIMPLEX,.7,4,&descent);
    return cv::Rect(x-4,item.y+22-size.height-4,size.width+8,size.height+descent+8)&cv::Rect(0,0,output.width,output.height);
}
OcclusionPlan plan_occlusion(const std::vector<Item> &layers,cv::Size output) {
    OcclusionPlan plan;
    bool intersects=false;
    for(const auto &item:layers) {
        auto rect=cv::Rect(item->x,item->y,item->bitmap.cols,item->bitmap.rows)&cv::Rect(0,0,output.width,output.height);
        for(const auto &higher:plan.clipped)if((higher&rect).area()>0)intersects=true;
        plan.clipped.push_back(rect);plan.visible.push_back(item->opacity>0 ? rect.area():0);
        plan.text_visible.push_back(!text_bounds(*item,item->x+(item->bitmap.empty() ? 0:item->bitmap.cols+8),output).empty());
    }
    for(size_t i=0;i<layers.size();i++) {
        const auto &item=layers[i];const auto bounds=text_bounds(*item,item->x+(item->bitmap.empty() ? 0:item->bitmap.cols+8),output);
        for(size_t higher=i+1;higher<layers.size();higher++)if((bounds&plan.clipped[higher]).area()>0)intersects=true;
    }
    if(!intersects)return plan;
    plan.opaque=cv::Mat::zeros(output,CV_8UC1);
    for(size_t n=layers.size();n>0;n--) {
        const size_t i=n-1;const auto &item=layers[i];const auto &rect=plan.clipped[i];
        if(!rect.area() || item->opacity==0)continue;
        if(item->opacity==1 && !item->opaque_bgr.empty()) {
            auto covered=plan.opaque(rect);
            plan.visible[i]-=cv::countNonZero(covered);
            covered.setTo(static_cast<unsigned char>(i+1),covered==0);
            continue;
        }
        for(int y=0;y<rect.height;y++) {
            const auto *src=item->bitmap.ptr<cv::Vec4b>(y+rect.y-item->y)+(rect.x-item->x);
            auto *covered=plan.opaque.ptr<unsigned char>(y+rect.y)+rect.x;
            for(int x=0;x<rect.width;x++) {
                if(covered[x])plan.visible[i]--;
                else if(effective_alpha(src[x][3],item->opacity)==255)covered[x]=static_cast<unsigned char>(i+1);
            }
        }
    }
    for(size_t i=0;i<layers.size();i++) {
        const auto &item=layers[i];const auto bounds=text_bounds(*item,item->x+(item->bitmap.empty() ? 0:item->bitmap.cols+8),output);
        bool visible=false;
        for(int y=0;y<bounds.height && !visible;y++) {
            const auto *covered=plan.opaque.ptr<unsigned char>(bounds.y+y)+bounds.x;
            for(int x=0;x<bounds.width;x++)if(covered[x]<=i+1) {visible=true;break;}
        }
        plan.text_visible[i]=visible;
    }
    return plan;
}
void draw_text(cv::Mat &image,const Overlay &item,int x) {
    if(item.text.empty() || item.opacity==0)return;
    const cv::Point baseline(x,item.y+22);
    if(item.opacity==1) {
        cv::putText(image,item.text,baseline,cv::FONT_HERSHEY_SIMPLEX,.7,{0,0,0},4,cv::LINE_AA);
        cv::putText(image,item.text,baseline,cv::FONT_HERSHEY_SIMPLEX,.7,item.color,2,cv::LINE_AA);
        return;
    }
    const auto bounds=text_bounds(item,x,image.size());
    if(bounds.empty())return;
    auto target=image(bounds);auto rendered=target.clone();const auto local=baseline-bounds.tl();
    cv::putText(rendered,item.text,local,cv::FONT_HERSHEY_SIMPLEX,.7,{0,0,0},4,cv::LINE_AA);
    cv::putText(rendered,item.text,local,cv::FONT_HERSHEY_SIMPLEX,.7,item.color,2,cv::LINE_AA);
    const auto alpha=effective_alpha(255,item.opacity);
    for(int y=0;y<bounds.height;y++) {
        auto *dst=target.ptr<cv::Vec3b>(y);const auto *src=rendered.ptr<cv::Vec3b>(y);
        for(int x0=0;x0<bounds.width;x0++)for(int c=0;c<3;c++)
            dst[x0][c]=static_cast<unsigned char>((src[x0][c]*alpha+dst[x0][c]*(255-alpha)+127)/255);
    }
}
void focus_background(cv::Mat &image) {
    // shortcut: this installed scene layout is1080p; retain normal video for other output sizes.
    if(image.cols!=1920 || image.rows!=1080)return;
    const auto background=image.clone();image.setTo(cv::Scalar(16,18,24));
    for(int i=0;i<4;i++) {
        const auto input=cv::Rect(i%2*960,i/2*540,960,540);
        const auto output=cv::Rect(1576,120+i*210,320,180);
        cv::resize(background(input),image(output),output.size(),0,0,cv::INTER_AREA);
    }
}

}

extern "C" int image_overlay_apply(const char *data,size_t length,double now,char *error,size_t size) {
    int status=400;
    try {status=apply(data,length,now);}
    catch(const std::bad_alloc &) {status=413;}
    catch(const std::exception &) {status=400;}
    const char *message=status==200 ? "":status==413 ? "Overlay too large":status==409 ? "Overlay capacity reached":"Invalid overlay";
    if(error && size)g_strlcpy(error,message,size);
    return status;
}

extern "C" int image_overlay_apply_serialized(const char *data,size_t length,double now,
                                               char *error,size_t size,void *publication_mutex) {
    int status=400;
    try {status=apply(data,length,now,static_cast<GMutex*>(publication_mutex));}
    catch(const std::bad_alloc &) {status=413;}
    catch(const std::exception &) {status=400;}
    const char *message=status==200 ? "":status==413 ? "Overlay too large":
        status==409 ? "Overlay capacity reached":"Invalid overlay";
    if(error && size)g_strlcpy(error,message,size);
    return status;
}

ImageOverlayBaseAdmission image_overlay_base_admission(unsigned plates,double at) {
    std::lock_guard<std::mutex> lock(guard);
    expire(at);
    ImageOverlayBaseAdmission result{0,0,false};
    for(const auto &item:items) {
        if(item->id=="studio-objects")continue;
        result.used_slots++;
        const bool selected=scene.only.empty() ||
            std::find(scene.only.begin(),scene.only.end(),item->id)!=scene.only.end();
        if(selected && item->opacity>0 && (!item->bitmap.empty() || !item->text.empty()))
            result.unmanaged_visible_count++;
    }
    const auto style=styles.find("studio-objects");
    const bool opaque=style==styles.end() || style->second.opacity==1;
    const bool selected=scene.only.empty() ||
        std::find(scene.only.begin(),scene.only.end(),"studio-objects")!=scene.only.end();
    result.available=scene.mode=="mosaic" && selected && opaque &&
        result.unmanaged_visible_count==0 && plates<=max_items && result.used_slots<=max_items-plates;
    return result;
}

void image_overlay_retire_studio_canvas(void) {
    std::lock_guard<std::mutex> lock(guard);
    items.erase(std::remove_if(items.begin(),items.end(),[](const Item &item) {
        return item->id=="studio-objects";
    }),items.end());
}

void image_overlay_commit_studio_canvas(const cv::Mat &pixels,const unsigned char *jpeg,
                                       size_t length,double at,double expires) {
    if(pixels.type()!=CV_8UC3 || pixels.cols!=1920 || pixels.rows!=1080 || !jpeg ||
       !length || length>max_image || !std::isfinite(at) || !std::isfinite(expires) || expires<=at)
        throw std::runtime_error("Invalid prepared Studio fallback");
    auto next=std::make_shared<Overlay>();
    next->id="studio-objects";next->z=-1000;next->expires=expires;
    next->opaque_bgr=pixels;
    cv::cvtColor(pixels,next->bitmap,cv::COLOR_BGR2BGRA);
    std::unique_ptr<gchar,decltype(&g_free)> encoded(g_base64_encode(jpeg,length),&g_free);
    if(!encoded)throw std::bad_alloc();
    next->jpeg=encoded.get();
    std::lock_guard<std::mutex> lock(guard);
    auto replacement=items;
    replacement.erase(std::remove_if(replacement.begin(),replacement.end(),[](const Item &item) {
        return item->id=="studio-objects";
    }),replacement.end());
    if(replacement.size()>=max_items)throw std::runtime_error("Studio fallback exceeds item capacity");
    replacement.push_back(next);
    // All allocations and validation precede this sole noexcept mutation.
    items.swap(replacement);
}

extern "C" char *image_overlay_list(double now) {
    try {
        std::unique_ptr<json_object,decltype(&json_object_put)> list(json_object_new_array(),&json_object_put);
        std::lock_guard<std::mutex> lock(guard);
        expire(now);
        for(const auto &item:items) {
            auto row=json_object_new_object();
            json_object_object_add(row,"id",json_object_new_string(item->id.c_str()));
            json_object_object_add(row,"text",json_object_new_string(item->text.c_str()));
            json_object_object_add(row,"x",json_object_new_int(item->x));
            json_object_object_add(row,"y",json_object_new_int(item->y));
            json_object_object_add(row,"z",json_object_new_int(item->z));
            json_object_object_add(row,"opacity",json_object_new_double(item->opacity));
            json_object_object_add(row,"width",json_object_new_int(item->bitmap.cols));
            json_object_object_add(row,"height",json_object_new_int(item->bitmap.rows));
            json_object_object_add(row,"remaining_seconds",json_object_new_double(item->expires>0 ? std::max(0.0,item->expires-now):0));
            json_object_array_add(list.get(),row);
        }
        return g_strdup(json_object_to_json_string_ext(list.get(),JSON_C_TO_STRING_PLAIN));
    } catch(const std::exception &) {return g_strdup("[]");}
}

bool image_overlay_copy_full_jpeg(double now,unsigned char **out,size_t *length) {
    if(!out || !length)return false;
    *out=nullptr;*length=0;
    if(!std::isfinite(now) || now<0)return false;
    Item selected;
    {
        std::lock_guard<std::mutex> lock(guard);
        expire(now);
        if(scene.mode!="mosaic")return false;
        for(const auto &item:items) {
            if(!scene.only.empty() && std::find(scene.only.begin(),scene.only.end(),item->id)==scene.only.end())continue;
            // Be conservative: even an invisible or covered second item uses
            // the established draw path rather than adding ordering algebra.
            if(selected)return false;
            selected=item;
        }
        if(!selected || selected->jpeg.empty() || !selected->text.empty() ||
           selected->x!=0 || selected->y!=0 || selected->opacity!=1 ||
           selected->bitmap.cols!=1920 || selected->bitmap.rows!=1080 || selected->opaque_bgr.empty())return false;
    }
    // The shared immutable item survives removal, replacement and style edits.
    // Base64 was already canonical, bounded and decoded successfully at apply.
    gsize size=0;
    std::unique_ptr<guchar,decltype(&g_free)> bytes(g_base64_decode(selected->jpeg.c_str(),&size),&g_free);
    if(!bytes || !size || size>max_image)return false;
    auto *copy=static_cast<unsigned char*>(std::malloc(size));
    if(!copy)return false;
    std::memcpy(copy,bytes.get(),size);*out=copy;*length=size;return true;
}

void image_overlay_draw(cv::Mat &image,double now) {
    std::vector<Item> snapshot;Scene active;
    {
        std::lock_guard<std::mutex> lock(guard);
        expire(now);active=scene;
        for(const auto &item:items)
            if(active.only.empty() || std::find(active.only.begin(),active.only.end(),item->id)!=active.only.end())snapshot.push_back(item);
    }
    std::stable_sort(snapshot.begin(),snapshot.end(),[](const Item &left,const Item &right){return left->z<right->z;});
    if(active.mode=="ha-focus")focus_background(image);
    const auto plan=plan_occlusion(snapshot,image.size());
    for(size_t i=0;i<snapshot.size();i++) {
        const auto &item=snapshot[i];int text_x=item->x;
        if(!item->bitmap.empty()) {
            const auto &rect=plan.clipped[i];
            if(plan.visible[i] && item->opacity==1 && !item->opaque_bgr.empty()) {
                const auto source=item->opaque_bgr(cv::Rect(rect.x-item->x,rect.y-item->y,rect.width,rect.height));
                auto target=image(rect);
                if(plan.opaque.empty())source.copyTo(target);
                else source.copyTo(target,plan.opaque(rect)<=static_cast<int>(i+1));
            } else if(plan.visible[i])for(int y=0;y<rect.height;y++) {
                const auto *src=item->bitmap.ptr<cv::Vec4b>(y+rect.y-item->y)+(rect.x-item->x);
                auto *dst=image.ptr<cv::Vec3b>(y+rect.y)+rect.x;
                const auto *covered=plan.opaque.empty() ? nullptr:plan.opaque.ptr<unsigned char>(y+rect.y)+rect.x;
                for(int x=0;x<rect.width;x++) {
                    if(covered && covered[x]>i+1)continue;
                    const unsigned alpha=effective_alpha(src[x][3],item->opacity);
                    if(!alpha)continue;
                    for(int c=0;c<3;c++)dst[x][c]=static_cast<unsigned char>((src[x][c]*alpha+dst[x][c]*(255-alpha)+127)/255);
                }
            }
            text_x+=item->bitmap.cols+8;
        }
        if(plan.text_visible[i])draw_text(image,*item,text_x);
    }
}
