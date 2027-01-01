// Native kernels, by OpenCV, for the operators of the domains nfcxx.opencv and nfcxx.ffmpeg (scripts/uopgen/vision/nodes.rb,
// docs/notes/vision-onnx.md): a library for ONNX Runtime's SessionOptions.register_custom_ops_library.
//
// It is optional. A model carries each operator's definition as a function of standard operators, the proved one, and what
// this library does not register runs by that: nfcxx.ffmpeg's convolution, whose rounding is not OpenCV's. The kernels are
// not proved; tests/lean-pathb/vision/custom.rb compares them with the functions, pixel by pixel.
#define ORT_API_MANUAL_INIT
#include "onnxruntime_cxx_api.h"

#include <functional>
#include <opencv2/imgproc.hpp>
#include <string>
#include <vector>

namespace {

using Mat = cv::Mat;
using Run = std::function<void(const Mat &, Mat &)>;       // the output has its size when `run` is called
using Size = std::function<cv::Size(cv::Size)>;            // of the output, from that of the input
struct Kernel { Run run; Size size; };
using Info = Ort::ConstKernelInfo;

cv::Size same(cv::Size s) { return s; }
cv::Size swapped(cv::Size s) { return {s.height, s.width}; }
int num(const Info &a, const char *key) { return static_cast<int>(a.GetAttribute<int64_t>(key)); }

Mat table(const Info &a) {
  std::vector<int64_t> t = a.GetAttributes<int64_t>("table");
  if (t.size() != 256) ORT_CXX_API_THROW("table: 256 values", ORT_INVALID_ARGUMENT);
  Mat m(1, 256, CV_8U);
  for (int i = 0; i < 256; ++i) m.at<uchar>(i) = static_cast<uchar>(t[i]);
  return m;
}

int border_type(const std::string &s) {
  if (s == "reflect101") return cv::BORDER_REFLECT_101;
  if (s == "reflect") return cv::BORDER_REFLECT;
  if (s == "replicate") return cv::BORDER_REPLICATE;
  if (s == "wrap") return cv::BORDER_WRAP;
  ORT_CXX_API_THROW("borderType: " + s, ORT_INVALID_ARGUMENT);
}

int threshold_type(const std::string &s) {
  if (s == "binary") return cv::THRESH_BINARY;
  if (s == "binary_inv") return cv::THRESH_BINARY_INV;
  if (s == "trunc") return cv::THRESH_TRUNC;
  if (s == "tozero") return cv::THRESH_TOZERO;
  if (s == "tozero_inv") return cv::THRESH_TOZERO_INV;
  ORT_CXX_API_THROW("type: " + s, ORT_INVALID_ARGUMENT);
}

Kernel lut(const Info &a) { return {[t = table(a)](const Mat &x, Mat &y) { cv::LUT(x, t, y); }, same}; }
Kernel invert(const Info &) { return {[](const Mat &x, Mat &y) { cv::bitwise_not(x, y); }, same}; }
Kernel transpose(const Info &) { return {[](const Mat &x, Mat &y) { cv::transpose(x, y); }, swapped}; }
Kernel flip_by(int code) { return {[code](const Mat &x, Mat &y) { cv::flip(x, y, code); }, same}; }
Kernel morph(bool dilate, int n) {
  return {[dilate, box = Mat::ones(n, n, CV_8U)](const Mat &x, Mat &y) {
    if (dilate) cv::dilate(x, y, box); else cv::erode(x, y, box);
  }, same};
}
Kernel threshold(const Info &a) {
  int t = num(a, "thresh"), m = num(a, "maxval"), type = threshold_type(a.GetAttribute<std::string>("type"));
  return {[=](const Mat &x, Mat &y) { cv::threshold(x, y, t, m, type); }, same};
}
Kernel copy_make_border(const Info &a) {
  int t = num(a, "top"), b = num(a, "bottom"), l = num(a, "left"), r = num(a, "right");
  int type = border_type(a.GetAttribute<std::string>("borderType"));
  return {[=](const Mat &x, Mat &y) { cv::copyMakeBorder(x, y, t, b, l, r, type); },
          [=](cv::Size s) { return cv::Size(s.width + l + r, s.height + t + b); }};
}
Kernel gaussian(const Info &a) {
  return {[n = num(a, "ksize")](const Mat &x, Mat &y) { cv::GaussianBlur(x, y, {n, n}, 0); }, same};
}
Kernel blur(const Info &a) { return {[n = num(a, "ksize")](const Mat &x, Mat &y) { cv::blur(x, y, {n, n}); }, same}; }
Kernel filter2d(const Info &a) {
  std::vector<int64_t> k = a.GetAttributes<int64_t>("kernel");
  int n = 1;
  while (static_cast<size_t>(n) * n < k.size()) ++n;
  if (static_cast<size_t>(n) * n != k.size()) ORT_CXX_API_THROW("kernel: not square", ORT_INVALID_ARGUMENT);
  Mat m(n, n, CV_64F);
  for (int i = 0; i < n * n; ++i) m.at<double>(i / n, i % n) = static_cast<double>(k[i]) / num(a, "divisor");
  return {[m](const Mat &x, Mat &y) { cv::filter2D(x, y, -1, m); }, same};
}
Kernel crop(const Info &a) {
  cv::Rect r(num(a, "x"), num(a, "y"), num(a, "w"), num(a, "h"));
  return {[r](const Mat &x, Mat &y) {
    if ((r & cv::Rect({0, 0}, x.size())) != r) ORT_CXX_API_THROW("crop: outside the image", ORT_INVALID_ARGUMENT);
    x(r).copyTo(y);
  }, [r](cv::Size) { return r.size(); }};
}

struct Filter {
  Kernel k;
  void Compute(OrtKernelContext *c) const {
    Ort::KernelContext ctx(c);
    Ort::ConstValue in = ctx.GetInput(0);
    std::vector<int64_t> d = in.GetTensorTypeAndShapeInfo().GetShape();
    if (d.size() != 4 || d[0] != 1 || d[1] != 1) ORT_CXX_API_THROW("the image has shape [1, 1, H, W]", ORT_INVALID_ARGUMENT);
    const Mat x(static_cast<int>(d[2]), static_cast<int>(d[3]), CV_8U, const_cast<uint8_t *>(in.GetTensorData<uint8_t>()));
    cv::Size s = k.size(x.size());
    Ort::UnownedValue out = ctx.GetOutput(0, {1, 1, s.height, s.width});
    Mat y(s, CV_8U, out.GetTensorMutableData<uint8_t>());
    const uchar *place = y.data;
    k.run(x, y);
    if (y.data != place) ORT_CXX_API_THROW("OpenCV made an output of another size", ORT_FAIL);
  }
};

using Make = Kernel (*)(const Info &);
struct Op : Ort::CustomOpBase<Op, Filter> {
  const char *name;
  Make make;
  Op(const char *n, Make m) : name(n), make(m) {}
  void *CreateKernel(const OrtApi &, const OrtKernelInfo *info) const { return new Filter{make(Info(info))}; }
  const char *GetName() const { return name; }
  size_t GetInputTypeCount() const { return 1; }
  ONNXTensorElementDataType GetInputType(size_t) const { return ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8; }
  size_t GetOutputTypeCount() const { return 1; }
  ONNXTensorElementDataType GetOutputType(size_t) const { return ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8; }
};

const Op opencv_ops[] = {
    {"BitwiseNot", invert}, {"LUT", lut}, {"Threshold", threshold}, {"Transpose", transpose},
    {"Flip", [](const Info &a) { return flip_by(num(a, "flipCode")); }},
    {"CopyMakeBorder", copy_make_border}, {"GaussianBlur", gaussian}, {"Blur", blur}, {"Filter2D", filter2d},
    {"Erode", [](const Info &a) { return morph(false, num(a, "ksize")); }},
    {"Dilate", [](const Info &a) { return morph(true, num(a, "ksize")); }}};
// Those that OpenCV has the same of. `transpose` here is dir=cclock_flip, the plain one, and `erosion` and `dilation` read
// all eight neighbours: at the edge ffmpeg mirrors, which adds no pixel that the window does not hold.
const Op ffmpeg_ops[] = {
    {"negate", invert}, {"lut", lut}, {"transpose", transpose}, {"crop", crop},
    {"hflip", [](const Info &) { return flip_by(1); }}, {"vflip", [](const Info &) { return flip_by(0); }},
    {"erosion", [](const Info &) { return morph(false, 3); }}, {"dilation", [](const Info &) { return morph(true, 3); }}};

}  // namespace

extern "C" __attribute__((visibility("default"))) OrtStatus *RegisterCustomOps(OrtSessionOptions *options, const OrtApiBase *base) {
  const OrtApi *api = base->GetApi(ORT_API_VERSION);
  if (!api) return base->GetApi(1)->CreateStatus(ORT_FAIL, "vision-ops: built for a newer ONNX Runtime");
  Ort::InitApi(api);
  try {
    static Ort::CustomOpDomain cv_domain("nfcxx.opencv"), ff_domain("nfcxx.ffmpeg");
    static const bool once = [] {
      for (const Op &o : opencv_ops) cv_domain.Add(&o);
      for (const Op &o : ffmpeg_ops) ff_domain.Add(&o);
      return true;
    }();
    (void)once;
    Ort::UnownedSessionOptions s(options);
    s.Add(cv_domain);
    s.Add(ff_domain);
    return nullptr;
  } catch (const std::exception &e) { return api->CreateStatus(ORT_FAIL, e.what()); }
}
