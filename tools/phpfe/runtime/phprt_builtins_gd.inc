/* The GD prelude owns image handles. libgd supplies pixel operations and codecs. */
#include <gd.h>
#include <webp/decode.h>

enum { PHPRT_GD_GIF = 1, PHPRT_GD_JPEG = 2, PHPRT_GD_PNG = 3, PHPRT_GD_WEBP = 18 };

static int gd_format(const PStr *s) {
  if (s->len >= 6 && (!memcmp(s->s, "GIF87a", 6) || !memcmp(s->s, "GIF89a", 6))) return PHPRT_GD_GIF;
  if (s->len >= 3 && !memcmp(s->s, "\xff\xd8\xff", 3)) return PHPRT_GD_JPEG;
  if (s->len >= 8 && !memcmp(s->s, "\x89PNG\r\n\x1a\n", 8)) return PHPRT_GD_PNG;
  if (s->len >= 12 && !memcmp(s->s, "RIFF", 4) && !memcmp(s->s + 8, "WEBP", 4)) return PHPRT_GD_WEBP;
  return 0;
}

static unsigned gd_be16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }

static uint32_t gd_be32(const unsigned char *p) {
  return (uint32_t)gd_be16(p) << 16 | gd_be16(p + 2);
}

static int gd_jpeg_info(const unsigned char *p, size_t len, unsigned *w, unsigned *h, int *bits, int *channels) {
  size_t pos = 2;
  while (pos < len && p[pos++] == 0xff) {
    while (pos < len && p[pos] == 0xff) pos++;
    if (len - pos < 3) return 0;
    unsigned marker = p[pos++];
    if (marker == 0xd9 || marker == 0xda) return 0;
    unsigned size = gd_be16(p + pos);
    if (size < 2 || size > len - pos) return 0;
    if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc) {
      if (size < 8) return 0;
      *bits = p[pos + 2];
      *h = gd_be16(p + pos + 3);
      *w = gd_be16(p + pos + 5);
      *channels = p[pos + 7];
      return 1;
    }
    pos += size;
  }
  return 0;
}

static void gd_image_info(PV *r, const PStr *s) {
  const unsigned char *p = (const unsigned char *)s->s;
  int type = gd_format(s), bits = 0, channels = 0;
  unsigned w = 0, h = 0;
  const char *mime = NULL;
  switch (type) {
    case PHPRT_GD_GIF:
      if (s->len < 11) break;
      w = p[6] | (unsigned)p[7] << 8;
      h = p[8] | (unsigned)p[9] << 8;
      if (p[10] & 0x80) bits = (p[10] & 7) + 1;
      channels = 3;
      mime = "image/gif";
      break;
    case PHPRT_GD_JPEG:
      if (gd_jpeg_info(p, s->len, &w, &h, &bits, &channels)) mime = "image/jpeg";
      break;
    case PHPRT_GD_PNG:
      if (s->len < 25 || memcmp(p + 12, "IHDR", 4)) break;
      w = gd_be32(p + 16);
      h = gd_be32(p + 20);
      bits = p[24];
      mime = "image/png";
      break;
    case PHPRT_GD_WEBP: {
      int width, height;
      if (!WebPGetInfo(p, s->len, &width, &height)) break;
      w = width;
      h = height;
      bits = 8;
      mime = "image/webp";
      break;
    }
  }
  if (!mime || !w || !h) {
    set_bool(r, 0);
    return;
  }
  PArr *result = new_arr(7);
  set_long(arr_append(result), w);
  set_long(arr_append(result), h);
  set_long(arr_append(result), type);
  char dimensions[80];
  snprintf(dimensions, sizeof dimensions, "width=\"%u\" height=\"%u\"", w, h);
  set_pstr(arr_append(result), cstr(dimensions));
  if (bits) set_long(arr_set_cstr(result, "bits"), bits);
  if (channels) set_long(arr_set_cstr(result, "channels"), channels);
  set_pstr(arr_set_cstr(result, "mime"), cstr(mime));
  set_parr(r, result);
}

static gdImagePtr gd_decode(PStr *s, int type) {
  if (s->len > INT_MAX) return NULL;
  if (!type) type = gd_format(s);
  switch (type) {
    case PHPRT_GD_GIF: return gdImageCreateFromGifPtr((int)s->len, s->s);
    case PHPRT_GD_JPEG: return gdImageCreateFromJpegPtr((int)s->len, s->s);
    case PHPRT_GD_PNG: return gdImageCreateFromPngPtr((int)s->len, s->s);
    case PHPRT_GD_WEBP: return gdImageCreateFromWebpPtr((int)s->len, s->s);
    default: return NULL;
  }
}

static PRes *gd_handle(const PV *v) {
  if (v->tag != PHP_RESOURCE || strcmp(res_of(v)->type, "gd image") || !res_of(v)->dir)
    fatalf("Error", "GdImage object is not initialized");
  return res_of(v);
}

static void gd_result(PV *result, gdImagePtr image) {
  if (image) phprt_new_res(result, NULL, image)->type = "gd image";
  else set_bool(result, 0);
}

static int gd_int(const PV *v) {
  int64_t n = get_long(v);
  if (n < INT_MIN || n > INT_MAX) fatalf("ValueError", "GD argument is out of range");
  return (int)n;
}

static int gd_builtin(PV *r, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
#define ARG(i) deref(&args[i])
#define REQUIRE_ARGS(n) if (nargs < (n)) fatalf("ArgumentCountError", "__phprt_gd(): Missing arguments")
  if (!strcmp(op, "version")) {
    set_pstr(r, cstr(gdVersionString()));
    return 1;
  }
  REQUIRE_ARGS(2);
  if (!strcmp(op, "info")) {
    gd_image_info(r, to_str(ARG(1)));
    return 1;
  }
  if (!strcmp(op, "create")) {
    REQUIRE_ARGS(4);
    int64_t width = get_long(ARG(1)), height = get_long(ARG(2));
    int truecolor = phprt_truthy(ARG(3));
    const char *name = truecolor ? "imagecreatetruecolor" : "imagecreate";
    if (width <= 0 || width >= INT_MAX)
      fatalf("ValueError", "%s(): Argument #1 ($width) must be greater than 0", name);
    if (height <= 0 || height >= INT_MAX)
      fatalf("ValueError", "%s(): Argument #2 ($height) must be greater than 0", name);
    gd_result(r, truecolor ? gdImageCreateTrueColor(width, height) : gdImageCreate(width, height));
    return 1;
  }
  if (!strcmp(op, "decode")) {
    REQUIRE_ARGS(3);
    gd_result(r, gd_decode(to_str(ARG(1)), gd_int(ARG(2))));
    return 1;
  }
  PRes *handle = gd_handle(ARG(1));
  gdImagePtr image = handle->dir;
  if (!strcmp(op, "release")) {
    gdImageDestroy(image);
    handle->dir = NULL;
    set_null(r);
  } else if (!strcmp(op, "width")) {
    set_long(r, gdImageSX(image));
  } else if (!strcmp(op, "height")) {
    set_long(r, gdImageSY(image));
  } else if (!strcmp(op, "truecolor")) {
    set_bool(r, gdImageTrueColor(image));
  } else if (!strcmp(op, "colors")) {
    set_long(r, gdImageColorsTotal(image));
  } else if (!strcmp(op, "to_palette")) {
    REQUIRE_ARGS(4);
    int64_t colors = get_long(ARG(3));
    if (colors <= 0 || colors > INT_MAX)
      fatalf("ValueError", "imagetruecolortopalette(): Argument #3 ($num_colors) must be greater than 0 and less than %d", INT_MAX);
    int converted = gdImageTrueColorToPalette(image, phprt_truthy(ARG(2)), (int)colors);
    if (!converted) warnf("imagetruecolortopalette(): Couldn't convert to palette");
    set_bool(r, converted);
  } else if (!strcmp(op, "to_truecolor")) {
    set_bool(r, gdImagePaletteToTrueColor(image));
  } else if (!strcmp(op, "transparent")) {
    REQUIRE_ARGS(3);
    if (ARG(2)->tag != PHP_NULL) gdImageColorTransparent(image, (int)get_long(ARG(2)));
    set_long(r, gdImageGetTransparent(image));
  } else if (!strcmp(op, "interlace")) {
    REQUIRE_ARGS(3);
    if (ARG(2)->tag != PHP_NULL) gdImageInterlace(image, phprt_truthy(ARG(2)));
    set_bool(r, gdImageGetInterlaced(image));
  } else if (!strcmp(op, "blending") || !strcmp(op, "alpha")) {
    REQUIRE_ARGS(3);
    int mode = phprt_truthy(ARG(2));
    if (!strcmp(op, "blending")) gdImageAlphaBlending(image, mode);
    else gdImageSaveAlpha(image, mode);
    set_bool(r, 1);
  } else if (!strcmp(op, "allocate")) {
    REQUIRE_ARGS(6);
    int red = gd_int(ARG(2)), green = gd_int(ARG(3)), blue = gd_int(ARG(4)), alpha = gd_int(ARG(5));
    if (red < 0 || red > 255 || green < 0 || green > 255 || blue < 0 || blue > 255 || alpha < 0 || alpha > 127)
      fatalf("ValueError", "GD color or alpha is out of range");
    int color = gdImageColorAllocateAlpha(image, red, green, blue, alpha);
    if (color >= 0) set_long(r, color);
    else set_bool(r, 0);
  } else if (!strcmp(op, "fill")) {
    REQUIRE_ARGS(7);
    gdImageFilledRectangle(image, gd_int(ARG(2)), gd_int(ARG(3)), gd_int(ARG(4)), gd_int(ARG(5)), gd_int(ARG(6)));
    set_bool(r, 1);
  } else if (!strcmp(op, "pixel")) {
    REQUIRE_ARGS(4);
    int x = gd_int(ARG(2)), y = gd_int(ARG(3));
    if (gdImageBoundsSafe(image, x, y)) set_long(r, gdImageGetPixel(image, x, y));
    else {
      noticef("imagecolorat(): %d,%d is out of bounds", x, y);
      set_bool(r, 0);
    }
  } else if (!strcmp(op, "flip")) {
    REQUIRE_ARGS(3);
    switch (get_long(ARG(2))) {
      case GD_FLIP_HORIZONTAL: gdImageFlipHorizontal(image); break;
      case GD_FLIP_VERTICAL: gdImageFlipVertical(image); break;
      case GD_FLIP_BOTH: gdImageFlipBoth(image); break;
      default:
        fatalf("ValueError", "imageflip(): Argument #2 ($mode) must be one of IMG_FLIP_VERTICAL, IMG_FLIP_HORIZONTAL, or IMG_FLIP_BOTH");
    }
    set_bool(r, 1);
  } else if (!strcmp(op, "rotate")) {
    REQUIRE_ARGS(4);
    double angle = get_double(ARG(2));
    if (angle < INT_MIN / 100 || angle > INT_MAX / 100)
      fatalf("ValueError", "imagerotate(): Argument #2 ($angle) must be between %d and %d", INT_MIN / 100, INT_MAX / 100);
    int color = gd_int(ARG(3));
    gd_result(r, isnan(angle) ? NULL : gdImageRotateInterpolated(image, (float)fmod(angle, 360.0), color));
  } else if (!strcmp(op, "resample")) {
    REQUIRE_ARGS(11);
    gdImagePtr src = gd_handle(ARG(2))->dir;
    int dw = gd_int(ARG(7)), dh = gd_int(ARG(8)), sw = gd_int(ARG(9)), sh = gd_int(ARG(10));
    if (dw > 0 && dh > 0)
      gdImageCopyResampled(image, src, gd_int(ARG(3)), gd_int(ARG(4)), gd_int(ARG(5)),
                           gd_int(ARG(6)), dw, dh, sw, sh);
    set_bool(r, 1);
  } else if (!strcmp(op, "encode")) {
    REQUIRE_ARGS(4);
    int size = 0, quality = gd_int(ARG(3));
    void *data = NULL;
    switch (gd_int(ARG(2))) {
      case PHPRT_GD_GIF: data = gdImageGifPtr(image, &size); break;
      case PHPRT_GD_JPEG: data = gdImageJpegPtr(image, &size, quality); break;
      case PHPRT_GD_PNG: data = gdImagePngPtrEx(image, &size, quality); break;
      case PHPRT_GD_WEBP: data = gdImageWebpPtrEx(image, &size, quality); break;
    }
    if (!data) set_bool(r, 0);
    else {
      set_pstr(r, new_str(data, size));
      gdFree(data);
    }
  } else {
    fatalf("Error", "__phprt_gd(): Unknown operation %s", op);
  }
#undef REQUIRE_ARGS
#undef ARG
  return 1;
}
