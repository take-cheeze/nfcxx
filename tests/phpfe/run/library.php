<?php
// json
echo json_encode(["a" => 1, "b" => [1, 2, 3], "c" => null, "d" => 1.5, "e" => "x\"y/z", "f" => true]), "\n";
echo json_encode([1, 2, 3]), "\n";
echo json_encode(["x" => ["y" => []]], JSON_PRETTY_PRINT), "\n";
echo json_encode("é", JSON_UNESCAPED_UNICODE), json_encode("é"), json_encode("a/b", JSON_UNESCAPED_SLASHES), "\n";
var_dump(json_decode('{"a":1,"b":[1,2,{"c":"d"}],"e":1.5,"f":null,"g":true}', true));
$o = json_decode('{"a":{"b":2}}');
echo $o->a->b, " ", get_class($o), "\n";
var_dump(json_decode('{bad'), json_last_error(), json_last_error_msg());
// handlers
set_error_handler(function ($no, $str, $file, $line) { echo "handled $no: $str\n"; return true; });
trigger_error("custom", E_USER_WARNING);
echo $undefinedVar ?? "dflt", "\n";
$x = [];
echo @$x["nokey"], "|\n";
restore_error_handler();
// arrays
print_r(array_replace([1, 2, 3], [1 => "b"], [3 => "d"]));
print_r(array_replace_recursive(["a" => ["x" => 1, "y" => 2]], ["a" => ["y" => 3]]));
print_r(array_merge_recursive(["a" => [1], "b" => 2], ["a" => [3], "b" => 4]));
$a = [1, 2, 3, 4, 5];
print_r(array_splice($a, 1, 2, ["x", "y", "z"]));
print_r($a);
print_r(array_pad([1, 2], 4, 0));
print_r(array_pad([1, 2], -4, 0));
print_r(array_diff_key(["a" => 1, "b" => 2, "c" => 3], ["a" => 9]));
print_r(array_intersect_key(["a" => 1, "b" => 2, "c" => 3], ["a" => 9, "c" => 9]));
print_r(array_diff_assoc(["a" => 1, "b" => 2], ["a" => 1, "b" => 3]));
$p = [10, 20, 30];
echo current($p), next($p), next($p), var_export(next($p), true), reset($p), end($p), key($p), prev($p), "\n";
// strings
echo strtr("Hi all", "ai", "eo"), " ", strtr("Hi all, I said", ["Hi" => "Hello", "said" => "say", "a" => "A"]), "\n";
echo get_debug_type(1), get_debug_type("s"), get_debug_type(null), get_debug_type([]), get_debug_type(new stdClass), get_debug_type(1.0), "\n";
echo bin2hex("abc"), hex2bin("616263"), base64_encode("hello!?"), base64_decode("aGVsbG8hPw=="), "\n";
echo md5("hello"), " ", sha1("hello"), " ", crc32("hello"), "\n";
echo hash("sha256", "abc"), " ", hash("crc32b", "hello"), "\n";
var_dump(hash_equals("abc", "abc"), hash_equals("abc", "abd"));
var_dump(version_compare("1.0.0", "1.0.1"), version_compare("5.2", "5.2.0", ">="), version_compare("1.0rc1", "1.0", "<"), version_compare("8.3.6", "8.1.0", ">="));
var_dump(stripos("HeLLo", "ll"), strrpos("hello", "l"), strripos("HELLO", "l"), strstr("user@host", "@"), strstr("user@host", "@", true), stristr("HAYSTACK", "st"), strrchr("a/b/c", "/"));
echo strspn("42 is", "1234567890"), strcspn("abcd", "cd"), strpbrk("This is", "st"), substr_replace("Hello", "J", 0, 1), substr_replace("abc", "X", -1), "\n";
echo hexdec("ff"), octdec("777"), bindec("1010"), decbin(10), decoct(8), "\n";
echo str_word_count("Hello fri3nd, you're looking good"), "\n";
echo wordwrap("The quick brown fox sat over the lazy dog", 15, "\n", true), "\n";
echo nl2br("a\nb"), strnatcmp("img12", "img10"), strnatcasecmp("A1", "a2"), substr_compare("Hello", "ello", 1), "\n";
echo str_ireplace("WORLD", "there", "Hello world"), "\n";
echo htmlspecialchars("<a href='x'>T&C</a>"), "\n";
print_r(pathinfo("/www/htdocs/inc/lib.inc.php"));
echo pathinfo("/a/b.txt", PATHINFO_EXTENSION), "\n";
var_dump(is_countable([]), is_countable(1));
echo urlencode("a b&c=d/é"), " ", rawurlencode("a b~"), " ", urldecode("a+b%20c"), " ", rawurldecode("a+b%20c"), "\n";
echo http_build_query(["a" => 1, "b" => [1, 2], "c" => "x y", "d" => null, "e" => true]), "\n";
print_r(parse_url("https://user:pw@example.com:8080/path/x.php?q=1&r=2#frag"));
var_dump(parse_url("//example.com/p", PHP_URL_HOST), parse_url("/just/path?x", PHP_URL_QUERY));
echo vsprintf("%s-%05d", ["a", 42]), "\n";
var_dump(is_long(1), is_double(1.0), is_integer("1"), key_exists("a", ["a" => 1]));
$v = "12abc"; settype($v, "integer"); var_dump($v);
class Orig {} class_alias("Orig", "AO");
var_dump(class_exists("AO"), get_class(new AO));
interface I1 {} interface I2 extends I1 {} class P0 implements I2 {} class C0 extends P0 { public function m() {} protected function n() {} }
print_r(class_implements(new C0)); print_r(class_parents("C0")); print_r(get_class_methods("C0"));
var_dump(trait_exists("Nope"), enum_exists("Nope"), is_nan(NAN), is_finite(1.0), is_infinite(INF));
$r = random_int(5, 5); echo $r, strlen(uniqid()), "\n";
$s = [1, 2, 3]; shuffle($s); sort($s); echo implode(",", $s), "\n";
