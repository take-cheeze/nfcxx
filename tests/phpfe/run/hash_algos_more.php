<?php
foreach (['sha224', 'sha384', 'sha512', 'sha512/256', 'sha3-256', 'sha3-512', 'SHA384'] as $a) {
    echo $a, ' ', hash($a, 'abc'), "\n";
    echo $a, ' hmac ', hash_hmac($a, 'data', 'key'), "\n";
}
echo base64_encode(hash_hmac('sha384', 'pass', 'wp-sha384', true)), "\n";
$h = hash_init('sha512', HASH_HMAC, 'k');
hash_update($h, 'ab');
hash_update($h, 'c');
echo hash_final($h), "\n";
try { hash_hmac('crc32b', 'x', 'k'); } catch (ValueError $e) { echo $e->getMessage(), "\n"; }
