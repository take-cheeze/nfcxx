<?php

final class CurlHandle {
    private $handle;

    private function __construct($handle) {
        $this->handle = $handle;
    }

    public static function open(?string $url): CurlHandle|false {
        $handle = __phprt_curl('init');
        if ($handle === false) return false;
        $curl = new self($handle);
        if ($url !== null && !$curl->option(CURLOPT_URL, $url)) return false;
        return $curl;
    }

    public function __destruct() {
        __phprt_curl('release', $this->handle);
    }

    private function __clone() {}
    public function option(int $option, mixed $value): bool {
        return __phprt_curl('setopt', $this->handle, $option, $value);
    }
    public function execute(): string|bool {
        return __phprt_curl('exec', $this->handle, $this);
    }
    public function reset(): void { __phprt_curl('reset', $this->handle); }
    public function close(): void { __phprt_curl('close', $this->handle); }
    public function info(?int $option): mixed {
        return __phprt_curl('info', $this->handle, $option ?? 0);
    }
    public function errno(): int {
        return __phprt_curl('errno', $this->handle);
    }
    public function error(): string {
        return __phprt_curl('error', $this->handle);
    }
}

function curl_init(?string $url = null): CurlHandle|false { return CurlHandle::open($url); }
function curl_version(): array|false { return __phprt_curl('version'); }
function curl_setopt(CurlHandle $handle, int $option, mixed $value): bool { return $handle->option($option, $value); }
function curl_setopt_array(CurlHandle $handle, array $options): bool {
    foreach ($options as $option => $value) {
        if (!is_int($option)) throw new ValueError('curl_setopt_array(): Argument #2 ($options) must contain only valid cURL options');
        if (!$handle->option($option, $value)) return false;
    }
    return true;
}
function curl_exec(CurlHandle $handle): string|bool { return $handle->execute(); }
function curl_getinfo(CurlHandle $handle, ?int $option = null): mixed { return $handle->info($option); }
function curl_errno(CurlHandle $handle): int { return $handle->errno(); }
function curl_error(CurlHandle $handle): string { return $handle->error(); }
function curl_close(CurlHandle $handle): void { $handle->close(); }
function curl_reset(CurlHandle $handle): void { $handle->reset(); }
