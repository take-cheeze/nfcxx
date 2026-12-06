<?php
// The request as a script sees it under php -S (and under prog --serve): $_SERVER without the times and the client's port.
$s = $_SERVER;
unset($s['REQUEST_TIME'], $s['REQUEST_TIME_FLOAT'], $s['REMOTE_PORT'], $s['DOCUMENT_ROOT'], $s['SCRIPT_FILENAME']);
ksort($s);
var_dump($s, $_GET, $_POST, $_COOKIE, $_REQUEST, $_FILES, file_get_contents('php://input'), php_sapi_name(), PHP_SAPI,
  http_response_code(), headers_list(), basename($_SERVER['SCRIPT_FILENAME']));
$in = fopen('php://input', 'r');
var_dump(stream_get_contents($in));
