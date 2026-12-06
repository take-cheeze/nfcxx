<?php
// output buffering
ob_start();
echo "inner";
$x = ob_get_clean();
echo strtoupper($x), " ", ob_get_level(), "\n";
ob_start(fn($buf) => str_replace("a", "4", $buf));
echo "banana\n";
ob_start();
echo "nested ";
echo ob_get_level();
ob_end_flush();
echo "\n";
ob_end_flush();
ob_start();
print_r([1, 2]);
$p = ob_get_contents();
ob_end_clean();
echo strlen($p), " ", print_r(["k" => "v"], true);
var_dump(ob_get_clean());
// resources
var_dump(STDOUT, gettype(STDERR), (int)STDIN, is_resource(STDOUT), get_resource_type(STDOUT));
fwrite(STDOUT, "to stdout\n");
$tmp = tempnam(sys_get_temp_dir(), "phpfe");
$f = fopen($tmp, "w");
fwrite($f, "line1\nline2\nline3");
fclose($f);
var_dump($f, gettype($f), is_resource($f));
$f = fopen($tmp, "r");
while (($line = fgets($f)) !== false) echo "[", rtrim($line), "]";
echo "\n";
var_dump(feof($f));
rewind($f);
echo fread($f, 5), " ", ftell($f), "\n";
fclose($f);
echo filesize($tmp), " ", is_executable($tmp) ? "x" : "-", "\n";
$m = fopen("php://memory", "w+");
fwrite($m, "memory data");
rewind($m);
echo stream_get_contents($m), "\n";
unlink($tmp);
$d = opendir(__DIR__);
$names = [];
while (($e = readdir($d)) !== false) $names[] = $e;
closedir($d);
echo in_array(".", $names) ? "dot " : "", in_array(basename(__FILE__), $names) ? "self\n" : "?\n";
// serialize
class Pt { public $x = 1; protected $y = 2; private $z = 3; public function sum() { return $this->x + $this->y + $this->z; } }
class Sl { public $a = 1; public $b = 2; public function __sleep() { return ["a"]; } public function __wakeup() { echo "woke\n"; } }
class Ser { public $data = [1]; public function __serialize(): array { return ["d" => $this->data]; } public function __unserialize(array $d): void { $this->data = $d["d"]; echo "unser\n"; } }
enum Suit: string { case Hearts = "H"; case Spades = "S"; }
$vals = [null, true, false, 42, -7, 1.5, 0.1, "héllo", [1, "a" => [2, 3]], new Pt, new Sl, new Ser, Suit::Hearts];
foreach ($vals as $v) {
  $s = serialize($v);
  echo str_replace("\0", "~", $s), "\n";
  $u = unserialize($s);
  echo $u == $v || $u === $v || is_object($u) ? "ok" : "MISMATCH", "\n";
}
echo unserialize(serialize(new Pt))->sum(), "\n";
var_dump(unserialize("a:1:{i:0;s:3:\"abc\";}"), @unserialize("garbage"));
// strings
echo strip_tags("<p>Hello <b>World</b><br/> <a href='x>y'>link</a></p><!-- c -->!"), "\n";
echo strip_tags("<p>Hello <b>World</b> <i>it</i></p>", "<b><i>"), "\n";
echo strip_tags("a < b and <c"), "\n";
echo html_entity_decode("&lt;p&gt; &amp;amp; &quot;q&quot; &#039;s&#039; &copy; &hellip; &#8364; &#x41; &nbsp;|"), "\n";
echo htmlspecialchars_decode("&lt;b&gt; &amp; &quot; &#039;"), "\n";
echo htmlentities("café <b> © \"x\" 'y'"), "\n";
echo stripslashes("O\\'Re\\\\illy\\\"s"), " ", addslashes("O'Re\"il\\ly"), " ", addcslashes("foo[bar]\n", 'A..Z\n['), " ", stripcslashes('a\tb\x41\101\\\\'), "\n";
$tok = strtok("a,b,,c", ","); $toks = []; while ($tok !== false) { $toks[] = $tok; $tok = strtok(","); } echo implode("|", $toks), "\n";
echo sizeof([1, 2, 3]), join("-", ["a", "b"]), " ", round(log(M_E), 5), " ", log10(1000), " ", log(8, 2), " ", round(exp(1), 6), "\n";
$n = ["img12.png", "img10.png", "IMG2.png", "img1.png"]; natsort($n); print_r($n); natcasesort($n); print_r($n);
echo mb_strlen("héllo wörld"), " ", mb_strtoupper("héllo"), " ", mb_strtolower("ÀÉÎ"), " ", mb_substr("héllo", 1, 3), " ", mb_substr("héllo", -2), "\n";
var_dump(mb_check_encoding("é", "UTF-8"), mb_check_encoding("\xff", "UTF-8"), mb_chr(233), mb_ord("é"), mb_strpos("héllo", "l"), mb_str_split("héé"));
var_dump(ctype_print("abc def"), ctype_print("a\n"), ctype_graph("abc"), ctype_cntrl("\n\t"));
parse_str("a=1&b[]=2&b[]=3&c[x][y]=4&d+e=f%20g&arr[k]=v", $out);
print_r($out);
// dates (UTC)
$t = 1700000000;
echo date("Y-m-d H:i:s D N jS F M n t L y a A g G h i s e T P O c r U z W o", $t), "\n";
echo gmdate("D, d M Y H:i:s", $t) . " GMT\n";
echo date("\\T\\o\\d\\a\\y \\i\\s l", $t), "\n";
echo mktime(12, 30, 0, 6, 15, 2024), " ", gmmktime(0, 0, 0, 1, 1, 2000), " ", var_export(checkdate(2, 29, 2023), true), var_export(checkdate(2, 29, 2024), true), "\n";
foreach (["2024-01-15", "2024-01-15 10:20:30", "2024-01-15T10:20:30Z", "2024-01-15T10:20:30+02:00", "@86400", "+1 day", "1 week ago", "tomorrow", "next month", "garbage text"] as $s)
  echo $s, " => ", var_export(strtotime($s, $t), true), "\n";
// misc
echo ip2long("192.168.1.1"), " ", long2ip(3232235777), "\n";
var_dump(filter_var("42", FILTER_VALIDATE_INT), filter_var("4x", FILTER_VALIDATE_INT), filter_var("yes", FILTER_VALIDATE_BOOLEAN), filter_var("a@b.co", FILTER_VALIDATE_EMAIL), filter_var("nope", FILTER_VALIDATE_EMAIL), filter_var("http://x.org/p", FILTER_VALIDATE_URL), filter_var("::1", FILTER_VALIDATE_IP), filter_var("5", FILTER_VALIDATE_INT, ["options" => ["min_range" => 10]]), filter_var("maybe", FILTER_VALIDATE_BOOLEAN, FILTER_NULL_ON_FAILURE));
echo hash_hmac("sha256", "data", "key"), " ", hash_hmac("md5", "data", "key"), " ", hash_hmac("sha1", "data", str_repeat("k", 100)), "\n";
echo strlen(random_bytes(16)), " ", session_status(), " ", count(glob(__DIR__ . "/*.php")) > 0 ? "glob" : "noglob", "\n";
var_dump(headers_sent(), http_response_code());
