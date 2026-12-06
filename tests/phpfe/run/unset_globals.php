<?php
$post = 'p1'; $locale = 'en';
function f() { unset($GLOBALS['post'], $GLOBALS['nope']); global $post; var_dump(isset($post), $GLOBALS['locale']); }
f();
var_dump(isset($post), array_key_exists('post', $GLOBALS), $locale);
$post = 'again';
echo $post, "\n";
