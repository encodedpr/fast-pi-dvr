#include "studio_base.h"
#include "image_overlay.h"
#include <glib.h>
#include <json-c/json.h>
#include <opencv2/imgcodecs.hpp>
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Identity=std::array<char,33>;
struct Plate {int x=0,y=0;cv::Mat pixels;};
struct Plan {
    Identity instance{},owner{};
    uint64_t generation=0,epoch=0;
    unsigned profile=0;
    double expires=0;
    std::vector<Plate> plates;
};
struct Owner {Identity id{};uint64_t generation=0,age=0;bool used=false;};
std::mutex plan_mutex;
Identity instance_id{};
std::shared_ptr<const Plan> current_plan;
std::array<Owner,32> owners{};
uint64_t native_revision=0,owner_age=0;
std::array<char,96> last_error{};
Identity last_owner{};
uint64_t last_generation=0;

struct Failure:std::runtime_error {int status;Failure(const char *message,int code):std::runtime_error(message),status(code) {}};
void fail(const char *message,int code=400) {throw Failure(message,code);}
void set_error(char *out,size_t size,const char *message) {
    if(!out||!size)return;
    size_t at=0;
    while(message[at]&&at+1<size) {const unsigned char c=message[at];out[at]=(c>=32&&c<127)?static_cast<char>(c):'?';at++;}
    out[at]=0;
}
bool lower_hex(const std::string &value,size_t count) {
    return value.size()==count && std::all_of(value.begin(),value.end(),[](char c) {
        return (c>='0'&&c<='9') || (c>='a'&&c<='f');
    });
}
bool same(const Identity &a,const Identity &b) {return a==b;}
Identity identity(const std::string &value) {
    if(!lower_hex(value,32))fail("invalid identity");
    Identity result{};std::copy(value.begin(),value.end(),result.begin());return result;
}
std::string string_field(json_object *root,const char *key) {
    json_object *value=nullptr;
    if(!json_object_object_get_ex(root,key,&value) || !json_object_is_type(value,json_type_string))fail("missing or invalid string");
    std::string result(json_object_get_string(value),json_object_get_string_len(value));
    if(result.find('\0')!=std::string::npos)fail("embedded null");
    return result;
}
uint64_t decimal(json_object *root,const char *key) {
    const auto value=string_field(root,key);
    if(value.empty() || (value.size()>1 && value[0]=='0'))fail("noncanonical decimal");
    uint64_t number=0;
    for(char c:value) {
        if(c<'0'||c>'9'||number>(UINT64_MAX-static_cast<unsigned>(c-'0'))/10)fail("invalid decimal");
        number=number*10+static_cast<unsigned>(c-'0');
    }
    return number;
}
int integer(json_object *root,const char *key,int low,int high) {
    json_object *value=nullptr;
    if(!json_object_object_get_ex(root,key,&value) || !json_object_is_type(value,json_type_int))fail("missing or invalid integer");
    const auto number=json_object_get_int64(value);
    if(number<low || number>high)fail("integer outside bounds");
    return static_cast<int>(number);
}
void keys(json_object *object,std::initializer_list<const char*> allowed) {
    if(!json_object_is_type(object,json_type_object))fail("object required");
    json_object_object_foreach(object,key,value) {
        (void)value;
        if(std::none_of(allowed.begin(),allowed.end(),[key](const char *s){return std::strcmp(s,key)==0;}))fail("unknown field");
    }
}

/* json-c accepts duplicate keys. Inspect decoded object keys before constructing
 * the request, including differently escaped spellings of the same key. */
class UniqueKeys {
    const char *data;size_t size,pos=0;
    void space() {while(pos<size && (data[pos]==' '||data[pos]=='\r'||data[pos]=='\n'||data[pos]=='\t'))pos++;}
    std::string quoted() {
        const size_t begin=pos++;
        while(pos<size) {
            if(data[pos]=='\\') {pos+=2;continue;}
            if(data[pos++]=='"') {
                const auto token=std::string(data+begin,pos-begin);
                std::unique_ptr<json_object,decltype(&json_object_put)> value(json_tokener_parse(token.c_str()),&json_object_put);
                if(!value)fail("invalid string");
                return std::string(json_object_get_string(value.get()),json_object_get_string_len(value.get()));
            }
        }
        fail("unterminated string");return {};
    }
    void value(unsigned depth) {
        if(depth>16)fail("JSON nesting limit");
        space();if(pos>=size)fail("missing JSON value");
        if(data[pos]=='"') {(void)quoted();return;}
        if(data[pos]=='{' || data[pos]=='[') {
            const bool object=data[pos++]=='{';const char end=object?'}':']';
            std::set<std::string> found;space();
            if(pos<size && data[pos]==end) {pos++;return;}
            for(;;) {
                space();
                if(object) {
                    if(pos>=size || data[pos]!='"')fail("object key required");
                    if(!found.insert(quoted()).second)fail("duplicate field");
                    space();if(pos>=size || data[pos++]!=':')fail("missing colon");
                }
                value(depth+1);space();if(pos>=size)fail("unfinished JSON");
                const char c=data[pos++];if(c==end)return;if(c!=',')fail("invalid JSON separator");
            }
        }
        while(pos<size && data[pos]!=',' && data[pos]!=']' && data[pos]!='}' && data[pos]!=' ' && data[pos]!='\r' && data[pos]!='\n' && data[pos]!='\t')pos++;
    }
public:
    UniqueKeys(const char *input,size_t length):data(input),size(length) {}
    void check() {value(0);space();if(pos!=size)fail("trailing JSON");}
};
std::vector<unsigned char> base64(const std::string &value,size_t limit) {
    if(value.size()>4*((limit+2)/3))fail("base64 size",413);
    if(value.empty()||value.size()%4)fail("base64 size");
    gsize length=0;
    std::unique_ptr<guchar,decltype(&g_free)> decoded(g_base64_decode(value.c_str(),&length),&g_free);
    if(length>limit)fail("decoded size",413);
    if(!decoded || !length)fail("decoded size");
    std::unique_ptr<gchar,decltype(&g_free)> canonical(g_base64_encode(decoded.get(),length),&g_free);
    if(!canonical || value!=canonical.get())fail("noncanonical base64");
    return {decoded.get(),decoded.get()+length};
}
uint32_t be32(const unsigned char *p) {
    return (static_cast<uint32_t>(p[0])<<24)|(static_cast<uint32_t>(p[1])<<16)|(static_cast<uint32_t>(p[2])<<8)|p[3];
}
cv::Mat png(const std::vector<unsigned char> &bytes,int width,int height) {
    static const unsigned char magic[]={137,80,78,71,13,10,26,10};
    if(bytes.size()<33 || std::memcmp(bytes.data(),magic,8))fail("invalid PNG signature");
    size_t pos=8;bool ihdr=false,idat=false,ended=false,after_idat=false;
    while(pos<bytes.size()) {
        if(bytes.size()-pos<12)fail("truncated PNG chunk");
        const size_t length=be32(bytes.data()+pos);
        if(length>bytes.size()-pos-12)fail("PNG chunk bounds");
        const auto *kind=bytes.data()+pos+4,*payload=kind+4;
        for(unsigned i=0;i<4;i++)if(!((kind[i]>='A'&&kind[i]<='Z')||(kind[i]>='a'&&kind[i]<='z')))fail("PNG chunk type");
        if(kind[2]&32)fail("PNG reserved chunk bit");
        if(crc32(0,kind,static_cast<uInt>(length+4))!=be32(payload+length))fail("PNG CRC");
        if(!std::memcmp(kind,"IHDR",4)) {
            if(ihdr||pos!=8||length!=13||be32(payload)!=static_cast<unsigned>(width)||be32(payload+4)!=static_cast<unsigned>(height)||
               payload[8]!=8||payload[9]!=6||payload[10]||payload[11]||payload[12])fail("PNG must be noninterlaced RGBA8");
            ihdr=true;
        } else if(!std::memcmp(kind,"IDAT",4)) {
            if(!ihdr||after_idat)fail("PNG IDAT order");
            idat=true;
        } else if(!std::memcmp(kind,"IEND",4)) {
            if(!idat||length || pos+12!=bytes.size())fail("PNG IEND");
            ended=true;
        } else {
            if(!ihdr || !(kind[0]&32) || !std::memcmp(kind,"acTL",4)||!std::memcmp(kind,"fcTL",4)||!std::memcmp(kind,"fdAT",4))fail("unsupported PNG chunk");
            if(idat)after_idat=true;
        }
        pos+=length+12;
    }
    if(!ended)fail("missing PNG IEND");
    cv::Mat result=cv::imdecode(bytes,cv::IMREAD_UNCHANGED);
    if(result.rows!=height||result.cols!=width||result.type()!=CV_8UC4)fail("PNG decode failed");
    return result;
}

bool q90_jpeg(const std::vector<unsigned char> &b) {
    static const unsigned char luma[]={16,11,10,16,24,40,51,61,12,12,14,19,26,58,60,55,14,13,16,24,40,57,69,56,14,17,22,29,51,87,80,62,18,22,37,56,68,109,103,77,24,35,55,64,81,104,113,92,49,64,78,87,103,121,120,101,72,92,95,98,112,100,103,99};
    static const unsigned char chroma[]={17,18,24,47,99,99,99,99,18,21,26,66,99,99,99,99,24,26,56,99,99,99,99,99,47,66,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99,99};
    static const unsigned zig[]={0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63};
    if(b.size()<4||b[0]!=255||b[1]!=216)return false;
    size_t pos=2;bool jfif=false,sof=false;unsigned tables=0;
    while(pos<b.size()) {
        if(b[pos++]!=255)return false;
        while(pos<b.size()&&b[pos]==255)pos++;
        if(pos>=b.size())return false;
        const unsigned marker=b[pos++];
        if(b.size()-pos<2)return false;
        const size_t length=(static_cast<unsigned>(b[pos])<<8)|b[pos+1];
        if(length<2||length>b.size()-pos)return false;
        const auto *d=b.data()+pos+2;
        if(marker==0xe0) {
            if(jfif||length!=16||std::memcmp(d,"JFIF\0",5)||d[5]!=1||d[6]>2||d[7]>2||!(d[8]||d[9])||d[8]!=d[10]||d[9]!=d[11]||d[12]||d[13])return false;
            jfif=true;
        } else if(marker==0xdb) {
            size_t at=0;
            while(at<length-2) {
                if(length-2-at<65||d[at]>1)return false;
                const unsigned table=d[at++];
                if(tables&(1u<<table))return false;
                const auto *standard=table?chroma:luma;
                for(unsigned i=0;i<64;i++)if(d[at+i]!=std::max(1u,(standard[zig[i]]*20u+50u)/100u))return false;
                at+=64;tables|=1u<<table;
            }
        } else if(marker==0xc0) {
            if(sof||length!=17||d[0]!=8||d[1]!=4||d[2]!=56||d[3]!=7||d[4]!=128||d[5]!=3||
               d[6]!=1||d[7]!=0x22||d[8]!=0||d[9]!=2||d[10]!=0x11||d[11]!=1||d[12]!=3||d[13]!=0x11||d[14]!=1)return false;
            sof=true;
        } else if(marker==0xda) {
            if(!jfif||!sof||tables!=3||length!=12||d[0]!=3||d[1]!=1||d[3]!=2||d[5]!=3||d[7]||d[8]!=63||d[9])return false;
            pos+=length;
            while(pos<b.size()) {
                if(b[pos++]!=255)continue;
                while(pos<b.size()&&b[pos]==255)pos++;
                if(pos>=b.size())return false;
                const unsigned scan=b[pos++];
                if(scan==0||(scan>=0xd0&&scan<=0xd7))continue;
                return scan==0xd9&&pos==b.size();
            }
            return false;
        } else if(marker!=0xc4 && marker!=0xdd)return false;
        pos+=length;
    }
    return false;
}
bool alive(const std::shared_ptr<const Plan> &plan,double now) {return plan&&std::isfinite(now)&&now<plan->expires;}
size_t owner_slot(const Identity &id) {
    size_t oldest=0;uint64_t age=UINT64_MAX;
    for(size_t i=0;i<owners.size();i++)if(owners[i].used&&same(owners[i].id,id))return i;
    for(size_t i=0;i<owners.size();i++) {
        if(!owners[i].used)return i;
        if((!current_plan||!same(owners[i].id,current_plan->owner))&&owners[i].age<age) {oldest=i;age=owners[i].age;}
    }
    return oldest;
}
}

struct StudioBaseRequest {
    bool apply=false;
    Identity instance{},owner{};
    uint64_t generation=0,revision=0,epoch=0;
    unsigned lease=0,fallback_lease=0;
    std::shared_ptr<Plan> plan;
    std::vector<unsigned char> fallback;
    cv::Mat fallback_pixels;
};
struct StudioBaseSnapshot {std::shared_ptr<const Plan> plan;};

extern "C" void studio_base_initialize(const char *instance) {
    std::lock_guard<std::mutex> lock(plan_mutex);
    instance_id={};if(instance&&lower_hex(instance,32))std::memcpy(instance_id.data(),instance,32);
    current_plan.reset();owners={};native_revision=owner_age=last_generation=0;last_error={};last_owner={};
}
extern "C" int studio_base_prepare(const char *body,size_t length,StudioBaseRequest **out,char *error,size_t error_size) {
    if(out)*out=nullptr;
    try {
        if(length>STUDIO_BASE_MAX_BODY)fail("body bounds",413);
        if(!out||!body||!length||std::memchr(body,0,length))fail("invalid body");
        UniqueKeys(body,length).check();
        std::unique_ptr<json_tokener,decltype(&json_tokener_free)> tok(json_tokener_new_ex(16),&json_tokener_free);
        if(!tok)throw std::bad_alloc();
        json_tokener_set_flags(tok.get(),JSON_TOKENER_STRICT|JSON_TOKENER_VALIDATE_UTF8);
        std::unique_ptr<json_object,decltype(&json_object_put)> root(json_tokener_parse_ex(tok.get(),body,static_cast<int>(length)),&json_object_put);
        if(json_tokener_get_error(tok.get())!=json_tokener_success||!root||!json_object_is_type(root.get(),json_type_object))fail("invalid JSON");
        auto result=std::make_unique<StudioBaseRequest>();
        const auto op=string_field(root.get(),"op");result->apply=op=="apply";
        if(!result->apply&&op!="exit")fail("invalid operation");
        if(string_field(root.get(),"api")!=STUDIO_BASE_API)fail("invalid API");
        result->instance=identity(string_field(root.get(),"instance"));result->owner=identity(string_field(root.get(),"owner"));
        result->generation=decimal(root.get(),"generation");result->revision=decimal(root.get(),"expected_revision");
        if(!result->generation)fail("generation must be positive");
        if(result->apply) {
            keys(root.get(),{"api","op","instance","owner","generation","expected_revision","capture_epoch","profile","lease_ms","plates"});
            result->epoch=decimal(root.get(),"capture_epoch");
            result->lease=integer(root.get(),"lease_ms",STUDIO_BASE_MIN_LEASE_MS,STUDIO_BASE_MAX_LEASE_MS);
            result->plan=std::make_shared<Plan>();auto &plan=*result->plan;
            plan.instance=result->instance;plan.owner=result->owner;plan.generation=result->generation;plan.epoch=result->epoch;
            plan.profile=integer(root.get(),"profile",0,7);
            json_object *plates=nullptr;
            if(!json_object_object_get_ex(root.get(),"plates",&plates)||!json_object_is_type(plates,json_type_array)||json_object_array_length(plates)>STUDIO_BASE_MAX_PLATES)fail("invalid plates");
            std::set<std::string> ids;size_t pixels=0;
            for(size_t i=0;i<json_object_array_length(plates);i++) {
                auto *plate=json_object_array_get_idx(plates,i);keys(plate,{"id","x","y","width","height","png"});
                const auto id=string_field(plate,"id");
                if(id.size()!=30||id.compare(0,10,"studio-nb-")||!lower_hex(id.substr(10),20)||!ids.insert(id).second)fail("invalid plate ID");
                const int width=integer(plate,"width",1,STUDIO_BASE_WIDTH),height=integer(plate,"height",1,STUDIO_BASE_HEIGHT);
                const int x=integer(plate,"x",-STUDIO_BASE_WIDTH+1,STUDIO_BASE_WIDTH-1),y=integer(plate,"y",-STUDIO_BASE_HEIGHT+1,STUDIO_BASE_HEIGHT-1);
                if(x+width<=0||y+height<=0)fail("plate outside canvas");
                pixels+=static_cast<size_t>(width)*height;if(pixels>STUDIO_BASE_MAX_PIXELS)fail("plate pixel budget",413);
                const auto bytes=base64(string_field(plate,"png"),STUDIO_BASE_MAX_PNG);
                plan.plates.push_back({x,y,png(bytes,width,height)});
            }
        } else {
            keys(root.get(),{"api","op","instance","owner","generation","expected_revision","fallback"});
            json_object *fallback=nullptr;
            if(json_object_object_get_ex(root.get(),"fallback",&fallback)) {
                keys(fallback,{"jpeg","ttl_ms"});
                result->fallback_lease=integer(fallback,"ttl_ms",STUDIO_BASE_MIN_LEASE_MS,STUDIO_BASE_MAX_LEASE_MS);
                result->fallback=base64(string_field(fallback,"jpeg"),STUDIO_BASE_MAX_JPEG);
                if(!q90_jpeg(result->fallback))fail("fallback must be full-canvas baseline JFIF Q90 420");
                result->fallback_pixels=cv::imdecode(result->fallback,cv::IMREAD_COLOR);
                if(result->fallback_pixels.cols!=STUDIO_BASE_WIDTH||result->fallback_pixels.rows!=STUDIO_BASE_HEIGHT||result->fallback_pixels.type()!=CV_8UC3)fail("fallback decode failed");
            }
        }
        *out=result.release();set_error(error,error_size,"");return 200;
    } catch(const Failure &e) {set_error(error,error_size,e.what());return e.status;}
      catch(const std::bad_alloc &) {set_error(error,error_size,"allocation failed");return 413;}
      catch(const std::exception &e) {set_error(error,error_size,e.what());return 400;}
}
extern "C" int studio_base_commit(StudioBaseRequest *request,double now,uint64_t epoch,bool source_available,char *error,size_t error_size) {
    try {
        if(!request||!std::isfinite(now))fail("invalid transaction");
        size_t slot=0;
        {
            std::lock_guard<std::mutex> lock(plan_mutex);
            if(!same(request->instance,instance_id))fail("instance mismatch",409);
            if(native_revision==UINT64_MAX||request->revision!=native_revision)fail("revision conflict",409);
            if(alive(current_plan,now)&&!same(current_plan->owner,request->owner))fail("owner conflict",409);
            slot=owner_slot(request->owner);
            if(owners[slot].used&&same(owners[slot].id,request->owner)&&request->generation<=owners[slot].generation)fail("generation replay",409);
            if(request->apply&&!source_available)fail("source unavailable",503);
            if(request->apply&&request->epoch!=epoch)fail("capture epoch mismatch",409);
        }
        if(request->apply) {
            const auto admission=image_overlay_base_admission(static_cast<unsigned>(request->plan->plates.size()),now);
            if(!admission.available||admission.unmanaged_visible_count||admission.used_slots+request->plan->plates.size()>STUDIO_BASE_MAX_PLATES)fail("overlay admission denied",409);
            request->plan->expires=now+request->lease/1000.0;
            image_overlay_retire_studio_canvas();
        } else if(!request->fallback.empty()) {
            try {
                image_overlay_commit_studio_canvas(request->fallback_pixels,request->fallback.data(),request->fallback.size(),now,now+request->fallback_lease/1000.0);
            } catch(const std::runtime_error &) {fail("fallback admission denied",409);}
        }
        /* Service publication lock excludes mutations here. All operations after
         * the image-map publication are fixed-size stores or noexcept moves. */
        {
            std::lock_guard<std::mutex> lock(plan_mutex);
            owners[slot]={request->owner,request->generation,++owner_age,true};
            last_owner=request->owner;last_generation=request->generation;
            if(request->apply)current_plan=std::move(request->plan);else current_plan.reset();
            native_revision++;last_error={};
        }
        set_error(error,error_size,"");return 200;
    } catch(const Failure &e) {set_error(error,error_size,e.what());return e.status;}
      catch(const std::bad_alloc &) {set_error(error,error_size,"allocation failed");return 413;}
      catch(const std::exception &e) {set_error(error,error_size,e.what());return 400;}
}
extern "C" void studio_base_request_free(StudioBaseRequest *request) {delete request;}
extern "C" void studio_base_expire(double now) {
    std::lock_guard<std::mutex> lock(plan_mutex);
    if(current_plan&&std::isfinite(now)&&now>=current_plan->expires) {
        current_plan.reset();if(native_revision!=UINT64_MAX)native_revision++;
        g_strlcpy(last_error.data(),"lease expired",last_error.size());
    }
}
extern "C" void studio_base_invalidate(const char *reason) {
    std::lock_guard<std::mutex> lock(plan_mutex);
    const bool was_active=static_cast<bool>(current_plan);
    current_plan.reset();if(native_revision!=UINT64_MAX)native_revision++;
    if(was_active)g_strlcpy(last_error.data(),reason?reason:"invalidated",last_error.size());
}
extern "C" uint64_t studio_base_revision(void) {std::lock_guard<std::mutex> lock(plan_mutex);return native_revision;}
extern "C" const char *studio_base_snapshot_owner(const StudioBaseSnapshot *snapshot) {
    return snapshot?snapshot->plan->owner.data():"";
}
extern "C" unsigned studio_base_demand(double now) {
    std::lock_guard<std::mutex> lock(plan_mutex);return alive(current_plan,now)?1u<<current_plan->profile:0;
}
extern "C" StudioBaseSnapshot *studio_base_acquire(double now,uint64_t epoch) {
    try {
        std::lock_guard<std::mutex> lock(plan_mutex);
        if(!alive(current_plan,now)||current_plan->epoch!=epoch)return nullptr;
        return new StudioBaseSnapshot{current_plan};
    } catch(const std::bad_alloc &) {return nullptr;}
}
extern "C" void studio_base_release(StudioBaseSnapshot *snapshot) {delete snapshot;}
extern "C" bool studio_base_snapshot_current(const StudioBaseSnapshot *snapshot,double now,uint64_t epoch) {
    std::lock_guard<std::mutex> lock(plan_mutex);
    return snapshot&&snapshot->plan==current_plan&&alive(current_plan,now)&&current_plan->epoch==epoch;
}
extern "C" unsigned studio_base_snapshot_profile(const StudioBaseSnapshot *snapshot) {return snapshot?snapshot->plan->profile:0;}
extern "C" uint64_t studio_base_snapshot_generation(const StudioBaseSnapshot *snapshot) {return snapshot?snapshot->plan->generation:0;}
extern "C" const char *studio_base_snapshot_instance(const StudioBaseSnapshot *snapshot) {return snapshot?snapshot->plan->instance.data():"";}
extern "C" char *studio_base_state(double now) {
    std::shared_ptr<const Plan> plan;Identity instance{},owner{};uint64_t revision=0,generation=0;std::array<char,96> error{};
    {std::lock_guard<std::mutex> lock(plan_mutex);plan=current_plan;instance=instance_id;owner=last_owner;generation=last_generation;revision=native_revision;error=last_error;}
    const bool active=alive(plan,now);
    const auto admission=image_overlay_base_admission(active?static_cast<unsigned>(plan->plates.size()):0,now);
    json_object *state=json_object_new_object();
    if(!state)return nullptr;
    json_object_object_add(state,"api",json_object_new_string(STUDIO_BASE_API));
    json_object_object_add(state,"instance",json_object_new_string(instance.data()));
    json_object_object_add(state,"revision",json_object_new_string(std::to_string(revision).c_str()));
    json_object_object_add(state,"active",json_object_new_boolean(active));
    json_object_object_add(state,"owner",owner[0]?json_object_new_string(owner.data()):nullptr);
    json_object_object_add(state,"generation",generation?json_object_new_string(std::to_string(generation).c_str()):nullptr);
    json_object_object_add(state,"profile",active?json_object_new_int(plan->profile):nullptr);
    json_object_object_add(state,"expires_in_ms",json_object_new_int(active?static_cast<int>(std::max(0.0,std::ceil((plan->expires-now)*1000))):0));
    json_object_object_add(state,"error",error[0]?json_object_new_string(error.data()):nullptr);
    json_object *caps=json_object_new_object();
    for(const auto &field:std::initializer_list<std::pair<const char*,int>>{
        {"width",STUDIO_BASE_WIDTH},{"height",STUDIO_BASE_HEIGHT},{"quality",90},{"subsampling",2},
        {"max_output_bytes",STUDIO_BASE_MAX_JPEG},{"max_plates",STUDIO_BASE_MAX_PLATES},
        {"max_body_bytes",STUDIO_BASE_MAX_BODY},{"max_plate_png_bytes",STUDIO_BASE_MAX_PNG},
        {"max_total_plate_pixels",STUDIO_BASE_MAX_PIXELS},{"lease_min_ms",STUDIO_BASE_MIN_LEASE_MS},
        {"lease_max_ms",STUDIO_BASE_MAX_LEASE_MS}})
        json_object_object_add(caps,field.first,json_object_new_int(field.second));
    json_object_object_add(state,"capabilities",caps);
    json_object *gate=json_object_new_object();
    json_object_object_add(gate,"used_slots",json_object_new_int(admission.used_slots));
    json_object_object_add(gate,"max_slots",json_object_new_int(STUDIO_BASE_MAX_PLATES));
    json_object_object_add(gate,"unmanaged_visible_count",json_object_new_int(admission.unmanaged_visible_count));
    json_object_object_add(gate,"available",json_object_new_boolean(admission.available));
    json_object_object_add(state,"admission",gate);
    char *result=g_strdup(json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN));json_object_put(state);return result;
}
void studio_base_draw(cv::Mat &image,const StudioBaseSnapshot *snapshot) {
    if(!snapshot||image.type()!=CV_8UC3||image.cols!=STUDIO_BASE_WIDTH||image.rows!=STUDIO_BASE_HEIGHT)return;
    for(const auto &plate:snapshot->plan->plates) {
        const int x0=std::max(0,plate.x),y0=std::max(0,plate.y);
        const int x1=std::min(image.cols,plate.x+plate.pixels.cols),y1=std::min(image.rows,plate.y+plate.pixels.rows);
        for(int y=y0;y<y1;y++) {
            auto *dst=image.ptr<cv::Vec3b>(y);const auto *src=plate.pixels.ptr<cv::Vec4b>(y-plate.y);
            for(int x=x0;x<x1;x++) {
                const auto &p=src[x-plate.x];const unsigned a=p[3];
                for(int c=0;c<3;c++)dst[x][c]=static_cast<unsigned char>((p[c]*a+dst[x][c]*(255-a)+127)/255);
            }
        }
    }
}
