<?php
function fiberStep($label) {
    return Fiber::suspend($label);
}
$fiber = new Fiber(function (int $count): int {
    echo Fiber::getCurrent()->isRunning() ? "running\n" : "not running\n";
    try {
        $sent = fiberStep($count + 1);
        try {
            fiberStep($sent + 2);
        } catch (RuntimeException $error) {
            echo $error->getMessage(), "\n";
        }
        return $sent * 3;
    } finally {
        echo "finally\n";
    }
});
var_dump($fiber->start(count: 4), $fiber->isSuspended(), $fiber->isRunning(), Fiber::getCurrent());
try {
    $fiber->getReturn();
} catch (FiberError $error) {
    echo $error->getMessage(), "\n";
}
var_dump($fiber->resume(6), $fiber->throw(new RuntimeException('injected')));
var_dump($fiber->isTerminated(), $fiber->getReturn());

$outer = new Fiber(function () {
    $owner = Fiber::getCurrent();
    $inner = new Fiber(function () use ($owner) {
        var_dump(Fiber::getCurrent() !== $owner);
        return Fiber::suspend('inner');
    });
    var_dump($inner->start(), Fiber::getCurrent() === $owner);
    $token = Fiber::suspend('outer');
    $inner->resume($token);
    return $inner->getReturn();
});
var_dump($outer->start(), $outer->resume('answer'), $outer->getReturn());

function fiberGenerator() {
    $sent = Fiber::suspend('from generator');
    yield $sent;
}
$withGenerator = new Fiber(function () {
    foreach (fiberGenerator() as $item) {
        echo $item, "\n";
    }
});
var_dump($withGenerator->start(), $withGenerator->resume('to generator'));

$exceptional = new Fiber(function () {
    Fiber::suspend();
    throw new LogicException('escaped');
});
$exceptional->start();
try {
    $exceptional->resume();
} catch (LogicException $error) {
    echo $error->getMessage(), "\n";
    try {
        $exceptional->getReturn();
    } catch (FiberError $error) {
        echo $error->getMessage(), "\n";
    }
}
try {
    Fiber::suspend();
} catch (FiberError $error) {
    echo $error->getMessage(), "\n";
}
