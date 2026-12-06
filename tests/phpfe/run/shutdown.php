<?php
class Res {
  public function __construct(public string $name) { echo "open {$this->name}\n"; }
  public function __destruct() { echo "close {$this->name}\n"; }
}
register_shutdown_function(function ($tag) {
  echo "shutdown 1 ($tag)\n";
  register_shutdown_function(fn() => print("shutdown 3 (late)\n"));
}, "arg");
register_shutdown_function('later');
function later() { echo "shutdown 2\n"; }
$a = new Res("a");
$b = new Res("b");
echo "end of script\n";
