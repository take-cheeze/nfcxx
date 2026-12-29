// InstantGS's viewer in a window on Metal (docs/notes/cuda-metal.md, "InstantGS end to end"). Upstream's window is GLFW
// with a Vulkan swapchain and images CUDA imports (viewer/window.cpp, presenter.cpp); here it is GLFW with a CAMetalLayer,
// and the image igs::Renderer (viewer/renderer.cu, built by nfcxx) draws into is a shared MTLBuffer the runtime imports
// (nfcxxMetalImportBuffer). A frame: render into the buffer, cudaStreamSynchronize, resolve; then a Metal command buffer
// copies the buffer to an RGBA8 texture and draws it over the BGRA8 drawable with one triangle, and presents.
//   viewer_window -m MODEL [--iteration N] [--camera K] [--follow] [--no-vsync] [--frames N] [--dump OUT.ppm]
// The camera is upstream's (viewer/camera.cpp) with window.cpp's bindings: look with the right button held, W A S D move,
// Q / E down / up, U / O roll, Shift fast, the wheel (while looking) the speed, V free / follow, Space pause, Left / Right
// the previous / next training camera, P the nearest one, F11 full screen, Escape leave. Upstream's panel (ImGui), its
// points and camera frusta, and its splat scale are not here.
// --camera K starts at cameras.json's entry K (the test cameras, then the training ones, as viewer_headless counts);
// without it, at the first training camera, as upstream. --frames N leaves after N frames and prints their rate.
// --dump OUT.ppm is the check: no input is read, every frame is drawn at exactly the camera's image size into a drawable
// of that size (whatever the window's scale), and the last drawable is read back and written, so the file is what was
// presented, to be compared with viewer_headless's or render.py's image of the view.
// Status 77: no window (no GUI session) or no Metal device. An exception of the renderer does not arrive here: it ends
// the process ("A program of two compilers").
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include <cuda_runtime_api.h>

#include "camera.h"
#include "model.h"
#include "nfcxx_metal.h"
#include "renderer.h"

namespace {
constexpr int kNoWindow = 77;

bool cuda_ok(cudaError_t e, const char* what) {
    if (e == cudaSuccess) return true;
    std::fprintf(stderr, "viewer_window: %s: %s\n", what, cudaGetErrorString(e));
    return false;
}

// viewer/window.cpp's Input: the callbacks' state.
struct Input {
    int w = 0, h = 0, fbw = 0, fbh = 0;
    int saved_x = 0, saved_y = 0, saved_w = 0, saved_h = 0;
    double x = 0, y = 0, wheel = 0;
    bool resize = false, looking = false;
    std::vector<int> keys;

    static Input& of(GLFWwindow* window) { return *static_cast<Input*>(glfwGetWindowUserPointer(window)); }

    void init(GLFWwindow* window) {
        glfwGetWindowSize(window, &w, &h);
        glfwGetFramebufferSize(window, &fbw, &fbh);
        glfwGetCursorPos(window, &x, &y);
        glfwSetWindowUserPointer(window, this);
        glfwSetWindowSizeCallback(window, [](GLFWwindow* win, int w, int h) {
            auto& i = of(win);
            i.w = w;
            i.h = h;
        });
        glfwSetFramebufferSizeCallback(window, [](GLFWwindow* win, int w, int h) {
            auto& i = of(win);
            i.fbw = w;
            i.fbh = h;
            i.resize = true;
        });
        glfwSetCursorPosCallback(window, [](GLFWwindow* win, double x, double y) {
            auto& i = of(win);
            i.x = x;
            i.y = y;
        });
        glfwSetKeyCallback(window, [](GLFWwindow* win, int key, int, int action, int mods) {
            const int chord = GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER;
            if (action == GLFW_PRESS && !(mods & chord)) of(win).keys.push_back(key);
        });
        glfwSetScrollCallback(window, [](GLFWwindow* win, double, double dy) { of(win).wheel += dy; });
    }

    void fullscreen(GLFWwindow* window) {
        if (glfwGetWindowMonitor(window)) {
            glfwSetWindowMonitor(window, nullptr, saved_x, saved_y, saved_w, saved_h, GLFW_DONT_CARE);
            return;
        }
        glfwGetWindowPos(window, &saved_x, &saved_y);
        glfwGetWindowSize(window, &saved_w, &saved_h);
        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        if (!count) return;
        auto overlap = [&](GLFWmonitor* monitor) {
            int mx, my, mw, mh;
            glfwGetMonitorWorkarea(monitor, &mx, &my, &mw, &mh);
            return std::max(std::min(saved_x + saved_w, mx + mw) - std::max(saved_x, mx), 0) *
                   std::max(std::min(saved_y + saved_h, my + mh) - std::max(saved_y, my), 0);
        };
        GLFWmonitor* monitor = *std::max_element(monitors, monitors + count, [&](GLFWmonitor* a, GLFWmonitor* b) {
            return overlap(a) < overlap(b);
        });
        if (const auto* mode = glfwGetVideoMode(monitor))
            glfwSetWindowMonitor(window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
    }

    bool drawable() const { return w > 0 && h > 0 && fbw > 0 && fbh > 0; }
};

// viewer/window.cpp's Navigation without the panel: the keys and the mouse to upstream's two cameras.
struct Navigation {
    igs::FreeCamera free;
    igs::FollowCamera follow;
    bool following = false;

    enum class Action { ToggleCamera, TogglePause, Snap, Previous, Next };

    void apply(Action action) {
        switch (action) {
            case Action::ToggleCamera:
                if (following) free.set_pose(follow.pose());
                following = !following;
                break;
            case Action::TogglePause:
                if (following) follow.paused = !follow.paused;
                break;
            case Action::Previous:
            case Action::Next:
            case Action::Snap:
                if (!following || action == Action::Snap) follow.snap_nearest(following ? follow.pose() : free.pose);
                if (action != Action::Snap) follow.step(action == Action::Next ? 1 : -1);
                following = true;
                break;
        }
    }

    void keys(GLFWwindow* window, Input& input) {
        for (int key : input.keys) {
            switch (key) {
                case GLFW_KEY_ESCAPE:
                    if (glfwGetWindowMonitor(window)) input.fullscreen(window);
                    else glfwSetWindowShouldClose(window, GLFW_TRUE);
                    break;
                case GLFW_KEY_F11: input.fullscreen(window); break;
                case GLFW_KEY_V: apply(Action::ToggleCamera); break;
                case GLFW_KEY_SPACE: apply(Action::TogglePause); break;
                case GLFW_KEY_P: apply(Action::Snap); break;
                case GLFW_KEY_LEFT: apply(Action::Previous); break;
                case GLFW_KEY_RIGHT: apply(Action::Next); break;
            }
        }
        input.keys.clear();
    }

    void advance(GLFWwindow* window, Input& input, double dt, double prev_x, double prev_y) {
        const bool looking = !following && glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
        if (looking != input.looking) {
            glfwSetInputMode(window, GLFW_CURSOR, looking ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
            glfwGetCursorPos(window, &input.x, &input.y);
            input.looking = looking;
        } else if (looking) {
            free.look(input.x - prev_x, input.y - prev_y);
        }
        if (looking && input.wheel) free.scale_speed(input.wheel);
        input.wheel = 0;
        if (following) {
            follow.advance(dt);
            return;
        }
        auto held = [&](int key) { return glfwGetKey(window, key) == GLFW_PRESS; };
        const bool chord = held(GLFW_KEY_LEFT_CONTROL) || held(GLFW_KEY_RIGHT_CONTROL) || held(GLFW_KEY_LEFT_ALT) ||
                           held(GLFW_KEY_RIGHT_ALT) || held(GLFW_KEY_LEFT_SUPER) || held(GLFW_KEY_RIGHT_SUPER);
        auto down = [&](int key) { return !chord && held(key); };
        free.move(down(GLFW_KEY_W) - down(GLFW_KEY_S), down(GLFW_KEY_D) - down(GLFW_KEY_A),
                  down(GLFW_KEY_E) - down(GLFW_KEY_Q), dt, down(GLFW_KEY_LEFT_SHIFT) || down(GLFW_KEY_RIGHT_SHIFT));
        const int roll = down(GLFW_KEY_O) - down(GLFW_KEY_U);
        if (roll) free.roll_by(roll * 0.8 * dt);
    }

    igs::Pose pose() const { return following ? follow.pose() : free.pose; }
};

// The texture over the whole drawable: one triangle. Its sampler is nearest when the two are the same size, so the
// drawable has the renderer's bytes, and linear otherwise.
NSString* const kShader = @R"(
#include <metal_stdlib>
using namespace metal;
struct Corner {
    float4 position [[position]];
    float2 uv;
};
vertex Corner corner(uint id [[vertex_id]]) {
    const float2 p = float2((id << 1) & 2, id & 2);
    Corner c;
    c.position = float4(p * 2 - 1, 0, 1);
    c.uv = float2(p.x, 1 - p.y);
    return c;
}
fragment float4 texel(Corner c [[stage_in]], texture2d<float> image [[texture(0)]], sampler s [[sampler(0)]]) {
    return float4(image.sample(s, c.uv).rgb, 1);
}
)";

// The renderer's target at one size: the shared buffer with its device address, and the texture the buffer is copied to.
struct Target {
    id<MTLBuffer> buffer = nil;
    id<MTLTexture> texture = nil;
    void* device_ptr = nullptr;
    int w = 0, h = 0;
    size_t pitch = 0;

    // Nothing of the buffer may be in flight on either side.
    void release() {
        if (device_ptr) cudaFree(device_ptr);   // the runtime's hold on the buffer
        device_ptr = nullptr;
        buffer = nil;
        texture = nil;
        w = h = 0;
    }

    bool create(id<MTLDevice> device, int width, int height) {
        release();
        pitch = (size_t)width * 4;
        buffer = [device newBufferWithLength:pitch * (size_t)height options:MTLResourceStorageModeShared];
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                    width:(NSUInteger)width
                                                                                   height:(NSUInteger)height
                                                                                mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        texture = [device newTextureWithDescriptor:d];
        if (!buffer || !texture) {
            std::fprintf(stderr, "viewer_window: no Metal buffer or texture of %dx%d\n", width, height);
            return false;
        }
        device_ptr = nfcxxMetalImportBuffer((__bridge void*)buffer);
        if (!device_ptr) {
            std::fprintf(stderr, "viewer_window: nfcxxMetalImportBuffer refused the buffer\n");
            return false;
        }
        w = width;
        h = height;
        return true;
    }
};

struct Options {
    std::string model, dump;
    int iteration = -1;
    long camera = -1, frames = 0;
    bool follow = false, vsync = true;
};

int usage() {
    std::fprintf(stderr, "usage: viewer_window -m MODEL [--iteration N] [--camera K] [--follow] [--no-vsync] [--frames N] "
                         "[--dump OUT.ppm]\n");
    return 2;
}

bool write_ppm(const std::string& path, const unsigned char* bgra, size_t pitch, int w, int h) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        std::perror(path.c_str());
        return false;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row((size_t)w * 3);
    bool opaque = true;
    for (int y = 0; y < h; ++y) {
        const unsigned char* p = bgra + (size_t)y * pitch;
        for (int x = 0; x < w; ++x) {
            row[3 * x + 0] = p[4 * x + 2];
            row[3 * x + 1] = p[4 * x + 1];
            row[3 * x + 2] = p[4 * x + 0];
            opaque = opaque && p[4 * x + 3] == 255;
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    if (!opaque) std::fprintf(stderr, "viewer_window: an alpha that is not 255\n");
    return std::fclose(f) == 0 && opaque;
}

int run(const Options& opt) {
    igs::ModelFolder model;
    igs::PlyGaussians ply;
    Navigation nav;
    try {
        model = igs::load_model_folder(opt.model, opt.iteration);
        ply = igs::load_ply(model.ply_path);
        if (model.train_cameras.empty()) throw std::runtime_error(opt.model + ": no training camera");
        if (model.train_cameras.size() >= 2) nav.follow.build(model.train_cameras, model.cameras_extent);
        else if (opt.follow) throw std::runtime_error("follow mode needs at least two cameras");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "viewer_window: %s\n", e.what());
        return 1;
    }
    const bool can_follow = model.train_cameras.size() >= 2;
    // cameras.json's order, as viewer_headless counts: the start is the first training camera, as upstream's
    std::vector<igs::CameraEntry> cameras = model.test_cameras;
    cameras.insert(cameras.end(), model.train_cameras.begin(), model.train_cameras.end());
    const size_t index = opt.camera < 0 ? model.test_cameras.size() : (size_t)opt.camera;
    if (index >= cameras.size()) {
        std::fprintf(stderr, "viewer_window: camera %ld of %zu\n", opt.camera, cameras.size());
        return 1;
    }
    const igs::CameraEntry& start = cameras[index];
    int image_w = 0, image_h = 0;
    igs::camera_from_entry(start, image_w, image_h);
    nav.free.reset(start, model.cameras_extent);
    nav.free.level_up(model.train_cameras);
    if (opt.follow) {
        if (index >= model.test_cameras.size()) nav.follow.jump_to(index - model.test_cameras.size());
        nav.follow.paused = false;
        nav.following = true;
    }
    const bool check = !opt.dump.empty();
    std::printf("%s: %lld gaussians, camera %zu (%s) %dx%d\n", model.ply_path.c_str(), (long long)ply.count, index,
                start.name.c_str(), image_w, image_h);

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
        std::fprintf(stderr, "viewer_window: no Metal device\n");
        return kNoWindow;
    }
    glfwInitHint(GLFW_COCOA_CHDIR_RESOURCES, GLFW_FALSE);
    glfwInitHint(GLFW_COCOA_MENUBAR, GLFW_FALSE);
    auto glfw_fail = [](const char* what) {
        const char* text = nullptr;
        glfwGetError(&text);
        std::fprintf(stderr, "viewer_window: %s: %s\n", what, text ? text : "unknown GLFW error");
        return kNoWindow;
    };
    if (!glfwInit()) return glfw_fail("glfwInit");
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    if (check) glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(image_w, image_h, "instantgs-viewer", nullptr, nullptr);
    if (!window) {
        const int s = glfw_fail("glfwCreateWindow");
        glfwTerminate();
        return s;
    }
    Input input;
    input.init(window);

    int status = 1;
    {
        NSWindow* cocoa = glfwGetCocoaWindow(window);
        CAMetalLayer* layer = [CAMetalLayer layer];
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = NO;
        layer.displaySyncEnabled = opt.vsync;
        layer.opaque = YES;
        // The check's drawable is the camera's image whatever the window's scale; otherwise it follows the framebuffer.
        auto size_layer = [&] {
            const int w = check ? image_w : input.fbw, h = check ? image_h : input.fbh;
            layer.contentsScale = check ? 1.0 : cocoa.backingScaleFactor;
            layer.drawableSize = CGSizeMake(w, h);
        };
        size_layer();
        cocoa.contentView.wantsLayer = YES;
        cocoa.contentView.layer = layer;

        id<MTLCommandQueue> queue = [device newCommandQueue];
        NSError* error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:kShader options:nil error:&error];
        id<MTLRenderPipelineState> pipeline = nil;
        if (library) {
            MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
            d.vertexFunction = [library newFunctionWithName:@"corner"];
            d.fragmentFunction = [library newFunctionWithName:@"texel"];
            d.colorAttachments[0].pixelFormat = layer.pixelFormat;
            pipeline = [device newRenderPipelineStateWithDescriptor:d error:&error];
        }
        auto sampler = [&](MTLSamplerMinMagFilter filter) {
            MTLSamplerDescriptor* d = [MTLSamplerDescriptor new];
            d.minFilter = d.magFilter = filter;
            d.sAddressMode = d.tAddressMode = MTLSamplerAddressModeClampToEdge;
            return [device newSamplerStateWithDescriptor:d];
        };
        id<MTLSamplerState> nearest = sampler(MTLSamplerMinMagFilterNearest), linear = sampler(MTLSamplerMinMagFilterLinear);
        if (!queue || !pipeline || !nearest || !linear) {
            std::fprintf(stderr, "viewer_window: the Metal pipeline: %s\n",
                         error ? error.localizedDescription.UTF8String : "not made");
        } else {
            igs::Renderer renderer(model, ply, 0);
            cudaStream_t stream = nullptr;
            Target target;
            id<MTLCommandBuffer> last = nil;        // the newest command buffer that reads the target
            id<MTLBuffer> readback = nil;           // the check's copy of the last drawable
            bool read_drawable = false;
            long done = 0, presented = 0;
            double render_ms_sum = 0, first_end = 0;   // the first frame loads the kernels: the rate is the others'
            bool ok = cuda_ok(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), "cudaStreamCreate");
            using clock = std::chrono::steady_clock;
            auto ms_since = [](clock::time_point t) {
                return std::chrono::duration<double, std::milli>(clock::now() - t).count();
            };
            const double begun = glfwGetTime();
            double previous = begun, title_at = begun, title_ms = 0;
            long title_frames = 0;
            while (ok && !glfwWindowShouldClose(window) && (opt.frames <= 0 || done < opt.frames)) {
                const double x = input.x, y = input.y;
                glfwPollEvents();
                if (!check) nav.keys(window, input);
                else input.keys.clear();
                if (glfwWindowShouldClose(window)) break;
                if (!check && !can_follow) nav.following = false;
                if (!input.drawable() && !check) {
                    glfwWaitEvents();
                    previous = glfwGetTime();
                    continue;
                }
                if (input.resize) {
                    size_layer();
                    input.resize = false;
                }
                const double now = glfwGetTime();
                if (!check) nav.advance(window, input, std::min(now - previous, .1), x, y);
                previous = now;

                // Upstream draws at the swapchain's size (the framebuffer's), with no cap of its own.
                const int w = check ? image_w : input.fbw, h = check ? image_h : input.fbh;
                if (w != target.w || h != target.h) {
                    if (last) [last waitUntilCompleted];
                    last = nil;
                    if (!(ok = target.create(device, w, h))) break;
                }
                const IgsCamera camera = igs::camera_of(nav.pose(), w, h);
                const auto t0 = clock::now();
                // The frame as viewer_headless draws it: the deferred draw, the wait a Metal host owes before another
                // queue reads the buffer, and the redraw of a frame whose pairs overflowed.
                renderer.render(target.device_ptr, target.pitch, w, h, stream, camera, 1.f);
                if (!(ok = cuda_ok(cudaStreamSynchronize(stream), "cudaStreamSynchronize"))) break;
                if (renderer.resolve() && !(ok = cuda_ok(cudaStreamSynchronize(stream), "cudaStreamSynchronize (redraw)")))
                    break;
                const double render_ms = ms_since(t0);
                render_ms_sum += render_ms;
                title_ms += render_ms;

                @autoreleasepool {
                    id<MTLCommandBuffer> cb = [queue commandBuffer];
                    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                    [blit copyFromBuffer:target.buffer
                               sourceOffset:0
                          sourceBytesPerRow:target.pitch
                        sourceBytesPerImage:target.pitch * (size_t)h
                                 sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                  toTexture:target.texture
                           destinationSlice:0
                           destinationLevel:0
                          destinationOrigin:MTLOriginMake(0, 0, 0)];
                    [blit endEncoding];
                    id<CAMetalDrawable> drawable = [layer nextDrawable];
                    if (drawable) {
                        id<MTLTexture> screen = drawable.texture;
                        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
                        pass.colorAttachments[0].texture = screen;
                        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
                        [enc setRenderPipelineState:pipeline];
                        [enc setFragmentTexture:target.texture atIndex:0];
                        const bool same = (int)screen.width == w && (int)screen.height == h;
                        [enc setFragmentSamplerState:same ? nearest : linear atIndex:0];
                        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                        [enc endEncoding];
                        read_drawable = false;
                        if (check && same) {
                            if (!readback)
                                readback = [device newBufferWithLength:target.pitch * (size_t)h
                                                               options:MTLResourceStorageModeShared];
                            id<MTLBlitCommandEncoder> back = [cb blitCommandEncoder];
                            [back copyFromTexture:screen
                                             sourceSlice:0
                                             sourceLevel:0
                                            sourceOrigin:MTLOriginMake(0, 0, 0)
                                              sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                                toBuffer:readback
                                       destinationOffset:0
                                  destinationBytesPerRow:target.pitch
                                destinationBytesPerImage:target.pitch * (size_t)h];
                            [back endEncoding];
                            read_drawable = true;
                        }
                        [cb presentDrawable:drawable];
                        ++presented;
                    }
                    [cb commit];
                    // The next render writes the buffer this command buffer reads.
                    [cb waitUntilCompleted];
                    if (cb.status != MTLCommandBufferStatusCompleted) {
                        std::fprintf(stderr, "viewer_window: the frame's command buffer: %s\n",
                                     cb.error ? cb.error.localizedDescription.UTF8String : "not completed");
                        ok = false;
                    }
                    last = cb;
                }
                ++done;
                ++title_frames;
                const double t = glfwGetTime();
                if (done == 1) {
                    first_end = t;
                    render_ms_sum = 0;
                    std::printf("the first frame: %.0f ms; window %dx%d, framebuffer %dx%d, scale %.1f\n", (t - begun) * 1e3,
                                input.w, input.h, input.fbw, input.fbh, (double)cocoa.backingScaleFactor);
                }
                if (t - title_at >= .5) {
                    char title[160];
                    std::snprintf(title, sizeof title, "instantgs-viewer - %.0f fps, render %.2f ms, %dx%d, %s",
                                  title_frames / (t - title_at), title_ms / title_frames, w, h,
                                  nav.following ? (nav.follow.paused ? "follow (paused)" : "follow") : "free");
                    glfwSetWindowTitle(window, title);
                    title_at = t;
                    title_frames = 0;
                    title_ms = 0;
                }
            }
            const double seconds = glfwGetTime() - first_end;
            if (ok && done > 1)
                std::printf("%ld frames of %dx%d after it in %.2f s: %.1f fps, render %.2f ms a frame; %ld of %ld presented\n",
                            done - 1, target.w, target.h, seconds, (done - 1) / seconds, render_ms_sum / (done - 1),
                            presented, done);
            if (ok && check) {
                if (done == 0) {
                    std::fprintf(stderr, "viewer_window: no frame was drawn\n");
                } else if (!read_drawable) {
                    // No drawable for the last frame (a window that is not on a screen): not what the check is for.
                    std::fprintf(stderr, "viewer_window: the last frame had no drawable of %dx%d to read back\n", image_w, image_h);
                    status = kNoWindow;
                } else if (write_ppm(opt.dump, (const unsigned char*)readback.contents, target.pitch, image_w, image_h)) {
                    std::printf("%s: the last drawable\n", opt.dump.c_str());
                    status = 0;
                }
            } else if (ok) {
                status = 0;
            }
            if (last) [last waitUntilCompleted];
            if (stream) cudaStreamSynchronize(stream);
            target.release();
            if (stream) cudaStreamDestroy(stream);
        }
    }
    glfwDestroyWindow(window);
    glfwTerminate();
    return status;
}
}  // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--follow") { opt.follow = true; continue; }
        if (key == "--no-vsync") { opt.vsync = false; continue; }
        if (i + 1 >= argc) return usage();
        const char* value = argv[++i];
        if (key == "-m" || key == "--model_path") opt.model = value;
        else if (key == "--iteration") opt.iteration = std::atoi(value);
        else if (key == "--camera") opt.camera = std::strtol(value, nullptr, 10);
        else if (key == "--frames") opt.frames = std::strtol(value, nullptr, 10);
        else if (key == "--dump") opt.dump = value;
        else return usage();
    }
    if (opt.model.empty() || opt.frames < 0) return usage();
    if (!opt.dump.empty() && opt.frames <= 0) opt.frames = 1;
    @autoreleasepool {
        return run(opt);
    }
}
