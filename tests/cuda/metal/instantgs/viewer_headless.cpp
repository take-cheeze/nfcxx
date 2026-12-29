// InstantGS's viewer without its window (docs/notes/cuda-metal.md, "InstantGS end to end"): the viewer's own loader
// (viewer/model.cpp, viewer/camera.cpp) reads a trained model folder, its igs::Renderer (viewer/renderer.cu, built by
// nfcxx) draws one of the folder's cameras into an RGBA8 buffer of cudaMalloc as the window's presenter would have it
// drawn, and the buffer is written as a PPM.
//   viewer_headless MODEL INDEX OUT.ppm [FRAMES]
// INDEX counts cameras.json's entries: the test cameras, then the training ones (render.py's test view k is INDEX k).
// With FRAMES the view is drawn that many more times and the mean time of one is printed.
// This file is the system compiler's and the renderer is nfcxx's, so an exception of the renderer does not arrive here:
// it ends the process ("A program of two compilers").
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

#include <cuda_runtime_api.h>

#include "camera.h"
#include "model.h"
#include "renderer.h"

namespace {
bool cuda_ok(cudaError_t e, const char* what) {
    if (e == cudaSuccess) return true;
    std::fprintf(stderr, "viewer_headless: %s: %s\n", what, cudaGetErrorString(e));
    return false;
}

// One frame as the presenter draws it: the deferred draw, the wait a Metal host owes before it reads, and the redraw
// of a frame whose pairs overflowed.
bool frame(igs::Renderer& renderer, void* rgba, size_t pitch, int w, int h, cudaStream_t stream, const IgsCamera& cam,
           bool* redrawn) {
    renderer.render(rgba, pitch, w, h, stream, cam, 1.f);
    if (!cuda_ok(cudaStreamSynchronize(stream), "cudaStreamSynchronize")) return false;
    const bool again = renderer.resolve();
    if (again && !cuda_ok(cudaStreamSynchronize(stream), "cudaStreamSynchronize (redraw)")) return false;
    if (redrawn) *redrawn = again;
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: viewer_headless MODEL INDEX OUT.ppm [FRAMES]\n");
        return 2;
    }
    const std::string out = argv[3];
    const long index = std::strtol(argv[2], nullptr, 10);
    const long frames = argc > 4 ? std::strtol(argv[4], nullptr, 10) : 0;

    igs::ModelFolder model;
    igs::PlyGaussians ply;
    try {
        model = igs::load_model_folder(argv[1]);
        ply = igs::load_ply(model.ply_path);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "viewer_headless: %s\n", e.what());
        return 1;
    }
    std::vector<igs::CameraEntry> cameras = model.test_cameras;
    cameras.insert(cameras.end(), model.train_cameras.begin(), model.train_cameras.end());
    if (index < 0 || (size_t)index >= cameras.size()) {
        std::fprintf(stderr, "viewer_headless: camera %ld of %zu\n", index, cameras.size());
        return 1;
    }
    int w = 0, h = 0;
    const IgsCamera cam = igs::camera_from_entry(cameras[(size_t)index], w, h);
    std::printf("%s: %lld gaussians, camera %ld (%s) %dx%d\n", model.ply_path.c_str(), (long long)ply.count, index,
                cameras[(size_t)index].name.c_str(), w, h);

    int status = 1;
    {
        igs::Renderer renderer(model, ply, 0);
        const size_t pitch = (size_t)w * 4, bytes = pitch * (size_t)h;
        cudaStream_t stream = nullptr;
        unsigned char* rgba = nullptr;
        std::vector<unsigned char> host(bytes);
        bool redrawn = false;
        if (cuda_ok(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), "cudaStreamCreate") &&
            cuda_ok(cudaMalloc(&rgba, bytes), "cudaMalloc") && frame(renderer, rgba, pitch, w, h, stream, cam, &redrawn) &&
            cuda_ok(cudaMemcpy(host.data(), rgba, bytes, cudaMemcpyDeviceToHost), "cudaMemcpy")) {
            if (redrawn) std::printf("the frame was drawn again: its pairs overflowed\n");
            if (std::FILE* f = std::fopen(out.c_str(), "wb")) {
                std::fprintf(f, "P6\n%d %d\n255\n", w, h);
                bool opaque = true;
                for (size_t i = 0; i < bytes; i += 4) {
                    std::fwrite(&host[i], 1, 3, f);
                    opaque = opaque && host[i + 3] == 255;
                }
                status = std::fclose(f) == 0 && opaque ? 0 : 1;
                if (!opaque) std::fprintf(stderr, "viewer_headless: an alpha that is not 255\n");
            } else {
                std::perror(out.c_str());
            }
            if (status == 0 && frames > 0) {
                const auto start = std::chrono::steady_clock::now();
                long done = 0;
                while (done < frames && frame(renderer, rgba, pitch, w, h, stream, cam, nullptr)) ++done;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                if (done == frames) std::printf("frame time: %.2f ms (mean of %ld)\n", ms / (double)frames, frames);
                else status = 1;
            }
        }
        if (rgba) cudaFree(rgba);
        if (stream) cudaStreamDestroy(stream);
    }
    return status;
}
