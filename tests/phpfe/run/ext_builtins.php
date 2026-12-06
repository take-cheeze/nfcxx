<?php
// error_get_last
var_dump(error_get_last());
@trigger_error("boom", E_USER_NOTICE);
$e = error_get_last();
echo $e['type'], " ", $e['message'], "\n";
error_clear_last();
var_dump(error_get_last());
// iconv, utf8
echo bin2hex(iconv("UTF-8", "ISO-8859-1", "caf\u{e9}")), "\n";
echo iconv("ISO-8859-1", "UTF-8", "caf\xe9"), "\n";
var_dump(@iconv("UTF-8", "ASCII", "caf\u{e9}"));
echo iconv("UTF-8", "ASCII//IGNORE", "caf\u{e9}!"), "\n";
echo bin2hex(utf8_decode("\u{e9}\u{4e00}")), " ", utf8_encode("\xe9"), "\n";
// strings
echo escapeshellarg("it's"), " ", escapeshellcmd("a;b|c"), "\n";
echo levenshtein("kitten", "sitting"), " ", similar_text("World", "Word", $p), " ", round($p, 2), "\n";
echo soundex("Robert"), " ", soundex("Tymczak"), " ", base_convert("ff", 16, 2), " ", base_convert("777", 8, 10), "\n";
echo chunk_split("abcdefg", 3, "|"), " ", quotemeta("1+1=2?"), "\n";
echo count_chars("hello", 3), " ", json_encode(count_chars("aab", 1)), "\n";
var_dump(str_getcsv('a,"b,c",d""e,"f""g"'));
var_dump(json_validate('{"a":1}'), json_validate('{a:1}'));
// pack
echo bin2hex(pack("nvN", 0x1234, 0x1234, 1)), " ", bin2hex(pack("a4A4Z4", "ab", "cd", "ef")), " ", bin2hex(pack("H*", "deadbeef")), "\n";
var_dump(unpack("nbig/vlittle", "\x12\x34\x12\x34"));
var_dump(unpack("C*", "abc"));
var_dump(unpack("a3x/A3y", "ab\0cd "));
echo bin2hex(pack("J", 1)), " ", bin2hex(pack("e", 1.5)), "\n";
// mb
echo mb_strwidth("ab\u{3042}"), " ", mb_strimwidth("Hello World", 0, 8, "..."), " ", mb_convert_case("hello wORLD", MB_CASE_TITLE), "\n";
var_dump(mb_strrpos("a\u{3042}ba\u{3042}", "\u{3042}"), mb_stripos("ABC\u{e9}", "\u{c9}"), mb_strripos("aXbx", "x"));
echo mb_str_pad("\u{3042}", 4, "-", STR_PAD_BOTH), " ", mb_substr_count("aaa", "a"), " ", mb_strcut("\u{3042}\u{3044}", 1, 4), "\n";
echo bin2hex(mb_convert_encoding("\u{e9}", "ISO-8859-1", "UTF-8")), " ", mb_detect_encoding("abc"), " ", mb_detect_encoding("\u{e9}"), "\n";
// files
$f = tmpfile();
fputcsv($f, ["a", "b c", 'q"q', "x,y"]);
fwrite($f, "1,2\n");
rewind($f);
var_dump(fgetcsv($f), fgetcsv($f), fgetcsv($f));
echo fstat($f)['size'], "\n";
var_dump(flock($f, LOCK_EX), fnmatch("*.php", "a.php"), fnmatch("*.php", "a.txt"));
$m = stream_get_meta_data($f);
echo $m['mode'], " ", var_export($m['seekable'], true), " ", $m['wrapper_type'], "\n";
$st = stat(__FILE__);
var_dump($st['size'] === filesize(__FILE__), $st[7] === $st['size']);
// processes
echo shell_exec("echo hi"), exec("printf 'a\\nb  \\n'", $out, $rc), " ", json_encode($out), " ", $rc, "\n";
$last = system("echo sys", $rc2);
echo "[$last] $rc2\n";
$p = popen("echo piped", "r");
echo fgets($p);
echo pclose($p), "\n";
// misc
echo inet_ntop(inet_pton("127.0.0.1")), " ", inet_ntop(inet_pton("::1")), " ", setlocale(LC_NUMERIC, 0), "\n";
echo iterator_count(new ArrayIterator([1, 2, 3])), " ", gettype(hrtime(true)), " ", count(hrtime()), "\n";
trait T {}
class UsesT { use T; }
var_dump(class_uses(new UsesT), in_array("UsesT", get_declared_classes()), in_array("T", get_declared_traits()));
function my_fn() {}
var_dump(in_array("my_fn", get_defined_functions()["user"]), in_array("strlen", get_defined_functions()["internal"]));
define("MYC", 5);
var_dump(get_defined_constants()["MYC"]);
$d = getdate(86400 * 365);
echo $d['year'], " ", $d['weekday'], " ", $d['month'], " ", $d[0], " ", idate("Y", 0), "\n";
echo strlen(hash_file("sha256", __FILE__)), "\n";
