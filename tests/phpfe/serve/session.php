<?php
// Sessions under --serve (serve_check.sh): a counter kept across requests by the PHPSESSID cookie.
if (isset($_GET['name'])) session_name($_GET['name']);
session_start();
$_SESSION['n'] = ($_SESSION['n'] ?? 0) + 1;
$_SESSION['seen'][] = $_GET['tag'] ?? '-';
echo "n=", $_SESSION['n'], " status=", session_status(), " seen=", implode(',', $_SESSION['seen']), "\n";
if (isset($_GET['regen'])) {
  $old = session_id();
  session_regenerate_id(true);
  echo "regenerated: ", $old === session_id() ? "same" : "new", " len=", strlen(session_id()), "\n";
}
if (isset($_GET['destroy'])) {
  session_destroy();
  echo "destroyed: ", session_status(), "\n";
}
if (isset($_GET['close'])) {
  session_write_close();
  $_SESSION['n'] = 100; // not written
  echo "closed: ", session_status(), "\n";
}
