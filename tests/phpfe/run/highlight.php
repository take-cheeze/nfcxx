<?php
// highlight_string, highlight_file, show_source and php_strip_whitespace, as php colours and strips source.
$cases = [
    "<h1>x & y</h1>\n<?php echo 1; ?>\ntail <b>",
    "<?php\n// line\n# hash\n#[Attr(1)]\n/** doc */ /* block */\n\$a = 1 + 2.5e3 - 0x1F + 0b101 + 1_000 + .5;",
    "<?php \$s = \"x \$b {\$c->d} \${e} \${f['g']} \$h[0] \$h[k] \$h[\$i] \$h[-1] \$o->p \$o?->q \\\$no {no\";",
    "<?php \$t = <<<EOT\n  a \$x {\$y}\n  b\n  EOT;\n\$u = <<<'N'\nraw \$x\nN;\n\$v = <<<\"Q\"\nq\nQ;",
    "<?php (int)\$a; ( string )\$b; (Foo)\$c; \$o->class; \$o-> list; Foo::class; \\A\\B::f(true); namespace\\C;",
    "<?php function gen() { yield from x(); yield  /* c */ from y(); } enum E: int { case A = 1; } enum(1); readonly(); readonly class R {}",
    "<?php echo `ls \$d`, b'x', b\"y\$z\", __LINE__, __CLASS__, __COMPILER_HALT_OFFSET__; ?>",
    "<?php if (\$a): elseif (\$b): else: endif; \$x = fn() => match(true) { default => null }; exit;",
    "<?= \$x ?>\n<? echo 2 ?>",
    "no php at all\twith a tab",
    "<?php \"unterminated \$x",
    "<?php /* unterminated",
    "",
];
foreach ($cases as $c) {
    echo highlight_string($c, true), "\n";
}
var_dump(highlight_string("<?php 1;"));
echo "\n";
ini_set('highlight.keyword', '#123456');
ini_set('highlight.string', 'red');
echo highlight_string("<?php \$a = 'x';", true), "\n";

$f = tempnam(sys_get_temp_dir(), 'hl');
file_put_contents($f, "#!/usr/bin/env php\n<?php\n\$a = 1; // c\n/* x */ \$b   =\t\"q\"  ;\n\$h = <<<E\n  t\n  E;\n\$n = 2;\n#[A]\nfunction f() { return 1 ; } ?>\nhtml  here\n<?php echo 2 ?>");
var_dump(php_strip_whitespace($f));
var_dump(show_source($f, true) === highlight_file($f, true));
var_dump(highlight_file($f));
echo "\n";
unlink($f);
var_dump(@highlight_file('/nonexistent/x.php'));
var_dump(@php_strip_whitespace('/nonexistent/x.php'));
var_dump(strlen(php_strip_whitespace(__FILE__)) < filesize(__FILE__));
