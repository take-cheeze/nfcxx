<?php
$base = $argv[1];
$ca = $argv[2];
$version = curl_version();
var_dump(is_int($version['version_number']), $version['version'] !== '',
    ($version['features'] & CURL_VERSION_SSL) !== 0, in_array('https', $version['protocols'], true));
$handle = curl_init($base . '/redirect');
var_dump($handle instanceof CurlHandle, extension_loaded('curl'));
$initialInfo = curl_getinfo($handle);
var_dump($initialInfo['scheme'], $initialInfo['primary_ip'], $initialInfo['content_type'], $initialInfo['total_time_us']);
curl_setopt_array($handle, [
    CURLOPT_CAINFO => $ca,
    CURLOPT_RETURNTRANSFER => true,
    CURLOPT_FOLLOWLOCATION => true,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
    CURLOPT_PROTOCOLS_STR => 'HTTPS',
    CURLOPT_NOSIGNAL => true,
]);
var_dump(curl_exec($handle));
var_dump(curl_getinfo($handle, CURLINFO_HTTP_CODE), curl_getinfo($handle, CURLINFO_REDIRECT_COUNT));
var_dump(curl_getinfo($handle, CURLINFO_APPCONNECT_TIME) > 0);
$info = curl_getinfo($handle);
var_dump($info['content_type'], str_ends_with($info['url'], '/data'), curl_errno($handle), curl_error($handle));
var_dump($info['primary_ip'], $info['primary_port'] === (int) parse_url($base, PHP_URL_PORT),
    $info['local_ip'], $info['local_port'] > 0, $info['scheme']);
var_dump(curl_getinfo($handle, CURLINFO_PRIMARY_IP) === $info['primary_ip'],
    curl_getinfo($handle, CURLINFO_PRIMARY_PORT) === $info['primary_port'],
    curl_getinfo($handle, CURLINFO_SCHEME) === $info['scheme']);
var_dump($info['size_download'], $info['download_content_length'],
    curl_getinfo($handle, CURLINFO_SIZE_DOWNLOAD_T), curl_getinfo($handle, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T));
var_dump($info['total_time_us'] === curl_getinfo($handle, CURLINFO_TOTAL_TIME_T),
    $info['total_time_us'] >= $info['appconnect_time_us'],
    is_float($info['connect_time']), is_float($info['starttransfer_time']));
curl_setopt_array($handle, [
    CURLOPT_URL => $base . '/echo',
    CURLOPT_POSTFIELDS => "a\x00b",
    CURLOPT_HTTPHEADER => ['X-Curl-Test: yes'],
]);
var_dump(bin2hex(curl_exec($handle)));
var_dump(curl_getinfo($handle, CURLINFO_SIZE_UPLOAD_T), curl_getinfo($handle, CURLINFO_CONTENT_LENGTH_UPLOAD_T));
curl_setopt_array($handle, [
    CURLOPT_URL => $base . '/missing',
    CURLOPT_HTTPGET => true,
    CURLOPT_FAILONERROR => true,
]);
var_dump(curl_exec($handle), curl_errno($handle) === CURLE_HTTP_RETURNED_ERROR, curl_error($handle) !== '');
$untrusted = curl_init($base);
curl_setopt_array($untrusted, [CURLOPT_RETURNTRANSFER => true, CURLOPT_PROXY => '', CURLOPT_TIMEOUT => 5]);
var_dump(curl_exec($untrusted), curl_errno($untrusted) === CURLE_SSL_CACERT);
curl_close($handle);

$callbacks = curl_init($base . '/redirect');
$statuses = [];
$body = '';
curl_setopt_array($callbacks, [
    CURLOPT_CAINFO => $ca,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
    CURLOPT_FOLLOWLOCATION => true,
    CURLOPT_RETURNTRANSFER => true,
    CURLOPT_HEADERFUNCTION => function (CurlHandle $current, string $line) use (&$statuses, $callbacks): int {
        if ($current !== $callbacks) throw new RuntimeException('Unexpected cURL handle');
        if (str_starts_with($line, 'HTTP/')) $statuses[] = explode(' ', $line)[1];
        return strlen($line);
    },
    CURLOPT_WRITEFUNCTION => function (CurlHandle $current, string $chunk) use (&$body): int {
        $body .= $chunk;
        return strlen($chunk);
    },
]);
var_dump(curl_exec($callbacks), $statuses, $body);
curl_setopt($callbacks, CURLOPT_RETURNTRANSFER, true);
var_dump(curl_exec($callbacks));
curl_setopt($callbacks, CURLOPT_WRITEFUNCTION, fn ($current, $chunk) => 0);
var_dump(curl_exec($callbacks), curl_errno($callbacks) === CURLE_WRITE_ERROR);
curl_setopt($callbacks, CURLOPT_WRITEFUNCTION, function ($current, $chunk) {
    throw new RuntimeException('response sink failed');
});
try {
    curl_exec($callbacks);
} catch (RuntimeException $error) {
    echo $error->getMessage(), "\n";
}
curl_reset($callbacks);
curl_setopt_array($callbacks, [
    CURLOPT_URL => $base . '/data',
    CURLOPT_CAINFO => $ca,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
    CURLOPT_RETURNTRANSFER => true,
]);
$statuses = [];
var_dump(curl_exec($callbacks), $statuses, curl_errno($callbacks));
curl_setopt_array($callbacks, [
    CURLOPT_URL => $base . '/redirect',
    CURLOPT_FOLLOWLOCATION => true,
    CURLOPT_REDIR_PROTOCOLS => CURLPROTO_HTTP,
]);
var_dump(curl_exec($callbacks), curl_errno($callbacks) === CURLE_UNSUPPORTED_PROTOCOL);
curl_setopt($callbacks, CURLOPT_REDIR_PROTOCOLS_STR, 'https');
var_dump(curl_exec($callbacks));
curl_setopt($callbacks, CURLOPT_PROTOCOLS, CURLPROTO_HTTP);
var_dump(curl_exec($callbacks), curl_errno($callbacks) === CURLE_UNSUPPORTED_PROTOCOL);

$progress = curl_init($base . '/data');
$complete = false;
curl_setopt_array($progress, [
    CURLOPT_CAINFO => $ca,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
    CURLOPT_RETURNTRANSFER => true,
    CURLOPT_PROGRESSFUNCTION => function (CurlHandle $current, int $total, int $received, int $sendTotal, int $sent)
        use ($progress, &$complete): int {
        $complete = $complete || ($current === $progress && $total === 9 && $received === 9 && $sendTotal === 0 && $sent === 0);
        return 0;
    },
]);
var_dump(curl_exec($progress), $complete);
curl_setopt($progress, CURLOPT_NOPROGRESS, false);
var_dump(curl_exec($progress), $complete);
curl_setopt($progress, CURLOPT_XFERINFOFUNCTION, fn ($current, $total, $received, $sendTotal, $sent) => -1);
var_dump(curl_exec($progress), curl_errno($progress) === CURLE_ABORTED_BY_CALLBACK);
curl_setopt($progress, CURLOPT_XFERINFOFUNCTION, function () {
    throw new RuntimeException('progress handler failed');
});
try {
    curl_exec($progress);
} catch (RuntimeException $error) {
    echo $error->getMessage(), "\n";
}
curl_setopt($progress, CURLOPT_NOPROGRESS, true);
var_dump(curl_exec($progress), curl_errno($progress));

$uploaded = false;
curl_setopt_array($progress, [
    CURLOPT_URL => $base . '/echo',
    CURLOPT_POSTFIELDS => "a\x00b",
    CURLOPT_HTTPHEADER => ['X-Curl-Test: yes'],
    CURLOPT_NOPROGRESS => false,
    CURLOPT_XFERINFOFUNCTION => function (CurlHandle $current, int $total, int $received, int $sendTotal, int $sent)
        use (&$uploaded): int {
        $uploaded = $uploaded || ($sendTotal === 3 && $sent === 3);
        return 0;
    },
]);
var_dump(bin2hex(curl_exec($progress)), $uploaded);

$upload = curl_init($base . '/echo');
$payload = "upload\0bytes";
curl_setopt_array($upload, [
    CURLOPT_RETURNTRANSFER => true,
    CURLOPT_CAINFO => $ca,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
    CURLOPT_HTTPHEADER => ['X-Curl-Test: stream', 'Expect:'],
    CURLOPT_UPLOAD => true,
    CURLOPT_INFILESIZE => strlen($payload),
]);
$source = fopen('php://temp', 'w+');
fwrite($source, $payload);
rewind($source);
curl_setopt($upload, CURLOPT_INFILE, $source);
var_dump(bin2hex(curl_exec($upload)));
rewind($source);
$receivedStream = false;
curl_setopt($upload, CURLOPT_READFUNCTION,
    function (CurlHandle $current, $stream, int $length) use ($upload, $source, &$receivedStream): string {
        $receivedStream = $current === $upload && $stream === $source;
        return fread($stream, min(3, $length));
    });
var_dump(bin2hex(curl_exec($upload)), $receivedStream);
curl_setopt($upload, CURLOPT_INFILE, null);
curl_setopt($upload, CURLOPT_READFUNCTION, function (CurlHandle $current, $stream, int $length): string {
    throw new RuntimeException('source read failed');
});
try {
    curl_exec($upload);
} catch (RuntimeException $e) {
    echo $e->getMessage(), "\n";
}
// libcurl's abort sentinel is not exposed as a constant by PHP 8.3.
curl_setopt($upload, CURLOPT_READFUNCTION, fn () => 0x10000000);
var_dump(curl_exec($upload), curl_errno($upload) === CURLE_ABORTED_BY_CALLBACK);
$receivedNull = false;
curl_setopt($upload, CURLOPT_READFUNCTION,
    function (CurlHandle $current, $stream, int $length) use (&$receivedNull, $payload): string {
        $receivedNull = $stream === null;
        return $payload;
    });
var_dump(bin2hex(curl_exec($upload)), $receivedNull);
fclose($source);
