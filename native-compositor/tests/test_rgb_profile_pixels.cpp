/* Local RGB8 profile contract draft. No application/service access. */
#define main inherited_profile_cache_main
#include "tests/test_profile_jpeg_cache.cpp"
#undef main
#include <zlib.h>

namespace rgb_contract {
struct RgbResult {
    Result jpeg;
    unsigned char *rgb[8]={};
    size_t sizes[8]={};
    ~RgbResult(){for(auto *value:rgb)free(value);}
};
int render_rgb(void *renderer,const Bytes &raw,RgbResult &result,unsigned jpeg_mask,unsigned rgb_mask,
               const unsigned char *labels=nullptr,const double *boxes=nullptr,size_t count=0) {
#ifdef VIDEO_RGB_PROFILE_API
    return video_render_profiles_rgb(renderer,raw.data(),raw.size(),labels,1,boxes,count,
        &result.jpeg.display,&result.jpeg.len,nullptr,nullptr,jpeg_mask,result.jpeg.profiles,
        result.jpeg.sizes,rgb_mask,result.rgb,result.sizes);
#else
    // Behavioral Red: exercise the working old renderer rather than failing to
    // compile merely because the proposed API does not exist yet.
    (void)rgb_mask;
    return video_render_profiles(renderer,raw.data(),raw.size(),labels,1,boxes,count,
        &result.jpeg.display,&result.jpeg.len,nullptr,nullptr,jpeg_mask,result.jpeg.profiles,result.jpeg.sizes);
#endif
}
struct Inputs {
    Bytes raw=jpeg(0,true);
    std::vector<unsigned char> labels=std::vector<unsigned char>(4*960*540,10);
    double boxes[5]={.65,.1,.85,.4,.9};
    Inputs(){for(int y=120;y<230;y++)for(int x=120;x<280;x++)labels[y*960+x]=13;}
};
std::vector<cv::Mat> reference_pixels(const Inputs &input,std::vector<Bytes> *jpegs=nullptr) {
    void *renderer=video_renderer_new();Result result;fixture::reset();
    g_assert_cmpint(render(renderer,input.raw,result,255,input.labels.data(),1,input.boxes,1),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,8);
    g_assert_cmpuint(fixture::encoded_pixels.size(),==,8);
    std::vector<cv::Mat> pixels;
    for(unsigned i=0;i<8;i++) {
        cv::Mat rgb;cv::cvtColor(fixture::encoded_pixels[i],rgb,cv::COLOR_BGR2RGB);
        g_assert_true(rgb.isContinuous());pixels.push_back(std::move(rgb));
        if(jpegs)jpegs->emplace_back(result.profiles[i],result.profiles[i]+result.sizes[i]);
    }
    video_renderer_free(renderer);return pixels;
}
void assert_rgb(const RgbResult &result,unsigned index,const cv::Mat &expected) {
    g_assert_nonnull(result.rgb[index]);g_assert_cmpuint(result.sizes[index],==,VIDEO_PROFILE_RGB_BYTES);
    g_assert_cmpint(expected.cols,==,VIDEO_PROFILE_RGB_WIDTH);
    g_assert_cmpint(expected.rows,==,VIDEO_PROFILE_RGB_HEIGHT);
    g_assert_cmpuint(expected.step[0],==,VIDEO_PROFILE_RGB_STRIDE);
    g_assert_cmpmem(result.rgb[index],result.sizes[index],expected.data,expected.total()*expected.elemSize());
}
void rgb_payload_required() {
    config();const auto raw=jpeg();overlay(jpeg(7));void *renderer=video_renderer_new();
    RgbResult result;fixture::reset();
    g_assert_cmpint(render_rgb(renderer,raw,result,0,1),==,0);
    g_assert_nonnull(result.jpeg.display);
    g_assert_nonnull(result.rgb[0]);
    g_assert_cmpuint(result.sizes[0],==,1920u*1080u*3u);
    video_renderer_free(renderer);
}
void all_masks_exact_pixels_and_no_profile_jpeg() {
    config();overlay(jpeg(7));const Inputs input;const auto expected=reference_pixels(input);
    void *renderer=video_renderer_new();RgbResult result;fixture::reset();
    g_assert_cmpint(render_rgb(renderer,input.raw,result,0,255,input.labels.data(),input.boxes,1),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,0);
    for(unsigned i=0;i<8;i++){assert_rgb(result,i,expected[i]);g_assert_null(result.jpeg.profiles[i]);}
    // Annotation fixtures must distinguish all independent motion/terrain/person bits.
    for(unsigned i=1;i<8;i++)g_assert_cmpint(std::memcmp(expected[0].data,expected[i].data,VIDEO_PROFILE_RGB_BYTES),!=,0);
    video_renderer_free(renderer);
}
void simultaneous_jpeg_rgb_preserves_jpeg85() {
    config();overlay(jpeg(7));const Inputs input;std::vector<Bytes> expected_jpeg;
    const auto expected=reference_pixels(input,&expected_jpeg);
    void *renderer=video_renderer_new();RgbResult result;fixture::reset();
    g_assert_cmpint(render_rgb(renderer,input.raw,result,255,255,input.labels.data(),input.boxes,1),==,0);
    g_assert_cmpuint(fixture::decode_calls,==,1);g_assert_cmpuint(fixture::encode_calls,==,8);
    for(unsigned i=0;i<8;i++) {
        assert_rgb(result,i,expected[i]);
        g_assert_cmpmem(result.jpeg.profiles[i],result.jpeg.sizes[i],expected_jpeg[i].data(),expected_jpeg[i].size());
    }
    video_renderer_free(renderer);
}
void output_allocations_are_independent() {
    config();overlay(jpeg(7));const Inputs input;
    void *renderer=video_renderer_new();RgbResult first,second;fixture::reset();
    g_assert_cmpint(render_rgb(renderer,input.raw,first,3,3),==,0);
    g_assert_cmpint(render_rgb(renderer,input.raw,second,3,3),==,0);
    for(unsigned i=0;i<2;i++) {
        g_assert_true(first.rgb[i]!=second.rgb[i]);
        g_assert_true(first.rgb[i]!=first.jpeg.profiles[i]);
        g_assert_cmpmem(first.rgb[i],first.sizes[i],second.rgb[i],second.sizes[i]);
    }
    g_assert_true(first.rgb[0]!=first.rgb[1]);
    const auto retained=second.rgb[0][123];first.rgb[0][123]^=255;
    g_assert_cmpuint(second.rgb[0][123],==,retained);
    video_renderer_reset(renderer);
    g_assert_cmpuint(second.rgb[0][123],==,retained);
    video_renderer_free(renderer);
    g_assert_cmpuint(second.rgb[0][123],==,retained);
}
void invalid_input_masks_and_output_pairs() {
    config();overlay(jpeg(7));const auto raw=jpeg();void *renderer=video_renderer_new();
    RgbResult result;const Bytes broken={0xff,0xd8,0xff,0xd9};
    g_assert_cmpint(render_rgb(renderer,broken,result,0,255),==,-1);
    for(unsigned i=0;i<8;i++){g_assert_null(result.rgb[i]);g_assert_cmpuint(result.sizes[i],==,0);}
    g_assert_cmpint(render_rgb(renderer,raw,result,0,256),==,-1);
    g_assert_cmpint(render_rgb(renderer,raw,result,256,0),==,-1);
    auto call=[&](unsigned mask,unsigned char **rgb,size_t *sizes,unsigned char **jpg,size_t *jpg_sizes) {
        return video_render_profiles_rgb(renderer,raw.data(),raw.size(),nullptr,1,nullptr,0,
            &result.jpeg.display,&result.jpeg.len,nullptr,nullptr,0,jpg,jpg_sizes,mask,rgb,sizes);
    };
    g_assert_cmpint(call(1,nullptr,nullptr,nullptr,nullptr),==,-1);
    g_assert_cmpint(call(0,result.rgb,nullptr,nullptr,nullptr),==,-1);
    g_assert_cmpint(call(0,nullptr,result.sizes,nullptr,nullptr),==,-1);
    g_assert_cmpint(call(1,result.rgb,result.sizes,result.rgb,result.jpeg.sizes),==,-1);
    g_assert_cmpint(call(1,result.rgb,result.sizes,result.jpeg.profiles,result.sizes),==,-1);
    video_renderer_free(renderer);
}
void optional_jpeg_failure_preserves_rgb() {
    config();overlay(jpeg(7));const Inputs input;const auto expected=reference_pixels(input);
    void *renderer=video_renderer_new();RgbResult result;fixture::reset();fixture::fail_encode=1;
    g_assert_cmpint(render_rgb(renderer,input.raw,result,3,3,input.labels.data(),input.boxes,1),==,0);
    g_assert_nonnull(result.jpeg.display);g_assert_null(result.jpeg.profiles[0]);
    g_assert_cmpuint(result.jpeg.sizes[0],==,0);g_assert_nonnull(result.jpeg.profiles[1]);
    g_assert_cmpuint(fixture::encode_calls,==,2);
    assert_rgb(result,0,expected[0]);assert_rgb(result,1,expected[1]);
    video_renderer_free(renderer);fixture::reset();
}
void transport_benchmark_json() {
    constexpr unsigned calls=30;
    config();overlay(jpeg(7));std::vector<Bytes> raws,jpeg_reference;
    std::vector<uLong> rgb_crc;
    for(unsigned index=0;index<calls;index++) {
        cv::Mat image(1080,1920,CV_8UC3);
        for(int y=0;y<image.rows;y++)for(int x=0;x<image.cols;x++)
            image.at<cv::Vec3b>(y,x)=cv::Vec3b((x/3+y/5)%256,(y/3+x/11)%256,(x/7+y/7)%256);
        cv::rectangle(image,cv::Rect(100+index*37,760,96,96),cv::Scalar(20+index*5,200-index*3,100),-1);
        Bytes raw;g_assert_true(cv::imencode(".jpg",image,raw,{cv::IMWRITE_JPEG_QUALITY,92}));
        raws.push_back(std::move(raw));
        void *renderer=video_renderer_new();Result reference;fixture::reset();
        g_assert_cmpint(render(renderer,raws.back(),reference,2),==,0);
        g_assert_cmpuint(fixture::encode_calls,==,1);
        jpeg_reference.emplace_back(reference.profiles[1],reference.profiles[1]+reference.sizes[1]);
        cv::Mat rgb;cv::cvtColor(fixture::encoded_pixels.front(),rgb,cv::COLOR_BGR2RGB);
        rgb_crc.push_back(crc32(0,rgb.data,VIDEO_PROFILE_RGB_BYTES));video_renderer_free(renderer);
    }
    std::printf("{\"calls_per_scenario\":%u,\"profile\":1,\"jpeg_quality\":85,"
        "\"timed_capture_clones\":false,\"all_inputs_change\":true,"
        "\"checks_outside_timing\":true,\"scenarios\":[",calls);
    for(unsigned mode=0;mode<2;mode++) {
        void *renderer=video_renderer_new();RgbResult warm;
        g_assert_cmpint(render_rgb(renderer,raws.back(),warm,mode?0:2,mode?2:0),==,0);
        static_cast<Renderer*>(renderer)->motion_updated=std::chrono::steady_clock::now()+std::chrono::hours(1);
        fixture::reset();fixture::capture_pixels=false;
        std::vector<RgbResult> outputs(calls);std::vector<int> statuses(calls);
        const auto wall=std::chrono::steady_clock::now();const double cpu=thread_cpu_ms();
        for(unsigned index=0;index<calls;index++)
            statuses[index]=render_rgb(renderer,raws[index],outputs[index],mode?0:2,mode?2:0);
        const double cpu_ms=thread_cpu_ms()-cpu;
        const double wall_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-wall).count();
        const unsigned encodes=fixture::encode_calls,decodes=fixture::decode_calls;
        uint64_t output_bytes=0;fixture::capture_pixels=true;
        g_assert_cmpuint(decodes,==,calls);g_assert_cmpuint(encodes,==,mode?0:calls);
        for(unsigned index=0;index<calls;index++) {
            g_assert_cmpint(statuses[index],==,0);
            const auto &output=outputs[index];
            if(!mode) {
                g_assert_cmpmem(output.jpeg.profiles[1],output.jpeg.sizes[1],
                    jpeg_reference[index].data(),jpeg_reference[index].size());
                output_bytes+=output.jpeg.sizes[1];
            } else {
                g_assert_cmpuint(output.sizes[1],==,VIDEO_PROFILE_RGB_BYTES);
                g_assert_cmpuint(crc32(0,output.rgb[1],output.sizes[1]),==,rgb_crc[index]);
                // Regenerate one legacy pre-encoder reference at a time after
                // timing, avoiding retention of a second thirty-frame RGB set.
                void *check_renderer=video_renderer_new();Result reference;fixture::reset();
                g_assert_cmpint(render(check_renderer,raws[index],reference,2),==,0);
                cv::Mat expected;cv::cvtColor(fixture::encoded_pixels.front(),expected,cv::COLOR_BGR2RGB);
                assert_rgb(output,1,expected);video_renderer_free(check_renderer);
                output_bytes+=output.sizes[1];
            }
        }
        std::printf("%s{\"name\":\"%s\",\"wall_ms\":%.6f,\"thread_cpu_ms\":%.6f,"
            "\"encodes\":%u,\"decodes\":%u,\"output_bytes\":%llu,\"reference_bytes_equal\":true,"
            "\"rgb_crc_equal\":%s}",mode?",":"",mode?"rgb8":"jpeg85",wall_ms,cpu_ms,
            encodes,decodes,static_cast<unsigned long long>(output_bytes),mode?"true":"null");
        video_renderer_free(renderer);
    }
    std::puts("],\"rgb_bytes_per_frame\":6220800,\"rgb_bytes_per_second_at_25fps\":155520000,"
        "\"timed_outputs_retained_max_rgb_bytes\":186624000}");
}
}
int main(int argc,char **argv) {
    const bool benchmark=argc==2 && std::strcmp(argv[1],"--benchmark-json")==0;
    if(!benchmark)g_test_init(&argc,&argv,nullptr);
    char *temp=g_dir_make_tmp("rgb-profile-XXXXXX",nullptr);
    g_assert_nonnull(temp);folder=temp;g_free(temp);settings=folder+"/settings.conf";
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings.c_str(),TRUE);
    if(benchmark){rgb_contract::transport_benchmark_json();std::remove(settings.c_str());g_rmdir(folder.c_str());return 0;}
    g_test_add_func("/rgb-profile/payload-required",rgb_contract::rgb_payload_required);
    g_test_add_func("/rgb-profile/all-mask-exact-pixels-zero-jpeg",rgb_contract::all_masks_exact_pixels_and_no_profile_jpeg);
    g_test_add_func("/rgb-profile/simultaneous-jpeg85-rgb",rgb_contract::simultaneous_jpeg_rgb_preserves_jpeg85);
    g_test_add_func("/rgb-profile/independent-owned-allocations",rgb_contract::output_allocations_are_independent);
    g_test_add_func("/rgb-profile/invalid-input-masks-array-pairs",rgb_contract::invalid_input_masks_and_output_pairs);
    g_test_add_func("/rgb-profile/optional-jpeg-failure-keeps-rgb",rgb_contract::optional_jpeg_failure_preserves_rgb);
    const int result=g_test_run();std::remove(settings.c_str());g_rmdir(folder.c_str());return result;
}
