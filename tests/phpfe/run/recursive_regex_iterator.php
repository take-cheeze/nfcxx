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

$entries = [
    'first' => 'page.html',
    'parts' => ['template' => 'header.html', 'ignored' => 'readme.txt'],
    'empty' => [],
    'ignored' => 'note.txt',
    'last' => 'index.html',
];
$regex = new RecursiveRegexIterator(
    new RecursiveArrayIterator($entries), '/[a-z]+\.html$/', RecursiveRegexIterator::GET_MATCH
);
$regex->setPregFlags(PREG_OFFSET_CAPTURE);
$regex->rewind();
var_dump($regex->current(), $regex->hasChildren());
$regex->next();
var_dump($regex->key(), $regex->current(), $regex->hasChildren());
$child = $regex->getChildren();
var_dump($child->getRegex(), $child->getMode(), $child->getFlags(), $child->getPregFlags());
var_dump(iterator_to_array($child));
var_dump(iterator_to_array(new RecursiveIteratorIterator($regex)));
$keys = new RecursiveRegexIterator(new RecursiveArrayIterator($entries), '/^first$/',
    RecursiveRegexIterator::MATCH, RecursiveRegexIterator::USE_KEY | RecursiveRegexIterator::INVERT_MATCH);
var_dump(array_keys(iterator_to_array($keys)));
$all = new RegexIterator(new ArrayIterator(['readme.txt', 'a.html b.html']), '/[a-z]+\.html/',
    RegexIterator::ALL_MATCHES, 0, PREG_SET_ORDER);
var_dump(iterator_to_array($all));
