<?php
// openssl's ciphers (the forms Laravel's Encrypter uses) and the xxh hashes
$k = str_repeat("k", 32);
$iv = str_repeat("i", 16);
$c = openssl_encrypt("hello", "aes-256-cbc", $k, 0, $iv, $tag);
var_dump($c, $tag, openssl_decrypt($c, "aes-256-cbc", $k, 0, $iv));
var_dump(bin2hex(openssl_encrypt("hello world", "AES-128-CBC", substr($k, 0, 16), OPENSSL_RAW_DATA, $iv)));
$g = openssl_encrypt("hello", "aes-256-gcm", $k, 0, "123456789012", $t2);
var_dump($g, bin2hex($t2), openssl_decrypt($g, "aes-256-gcm", $k, 0, "123456789012", $t2));
var_dump(openssl_decrypt($g, "aes-256-gcm", $k, 0, "123456789012", str_repeat("x", 16)));
var_dump(openssl_encrypt("x", "aes-256-cbc", "short", 0, "abc"));
var_dump(openssl_encrypt("x", "nope", "k"), openssl_cipher_iv_length("AES-256-CBC"), openssl_cipher_iv_length("aes-256-gcm"),
  openssl_cipher_key_length("aes-128-gcm"), openssl_cipher_key_length("aes-256-cbc"));
var_dump(openssl_decrypt("aGVsbG8=", "aes-256-cbc", $k, 0, $iv));
var_dump(openssl_encrypt("x", "aes-256-cbc", $k));
var_dump(openssl_encrypt("x", "aes-256-cbc", $k, OPENSSL_RAW_DATA, $iv . "extra") === openssl_encrypt("x", "aes-256-cbc", $k, OPENSSL_RAW_DATA, $iv));
var_dump(openssl_encrypt(str_repeat("a", 32), "aes-256-ecb", $k, OPENSSL_RAW_DATA | OPENSSL_ZERO_PADDING));
var_dump(openssl_digest("abc", "sha512"), openssl_digest("abc", "sha256", true) === hash("sha256", "abc", true));
var_dump(strlen(openssl_random_pseudo_bytes(10, $strong)), $strong, OPENSSL_RAW_DATA, OPENSSL_ZERO_PADDING);
$plain = json_encode(['a' => 1, 'b' => str_repeat('z', 100)]);
foreach (['aes-128-cbc', 'aes-256-cbc', 'aes-128-ctr', 'chacha20'] as $cipher) {
  $ivl = openssl_cipher_iv_length($cipher);
  $x = openssl_encrypt($plain, $cipher, $k, 0, str_repeat("v", $ivl));
  var_dump($cipher, $x, openssl_decrypt($x, $cipher, $k, 0, str_repeat("v", $ivl)) === $plain);
}
foreach (['', 'abc', str_repeat('The quick brown fox ', 20)] as $s) {
  foreach (['xxh32', 'xxh64', 'xxh3', 'xxh128', 'XXH128'] as $a) echo $a, ' ', hash($a, $s), "\n";
}
var_dump(bin2hex(hash('xxh128', 'v2/resources/views/welcome.blade.php', true)));
