<?php

var_dump(extension_loaded('gd'), (imagetypes() & (IMG_PNG | IMG_JPG | IMG_GIF | IMG_WEBP)) === (IMG_PNG | IMG_JPG | IMG_GIF | IMG_WEBP));
$capabilities = gd_info();
var_dump($capabilities['GD Version'] !== '', $capabilities['GIF Read Support'], $capabilities['GIF Create Support'],
    $capabilities['JPEG Support'], $capabilities['PNG Support'], $capabilities['WebP Support']);
$source = imagecreatetruecolor(20, 12);
var_dump($source instanceof GdImage, imagesx($source), imagesy($source), imageistruecolor($source));
var_dump(imagealphablending($source, false), imagesavealpha($source, true));
$color = imagecolorallocatealpha($source, 90, 40, 210, 40);
var_dump($color, imagefilledrectangle($source, 0, 0, 19, 11, $color));
$thumb = imagecreatetruecolor(10, 6);
imagealphablending($thumb, false);
imagesavealpha($thumb, true);
var_dump(imagecopyresampled($thumb, $source, 0, 0, 0, 0, 10, 6, 20, 12));
var_dump(imageinterlace($thumb), imageinterlace($thumb, true), imageinterlace($thumb, false));

$pattern = imagecreatetruecolor(3, 2);
imagefilledrectangle($pattern, 0, 0, 0, 0, 0xff0000);
imagefilledrectangle($pattern, 2, 1, 2, 1, 0x0000ff);
foreach ([90, -90, 180, 33.5] as $angle) {
    $rotated = imagerotate($pattern, $angle, 0);
    var_dump(imagesx($rotated), imagesy($rotated), imagecolorat($rotated, 0, 0));
}
$flipped = imagecreatetruecolor(3, 2);
var_dump(imagecopyresampled($flipped, $pattern, 0, 0, 2, 0, 3, 2, -3, 2));
var_dump(imagecolorat($flipped, 2, 0), imagecolorat($flipped, 0, 1));
var_dump(imageflip($flipped, IMG_FLIP_BOTH));
var_dump(imagecolorat($flipped, 0, 1), imagecolorat($flipped, 2, 0));
try {
    imageflip($flipped, 0);
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}

$file = tempnam(sys_get_temp_dir(), 'phpfe-gd-');
try {
    foreach (['png', 'jpeg', 'gif', 'webp'] as $format) {
        $write = 'image' . $format;
        $read = 'imagecreatefrom' . $format;
        var_dump($write($thumb, $file));
        $info = getimagesize($file, $extra);
        var_dump($info[0], $info[1], $info[2], $info[3], $info['mime'], is_array($extra));
        $readImage = $read($file);
        var_dump($readImage instanceof GdImage, imagesx($readImage), imagesy($readImage));
    }
    ob_start();
    imagewebp($thumb);
    $webp = ob_get_clean();
    var_dump(getimagesizefromstring($webp));
    $decoded = imagecreatefromstring($webp);
    var_dump(imagesx($decoded), imagesy($decoded), imagedestroy($decoded), imagesx($decoded));
    var_dump(@getimagesizefromstring('not an image'));
} finally {
    unlink($file);
}

$palette = imagecreate(3, 2);
$background = imagecolorallocate($palette, 18, 24, 36);
$foreground = imagecolorallocate($palette, 200, 160, 40);
imagefilledrectangle($palette, 1, 0, 1, 0, $foreground);
var_dump(imageistruecolor($palette), imagecolorstotal($palette), imagecolorat($palette, 1, 0));
var_dump(imagecolortransparent($palette), imagecolortransparent($palette, $background));
var_dump(imagecolortransparent($palette, null));
var_dump(imagetruecolortopalette($palette, false, imagecolorstotal($palette)));
ob_start();
imagepng($palette);
$indexedPng = ob_get_clean();
$decodedPalette = imagecreatefromstring($indexedPng);
var_dump(imageistruecolor($decodedPalette), imagecolortransparent($decodedPalette) === imagecolorat($decodedPalette, 0, 0));
var_dump(imagepalettetotruecolor($decodedPalette), imageistruecolor($decodedPalette));
var_dump(imagecolorat($decodedPalette, 0, 0) >> 24, imagecolorat($decodedPalette, 1, 0));

$quantized = imagecreatetruecolor(3, 2);
imagefilledrectangle($quantized, 1, 0, 2, 1, 0xff0000);
var_dump(imagetruecolortopalette($quantized, true, 2), imageistruecolor($quantized), imagecolorstotal($quantized) === 2);
var_dump(imagecolorat($quantized, 0, 0) !== imagecolorat($quantized, 1, 0));
try {
    imagetruecolortopalette($quantized, false, 0);
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}
