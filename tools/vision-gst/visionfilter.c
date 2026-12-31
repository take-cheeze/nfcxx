// visionfilter: a GStreamer element that runs the filters of an ffmpeg command, compiled.
//
//     scripts/uopgen/vision/cli.rb -o kernel.so 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -i in -vf "boxblur=2,scale=1280:720" out'
//     gst-launch-1.0 ... ! videoconvert ! visionfilter location=kernel.so ! ...
//
// The library has the format and the size of its frames in `image_video`, and these are the only caps of the element's pads.
// It is linked against nothing of nfcxx: image_new, image_run and image_free are what scripts/uopgen/targets/host_image.rb writes.
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC(debug);
#define GST_CAT_DEFAULT debug

typedef struct {
  GstVideoFormat format;
  int width, height;
} Side;

typedef struct {
  GstVideoFilter parent;
  gchar *location, *error;  // error: why there is no kernel
  guint threads;
  void *lib;
  void *(*create)(int threads);
  void (*run)(void *plan, const guint8 *const in[], guint8 *const out[]);
  void (*destroy)(void *plan);
  Side in, out;
  int full, matrix;  // what the filters make of the range and the matrix, or -1
  void *plan;
  guint8 *tight[2][GST_VIDEO_MAX_PLANES];  // copies of planes whose rows have gaps
} VisionFilter;
typedef struct { GstVideoFilterClass parent; } VisionFilterClass;

G_DEFINE_TYPE(VisionFilter, vision_filter, GST_TYPE_VIDEO_FILTER)
#define FILTER(o) ((VisionFilter *)(o))

enum { PROP_0, PROP_LOCATION, PROP_THREADS };

#define FORMATS "{ GRAY8, GBR, I420, Y42B, Y444, RGB, BGR, RGBA, BGRA, ARGB, ABGR, BGRx, GBRA, A420 }"
static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE(FORMATS)));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE(FORMATS)));

// ffmpeg's name of a format -> GStreamer's, whose planes are in the same order. yuv440p has none
static GstVideoFormat format_of(const char *name) {
  static const struct { const char *name; GstVideoFormat format; } all[] = {
    {"gray", GST_VIDEO_FORMAT_GRAY8}, {"gbrp", GST_VIDEO_FORMAT_GBR}, {"yuv420p", GST_VIDEO_FORMAT_I420}, {"yuv422p", GST_VIDEO_FORMAT_Y42B},
    {"yuv444p", GST_VIDEO_FORMAT_Y444}, {"rgb24", GST_VIDEO_FORMAT_RGB}, {"bgr24", GST_VIDEO_FORMAT_BGR},
    {"rgba", GST_VIDEO_FORMAT_RGBA}, {"bgra", GST_VIDEO_FORMAT_BGRA}, {"argb", GST_VIDEO_FORMAT_ARGB}, {"abgr", GST_VIDEO_FORMAT_ABGR}, {"bgr0", GST_VIDEO_FORMAT_BGRx},
    {"gbrap", GST_VIDEO_FORMAT_GBRA}, {"yuva420p", GST_VIDEO_FORMAT_A420}};
  for (guint i = 0; i < G_N_ELEMENTS(all); i++)
    if (!strcmp(name, all[i].name)) return all[i].format;
  return GST_VIDEO_FORMAT_UNKNOWN;
}

static gboolean is_yuv(GstVideoFormat f) { return f == GST_VIDEO_FORMAT_I420 || f == GST_VIDEO_FORMAT_Y42B || f == GST_VIDEO_FORMAT_Y444 || f == GST_VIDEO_FORMAT_A420; }

// --- the library

static void stop_kernel(VisionFilter *f) {
  if (f->plan) f->destroy(f->plan);
  f->plan = NULL;
  for (int i = 0; i < 2 * GST_VIDEO_MAX_PLANES; i++) g_clear_pointer(&f->tight[0][0] + i, g_free);
}

static void unload(VisionFilter *f) {
  stop_kernel(f);
  // its OpenMP threads may still be there, so the code stays (RTLD_NODELETE)
  g_clear_pointer(&f->lib, dlclose);
}

static void load(VisionFilter *f) {
  unload(f);
  g_clear_pointer(&f->error, g_free);
  if (!f->location) return;
  // without a slash dlopen looks in the system's directories
  gchar *path = strchr(f->location, '/') ? g_strdup(f->location) : g_strconcat("./", f->location, NULL);
  f->lib = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
  g_free(path);
  if (!f->lib) {
    f->error = g_strdup(dlerror());
    return;
  }
  *(void **)&f->create = dlsym(f->lib, "image_new");
  *(void **)&f->run = dlsym(f->lib, "image_run");
  *(void **)&f->destroy = dlsym(f->lib, "image_free");
  const char *video = dlsym(f->lib, "image_video");
  char in[16], out[16];
  if (!f->create || !f->run || !f->destroy || !video)
    f->error = g_strdup_printf("%s was not made by scripts/uopgen/vision/cli.rb", f->location);
  else if (dlsym(f->lib, "image_window"))
    f->error = g_strdup_printf("%s has filters over time: a frame of it is made of several, and this element gives it one", f->location);
  else if (sscanf(video, "%15s %dx%d %15s %dx%d %d %d", in, &f->in.width, &f->in.height, out, &f->out.width, &f->out.height, &f->full, &f->matrix) != 8)
    f->error = g_strdup_printf("%s: the frames are '%s'", f->location, video);
  else if (!(f->in.format = format_of(in)) || !(f->out.format = format_of(out)))
    f->error = g_strdup_printf("%s: GStreamer has no format %s", f->location, f->in.format ? out : in);
  if (f->error) unload(f);
}

// --- caps

// The caps of the one side for those of the other: its own format and size, and the rest (the frame rate, ...) as it is there
static GstCaps *transform_caps(GstBaseTransform *base, GstPadDirection direction, GstCaps *caps, GstCaps *filter) {
  VisionFilter *f = FILTER(base);
  GstCaps *result;
  if (!f->lib) {
    result = gst_static_pad_template_get_caps(direction == GST_PAD_SINK ? &src_template : &sink_template);
  } else {
    const gboolean forward = direction == GST_PAD_SINK;
    const Side *from = forward ? &f->in : &f->out, *to = forward ? &f->out : &f->in;
    GstCaps *own = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, gst_video_format_to_string(from->format),
                                       "width", G_TYPE_INT, from->width, "height", G_TYPE_INT, from->height, NULL);
    result = gst_caps_intersect_full(caps, own, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref(own);
    result = gst_caps_make_writable(result);
    const gboolean yuv = is_yuv(from->format) && is_yuv(to->format);
    for (guint i = 0; i < gst_caps_get_size(result); i++) {
      GstStructure *s = gst_caps_get_structure(result, i);
      if (from->format != to->format) gst_structure_remove_field(s, "chroma-site");
      if (from->format != to->format || !yuv || f->full >= 0 || f->matrix >= 0) {
        const gchar *text = gst_structure_get_string(s, "colorimetry");
        GstVideoColorimetry c = {GST_VIDEO_COLOR_RANGE_16_235, GST_VIDEO_COLOR_MATRIX_BT601, GST_VIDEO_TRANSFER_BT601, GST_VIDEO_COLOR_PRIMARIES_UNKNOWN};
        // backward it can be any
        gboolean known = forward && is_yuv(to->format) && (yuv ? text && gst_video_colorimetry_from_string(&c, text) : TRUE);
        gst_structure_remove_field(s, "colorimetry");
        if (known) {
          if (f->full >= 0) c.range = f->full ? GST_VIDEO_COLOR_RANGE_0_255 : GST_VIDEO_COLOR_RANGE_16_235;
          if (f->matrix >= 0) c.matrix = gst_video_color_matrix_from_iso(f->matrix);
          gchar *now = gst_video_colorimetry_to_string(&c);
          gst_structure_set(s, "colorimetry", G_TYPE_STRING, now, NULL);
          g_free(now);
        }
      }
      gst_structure_set(s, "format", G_TYPE_STRING, gst_video_format_to_string(to->format), "width", G_TYPE_INT, to->width,
                        "height", G_TYPE_INT, to->height, NULL);
    }
  }
  if (filter) {
    GstCaps *both = gst_caps_intersect_full(filter, result, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref(result);
    result = both;
  }
  GST_DEBUG_OBJECT(f, "%" GST_PTR_FORMAT " -> %" GST_PTR_FORMAT, caps, result);
  return result;
}

// --- frames

static gboolean start(GstBaseTransform *base) {
  VisionFilter *f = FILTER(base);
  if (!f->lib) {
    if (f->location) GST_ELEMENT_ERROR(f, RESOURCE, OPEN_READ, ("The compiled filters cannot be used."), ("%s", f->error));
    else GST_ELEMENT_ERROR(f, RESOURCE, NOT_FOUND, ("The property location is not set."), ("scripts/uopgen/vision/cli.rb -o kernel.so makes the library"));
    return FALSE;
  }
  if (!(f->plan = f->create(f->threads ? (int)f->threads : (int)g_get_num_processors()))) {
    GST_ELEMENT_ERROR(f, RESOURCE, FAILED, (NULL), ("no memory for the kernel"));
    return FALSE;
  }
  return TRUE;
}

static gboolean stop(GstBaseTransform *base) {
  stop_kernel(FILTER(base));
  return TRUE;
}

// The kernel's rows have no gaps. A plane that is the same in the frame is used as it is, else a copy of it
static guint8 *plane(VisionFilter *f, GstVideoFrame *v, int side, guint p, gsize *row, int *rows) {
  gint comp[GST_VIDEO_MAX_COMPONENTS];
  gst_video_format_info_component(v->info.finfo, p, comp);
  *row = (gsize)GST_VIDEO_FRAME_COMP_WIDTH(v, comp[0]) * GST_VIDEO_FRAME_COMP_PSTRIDE(v, comp[0]);
  *rows = GST_VIDEO_FRAME_COMP_HEIGHT(v, comp[0]);
  if ((gsize)GST_VIDEO_FRAME_PLANE_STRIDE(v, p) == *row) return GST_VIDEO_FRAME_PLANE_DATA(v, p);
  if (!f->tight[side][p]) f->tight[side][p] = g_malloc(*row * *rows + 64);
  return f->tight[side][p];
}

static GstFlowReturn transform_frame(GstVideoFilter *base, GstVideoFrame *in, GstVideoFrame *out) {
  VisionFilter *f = FILTER(base);
  guint8 *from[GST_VIDEO_MAX_PLANES], *to[GST_VIDEO_MAX_PLANES];
  gsize row;
  int rows;
  for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES(in); p++) {
    const guint8 *s = GST_VIDEO_FRAME_PLANE_DATA(in, p);
    from[p] = plane(f, in, 0, p, &row, &rows);
    if (from[p] != s)
      for (int y = 0; y < rows; y++) memcpy(from[p] + y * row, s + (gssize)y * GST_VIDEO_FRAME_PLANE_STRIDE(in, p), row);
  }
  for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES(out); p++) to[p] = plane(f, out, 1, p, &row, &rows);
  f->run(f->plan, (const guint8 *const *)from, to);
  for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES(out); p++) {
    guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(out, p);
    const guint8 *s = plane(f, out, 1, p, &row, &rows);
    if (s != d)
      for (int y = 0; y < rows; y++) memcpy(d + (gssize)y * GST_VIDEO_FRAME_PLANE_STRIDE(out, p), s + y * row, row);
  }
  return GST_FLOW_OK;
}

// --- the object

static void set_property(GObject *o, guint id, const GValue *value, GParamSpec *spec) {
  VisionFilter *f = FILTER(o);
  if (id == PROP_LOCATION) {
    if (f->plan) {
      GST_WARNING_OBJECT(f, "the location cannot change while frames pass");
      return;
    }
    g_free(f->location);
    f->location = g_value_dup_string(value);
    load(f);
    gst_base_transform_reconfigure_sink(GST_BASE_TRANSFORM(f));
  } else if (id == PROP_THREADS) {
    f->threads = g_value_get_uint(value);
  } else {
    G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, spec);
  }
}

static void get_property(GObject *o, guint id, GValue *value, GParamSpec *spec) {
  VisionFilter *f = FILTER(o);
  if (id == PROP_LOCATION) g_value_set_string(value, f->location);
  else if (id == PROP_THREADS) g_value_set_uint(value, f->threads);
  else G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, spec);
}

static void finalize(GObject *o) {
  VisionFilter *f = FILTER(o);
  unload(f);
  g_free(f->location);
  g_free(f->error);
  G_OBJECT_CLASS(vision_filter_parent_class)->finalize(o);
}

static void vision_filter_init(VisionFilter *f) { (void)f; }

static void vision_filter_class_init(VisionFilterClass *c) {
  GObjectClass *object = G_OBJECT_CLASS(c);
  GstElementClass *element = GST_ELEMENT_CLASS(c);
  GstBaseTransformClass *transform = GST_BASE_TRANSFORM_CLASS(c);
  object->set_property = set_property;
  object->get_property = get_property;
  object->finalize = finalize;
  g_object_class_install_property(object, PROP_LOCATION, g_param_spec_string(
      "location", "Location", "The compiled filters: the library that scripts/uopgen/vision/cli.rb -o kernel.so writes", NULL,
      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property(object, PROP_THREADS, g_param_spec_uint(
      "threads", "Threads", "The threads that share a frame (0: as many as there are processors)", 0, 1024, 0,
      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  gst_element_class_set_static_metadata(element, "Compiled ffmpeg filters", "Filter/Effect/Video",
                                        "Runs filters that nfcxx compiled from ONNX", "nfcxx");
  gst_element_class_add_static_pad_template(element, &sink_template);
  gst_element_class_add_static_pad_template(element, &src_template);
  transform->transform_caps = transform_caps;
  transform->start = start;
  transform->stop = stop;
  transform->passthrough_on_same_caps = FALSE;
  GST_VIDEO_FILTER_CLASS(c)->transform_frame = transform_frame;
}

static gboolean plugin_init(GstPlugin *plugin) {
  GST_DEBUG_CATEGORY_INIT(debug, "visionfilter", 0, "compiled filters");
  return gst_element_register(plugin, "visionfilter", GST_RANK_NONE, vision_filter_get_type());
}

#define PACKAGE "nfcxx"
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, visionfilter, "Compiled ffmpeg filters", plugin_init, "1", "MIT/X11", "nfcxx",
                  "https://github.com/take-cheeze/nfcxx")
