<?php

class finfo {
    private $handle = null;

    public function __construct(int $flags = FILEINFO_NONE, ?string $magic_database = null) {
        $handle = __phprt_fileinfo('open', $flags, $magic_database);
        if ($handle === false) throw new Exception('finfo::__construct(): Failed to open magic database');
        $this->handle = $handle;
    }

    public function __destruct() {
        if ($this->handle !== null) __phprt_fileinfo('release', $this->handle);
    }

    private function __clone() {}

    public function file(string $filename, int $flags = FILEINFO_NONE, $context = null): string|false {
        return __phprt_fileinfo('file', $this->handle, $filename, $flags);
    }

    public function buffer(string $string, int $flags = FILEINFO_NONE, $context = null): string|false {
        return __phprt_fileinfo('buffer', $this->handle, $string, $flags);
    }

    public function set_flags(int $flags): bool {
        return __phprt_fileinfo('flags', $this->handle, $flags);
    }
}

function finfo_open(int $flags = FILEINFO_NONE, ?string $magic_database = null): finfo|false {
    try {
        return new finfo($flags, $magic_database);
    } catch (Exception $error) {
        return false;
    }
}
function finfo_close(finfo $finfo): bool { return true; }
function finfo_file(finfo $finfo, string $filename, int $flags = FILEINFO_NONE, $context = null): string|false {
    return $finfo->file($filename, $flags, $context);
}
function finfo_buffer(finfo $finfo, string $string, int $flags = FILEINFO_NONE, $context = null): string|false {
    return $finfo->buffer($string, $flags, $context);
}
function finfo_set_flags(finfo $finfo, int $flags): bool { return $finfo->set_flags($flags); }
function mime_content_type(string $filename): string|false {
    static $finfo = null;
    $finfo ??= finfo_open(FILEINFO_MIME_TYPE) ?: null;
    return $finfo === null ? false : $finfo->file($filename);
}
