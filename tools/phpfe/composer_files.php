<?php
// The PHP files of a Composer project, for scripts/php-build.sh --composer DIR (docs/notes/php-pathb.md, "Composer projects"):
//   php tools/phpfe/composer_files.php DIR
// prints one line a file, "KIND<TAB>PATH" with the real path, each file once:
//   E  the entry when the build names none: the first "bin" of DIR/composer.json (absent when it has none)
//   R  compiled in, and a file the front end refuses fails the build: every *.php of the project outside its vendor
//      directory, vendor/autoload.php and vendor/composer/*.php (the autoloader Composer generated, which the program
//      runs as php runs it), and the "files" of every package vendor/composer/installed.json lists
//   P  the same, except that a file php cannot parse is skipped (a newer PHP's syntax, which a package includes only
//      under a PHP_VERSION_ID test, as symfony/polyfill-uuid does bootstrap85.php): the files under the packages'
//      autoload paths (psr-4, psr-0, classmap), less their exclude-from-classmap
//   O  compiled in when the front end takes it, else skipped: the other *.php files of those packages (what their
//      autoloaded code includes by path), except the ones under a directory of tests, fixtures, docs or examples
// No file under a hidden directory (.git, a package's tools/.phpstan/vendor) is listed.
// Status 1, with a message, when the project has no composer.json, or no vendor/autoload.php (composer install first).
if ($argc !== 2) {
    fwrite(STDERR, "usage: php tools/phpfe/composer_files.php DIR\n");
    exit(2);
}
$root = realpath($argv[1]);
if ($root === false || !is_file("$root/composer.json")) {
    fwrite(STDERR, "composer: {$argv[1]}: no composer.json\n");
    exit(1);
}
$json = json_decode(file_get_contents("$root/composer.json"), true);
if (!is_array($json)) {
    fwrite(STDERR, "composer: $root/composer.json: " . json_last_error_msg() . "\n");
    exit(1);
}
$vendor_name = $json['config']['vendor-dir'] ?? 'vendor';
$vendor = realpath(str_starts_with($vendor_name, '/') ? $vendor_name : "$root/$vendor_name");
if ($vendor === false || !is_file("$vendor/autoload.php")) {
    fwrite(STDERR, "composer: $root has no $vendor_name/autoload.php: run composer install (or composer dump-autoload) first\n");
    exit(1);
}

$out = [];   // real path => kind (R wins over P, P over O)
function add(array &$out, string $path, string $kind): void {
    static $rank = ['O' => 0, 'P' => 1, 'R' => 2];
    $real = realpath($path);
    if ($real === false || !is_file($real)) return;
    if (!isset($out[$real]) || $rank[$kind] > $rank[$out[$real]]) $out[$real] = $kind;
}
// The *.php files under $dir (or $dir itself when it is a file), sorted, outside hidden directories (named .*, which
// hold a repository's metadata and development tools, never code a program includes); $skip_dir(path, name) prunes.
function php_files(string $dir, ?callable $skip_dir = null): array {
    if (is_file($dir)) return [$dir];
    if (!is_dir($dir)) return [];
    $found = [];
    $stack = [$dir];
    while ($stack) {
        $d = array_pop($stack);
        $names = @scandir($d);
        if ($names === false) continue;
        foreach ($names as $n) {
            if ($n === '.' || $n === '..') continue;
            $p = "$d/$n";
            if (is_dir($p)) {
                if ($n[0] === '.') continue;   // .git, and the tools a package keeps in tools/.phpstan/vendor and the like
                if (is_link($p) && str_starts_with(realpath($p) ?: '', $d . '/')) continue;   // a link to a parent
                if ($skip_dir === null || !$skip_dir($p, $n)) $stack[] = $p;
            } elseif (str_ends_with($n, '.php') && is_file($p)) {
                $found[] = $p;
            }
        }
    }
    sort($found, SORT_STRING);
    return $found;
}
// Composer's exclude-from-classmap patterns (relative to the package, ** any directories, * within one) as a regex.
function exclude_regex(string $base, array $patterns): ?string {
    $parts = [];
    foreach ($patterns as $p) {
        $p = ltrim(str_replace('\\', '/', $p), '/');
        $q = preg_quote($p, '#');
        $q = str_replace(['\*\*', '\*'], ['.+?', '[^/]*?'], $q);
        $parts[] = $q;
    }
    return $parts ? '#^' . preg_quote(rtrim($base, '/'), '#') . '/(' . implode('|', $parts) . ')#' : null;
}
$is_doc_dir = fn(string $p, string $n): bool =>
    (bool)preg_match('/^(tests?|fixtures?|docs?|examples?|benchmarks?|stubs-dev)$/i', $n);

// the installed packages (installed.json: {"packages": [...]} since Composer 2, a list without install-path before),
// by the real path of each one's directory (a path repository's package is a link to it, maybe inside the project)
$installed = [];
if (is_file("$vendor/composer/installed.json")) {
    $j = json_decode(file_get_contents("$vendor/composer/installed.json"), true);
    $installed = is_array($j) ? ($j['packages'] ?? $j) : [];
}
$packages = [];   // real path => package
foreach ($installed as $pkg) {
    if (!is_array($pkg)) continue;
    $path = isset($pkg['install-path']) ? "$vendor/composer/{$pkg['install-path']}" : "$vendor/" . ($pkg['name'] ?? '');
    $base = realpath($path);
    if ($base === false || !is_dir($base) || $base === $root) continue;
    $packages[$base] = $pkg;
}

// the project: every *.php outside the vendor directory and the packages' directories (a path repository inside the
// project is a package: its tests are not the project's), and outside node_modules
$skip_root = function (string $p, string $n) use ($vendor, $packages): bool {
    if ($n === 'node_modules') return true;
    $real = realpath($p);
    return $real === $vendor || isset($packages[$real]);
};
foreach (php_files($root, $skip_root) as $f) add($out, $f, 'R');

// the autoloader Composer generated
add($out, "$vendor/autoload.php", 'R');
foreach (php_files("$vendor/composer", fn($p, $n) => true) as $f) add($out, $f, 'R');

foreach ($packages as $base => $pkg) {
    $al = $pkg['autoload'] ?? [];
    $excl = exclude_regex($base, $al['exclude-from-classmap'] ?? []);
    $dirs = [];
    foreach (['psr-4', 'psr-0'] as $kind) {
        foreach ($al[$kind] ?? [] as $paths) {
            foreach ((array)$paths as $d) $dirs[] = $d;
        }
    }
    foreach ($al['classmap'] ?? [] as $d) $dirs[] = $d;
    foreach ($dirs as $d) {
        foreach (php_files(rtrim("$base/$d", '/')) as $f) {
            $real = realpath($f);
            if ($excl !== null && $real !== false && preg_match($excl, $real)) continue;
            add($out, $f, 'P');
        }
    }
    foreach ($al['files'] ?? [] as $f) add($out, "$base/$f", 'R');
    foreach (php_files($base, $is_doc_dir) as $f) add($out, $f, 'O');
}

$bins = (array)($json['bin'] ?? []);
if ($bins) {
    $entry = realpath("$root/{$bins[0]}");
    if ($entry !== false) echo "E\t$entry\n";
}
foreach ($out as $path => $kind) echo "$kind\t$path\n";
