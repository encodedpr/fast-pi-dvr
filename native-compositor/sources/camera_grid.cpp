#include "camera_grid.h"
#include "video_input.h"
#include "jpeg_size.h"
#include <glib.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <vector>

namespace {
struct Camera {
    VideoEndpoint endpoint{};
    cv::Mat latest;
    gint64 received = 0;
};

// Process-lifetime readers. Only swap immutable Mat references under the lock.
// Neither blocking HTTP reads nor JPEG work can stall another input.
struct Grid {
    std::mutex mutex;
    std::array<Camera,4> cameras;
};
Grid &grid() {
    static Grid *instance = new Grid;
    return *instance;
}

gpointer reader(gpointer arg) {
    auto &camera = *static_cast<Camera *>(arg);
    for (;;) {
        VideoInput *in = video_input_open_endpoint(&camera.endpoint);
        unsigned char *data = nullptr;
        size_t size = 0;
        int64_t at=0;
        while (in && video_input_read_timed(in,&data,&size,&at)==0) {
            std::unique_ptr<unsigned char,decltype(&free)> owner(data,free);
            if (!video_jpeg_size(data,size,960,540)) continue;
            try {
                cv::Mat pixels = cv::imdecode(cv::Mat(1,static_cast<int>(size),CV_8U,data),
                                             cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
                if (pixels.size()!=cv::Size(960,540) || pixels.type()!=CV_8UC3) continue;
                std::lock_guard<std::mutex> guard(grid().mutex);
                camera.latest = std::move(pixels);
                camera.received = at;
            } catch (const cv::Exception &) {
                // A broken JPEG expires on this camera's own deadline.
            }
        }
        video_input_close(in);
        g_usleep(250000);
    }
}
}

extern "C" int video_grid_configure(unsigned display_port,unsigned raw_port) {
    unsigned count=0;
    for (unsigned i=0;i<4;i++) {
        static const char *keys[]={"VIDEO_COMPOSER_Q1_URL","VIDEO_COMPOSER_Q2_URL",
                                   "VIDEO_COMPOSER_Q3_URL","VIDEO_COMPOSER_Q4_URL"};
        const char *value=std::getenv(keys[i]);
        if (!value) continue;
        auto &ep=grid().cameras[i].endpoint;
        if (video_endpoint_parse(value,&ep)) return -1;
        if ((!g_ascii_strcasecmp(ep.host,"localhost") || g_str_has_prefix(ep.host,"127.") ||
             !g_strcmp0(ep.host,"0.0.0.0")) && (ep.port==display_port || ep.port==raw_port)) return -1;
        ++count;
    }
    return count==0 ? 0 : count==4 ? 1 : -1;
}

extern "C" void video_grid_run(double period, GridPublish publish) {
    for (auto &camera : grid().cameras)
        g_thread_unref(g_thread_new("mjpeg-input",reader,&camera));
    std::array<gint64,4> seen{};
    cv::Mat canvas(1080,1920,CV_8UC3,cv::Scalar::all(0));
    std::vector<unsigned char> jpeg;
    const gint64 interval=static_cast<gint64>((period>0 ? period : 1.0/30)*G_TIME_SPAN_SECOND);
    for (;;) {
        const gint64 start=g_get_monotonic_time();
        std::array<gint64,4> times{};
        std::array<cv::Mat,4> frames;
        gint64 oldest=start;
        unsigned mask=0;
        {
            std::lock_guard<std::mutex> guard(grid().mutex);
            for (unsigned i=0;i<4;i++) {
                const Camera &camera=grid().cameras[i];
                if (!camera.received || start-camera.received>G_TIME_SPAN_SECOND) continue;
                frames[i]=camera.latest;
                times[i]=camera.received;
                oldest=MIN(oldest,camera.received);
                mask|=1u<<i;
            }
        }
        if (times!=seen) {
            try {
                for (unsigned i=0;i<4;i++) {
                    if (times[i]==seen[i]) continue;
                    cv::Mat tile=canvas(cv::Rect((i%2)*960,(i/2)*540,960,540));
                    if (times[i]) frames[i].copyTo(tile);
                    else tile.setTo(cv::Scalar::all(0));
                }
                // Existing workers consume a clean JPEG. Never feed back the display.
                if (!mask) {
                    publish(nullptr,0,0,0);
                    seen=times;
                } else if (cv::imencode(".jpg",canvas,jpeg,{cv::IMWRITE_JPEG_QUALITY,90})) {
                    publish(jpeg.data(),jpeg.size(),mask,oldest/1000000.0);
                    seen=times;
                }
            } catch (const cv::Exception &) {
                seen.fill(0);
                canvas.setTo(cv::Scalar::all(0));
                publish(nullptr,0,0,0);
            }
        }
        const gint64 remaining=start+interval-g_get_monotonic_time();
        if (remaining>0) g_usleep(static_cast<gulong>(remaining));
    }
}
