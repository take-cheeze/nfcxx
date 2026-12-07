<?php

var_dump(extension_loaded('fileinfo'), function_exists('finfo_open'));
$info = new finfo(FILEINFO_MIME_TYPE);
$png = base64_decode('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jScQAAAAASUVORK5CYII=');
var_dump($info->buffer($png), $info->buffer("hello\n", FILEINFO_MIME), $info->buffer($png));
$file = tempnam(sys_get_temp_dir(), 'phpfe-finfo-');
try {
    file_put_contents($file, $png);
    var_dump($info->file($file), mime_content_type($file));
    $procedural = finfo_open(FILEINFO_MIME_TYPE);
    var_dump(finfo_file($procedural, $file), finfo_set_flags($procedural, FILEINFO_MIME_ENCODING));
    var_dump(finfo_buffer($procedural, "ASCII text\n"), finfo_close($procedural));
    var_dump(finfo_buffer($procedural, $png, FILEINFO_MIME_TYPE));
} finally {
    unlink($file);
}
