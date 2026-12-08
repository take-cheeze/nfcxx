<?php

$host = getenv('PHPFE_MYSQL_HOST') ?: '127.0.0.1';
$port = getenv('PHPFE_MYSQL_PORT') ?: '3306';
$database = getenv('PHPFE_MYSQL_DATABASE');
$pdo = new PDO("mysql:host=$host;port=$port;dbname=$database;charset=utf8mb4",
    getenv('PHPFE_MYSQL_USER'), getenv('PHPFE_MYSQL_PASSWORD'), [
        PDO::ATTR_EMULATE_PREPARES => false,
        PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
    ]);

var_dump(in_array('mysql', PDO::getAvailableDrivers(), true));
var_dump($pdo->getAttribute(PDO::ATTR_DRIVER_NAME), $pdo->getAttribute(PDO::ATTR_AUTOCOMMIT));
$pdo->exec('CREATE TEMPORARY TABLE phpfe_pdo_probe (
    id INTEGER NOT NULL AUTO_INCREMENT PRIMARY KEY,
    label VARCHAR(64) NOT NULL UNIQUE,
    score DECIMAL(7,2), payload VARBINARY(64)
) ENGINE=InnoDB');

$insert = $pdo->prepare('INSERT INTO phpfe_pdo_probe(label, score, payload) VALUES (:label, :score, :bytes)');
$insert->bindValue(':label', "quoted ' café");
$insert->bindValue(':score', '42.25');
$insert->bindValue(':bytes', "a\0b", PDO::PARAM_LOB);
var_dump($insert->execute(), $insert->rowCount(), $pdo->lastInsertId());
var_dump($insert->execute(['label' => 'second', ':score' => null, 'bytes' => '']));

$query = $pdo->prepare("SELECT id, label, score, HEX(payload) AS payload, ':literal ?' AS sample
    FROM phpfe_pdo_probe WHERE id > :min ORDER BY id /* :comment ? */");
$query->bindValue(':min', 0, PDO::PARAM_INT);
var_dump($query->execute(), $query->rowCount(), $query->columnCount());
var_dump($query->getColumnMeta(1)['name'], $query->fetchAll());
var_dump($query->execute(['min' => 1]), $query->fetchColumn(1), $query->closeCursor());
$roundtrip = $pdo->query('SELECT ' . $pdo->quote("single'\\quote"));
var_dump($roundtrip->fetchColumn());

var_dump($pdo->inTransaction(), $pdo->beginTransaction(), $pdo->inTransaction());
$update = $pdo->prepare('UPDATE phpfe_pdo_probe SET label = ? WHERE id = ?');
$update->execute(['temporary', 1]);
var_dump($update->rowCount(), $pdo->rollBack(), $pdo->inTransaction());
var_dump($pdo->query('SELECT label FROM phpfe_pdo_probe WHERE id = 1')->fetchColumn());
$pdo->beginTransaction();
$pdo->exec("UPDATE phpfe_pdo_probe SET score = 7 WHERE id = 2");
var_dump($pdo->commit(), $pdo->query('SELECT score FROM phpfe_pdo_probe WHERE id = 2')->fetchColumn());
$pdo->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, true);
var_dump($pdo->query('SELECT id FROM phpfe_pdo_probe ORDER BY id LIMIT 1')->fetchColumn());

try {
    $update->execute(['second', 1]);
} catch (PDOException $error) {
    var_dump($error->getCode(), $error->errorInfo[1]);
}
$pdo->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_SILENT);
var_dump($pdo->query('SELECT missing_phpfe_pdo_column'), $pdo->errorCode(), $pdo->errorInfo()[1]);

$pdo->exec('CREATE TEMPORARY TABLE phpfe_pdo_meta (
    id BIGINT UNSIGNED PRIMARY KEY,
    code VARCHAR(12) NOT NULL UNIQUE,
    category INTEGER,
    score DECIMAL(9,3),
    value_blob BLOB,
    enabled BIT(3),
    created DATE,
    INDEX by_category (category)
)');
$pdo->setAttribute(PDO::ATTR_CASE, PDO::CASE_UPPER);
$meta = $pdo->prepare('SELECT id, code AS token, category, score, value_blob, enabled, created, NULL AS absent
    FROM phpfe_pdo_meta AS probe');
var_dump($meta->columnCount(), $meta->getColumnMeta(0));
$meta->execute();
var_dump($meta->columnCount());
for ($i = 0; $i < $meta->columnCount(); $i++) {
    var_dump($meta->getColumnMeta($i));
}
var_dump($meta->getColumnMeta(99));
try {
    $meta->getColumnMeta(-1);
} catch (ValueError $error) {
    var_dump($error->getMessage());
}
var_dump($meta->closeCursor(), $meta->columnCount(), $meta->getColumnMeta(0));
$meta->execute();
var_dump($meta->getColumnMeta(0)['native_type']);
$pdo->setAttribute(PDO::ATTR_CASE, PDO::CASE_LOWER);
var_dump($meta->getColumnMeta(1)['name']);
$meta->execute();
var_dump($meta->getColumnMeta(1)['name']);
var_dump($pdo->query('SELECT 1 AS OtherAlias')->fetch());
