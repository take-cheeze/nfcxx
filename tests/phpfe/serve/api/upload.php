<?php
$f = $_FILES;
foreach ($f as &$one) {
  if (isset($one['tmp_name']) && is_string($one['tmp_name'])) {
    $one['content'] = $one['tmp_name'] === '' ? null : file_get_contents($one['tmp_name']);
    $one['tmp_name'] = $one['tmp_name'] === '' ? '' : 'TMP';
  }
}
unset($one);
var_dump($_POST, $f);
