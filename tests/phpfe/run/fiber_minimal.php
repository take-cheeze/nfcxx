<?php
var_dump(Fiber::getCurrent());
$f = new Fiber(function ($a) { var_dump(Fiber::getCurrent() instanceof Fiber); return $a * 2; });
var_dump($f->isStarted(), $f->start(21), $f->isTerminated(), $f->getReturn());
class H implements SessionHandlerInterface {
  function close(): bool { return true; } function destroy(string $id): bool { return true; }
  function gc(int $m): int|false { return 0; } function open(string $p, string $n): bool { return true; }
  function read(string $id): string|false { return ""; } function write(string $id, string $d): bool { return true; }
}
var_dump(new H instanceof SessionHandlerInterface);
