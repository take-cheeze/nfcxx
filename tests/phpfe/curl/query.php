<?php
$base = $argv[1];
$ca = $argv[2];
$handle = curl_init($base . '/redirect');
var_dump($handle instanceof CurlHandle, extension_loaded('curl'));
curl_setopt_array($handle, [
    CURLOPT_CAINFO => $ca,
    CURLOPT_RETURNTRANSFER => true,
    CURLOPT_FOLLOWLOCATION => true,
    CURLOPT_PROXY => '',
    CURLOPT_TIMEOUT => 5,
]);
var_dump(curl_exec($handle));
var_dump(curl_getinfo($handle, CURLINFO_HTTP_CODE), curl_getinfo($handle, CURLINFO_REDIRECT_COUNT));
$info = curl_getinfo($handle);
var_dump($info['content_type'], str_ends_with($info['url'], '/data'), curl_errno($handle), curl_error($handle));
curl_setopt_array($handle, [
    CURLOPT_URL => $base . '/echo',
    CURLOPT_POSTFIELDS => "a\x00b",
    CURLOPT_HTTPHEADER => ['X-Curl-Test: yes'],
]);
var_dump(bin2hex(curl_exec($handle)));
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
