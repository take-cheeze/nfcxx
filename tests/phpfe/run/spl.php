<?php
$it = new ArrayIterator(['a' => 1, 'b' => 2, 'c' => 3]);
foreach ($it as $k => $v) echo "$k=$v ";
echo count($it), "\n";
$ao = new ArrayObject([3, 1, 2]);
$ao[] = 9;
$ao->asort();
foreach ($ao as $k => $v) echo "$k:$v ";
echo "\n", json_encode($ao->getArrayCopy()), isset($ao[1]) ? " y" : " n", "\n";
$s = new SplObjectStorage;
$a = new stdClass; $b = new stdClass;
$s->attach($a, 'A'); $s[$b] = 'B'; $s->attach($a, 'A2');
echo count($s), $s[$a], $s->contains($b) ? 'y' : 'n', "\n";
foreach ($s as $i => $o) echo $i, $s[$o], " ";
echo "\n";
$f = new SplFixedArray(3);
$f[0] = 'x'; $f[2] = 'z';
echo $f->getSize(), json_encode($f->toArray()), "\n";
try { $f[5] = 1; } catch (RuntimeException $e) { echo get_class($e), ": ", $e->getMessage(), "\n"; }
$st = new SplStack; $st->push(1); $st->push(2); $st->push(3);
foreach ($st as $v) echo $v; echo " top=", $st->top(), "\n";
$q = new SplQueue; $q->enqueue('a'); $q->enqueue('b'); echo $q->dequeue(), count($q), "\n";
$h = new SplMinHeap; foreach ([5, 1, 3] as $x) $h->insert($x);
foreach ($h as $x) echo $x; echo "\n";
$pq = new SplPriorityQueue; $pq->insert('lo', 1); $pq->insert('hi', 10); $pq->insert('mid', 5);
while (!$pq->isEmpty()) echo $pq->extract(), " "; echo "\n";
$arr = ['a' => 1, 'b' => ['c' => 2, 'd' => ['e' => 3]], 'f' => 4];
foreach ([RecursiveIteratorIterator::LEAVES_ONLY, RecursiveIteratorIterator::SELF_FIRST, RecursiveIteratorIterator::CHILD_FIRST] as $m) {
    $rii = new RecursiveIteratorIterator(new RecursiveArrayIterator($arr), $m);
    foreach ($rii as $k => $v) echo $k, '@', $rii->getDepth(), is_array($v) ? '[]' : "=$v", ' ';
    echo "\n";
}
$even = new CallbackFilterIterator(new ArrayIterator(range(1, 10)), fn($v) => $v % 2 == 0);
echo implode(',', iterator_to_array($even, false)), "\n";
echo implode(',', iterator_to_array(new LimitIterator(new ArrayIterator(range(1, 10)), 2, 3), false)), "\n";
$ap = new AppendIterator; $ap->append(new ArrayIterator([1, 2])); $ap->append(new ArrayIterator([3]));
echo implode(',', iterator_to_array($ap, false)), "\n";
$wm = new WeakMap; $wm[$a] = 'wa'; echo count($wm), $wm[$a], "\n";
$d = sys_get_temp_dir() . '/phpfe_spl_' . getmypid();
@mkdir("$d/sub/deep", 0777, true);
file_put_contents("$d/one.txt", "l1\nl2\n");
file_put_contents("$d/sub/two.php", 'x');
file_put_contents("$d/sub/deep/three.md", 'yy');
$names = [];
foreach (new RecursiveIteratorIterator(new RecursiveDirectoryIterator($d, FilesystemIterator::SKIP_DOTS)) as $p => $fi)
    $names[] = substr($p, strlen($d) + 1) . ':' . $fi->getExtension() . ':' . $fi->getSize();
sort($names); echo implode(' ', $names), "\n";
$fi = new SplFileInfo("$d/one.txt");
echo $fi->getFilename(), ' ', $fi->getPath() === $d ? 'dir' : '?', ' ', $fi->getBasename('.txt'), ' ', $fi->isFile() ? 'file' : '-', "\n";
foreach (new SplFileObject("$d/one.txt") as $n => $line) echo $n, '[', rtrim($line), ']';
echo "\n";
$ii = new IteratorIterator(new ArrayObject([7, 8]));
foreach ($ii as $v) echo $v; echo "\n";
unlink("$d/one.txt"); unlink("$d/sub/two.php"); unlink("$d/sub/deep/three.md"); rmdir("$d/sub/deep"); rmdir("$d/sub"); rmdir($d);
