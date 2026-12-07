<?php

var_dump(extension_loaded('mysqli'), function_exists('mysqli_connect'));
$host = getenv('PHPFE_MYSQL_HOST') ?: '127.0.0.1';
$port = (int)(getenv('PHPFE_MYSQL_PORT') ?: 3306);
$user = getenv('PHPFE_MYSQL_USER');
$password = getenv('PHPFE_MYSQL_PASSWORD');
$database = getenv('PHPFE_MYSQL_DATABASE');

mysqli_report(MYSQLI_REPORT_OFF);
$db = mysqli_init();
var_dump(mysqli_real_connect($db, $host, $user, $password, null, $port));
var_dump($db->connect_errno, $db->connect_error, mysqli_connect_errno(), mysqli_connect_error());
var_dump(mysqli_set_charset($db, 'utf8mb4'), mysqli_character_set_name($db));
var_dump(mysqli_select_db($db, $database), strlen(mysqli_get_server_info($db)) > 0);

var_dump(mysqli_query($db, 'CREATE TEMPORARY TABLE phpfe_mysqli (id INT AUTO_INCREMENT PRIMARY KEY, payload VARBINARY(64), note TEXT NULL)'));
$bytes = "a'\\b\0c";
$escaped = mysqli_real_escape_string($db, $bytes);
var_dump(mysqli_query($db, "INSERT INTO phpfe_mysqli (payload) VALUES ('$escaped')"));
var_dump(mysqli_affected_rows($db), mysqli_insert_id($db));

$result = mysqli_query($db, 'SELECT id, payload, note FROM phpfe_mysqli');
var_dump($result instanceof mysqli_result, mysqli_num_fields($result), mysqli_num_rows($result));
$row = mysqli_fetch_object($result);
var_dump($row->id, $row->payload === $bytes, $row->note, mysqli_fetch_object($result));
$column = mysqli_fetch_field($result);
var_dump($column->name, $column->orgname, $column->type);
var_dump(array_map(fn ($field) => $field->name, mysqli_fetch_fields($result)));
mysqli_free_result($result);
try {
    mysqli_fetch_assoc($result);
} catch (Error $error) {
    var_dump($error->getMessage());
}

$result = $db->query("SELECT 'a' AS first, 'b' AS second UNION ALL SELECT 'c', 'd' UNION ALL SELECT 'e', 'f'");
var_dump(mysqli_fetch_array($result), mysqli_fetch_assoc($result), mysqli_fetch_row($result), mysqli_fetch_row($result));
$result->free();

$db->query("SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'");
$literal = mysqli_real_escape_string($db, $bytes);
$result = $db->query("SELECT '$literal' AS payload");
var_dump($result->fetch_assoc()['payload'] === $bytes);
$result->free();

var_dump(mysqli_query($db, 'SELECT missing FROM phpfe_mysqli'), mysqli_errno($db), mysqli_sqlstate($db));
var_dump(str_contains(mysqli_error($db), 'missing'), mysqli_affected_rows($db));
mysqli_report(MYSQLI_REPORT_ERROR | MYSQLI_REPORT_STRICT);
try {
    mysqli_query($db, 'SELECT missing FROM phpfe_mysqli');
} catch (mysqli_sql_exception $error) {
    var_dump($error->getCode(), $error->getSqlState());
}
var_dump(mysqli_more_results($db), mysqli_close($db));

mysqli_report(MYSQLI_REPORT_OFF);
$failed = mysqli_init();
var_dump(@mysqli_real_connect($failed, $host, $user, $password . '-invalid', $database, $port));
var_dump($failed->connect_errno, mysqli_connect_errno(), is_string(mysqli_connect_error()));
var_dump(mysqli_real_connect($failed, $host, $user, $password, $database, $port));
var_dump(mysqli_connect_errno(), mysqli_connect_error());
mysqli_close($failed);
