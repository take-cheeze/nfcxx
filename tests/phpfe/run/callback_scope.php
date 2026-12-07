<?php
// [$this, 'm'] for a protected or private method, passed to a builtin from inside the class: visible there.
class Enc {
    public function run(string $s): string {
        $s = preg_replace_callback('/%[0-9A-F]{2}/', [$this, 'dec'], $s);
        $parts = explode(',', 'b,a,c');
        usort($parts, [$this, 'cmp']);
        uasort($parts, [self::class, 'scmp']);
        return $s . ' ' . implode('', $parts) . ' ' . implode('', array_map([$this, 'up1'], ['x', 'y']));
    }
    protected function dec(array $m): string { return chr(hexdec(substr($m[0], 1))); }
    private function up(array $m): string { return strtoupper($m[0]); }
    private function up1(string $s): string { return strtoupper($s); }
    private function cmp($a, $b): int { return strcmp($a, $b); }
    private static function scmp($a, $b): int { return strcmp($b, $a); }
}
echo (new Enc())->run('%41b%43a'), "\n";
class Dyn {
    public function run(): string {
        $f = [$this, 'secret'];
        $g = [self::class, 'ssecret'];
        $h = 'Dyn::ssecret';
        return $f(1) . $g(2) . $h(3);
    }
    protected function secret($x) { return "p$x"; }
    private static function ssecret($x) { return "s$x"; }
}
echo (new Dyn())->run(), "\n";
