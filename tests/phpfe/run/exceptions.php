<?php
// Exceptions: throw, try/catch/finally (multiple and union catches, rethrow, nesting), engine errors as Error
// objects, custom exception classes, getPrevious, return and break through finally.
class AppException extends RuntimeException {
    public function __construct(string $msg, private string $extra = "x") { parent::__construct($msg, 42); }
    public function extra(): string { return $this->extra; }
}
class NotFound extends AppException {}

function find($k) {
    if ($k < 0) throw new InvalidArgumentException("negative: $k");
    if ($k > 10) throw new NotFound("missing $k", "nf");
    return $k * 2;
}

foreach ([1, -1, 11] as $k) {
    try {
        echo "found ", find($k), "\n";
    } catch (NotFound $e) {
        echo "NotFound: ", $e->getMessage(), " code=", $e->getCode(), " extra=", $e->extra(), "\n";
    } catch (InvalidArgumentException | TypeError $e) {
        echo get_class($e), ": ", $e->getMessage(), "\n";
    } finally {
        echo "finally $k\n";
    }
}

function withFinally() {
    try {
        return "from try";
    } finally {
        echo "cleanup\n";
    }
}
echo withFinally(), "\n";

function nested() {
    try {
        try {
            throw new LogicException("inner");
        } finally {
            echo "inner finally\n";
        }
    } catch (Exception $e) {
        throw new RuntimeException("outer", 1, $e);
    }
}
try {
    nested();
} catch (RuntimeException $e) {
    echo $e->getMessage(), " <- ", $e->getPrevious()->getMessage(), " ", get_class($e->getPrevious()), "\n";
}

for ($i = 0; $i < 5; $i++) {
    try {
        if ($i == 1) continue;
        if ($i == 3) break;
        echo "body $i\n";
    } finally {
        echo "fin $i\n";
    }
}

try {
    echo intdiv(1, 0);
} catch (DivisionByZeroError $e) {
    echo "caught: ", $e->getMessage(), "\n";
}
try {
    $x = [] + 1;
} catch (TypeError $e) {
    echo "caught: ", $e->getMessage(), "\n";
}
try {
    strlen(); // @phpstan-ignore-line (the ArgumentCountError is the test)
} catch (ArgumentCountError $e) {
    echo get_class($e), "\n";
}
function typed(int $x) { return $x; }
try {
    typed("abc");
} catch (TypeError $e) {
    echo "caught: ", $e->getMessage(), "\n";
}
try {
    (function () { throw new Exception("from closure"); })();
} catch (Throwable $t) {
    echo $t->getMessage(), " line ", $t->getLine(), " ", $t->getFile() === __FILE__ ? "here" : "elsewhere", "\n";
}
try {
    $f = "null_fn"; $f();
} catch (Error $e) {
    echo "Error: ", $e->getMessage(), "\n";
}
function rethrow() {
    try {
        throw new Exception("again");
    } catch (Exception $e) {
        echo "logging\n";
        throw $e;
    }
}
try { rethrow(); } catch (Exception $e) { echo "got ", $e->getMessage(), "\n"; }
$e = new Exception("plain");
echo get_class($e), " ", $e->getCode(), " ", $e->getLine(), "\n";
echo $e instanceof Throwable ? "throwable\n" : "";
try {
    throw new ErrorException("ee", 1, E_WARNING);
} catch (Exception $e) {
    echo get_class($e), " ", $e->getSeverity(), "\n";
}
function thrower() { throw new DomainException("uncaught one"); }
echo "before\n";
thrower();
echo "not reached\n";
