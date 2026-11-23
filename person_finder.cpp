// One full-view NanoDet inference for each camera quadrant.
#include <opencv2/dnn.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <cstdlib>
#include <string>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr int default_input_width = 416, default_input_height = 416;
using Box = std::array<double,5>;
using Boxes = std::vector<Box>;
const char *settings_path() {
    const char *path=std::getenv("VIDEO_COMPOSER_SETTINGS");
    return path && *path ? path : "settings.conf";
}
// Read the quadrant sliders each frame so Home Assistant changes take effect without restarting NanoDet.
std::array<double,4> person_score_thresholds() {
    std::array<int,4> levels{3,3,3,3};
    std::ifstream input(settings_path());
    std::string line;
    while(std::getline(input,line)) for(int quadrant=0;quadrant<4;quadrant++) {
        const std::string key="person_sensitivity_q"+std::to_string(quadrant+1)+"=";
        if(line.rfind(key,0)!=0) continue;
        char *end=nullptr;
        long level=std::strtol(line.c_str()+key.size(),&end,10);
        if(end!=line.c_str()+key.size() && !*end && level>=1 && level<=10)
            levels[quadrant]=static_cast<int>(level);
    }
    std::array<double,4> thresholds{};
    for(int quadrant=0;quadrant<4;quadrant++) {
        const int level=levels[quadrant];
        thresholds[quadrant]=level<=5?.50-.05*(level-1):.30-.04*(level-5);
    }
    return thresholds;
}

struct PreparedInput { cv::Mat tensor; double scale; int pad_x; int pad_y; };

PreparedInput prepare(const cv::Mat& image, int input_width, int input_height) {
    const double scale=std::min(static_cast<double>(input_width)/image.cols,
                                static_cast<double>(input_height)/image.rows);
    const int resized_width=std::max(1,static_cast<int>(image.cols*scale));
    const int resized_height=std::max(1,static_cast<int>(image.rows*scale));
    const int pad_x=(input_width-resized_width)/2, pad_y=(input_height-resized_height)/2;
    cv::Mat resized;
    cv::resize(image,resized,cv::Size(resized_width,resized_height),0,0,cv::INTER_LINEAR);
    const int shape[]={1,3,input_height,input_width};
    cv::Mat input(4,shape,CV_32F);
    constexpr double mean[]={103.53,116.28,123.675}, sd[]={57.375,57.12,58.395};
    for(int y=0;y<input_height;++y) {
        for(int c=0;c<3;++c) {
            float *dst=input.ptr<float>(0,c,y);
            std::fill(dst,dst+input_width,static_cast<float>((0-mean[c])/sd[c]));
        }
    }
    for(int y=0;y<resized_height;++y) {
        for(int c=0;c<3;++c) {
            float *dst=input.ptr<float>(0,c,y+pad_y)+pad_x;
            for(int x=0;x<resized_width;++x) {
                dst[x]=static_cast<float>((resized.ptr<cv::Vec3b>(y)[x][c]-mean[c])/sd[c]);
            }
        }
    }
    return {input,scale,pad_x,pad_y};
}

double iou(const Box& a,const Box& b) {
    double overlap=std::max(0.,std::min(a[2],b[2])-std::max(a[0],b[0]))*
                   std::max(0.,std::min(a[3],b[3])-std::max(a[1],b[1]));
    return overlap/((a[2]-a[0])*(a[3]-a[1])+(b[2]-b[0])*(b[3]-b[1])-overlap);
}
Boxes nms(Boxes candidates) {
    std::stable_sort(candidates.begin(),candidates.end(),[](const Box& a,const Box& b){return a[4]>b[4];});
    Boxes kept;
    for(const Box& box:candidates) {
        if(std::none_of(kept.begin(),kept.end(),[&](const Box& other){return iou(box,other)>.60;}))kept.push_back(box);
    }
    return kept;
}

Boxes infer(cv::dnn::Net& net,const cv::Mat& frame,cv::Rect area,double cutoff,
            int input_width,int input_height) {
    auto prepared=prepare(frame(area),input_width,input_height);
    net.setInput(prepared.tensor);
    auto out=net.forward();
    int expected_anchors=0;
    for(int stride:{8,16,32,64})
        expected_anchors+=((input_width+stride-1)/stride)*((input_height+stride-1)/stride);
    if(out.dims!=3 || out.size[0]!=1 || out.size[1]!=expected_anchors || out.size[2]!=112 || out.type()!=CV_32F)
        throw std::runtime_error("NanoDet output does not match configured input resolution/model");
    Boxes candidates;
    int idx=0;
    for(int stride:{8,16,32,64}) {
        int grid_width=(input_width+stride-1)/stride;
        int grid_height=(input_height+stride-1)/stride;
        for(int y=0;y<grid_height;++y)for(int x=0;x<grid_width;++x,++idx) {
            const float *p=out.ptr<float>(0,idx);
            if(!(p[0]>=cutoff && p[0]<=1))continue;
            Box box={0,0,0,0,p[0]};
            for(int c=0;c<4;++c) {
                const float *reg=p+80+c*8;
                float peak=*std::max_element(reg,reg+8);
                double total=0,weighted=0;
                for(int k=0;k<8;++k){double e=std::exp(reg[k]-peak);total+=e;weighted+=k*e;}
                double coord=((c%2?y:x)+(c<2?-1:1)*weighted/total)*stride;
                coord=(coord-(c%2?prepared.pad_y:prepared.pad_x))/prepared.scale;
                coord=std::clamp(coord,0.,double(c%2?area.height:area.width));
                box[c]=(c%2?area.y:area.x)+coord;
            }
            if(box[2]>box[0] && box[3]>box[1])candidates.push_back(box);
        }
    }
    return nms(std::move(candidates));
}

int configured_dimension(const char *name,int fallback) {
    const char *text=std::getenv(name);
    if(!text || !*text)return fallback;
    char *end=nullptr;
    long value=std::strtol(text,&end,10);
    if(end==text || *end || value<64 || value>4096)
        throw std::runtime_error(std::string("invalid ")+name+" (expected 64..4096)");
    return static_cast<int>(value);
}


void validate_jpeg(const std::vector<uint8_t>& j) {
    if(j.size()<4 || j[0]!=255 || j[1]!=216)throw std::runtime_error("Expected JPEG");
    for(size_t i=2;i+4<=j.size();) {
        if(j[i++]!=255)break;
        while(i<j.size() && j[i]==255)++i;
        if(i+2>=j.size())break;
        int marker=j[i++],n=(j[i]<<8)|j[i+1];
        if(n<2 || size_t(n)>j.size()-i || marker==0xda)break;
        if(marker==0xc0 || marker==0xc1 || marker==0xc2) {
            if(n<8)break;
            int h=(j[i+3]<<8)|j[i+4],w=(j[i+5]<<8)|j[i+6];
            if(w>=8 && h>=8 && w<=4096 && h<=2160)return;
            break;
        }
        i+=n;
    }
    throw std::runtime_error("Invalid or oversized JPEG geometry");
}
}

int main(int argc,char **argv) {
    try {
#ifdef _WIN32
        if (_setmode(_fileno(stdin), _O_BINARY) == -1)
            throw std::runtime_error("failed to set stdin binary mode");
#endif
        (void)argc;
        cv::setNumThreads(2);
        auto dir=std::filesystem::canonical(argv[0]).parent_path();
        const char *configured_model=std::getenv("VIDEO_COMPOSER_PEOPLE_MODEL");
        auto model=configured_model && *configured_model ? std::filesystem::path(configured_model) : dir/"models"/"nanodet-plus-m_416.onnx";
        auto net=cv::dnn::readNetFromONNX(model.string());
        const int input_width=configured_dimension("VIDEO_COMPOSER_PEOPLE_INPUT_WIDTH",default_input_width);
        const int input_height=configured_dimension("VIDEO_COMPOSER_PEOPLE_INPUT_HEIGHT",default_input_height);

        std::cout<<std::setprecision(10);
        while(true) {
            uint8_t hdr[4];
            std::cin.read(reinterpret_cast<char*>(hdr),4);
            if(std::cin.gcount()==0 && std::cin.eof())return 0;
            if(std::cin.gcount()!=4)throw std::runtime_error("Truncated header");
            size_t n=0;for(uint8_t b:hdr)n=n*256+b;
            if(n>12*1024*1024)throw std::runtime_error("Oversized request");
            if(!n){std::cout<<"[]\n"<<std::flush;continue;}
            std::vector<uint8_t> jpeg(n);
            if(!std::cin.read(reinterpret_cast<char*>(jpeg.data()),n))throw std::runtime_error("Truncated JPEG");
            validate_jpeg(jpeg);
            auto frame=cv::imdecode(jpeg,cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
            if(frame.empty())throw std::runtime_error("JPEG decode failed");
            const auto thresholds=person_score_thresholds();
            Boxes all;
            for(int q=0;q<4;++q) {
                int x=q%2?frame.cols/2:0,y=q/2?frame.rows/2:0;
                cv::Rect rect(x,y,q%2?frame.cols-x:frame.cols/2,q/2?frame.rows-y:frame.rows/2);
                Boxes current=infer(net,frame,rect,thresholds[q],input_width,input_height);
                for(size_t i=0;i<std::min<size_t>(100,current.size());++i)all.push_back(current[i]);
            }

            std::cout<<'[';
            for(size_t i=0;i<all.size();++i) {
                const auto& b=all[i];
                if(i)std::cout<<',';
                std::cout<<'['<<b[0]/frame.cols<<','<<b[1]/frame.rows<<','<<b[2]/frame.cols<<','<<b[3]/frame.rows<<','<<b[4]<<']';
            }
            std::cout<<"]\n"<<std::flush;
        }
    } catch(const std::exception& e){std::cerr<<"nanodet-people: "<<e.what()<<'\n';return 1;}
}
