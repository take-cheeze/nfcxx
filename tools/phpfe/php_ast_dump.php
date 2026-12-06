<?php
// Parses a PHP file with PHP's own parser through the php-ast extension (nikic/php-ast, AST version 90) and prints the
// tree for tools/phpfe (docs/notes/php-pathb.md). The engine's parser is the one php runs, so the front end sees exactly
// the syntax tree php compiles.
//
//   php tools/phpfe/php_ast_dump.php FILE           the tree in the format php_tree.cpp reads
//   php tools/phpfe/php_ast_dump.php --pretty FILE  the same, indented, for people
//   php tools/phpfe/php_ast_dump.php --check FILE...  for php_check: for each file three values, each on a line: the
//       file's name (a string), its tree (~ when PHP does not parse it: the message is on stderr) and its doc comments,
//       `(DOCS - 0 (DOC - LINE text STRING) ...)` with the line each ends on (inline `/** @var */` is not in the tree), and
//       the comments with @phpstan-ignore, `(IGNORE - LINE text STRING own #0|1)` with the line each starts on and whether
//       it is alone on it
//
// Format: a value is a node `(KIND FLAGS LINE KEY VALUE ...)`, `~` (null), `#INT`, `%HEX` (the 16 hex digits of a
// double's bits, big-endian), or `'LEN:BYTES` (a string, LEN bytes). KIND is the node kind without its AST_ prefix
// (BINARY_OP); FLAGS is `-` or the names of the node's flags joined by `|`, without the ast\flags\ prefix (BINARY_ADD,
// MODIFIER_PUBLIC|MODIFIER_STATIC), as php-ast's metadata names them for the kind; KEY is a child's name or, in a list,
// its index. Exit status: 0; 1 with `syntax error: MESSAGE (line N)` on stderr for a file PHP does not parse; 2 when
// the php-ast extension is missing or too old.
const AST_VERSION = 90;

if (!extension_loaded('ast')) {
    fwrite(STDERR, "php_ast_dump: the php-ast extension is not loaded (install php8.3-ast, or php-ast from PECL)\n");
    exit(2);
}
if (!in_array(AST_VERSION, ast\get_supported_versions(), true)) {
    fwrite(STDERR, "php_ast_dump: php-ast does not support AST version " . AST_VERSION . "\n");
    exit(2);
}

$pretty = false;
$args = array_slice($argv, 1);
if ($args && $args[0] === '--pretty') {
    $pretty = true;
    array_shift($args);
}
$check = $args && $args[0] === '--check';
if (!$check && count($args) !== 1) {
    fwrite(STDERR, "usage: php php_ast_dump.php [--pretty] FILE | --check FILE...\n");
    exit(2);
}

// The flag names of each kind (php-ast's metadata): [kind => [combinable, [name => value]]].
$flag_names = [];
foreach (ast\get_metadata() as $kind => $meta) {
    $names = [];
    foreach ($meta->flags as $full) {
        $names[substr($full, strlen('ast\\flags\\'))] = constant($full);
    }
    $flag_names[$kind] = [$meta->flagsCombinable, $names];
}
// A promoted constructor parameter's readonly (the engine's ZEND_ACC_READONLY) is missing from php-ast's metadata.
$flag_names[ast\AST_PARAM][1]['PARAM_MODIFIER_READONLY'] = ast\flags\MODIFIER_READONLY;

// The magic constants by the token id the engine stores in the node's flags: php-ast's MAGIC_* values come from the
// headers it was built against, which do not always match the engine's tokens (php8.3-ast 1.1.0 on Ubuntu 24.04).
const MAGIC_BY_TOKEN = [
    'T_LINE' => 'MAGIC_LINE', 'T_FILE' => 'MAGIC_FILE', 'T_DIR' => 'MAGIC_DIR', 'T_NS_C' => 'MAGIC_NAMESPACE',
    'T_FUNC_C' => 'MAGIC_FUNCTION', 'T_METHOD_C' => 'MAGIC_METHOD', 'T_CLASS_C' => 'MAGIC_CLASS',
    'T_TRAIT_C' => 'MAGIC_TRAIT',
];

function flags_text(int $kind, int $flags, array $flag_names): string {
    if ($kind === ast\AST_MAGIC_CONST) return MAGIC_BY_TOKEN[token_name($flags)] ?? 'UNKNOWN_' . $flags;
    if ($flags === 0 && !isset($flag_names[$kind])) return '-';
    if (!isset($flag_names[$kind])) return '-';
    [$combinable, $names] = $flag_names[$kind];
    $out = [];
    if ($combinable) {
        foreach ($names as $name => $value) {
            if ($value !== 0 && ($flags & $value) === $value) $out[] = $name;
        }
    } else {
        foreach ($names as $name => $value) {
            if ($value === $flags) { $out[] = $name; break; }
        }
        if (!$out && $flags !== 0) $out[] = 'UNKNOWN_' . $flags;
    }
    return $out ? implode('|', $out) : '-';
}

function emit($v, array $flag_names, bool $pretty, int $depth): string {
    if ($v instanceof ast\Node) {
        $kind = substr(ast\get_kind_name($v->kind), strlen('AST_'));
        $head = '(' . $kind . ' ' . flags_text($v->kind, $v->flags, $flag_names) . ' ' . $v->lineno;
        $parts = [];
        foreach ($v->children as $key => $child) {
            $parts[] = $key . ' ' . emit($child, $flag_names, $pretty, $depth + 1);
        }
        // a declaration's last line (functions, closures, methods, classes), for Reflection's getEndLine()
        if (isset($v->endLineno)) $parts[] = 'endLineno ' . emit($v->endLineno, $flag_names, $pretty, $depth + 1);
        if (!$parts) return $head . ')';
        if ($pretty) {
            $pad = "\n" . str_repeat('  ', $depth + 1);
            return $head . $pad . implode($pad, $parts) . ')';
        }
        return $head . ' ' . implode(' ', $parts) . ')';
    }
    if ($v === null) return '~';
    if (is_int($v)) return '#' . $v;
    if (is_float($v)) return '%' . bin2hex(pack('E', $v));
    if (is_string($v)) return $pretty ? var_export($v, true) : "'" . strlen($v) . ':' . $v;
    if (is_bool($v)) return '#' . (int)$v;
    throw new LogicException('unexpected value in the tree: ' . get_debug_type($v));
}

if ($check) {
    $st = 0;
    foreach (array_slice($args, 1) as $file) {
        echo emit($file, $flag_names, false, 0), "\n";
        $src = @file_get_contents($file);
        try {
            if ($src === false) throw new RuntimeException('cannot read ' . $file);
            echo emit(ast\parse_code($src, AST_VERSION), $flag_names, false, 0), "\n";
        } catch (Throwable $e) {
            fwrite(STDERR, $file . ': ' . ($e instanceof ParseError ? 'syntax error: ' : '') . $e->getMessage() . ' (line ' . $e->getLine() . ")\n");
            echo "~\n~\n";
            $st = 1;
            continue;
        }
        $docs = [];
        $toks = token_get_all($src);
        foreach ($toks as $ti => $t) {
            if (is_array($t) && $t[0] === T_DOC_COMMENT) {
                $docs[] = '(DOC - ' . ($t[2] + substr_count($t[1], "\n")) . ' text ' . emit($t[1], $flag_names, false, 0) . ')';
            }
            // PHPStan's @phpstan-ignore-line, @phpstan-ignore-next-line, @phpstan-ignore: on the line the comment starts
            if (is_array($t) && ($t[0] === T_COMMENT || $t[0] === T_DOC_COMMENT) && str_contains($t[1], '@phpstan-ignore')) {
                // own: the comment is alone on its line (it applies to the next line)
                $prev = $toks[$ti - 1] ?? null;
                $own = $ti === 0 || (is_array($prev) && ($prev[0] === T_WHITESPACE || $prev[0] === T_OPEN_TAG) && str_contains($prev[1], "\n"));
                $docs[] = '(IGNORE - ' . $t[2] . ' text ' . emit($t[1], $flag_names, false, 0) . ' own #' . (int)$own . ')';
            }
        }
        echo '(DOCS - 0', $docs ? ' ' : '', implode(' ', array_map(fn($i, $d) => "$i $d", array_keys($docs), $docs)), ")\n";
    }
    exit($st);
}
try {
    $tree = ast\parse_file($args[0], AST_VERSION);
} catch (ParseError $e) {
    fwrite(STDERR, 'syntax error: ' . $e->getMessage() . ' (line ' . $e->getLine() . ")\n");
    exit(1);
} catch (Throwable $e) {
    fwrite(STDERR, 'php_ast_dump: ' . $e->getMessage() . "\n");
    exit(1);
}
echo emit($tree, $flag_names, $pretty, 0), "\n";
