<?php
// PDO with the sqlite driver: connections, statements, bindings, fetch modes, errors and transactions.
$db = new PDO('sqlite::memory:');
var_dump($db->getAttribute(PDO::ATTR_DRIVER_NAME), $db->getAttribute(PDO::ATTR_ERRMODE), in_array('sqlite', PDO::getAvailableDrivers(), true));
var_dump($db->exec('CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, score REAL, data BLOB, active INTEGER DEFAULT 1)'));
$ins = $db->prepare('INSERT INTO users (name, score) VALUES (:name, :score)');
foreach ([['ann', 9.5], ['bob', 7], ['cy', null]] as [$n, $s]) {
  $ins->bindValue(':name', $n);
  $ins->bindValue(':score', $s, $s === null ? PDO::PARAM_NULL : PDO::PARAM_STR);
  var_dump($ins->execute(), $ins->rowCount(), $db->lastInsertId());
}
$q = $db->prepare('INSERT INTO users (name, score, active) VALUES (?, ?, ?)');
var_dump($q->execute(['dee', '3.25', 0]));
$pos = $db->prepare('INSERT INTO users (name, data) VALUES (?, ?)');
$name = 'eve';
$pos->bindParam(1, $name);
$pos->bindValue(2, "bin\0ary", PDO::PARAM_LOB);
$pos->execute();
$name = 'fay';
$pos->execute();
var_dump($db->query('SELECT count(*) FROM users')->fetchColumn());

$st = $db->query('SELECT id, name, score, active FROM users ORDER BY id');
var_dump($st->columnCount(), $st->fetch());
var_dump($st->fetch(PDO::FETCH_ASSOC), $st->fetch(PDO::FETCH_NUM));
var_export($st->fetch(PDO::FETCH_OBJ)); echo "\n";
var_dump($st->fetchAll(PDO::FETCH_ASSOC), $st->fetch());

var_dump($db->query('SELECT name, score FROM users ORDER BY id')->fetchAll(PDO::FETCH_KEY_PAIR));
var_dump($db->query('SELECT name FROM users ORDER BY name DESC')->fetchAll(PDO::FETCH_COLUMN));
var_dump($db->query('SELECT id, name FROM users ORDER BY id')->fetchAll(PDO::FETCH_COLUMN, 1));
var_dump($db->query('SELECT active, name FROM users ORDER BY id')->fetchAll(PDO::FETCH_GROUP | PDO::FETCH_COLUMN));
var_dump($db->query('SELECT id, name, score FROM users WHERE id < 3')->fetchAll(PDO::FETCH_UNIQUE | PDO::FETCH_ASSOC));
var_dump($db->query('SELECT id, name FROM users WHERE id < 3')->fetchAll(PDO::FETCH_FUNC, fn($id, $n) => "$id:$n"));
var_dump($db->query('SELECT 1 AS a, 2 AS a, 3 AS b')->fetch(PDO::FETCH_NAMED));
var_dump($db->query('SELECT data, length(data) FROM users WHERE name = \'eve\'')->fetch(PDO::FETCH_NUM));

class User {
  public $id;
  public $name;
  public $extra;
  public function __construct($extra = 'none') { $this->extra = $extra . ':' . $this->name; }
}
$o = $db->query('SELECT id, name FROM users WHERE id = 1')->fetchObject('User');
var_export($o); echo "\n";
var_export($db->query('SELECT id, name FROM users WHERE id = 2')->fetchAll(PDO::FETCH_CLASS | PDO::FETCH_PROPS_LATE, 'User', ['late'])); echo "\n";
$st = $db->query('SELECT id, name FROM users WHERE id <= 2', PDO::FETCH_OBJ);
foreach ($st as $row) { var_export($row); echo "\n"; }
$st = $db->prepare('SELECT name FROM users WHERE id = ?');
$st->setFetchMode(PDO::FETCH_CLASS, 'User', ['x']);
$st->execute([3]);
var_export($st->fetch()); echo "\n";

// updates and row counts
$up = $db->prepare('UPDATE users SET score = coalesce(score, 0) + 1 WHERE active = ?');
$up->execute([1]);
var_dump($up->rowCount(), $db->exec('DELETE FROM users WHERE name = \'fay\''), $db->exec('UPDATE users SET active = 1 WHERE 0'));

// errors
try { $ins->execute([':name' => 'ann', ':score' => 1]); } catch (PDOException $e) { var_dump($e->getMessage(), $e->getCode(), $e->errorInfo); }
try { $db->query('SELECT * FROM missing'); } catch (PDOException $e) { var_dump($e->getMessage(), $e->getCode()); }
try { $db->prepare('SELEC 1'); } catch (PDOException $e) { var_dump($e->getMessage()); }
$s2 = $db->prepare('SELECT ? AS x');
try { $s2->execute([1, 2]); } catch (PDOException $e) { var_dump($e->getMessage()); }
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_SILENT);
var_dump($db->query('SELECT * FROM missing'), $db->errorCode(), $db->errorInfo());
var_dump($db->exec('SELECT 1'), $db->errorCode());
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
try { new PDO('phpfe_unsupported:'); } catch (PDOException $e) { var_dump($e->getMessage()); }
try { new PDO('sqlite:/nonexistent/dir/db.sqlite'); } catch (PDOException $e) { var_dump($e->getMessage(), $e->getCode()); }

// transactions
var_dump($db->inTransaction(), $db->beginTransaction(), $db->inTransaction());
$db->exec("INSERT INTO users (name) VALUES ('tx')");
var_dump($db->rollBack(), $db->query("SELECT count(*) FROM users WHERE name = 'tx'")->fetchColumn());
$db->beginTransaction();
$db->exec("INSERT INTO users (name) VALUES ('tx2')");
var_dump($db->commit(), $db->query("SELECT count(*) FROM users WHERE name = 'tx2'")->fetchColumn());
try { $db->commit(); } catch (PDOException $e) { var_dump($e->getMessage()); }

// attributes
$db->setAttribute(PDO::ATTR_CASE, PDO::CASE_UPPER);
var_dump($db->query('SELECT id, name FROM users WHERE id = 1')->fetch(PDO::FETCH_ASSOC));
$db->setAttribute(PDO::ATTR_CASE, PDO::CASE_NATURAL);
$db->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, true);
var_dump($db->query('SELECT id, score, NULL AS n FROM users WHERE id = 1')->fetch(PDO::FETCH_ASSOC));
$db->setAttribute(PDO::ATTR_STRINGIFY_FETCHES, false);
$db->setAttribute(PDO::ATTR_DEFAULT_FETCH_MODE, PDO::FETCH_ASSOC);
var_dump($db->query('SELECT 1 AS one, 2.5 AS two, \'x\' AS three, NULL AS four')->fetch());
var_dump($db->quote("it's"), $db->query('SELECT sqlite_version() = ' . $db->quote($db->getAttribute(PDO::ATTR_SERVER_VERSION)))->fetchColumn());
$meta = $db->query('SELECT id, name, score FROM users WHERE id = 1');
var_dump($meta->getColumnMeta(0)['name'], $meta->getColumnMeta(1)['native_type'], $meta->getColumnMeta(2)['sqlite:decl_type']);

// a file database: tables persist across connections
$file = sys_get_temp_dir() . '/phpfe_pdo_' . getmypid() . '.sqlite';
@unlink($file);
$a = new PDO('sqlite:' . $file);
$a->exec('CREATE TABLE kv (k TEXT PRIMARY KEY, v TEXT)');
$a->prepare('INSERT INTO kv VALUES (?, ?)')->execute(['k1', 'v1']);
$b = new PDO('sqlite:' . $file, null, null, [PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_OBJ]);
var_export($b->query('SELECT * FROM kv')->fetchAll()); echo "\n";
unlink($file);
