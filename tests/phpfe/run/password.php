<?php
// password_hash/verify/get_info/needs_rehash and crypt (the hashes are salted at random: their shape is printed)
$shape = fn($h) => preg_replace('/\$[A-Za-z0-9.\/+]+$/', '$...', $h);
$b = password_hash("secret", PASSWORD_BCRYPT, ["cost" => 4]);
var_dump(strlen($b), substr($b, 0, 7), password_verify("secret", $b), password_verify("Secret", $b), password_get_info($b));
var_dump(password_needs_rehash($b, PASSWORD_BCRYPT), password_needs_rehash($b, PASSWORD_BCRYPT, ["cost" => 4]),
  password_needs_rehash($b, PASSWORD_ARGON2ID), password_needs_rehash($b, null, ["cost" => "4"]));
$d = password_hash("x", PASSWORD_DEFAULT);
var_dump(substr($d, 0, 7), password_verify("x", $d), substr(password_hash("x", 1, ["cost" => 5]), 0, 7));
foreach ([PASSWORD_ARGON2I, PASSWORD_ARGON2ID] as $algo) {
  $a = password_hash("pw", $algo, ["memory_cost" => 1024, "time_cost" => 1, "threads" => 1]);
  var_dump(preg_replace('/\$[^$]+\$[^$]+$/', '$S$H', $a), password_verify("pw", $a), password_verify("pq", $a), password_get_info($a),
    password_needs_rehash($a, $algo, ["memory_cost" => 1024, "time_cost" => 1]), password_needs_rehash($a, $algo));
}
var_dump(password_get_info("garbage"), password_verify("x", "garbage"), password_verify("x", ""), password_algos());
foreach ([[PASSWORD_BCRYPT, ["cost" => 3]], [PASSWORD_BCRYPT, ["cost" => 32]], ["nope", []], [9, []],
          [PASSWORD_ARGON2ID, ["memory_cost" => 1]], [PASSWORD_ARGON2ID, ["time_cost" => 0]], [PASSWORD_ARGON2ID, ["threads" => 0]]] as [$algo, $o]) {
  try { password_hash("x", $algo, $o); } catch (ValueError $e) { echo $e->getMessage(), "\n"; }
}
try { password_hash("a\0b", PASSWORD_BCRYPT); } catch (ValueError $e) { echo $e->getMessage(), "\n"; }
var_dump(crypt("x", '$2y$04$abcdefghijklmnopqrstuu'), crypt("x", "ab"), crypt("x", '$6$rounds=5000$salt$'), crypt("x", '$1$salt$'),
  crypt("x", '$5$salt$'), crypt("x", '$2y$04$short'), crypt("x", '*0'), password_verify("x", crypt("x", '$1$abc$')));
