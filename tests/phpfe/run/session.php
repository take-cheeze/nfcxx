<?php
// Sessions in the CLI: the files handler (in the temporary directory), ids, regeneration, the php serializer.
session_save_path(sys_get_temp_dir());
ob_start();
session_start(); $_SESSION["x"]=1; $a=session_id(); session_destroy(); var_dump(session_id(), session_status(), $_SESSION);
$id = "abc" . getmypid();
var_dump(session_id($id)); session_start(); var_dump(session_id()===$id, $_SESSION);
$_SESSION["k"] = [1, "two" => 2.5, true, null];
session_regenerate_id(); var_dump(session_id()===$id, strlen(session_id())); $nid = session_id();
var_dump(session_write_close(), session_id()===$nid, session_write_close(), session_status(), session_encode());
session_id($id); session_start(); var_dump($_SESSION);
session_id($nid); var_dump(session_name("X"));
session_write_close();
session_id($nid); session_start(); var_dump($_SESSION);
$_SESSION[5]=1; $_SESSION["q|r"]=2; $_SESSION["z"]=3; var_dump(session_encode());
var_dump(session_unset(), $_SESSION, session_decode("a|i:1;b|s:1:\"x\";"), $_SESSION);
var_dump(session_abort(), session_status(), strlen(session_create_id("p-")), session_start(["read_and_close"=>true]), session_status(), $_SESSION);
var_dump(session_start(), session_start(), session_reset(), session_destroy(), session_destroy());
var_dump(session_name(), session_save_path() === ini_get("session.save_path"), session_cache_limiter(), session_cache_expire(), session_module_name(), session_get_cookie_params());
var_dump(session_set_cookie_params(3600, "/p", "d.example", true, true), session_get_cookie_params(), session_set_cookie_params(["samesite" => "Lax"]), session_get_cookie_params()["samesite"]);
