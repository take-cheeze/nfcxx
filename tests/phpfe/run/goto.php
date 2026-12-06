<?php
function retry($times, $cb) {
    $attempts = 0;
    beginning:
    $attempts++;
    $times--;
    try {
        return $cb($attempts);
    } catch (Exception $e) {
        if ($times < 1) throw $e;
        goto beginning;
    }
}
echo retry(3, function ($a) { if ($a < 3) throw new Exception("no $a"); return "ok after $a\n"; });
try { retry(2, function ($a) { throw new Exception("fail $a"); }); } catch (Exception $e) { echo $e->getMessage(), "\n"; }

function fin() {
    $i = 0;
    try {
        try {
            $i++;
            if ($i < 5) goto out;
        } finally {
            echo "inner finally\n";
        }
    } finally {
        echo "outer finally\n";
    }
    out:
    return $i;
}
echo fin(), "\n";

$n = 0;
loop:
$n++;
if ($n < 4) goto loop;
echo "n=$n\n";
for ($i = 0; $i < 10; $i++) {
    foreach ([1, 2, 3] as $v) {
        if ($i * $v == 6) goto done;
    }
}
done:
echo "i=$i v=$v\n";
goto skip;
echo "not printed\n";
skip:
echo "end\n";
