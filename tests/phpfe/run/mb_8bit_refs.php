<?php
// mb_strlen/mb_substr with a single-byte encoding, and ReflectionReference
$key = "\xff\xfe\xc3\xa9abc";
var_dump(mb_strlen($key, '8bit'), mb_strlen($key), mb_strlen($key, 'ASCII'), bin2hex(mb_substr($key, 1, 2, '8bit')), mb_substr($key, 2, 1));
$x = 1;
$a = ['plain' => 1, 'ref' => &$x, 3 => &$x];
var_dump(ReflectionReference::fromArrayElement($a, 'plain'));
$r1 = ReflectionReference::fromArrayElement($a, 'ref');
$r2 = ReflectionReference::fromArrayElement($a, 3);
var_dump(get_class($r1), strlen($r1->getId()), $r1->getId() === $r2->getId());
$y = 2;
$a['other'] = &$y;
var_dump(ReflectionReference::fromArrayElement($a, 'other')->getId() === $r1->getId());
try { ReflectionReference::fromArrayElement($a, 'nope'); } catch (ReflectionException $e) { echo $e->getMessage(), "\n"; }
// ob_get_status
var_dump(ob_get_status(), ob_get_status(true));
ob_start();
echo "abc";
ob_start(fn($b) => $b, 10);
$s = ob_get_status(true);
$t = ob_get_status();
ob_end_clean();
ob_end_clean();
var_dump($s, $t);
