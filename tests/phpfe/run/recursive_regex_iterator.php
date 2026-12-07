<?php
$base = sys_get_temp_dir() . '/rri-' . getmypid();
@mkdir("$base/a/b", 0777, true);
foreach (['x.html', 'a/y.html', 'a/b/z.txt', 'a/b/w.HTML'] as $f) touch("$base/$f");
$files = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($base));
$html = new RegexIterator($files, '/^.+\.html$/i', RecursiveRegexIterator::GET_MATCH);
$list = [];
foreach ($html as $path => $m) $list[] = substr($path, strlen($base)) . ' ' . substr($m[0], strlen($base));
sort($list);
print_r($list);
$arr = new RecursiveArrayIterator(['apple', ['banana', 'avocado'], 'cherry']);
$rr = new RecursiveRegexIterator($arr, '/^a/');
foreach ($rr as $k => $v) echo $k, ' ', is_array($v) ? 'array' : $v, "\n";
var_dump($rr->hasChildren(), RecursiveRegexIterator::GET_MATCH, $rr instanceof RecursiveIterator);
foreach (['x.html', 'a/y.html', 'a/b/z.txt', 'a/b/w.HTML'] as $f) unlink("$base/$f");
rmdir("$base/a/b"); rmdir("$base/a"); rmdir($base);
