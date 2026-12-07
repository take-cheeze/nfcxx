<?php
// unpacking keeps a reference that has other holders: hooks called as $cb(...[&$url, &$headers]) change the caller's variables
class Jar { function before(&$url, &$headers, &$data) { $headers['Cookie'] = 'a=b'; $url .= '?x'; } }
class Hooks {
  public $hooks = [];
  function register($h, $cb) { $this->hooks[$h][0][] = $cb; }
  function dispatch($hook, $parameters = []) {
    if (empty($this->hooks[$hook])) return false;
    foreach ($this->hooks[$hook] as $priority => $hooked) {
      foreach ($hooked as $callback) { $callback(...$parameters); }
    }
    return true;
  }
}
function req($url, $headers) {
  $h = new Hooks; $j = new Jar; $h->register('before', [$j, 'before']);
  $data = null;
  $h->dispatch('before', [&$url, &$headers, &$data]);
  var_dump($url, $headers);
}
req('u', ['X' => 1]);
function before2(&$url) { $url .= '?x'; }
function d1($p) { before2(...$p); }
function d2($p) { $cb = "before2"; $cb(...$p); }
function d3($p) { foreach ([1] as $x) { $cb = "before2"; $cb(...$p); } }
$u = 'a'; d1([&$u]); echo $u, "\n";
$u = 'b'; d2([&$u]); echo $u, "\n";
$u = 'c'; d3([&$u]); echo $u, "\n";
$u = 'd'; $a = [&$u]; d2($a); echo $u, "\n";
$x = 1; $a = [&$x, 2]; $b = [...$a, 3]; $b[0] = 9; echo $x, "\n";
function f($v) { $v = 5; } $y = 1; $c = [&$y]; f(...$c); echo $y, "\n";
