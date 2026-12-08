<?php

final class GdImage {
    private function __construct(private $handle) {}
    private function __clone() {}

    public static function fromHandle($handle): GdImage|false {
        return $handle === false ? false : new self($handle);
    }

    public function __destruct() {
        __phprt_gd('release', $this->handle);
    }

    public function handle() { return $this->handle; }
}

function gd_info(): array {
    return [
        'GD Version' => __phprt_gd('version'),
        'FreeType Support' => false,
        'GIF Read Support' => true,
        'GIF Create Support' => true,
        'JPEG Support' => true,
        'PNG Support' => true,
        'WBMP Support' => false,
        'XPM Support' => false,
        'XBM Support' => false,
        'WebP Support' => true,
        'BMP Support' => false,
        'AVIF Support' => false,
        'TGA Read Support' => false,
        'JIS-mapped Japanese Font Support' => false,
    ];
}

function imagetypes(): int { return IMG_GIF | IMG_JPG | IMG_PNG | IMG_WEBP; }

function imagecreate(int $width, int $height): GdImage|false {
    return GdImage::fromHandle(__phprt_gd('create', $width, $height, false));
}
function imagecreatetruecolor(int $width, int $height): GdImage|false {
    return GdImage::fromHandle(__phprt_gd('create', $width, $height, true));
}

function imagecreatefromstring(string $data): GdImage|false {
    $image = GdImage::fromHandle(__phprt_gd('decode', $data, 0));
    if ($image === false) trigger_error('imagecreatefromstring(): Could not decode image', E_USER_WARNING);
    return $image;
}

function __phprt_gd_load(string $filename, int $format): GdImage|false {
    $data = file_get_contents($filename);
    return $data === false ? false : GdImage::fromHandle(__phprt_gd('decode', $data, $format));
}

function imagecreatefromgif(string $filename): GdImage|false { return __phprt_gd_load($filename, IMAGETYPE_GIF); }
function imagecreatefromjpeg(string $filename): GdImage|false { return __phprt_gd_load($filename, IMAGETYPE_JPEG); }
function imagecreatefrompng(string $filename): GdImage|false { return __phprt_gd_load($filename, IMAGETYPE_PNG); }
function imagecreatefromwebp(string $filename): GdImage|false { return __phprt_gd_load($filename, IMAGETYPE_WEBP); }

function imagesx(GdImage $image): int { return __phprt_gd('width', $image->handle()); }
function imagesy(GdImage $image): int { return __phprt_gd('height', $image->handle()); }
function imageistruecolor(GdImage $image): bool { return __phprt_gd('truecolor', $image->handle()); }
function imagecolorstotal(GdImage $image): int { return __phprt_gd('colors', $image->handle()); }
function imagedestroy(GdImage $image): bool { return true; }
function imagetruecolortopalette(GdImage $image, bool $dither, int $num_colors): bool {
    return __phprt_gd('to_palette', $image->handle(), $dither, $num_colors);
}
function imagepalettetotruecolor(GdImage $image): bool {
    return __phprt_gd('to_truecolor', $image->handle());
}
function imagecolortransparent(GdImage $image, ?int $color = null): int {
    return __phprt_gd('transparent', $image->handle(), $color);
}

function imagealphablending(GdImage $image, bool $enable): bool {
    return __phprt_gd('blending', $image->handle(), $enable);
}
function imagesavealpha(GdImage $image, bool $enable): bool {
    return __phprt_gd('alpha', $image->handle(), $enable);
}
function imageinterlace(GdImage $image, ?bool $enable = null): bool {
    return __phprt_gd('interlace', $image->handle(), $enable);
}

function imagecolorallocatealpha(GdImage $image, int $red, int $green, int $blue, int $alpha): int|false {
    return __phprt_gd('allocate', $image->handle(), $red, $green, $blue, $alpha);
}
function imagecolorallocate(GdImage $image, int $red, int $green, int $blue): int|false {
    return imagecolorallocatealpha($image, $red, $green, $blue, 0);
}
function imagefilledrectangle(GdImage $image, int $x1, int $y1, int $x2, int $y2, int $color): bool {
    return __phprt_gd('fill', $image->handle(), $x1, $y1, $x2, $y2, $color);
}
function imagecolorat(GdImage $image, int $x, int $y): int|false {
    return __phprt_gd('pixel', $image->handle(), $x, $y);
}
function imageflip(GdImage $image, int $mode): true {
    return __phprt_gd('flip', $image->handle(), $mode);
}
function imagerotate(GdImage $image, float $angle, int $background_color): GdImage|false {
    return GdImage::fromHandle(__phprt_gd('rotate', $image->handle(), $angle, $background_color));
}
function imagecopyresampled(GdImage $dst_image, GdImage $src_image, int $dst_x, int $dst_y,
    int $src_x, int $src_y, int $dst_width, int $dst_height, int $src_width, int $src_height): bool {
    return __phprt_gd('resample', $dst_image->handle(), $src_image->handle(), $dst_x, $dst_y, $src_x, $src_y,
        $dst_width, $dst_height, $src_width, $src_height);
}

function __phprt_gd_save(GdImage $image, $file, int $format, int $quality): bool {
    $data = __phprt_gd('encode', $image->handle(), $format, $quality);
    if ($data === false) return false;
    if ($file === null) {
        echo $data;
        return true;
    }
    $written = is_resource($file) ? fwrite($file, $data) : file_put_contents($file, $data);
    return $written === strlen($data);
}

function imagegif(GdImage $image, $file = null): bool { return __phprt_gd_save($image, $file, IMAGETYPE_GIF, -1); }
function imagejpeg(GdImage $image, $file = null, int $quality = -1): bool {
    return __phprt_gd_save($image, $file, IMAGETYPE_JPEG, $quality);
}
function imagepng(GdImage $image, $file = null, int $quality = -1, int $filters = -1): bool {
    return __phprt_gd_save($image, $file, IMAGETYPE_PNG, $quality);
}
function imagewebp(GdImage $image, $file = null, int $quality = -1): bool {
    return __phprt_gd_save($image, $file, IMAGETYPE_WEBP, $quality);
}

function getimagesizefromstring(string $string, &$image_info = null): array|false {
    $image_info = [];
    return __phprt_gd('info', $string);
}
function getimagesize(string $filename, &$image_info = null): array|false {
    $data = file_get_contents($filename);
    if ($data === false) {
        $image_info = [];
        return false;
    }
    return getimagesizefromstring($data, $image_info);
}
