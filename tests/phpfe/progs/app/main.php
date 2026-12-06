<?php
declare(strict_types=1);

require_once __DIR__ . '/lib/helpers.php';
require_once __DIR__ . '/lib/helpers.php';  // once: not again
$config = require __DIR__ . '/lib/config.php';
echo "config: ", $config['name'], " ", count($config), "\n";

spl_autoload_register(function (string $class) {
    $prefix = 'App\\';
    if (strncmp($class, $prefix, strlen($prefix)) !== 0) return;
    $file = __DIR__ . '/src/' . str_replace('\\', '/', substr($class, strlen($prefix))) . '.php';
    echo "autoload $class\n";
    if (file_exists($file)) require $file;
});

use App\Models\User;
use App\Models\Admin;

$u = new User('ann');
echo $u->describe(), "\n";
$a = new Admin('root');
echo $a->describe(), "\n";
var_dump(class_exists('App\Models\Nope'));
var_dump(class_exists('App\Models\User', false));
echo greet('world'), "\n";
echo counter(), counter(), "\n";
echo "shared: $shared\n";

function load_local() {
    $local = 'from function';
    include __DIR__ . '/lib/scope.php';
    return $seen . ' / ' . $made;
}
echo load_local(), "\n";
echo isset($made) ? "leaked\n" : "not leaked\n";
$r = @include 'lib/missing.php';
var_dump($r);
echo basename(__FILE__), " ", __LINE__, "\n";
