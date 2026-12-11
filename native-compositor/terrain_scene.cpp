// On-demand four-camera Fast-SCNN worker for the compositor's scene-map protocol.
#include <opencv2/dnn.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr int raw_width = 960, raw_height = 540, raw_area = raw_width * raw_height;
// Cityscapes train IDs -> native_cv.cpp renderer IDs. Generic rider -> other rider.
// The optional twentieth class is the explicitly trained curb label.
constexpr std::array<uint8_t, 20> display_ids{
    13, 15, 17, 6, 3, 45, 48, 50, 30, 29, 10, 19, 22, 55, 61, 54, 58, 57, 52, 2
};

int configured_dimension(const char *name, int fallback, int maximum) {
    const char *text = std::getenv(name);
    if (!text || !*text) return fallback;
    char *end = nullptr;
    long value = std::strtol(text, &end, 10);
    if (end == text || *end || value < 64 || value > maximum)
        throw std::runtime_error(std::string("invalid ") + name + " (expected 64.." + std::to_string(maximum) + ")");
    return static_cast<int>(value);
}

void predict(cv::dnn::Net &net, const cv::Mat &view, uint8_t *target,
             int input_width, int input_height) {
    if (view.size() != cv::Size(raw_width, raw_height))
        throw std::runtime_error("expected a raw 960x540 camera quadrant");
    cv::Mat model_view;
    if (view.size() == cv::Size(input_width, input_height)) model_view = view;
    else cv::resize(view, model_view, {input_width, input_height}, 0, 0, cv::INTER_LINEAR);
    cv::Mat rgb, normalized;
    cv::cvtColor(model_view, rgb, cv::COLOR_BGR2RGB);
    rgb.convertTo(normalized, CV_32FC3, 1.0 / 255);
    cv::subtract(normalized, cv::Scalar(.485, .456, .406), normalized);
    cv::divide(normalized, cv::Scalar(.229, .224, .225), normalized);
    net.setInput(cv::dnn::blobFromImage(normalized));
    const cv::Mat scores = net.forward();
    if (scores.type() != CV_32F || scores.dims != 4 || scores.size[0] != 1 ||
        (scores.size[1] != 19 && scores.size[1] != 20) ||
        scores.size[2] != input_height || scores.size[3] != input_width || !scores.isContinuous())
        throw std::runtime_error("unexpected Fast-SCNN logits");
    cv::Mat high(input_height, input_width, CV_32F);
    std::copy_n(scores.ptr<float>(0, 0), high.total(), high.ptr<float>());
    cv::Mat ids(input_height, input_width, CV_8U, cv::Scalar(display_ids[0]));
    for (int c = 1; c < scores.size[1]; ++c) {
        const float *plane = scores.ptr<float>(0, c);
        float *best = high.ptr<float>();
        uint8_t *chosen = ids.ptr<uint8_t>();
        for (size_t i = 0; i < high.total(); ++i) {
            if (plane[i] > best[i]) {
                best[i] = plane[i];
                chosen[i] = display_ids[c];
            }
        }
    }
    cv::Mat output(raw_height, raw_width, CV_8U, target);
    if (ids.size() == output.size()) std::copy_n(ids.ptr<uint8_t>(), raw_area, target);
    else cv::resize(ids, output, output.size(), 0, 0, cv::INTER_NEAREST);
}

uint32_t read_be32(const uint8_t bytes[4]) {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) | bytes[3];
}

void write_be32(uint32_t value, uint8_t bytes[4]) {
    bytes[0] = static_cast<uint8_t>(value >> 24);
    bytes[1] = static_cast<uint8_t>(value >> 16);
    bytes[2] = static_cast<uint8_t>(value >> 8);
    bytes[3] = static_cast<uint8_t>(value);
}
}

int main(int argc, char **argv) {
    try {
#ifdef _WIN32
        if(_setmode(_fileno(stdin),_O_BINARY)==-1 || _setmode(_fileno(stdout),_O_BINARY)==-1)
            throw std::runtime_error("failed to set binary pipe mode");
#endif
        if (argc > 2) throw std::runtime_error("usage: fastscnn-scene [model.onnx]");
        const char *configured_model = std::getenv("VIDEO_COMPOSER_SCENE_MODEL");
        const auto model = argc == 2 ? std::filesystem::path(argv[1]) :
            configured_model && *configured_model ? std::filesystem::path(configured_model) :
            std::filesystem::canonical(argv[0]).parent_path() / "models" / "fastscnn.onnx";
        cv::setNumThreads(2);
        const int input_width = configured_dimension("VIDEO_COMPOSER_SCENE_INPUT_WIDTH", raw_width, 4096);
        const int input_height = configured_dimension("VIDEO_COMPOSER_SCENE_INPUT_HEIGHT", raw_height, 2160);
        auto net = cv::dnn::readNetFromONNX(model.string());
        net.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
        net.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
        const std::string model_name = model.string();
        std::fprintf(stderr, "Fast-SCNN OpenCV %s CPU, 2 threads, %s\n", CV_VERSION, model_name.c_str());
        std::vector<uint8_t> maps(4 * raw_area), compressed(compressBound(maps.size()));
        for (;;) {
            uint8_t header[4];
            const size_t bytes = std::fread(header, 1, sizeof(header), stdin);
            if (!bytes && std::feof(stdin)) return 0;
            if (bytes != sizeof(header)) throw std::runtime_error("short scene header");
            const unsigned size = read_be32(header);
            const int selection = std::fgetc(stdin);
            if (!size || size > 12 * 1024 * 1024 || selection < 1 || selection > 15)
                throw std::runtime_error("invalid scene request");
            std::vector<uint8_t> jpeg(size);
            if (std::fread(jpeg.data(), 1, size, stdin) != size)
                throw std::runtime_error("incomplete composite");
            cv::Mat frame = cv::imdecode(jpeg, cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
            if (frame.size() != cv::Size(2 * raw_width, 2 * raw_height))
                throw std::runtime_error("expected 1920x1080 composite");
            std::fill(maps.begin(), maps.end(), 0);
            for (int view = 0; view < 4; ++view) {
                if (selection & (1 << view)) {
                    cv::Rect box((view % 2) * raw_width, (view / 2) * raw_height, raw_width, raw_height);
                    predict(net, frame(box), maps.data() + view * raw_area, input_width, input_height);
                }
            }
            uLongf count = compressed.size();
            if (compress2(compressed.data(), &count, maps.data(), maps.size(), 1) != Z_OK)
                throw std::runtime_error("map compression failed");
            write_be32(static_cast<uint32_t>(count), header);
            if (std::fwrite(header, 1, sizeof(header), stdout) != sizeof(header) ||
                std::fwrite(compressed.data(), 1, count, stdout) != count || std::fflush(stdout))
                throw std::runtime_error("scene output failed");
        }
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "%s\n", ex.what());
        return 1;
    }
}
