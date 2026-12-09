<?php
// Compile a Laravel application's Blade views before a whole-program build (docs/notes/php-pathb.md, "Composer
// projects"): a built program cannot compile PHP at run time, so every view it renders must be compiled, into
// storage/framework/views, before scripts/php-build.sh --composer compiles that directory in.
//   php tools/phpfe/laravel_views.php DIR
// runs `artisan view:cache` (the views of the application's view paths and of every registered namespace), then
// compiles the views that code names by a path of its own, `__DIR__ . '/../resources/health-up.blade.php'` (the
// framework's /up page): Laravel names a compiled view by a hash of the path as the code spells it, `..` and all, so
// each is compiled under that very string. Prints the number of each kind; status 1 when the application does not boot.
if ($argc !== 2) {
    fwrite(STDERR, "usage: php tools/phpfe/laravel_views.php DIR\n");
    exit(2);
}
$root = realpath($argv[1]);
if ($root === false || !is_file("$root/artisan") || !is_file("$root/bootstrap/app.php") || !is_file("$root/vendor/autoload.php")) {
    fwrite(STDERR, "laravel_views: {$argv[1]}: not an installed Laravel application\n");
    exit(1);
}
chdir($root);
require "$root/vendor/autoload.php";
$app = require "$root/bootstrap/app.php";
$kernel = $app->make(Illuminate\Contracts\Console\Kernel::class);
$kernel->bootstrap();
if ($kernel->call('view:cache') !== 0) {
    fwrite(STDERR, "laravel_views: artisan view:cache failed:\n" . $kernel->output());
    exit(1);
}
$cached = count(glob(config('view.compiled') . '/*.php'));

// The *.php files that spell a view's path: outside hidden directories, node_modules and the directories of tests,
// fixtures, docs and examples (as composer_files.php).
$files = [];
$stack = [$root];
while ($stack) {
    $d = array_pop($stack);
    foreach (scandir($d) ?: [] as $n) {
        if ($n === '.' || $n === '..') continue;
        $p = "$d/$n";
        if (is_dir($p)) {
            if ($n[0] !== '.' && $n !== 'node_modules' && !is_link($p) && $p !== config('view.compiled') &&
                !preg_match('/^(tests?|fixtures?|docs?|examples?|benchmarks?|stubs-dev)$/i', $n)) $stack[] = $p;
        } elseif (str_ends_with($n, '.php') && !str_ends_with($n, '.blade.php')) {
            $files[] = $p;
        }
    }
}
$compiler = $app['blade.compiler'];
$named = 0;
foreach ($files as $f) {
    $src = @file_get_contents($f);
    if ($src === false || !str_contains($src, '.blade.php')) continue;
    // __DIR__ . '...blade.php', tokens apart from whitespace
    $toks = array_values(array_filter(@token_get_all($src), fn($t) => !(is_array($t) && $t[0] === T_WHITESPACE)));
    for ($i = 0; $i + 2 < count($toks); $i++) {
        if (!is_array($toks[$i]) || $toks[$i][0] !== T_DIR || $toks[$i + 1] !== '.') continue;
        $lit = $toks[$i + 2];
        if (!is_array($lit) || $lit[0] !== T_CONSTANT_ENCAPSED_STRING) continue;
        $tail = stripcslashes(substr($lit[1], 1, -1));
        if (!str_ends_with($tail, '.blade.php')) continue;
        $path = dirname(realpath($f)) . $tail;
        if (!is_file($path)) continue;
        try {
            $compiler->compile($path);
            $named++;
        } catch (Throwable $e) {
            fwrite(STDERR, "laravel_views: $path: " . $e->getMessage() . "\n");
        }
    }
}
echo "laravel_views: $cached views compiled by view:cache, $named named by a path\n";
