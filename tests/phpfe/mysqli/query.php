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
var_dump(mysqli_fetch_lengths($result), $result->lengths);
$row = mysqli_fetch_object($result);
var_dump($row->id, $row->payload === $bytes, $row->note, mysqli_fetch_lengths($result));
var_dump(mysqli_fetch_object($result), mysqli_fetch_lengths($result));
$column = mysqli_fetch_field($result);
var_dump($column->name, $column->orgname, $column->type);
var_dump(array_map(fn ($field) => $field->name, mysqli_fetch_fields($result)));
var_dump(mysqli_field_tell($result), mysqli_field_seek($result, 1), $result->current_field);
var_dump(mysqli_fetch_field($result)->name, mysqli_field_tell($result));
var_dump(mysqli_data_seek($result, 1), $result->data_seek(0), $result->fetch_row()[1] === $bytes);
try {
    mysqli_field_seek($result, 3);
} catch (ValueError $error) {
    var_dump($error->getMessage());
}
mysqli_free_result($result);
try {
    mysqli_fetch_assoc($result);
} catch (Error $error) {
    var_dump($error->getMessage());
}

$result = $db->query("SELECT 'a' AS first, 'b' AS second UNION ALL SELECT 'c', 'd' UNION ALL SELECT 'e', 'f'");
var_dump(mysqli_fetch_array($result), mysqli_fetch_assoc($result), mysqli_fetch_row($result), mysqli_fetch_row($result));
$result->free();

$result = $db->query("SELECT 1 AS id, NULL AS payload UNION ALL SELECT 2, X'610062' UNION ALL SELECT 3, 'foo' ORDER BY id");
var_dump($result->fetch_field_direct(1)->name, mysqli_fetch_field_direct($result, 0)->name);
var_dump(mysqli_field_tell($result), mysqli_fetch_field($result)->name);
try {
    mysqli_fetch_field_direct($result, 2);
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}
try {
    $result->fetch_column(-1);
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}
var_dump(mysqli_fetch_column($result, 1), mysqli_fetch_lengths($result));
var_dump(bin2hex($result->fetch_column(1)), mysqli_fetch_lengths($result));
try {
    mysqli_fetch_all($result, 0);
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}
var_dump(mysqli_fetch_all($result, MYSQLI_ASSOC), $result->fetch_column(), $result->fetch_all());
$result->data_seek(0);
var_dump(mysqli_fetch_all($result));
$result->data_seek(2);
var_dump($result->fetch_all(MYSQLI_BOTH));
$iterator = $result->getIterator();
var_dump($result instanceof IteratorAggregate, $iterator->valid(), $iterator->key(), $iterator->current());
$iterator->next();
var_dump($iterator->key(), bin2hex($iterator->current()['payload']));
$iterator->rewind();
var_dump($iterator->key(), $iterator->current());
foreach ($result as $key => $row) {
    var_dump($key, $row);
    if ($key === 0) break;
}
var_dump($result->fetch_column(), array_column(iterator_to_array($result), 'id'), $result->fetch_assoc());
$result->free();
try {
    $iterator->next();
} catch (Error $error) {
    echo $error->getMessage(), "\n";
}
$empty = $db->query('SELECT 1 AS id WHERE FALSE');
$iterator = $empty->getIterator();
var_dump($iterator->valid(), $iterator->key(), $iterator->current(), iterator_to_array($empty));
$empty->free();

$db->query("SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'");
$literal = mysqli_real_escape_string($db, $bytes);
$result = $db->query("SELECT '$literal' AS payload");
var_dump($result->fetch_assoc()['payload'] === $bytes);
$result->free();

$db->query('CREATE TEMPORARY TABLE phpfe_tx (id INT PRIMARY KEY) ENGINE=InnoDB');
var_dump(mysqli_begin_transaction($db, MYSQLI_TRANS_START_READ_WRITE, 'phpfe transaction'));
$db->query('INSERT INTO phpfe_tx VALUES (1)');
var_dump(mysqli_savepoint($db, 'after_insert'));
$db->query('INSERT INTO phpfe_tx VALUES (2)');
$db->query('ROLLBACK TO SAVEPOINT after_insert');
var_dump($db->release_savepoint('after_insert'));
var_dump(mysqli_commit($db, MYSQLI_TRANS_COR_AND_CHAIN, 'phpfe chained commit'));
$db->query('INSERT INTO phpfe_tx VALUES (3)');
var_dump(mysqli_rollback($db, MYSQLI_TRANS_COR_AND_NO_CHAIN | MYSQLI_TRANS_COR_NO_RELEASE));
var_dump($db->query('SELECT id FROM phpfe_tx ORDER BY id')->fetch_row());
var_dump(mysqli_autocommit($db, false));
$db->query('INSERT INTO phpfe_tx VALUES (4)');
var_dump($db->rollback(), $db->autocommit(true));
var_dump($db->begin_transaction(MYSQLI_TRANS_START_READ_ONLY, 'phpfe read'));
var_dump($db->query('SELECT COUNT(*) FROM phpfe_tx')->fetch_row(), $db->commit());
try {
    mysqli_begin_transaction($db, -1);
} catch (ValueError $error) {
    var_dump($error->getMessage());
}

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
