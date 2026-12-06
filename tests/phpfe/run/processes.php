<?php
// proc_open with pipes, a command array and a string, cwd and env; stream_select; proc_get_status and proc_close.
$p = proc_open(['sh', '-c', 'read x; echo "got $x"; echo err >&2; exit 3'], [0 => ['pipe', 'r'], 1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes);
var_dump(is_resource($p), get_resource_type($p), array_keys($pipes));
fwrite($pipes[0], "hello\n");
fclose($pipes[0]);
$out = '';
$err = '';
$open = [1 => $pipes[1], 2 => $pipes[2]];
while ($open) {
    $r = $open;
    $w = $e = null;
    if (stream_select($r, $w, $e, 5) === false) break;
    foreach ($r as $k => $s) {
        $d = fread($s, 8192);
        if ($d === '' && feof($s)) { fclose($s); unset($open[$k]); continue; }
        if ($k === 1) $out .= $d; else $err .= $d;
    }
}
echo "out=", json_encode($out), " err=", json_encode($err), "\n";
usleep(100000);
$st = proc_get_status($p);
var_dump($st['running'], $st['exitcode'], $st['command']);
var_dump(proc_close($p));
$p = proc_open('pwd; echo $FOO', [1 => ['pipe', 'w']], $pipes, '/tmp', ['FOO' => 'bar']);
echo stream_get_contents($pipes[1]);
fclose($pipes[1]);
echo proc_close($p), "\n";
$p = proc_open(['sleep', '5'], [], $pipes);
var_dump(proc_get_status($p)['running'], proc_terminate($p));
usleep(100000);
$st = proc_get_status($p);
var_dump($st['running'], $st['signaled'], $st['termsig']);
proc_close($p);
