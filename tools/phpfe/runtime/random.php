<?php
// The random extension's classes, as PHP code compiled into every program (see scripts/php-build.sh, "preludes"):
// Random\Randomizer over an engine. The Secure engine (the default) draws from random_bytes; Mt19937 and the other
// seeded engines draw from mt_rand seeded with mt_srand, so their sequences are not php's.

namespace Random {
    class RandomError extends \Error {}
    class BrokenRandomEngineError extends RandomError {}
    class RandomException extends \Exception {}

    interface Engine {
        public function generate(): string;
    }
    interface CryptoSafeEngine extends Engine {}

    enum IntervalBoundary {
        case ClosedOpen;
        case ClosedClosed;
        case OpenClosed;
        case OpenOpen;
    }

    final class Randomizer {
        public readonly Engine $engine;

        public function __construct(?Engine $engine = null) {
            $this->engine = $engine ?? new Engine\Secure();
        }

        /** @internal a uniform integer in [MIN, MAX] */
        private function range(int $min, int $max): int {
            if ($this->engine instanceof Engine\Secure) return random_int($min, $max);
            if ($this->engine instanceof Engine\Mt19937 || $this->engine instanceof Engine\PcgOneseq128XslRr64 ||
                $this->engine instanceof Engine\Xoshiro256StarStar) return $this->engine->__range($min, $max);
            // a user engine: bytes until the span is covered, rejecting the biased top
            $span = $max - $min;
            if ($span === 0) return $min;
            $bytes = 1;
            while ($bytes < 8 && ($span >> (8 * $bytes)) > 0) $bytes++;
            for (;;) {
                $raw = '';
                while (strlen($raw) < $bytes) {
                    $g = $this->engine->generate();
                    if ($g === '') throw new BrokenRandomEngineError('A random engine must return a non-empty string');
                    $raw .= $g;
                }
                $v = 0;
                for ($i = 0; $i < $bytes; $i++) $v |= ord($raw[$i]) << (8 * $i);
                if ($bytes === 8) $v &= PHP_INT_MAX;
                if ($span < 0 || $v <= $span) return $min + ($span < 0 ? $v : $v % ($span + 1));
            }
        }

        public function nextInt(): int { return $this->range(0, PHP_INT_MAX); }

        public function getInt(int $min, int $max): int {
            if ($max < $min) throw new \ValueError('Random\Randomizer::getInt(): Argument #2 ($max) must be greater than or equal to argument #1 ($min)');
            return $this->range($min, $max);
        }

        public function nextFloat(): float { return $this->range(0, (1 << 53) - 1) / (1 << 53); }

        public function getFloat(float $min, float $max, IntervalBoundary $boundary = IntervalBoundary::ClosedOpen): float {
            if (!is_finite($min)) throw new \ValueError('Random\Randomizer::getFloat(): Argument #1 ($min) must be finite');
            if (!is_finite($max)) throw new \ValueError('Random\Randomizer::getFloat(): Argument #2 ($max) must be finite');
            if ($max < $min || ($max == $min && $boundary !== IntervalBoundary::ClosedClosed))
                throw new \ValueError('Random\Randomizer::getFloat(): Argument #2 ($max) must be greater than argument #1 ($min)');
            for (;;) {
                $f = $min + ($max - $min) * ($this->range(0, (1 << 53)) / (1 << 53));
                $ok = match ($boundary) {
                    IntervalBoundary::ClosedOpen => $f < $max,
                    IntervalBoundary::ClosedClosed => true,
                    IntervalBoundary::OpenClosed => $f > $min,
                    IntervalBoundary::OpenOpen => $f > $min && $f < $max,
                };
                if ($ok) return $f;
            }
        }

        public function getBytes(int $length): string {
            if ($length < 1) throw new \ValueError('Random\Randomizer::getBytes(): Argument #1 ($length) must be greater than 0');
            if ($this->engine instanceof Engine\Secure) return random_bytes($length);
            $s = '';
            while (strlen($s) < $length) $s .= $this->engine->generate();
            return substr($s, 0, $length);
        }

        public function getBytesFromString(string $string, int $length): string {
            if ($string === '') throw new \ValueError('Random\Randomizer::getBytesFromString(): Argument #1 ($string) cannot be empty');
            if ($length < 1) throw new \ValueError('Random\Randomizer::getBytesFromString(): Argument #2 ($length) must be greater than 0');
            $n = strlen($string) - 1;
            $s = '';
            for ($i = 0; $i < $length; $i++) $s .= $string[$this->range(0, $n)];
            return $s;
        }

        public function shuffleArray(array $array): array {
            $vals = array_values($array);
            for ($i = count($vals) - 1; $i > 0; $i--) {
                $j = $this->range(0, $i);
                [$vals[$i], $vals[$j]] = [$vals[$j], $vals[$i]];
            }
            return $vals;
        }

        public function shuffleBytes(string $bytes): string {
            return $bytes === '' ? '' : implode('', $this->shuffleArray(str_split($bytes)));
        }

        public function pickArrayKeys(array $array, int $num): array {
            $n = count($array);
            if ($n === 0) throw new \ValueError('Random\Randomizer::pickArrayKeys(): Argument #1 ($array) cannot be empty');
            if ($num < 1 || $num > $n) throw new \ValueError('Random\Randomizer::pickArrayKeys(): Argument #2 ($num) must be between 1 and the number of elements in argument #1 ($array)');
            $keys = array_keys($array);
            // a selection in the array's order
            $picked = [];
            $need = $num;
            for ($i = 0; $i < $n && $need > 0; $i++) {
                if ($this->range(0, $n - $i - 1) < $need) {
                    $picked[] = $keys[$i];
                    $need--;
                }
            }
            return $picked;
        }

        public function __serialize(): array { return [['engine' => $this->engine]]; }
        public function __unserialize(array $data): void { $this->engine = $data[0]['engine']; }
    }
}

namespace Random\Engine {
    use Random\CryptoSafeEngine;
    use Random\Engine;

    final class Secure implements CryptoSafeEngine {
        public function generate(): string { return random_bytes(8); }
    }

    /** @internal the seeded engines: mt_rand seeded with mt_srand */
    trait SeededEngine {
        private int $__seed;
        private int $__calls = 0;
        public function __range(int $min, int $max): int {
            mt_srand($this->__seed + $this->__calls++);
            return mt_rand($min, $max);
        }
        public function generate(): string {
            mt_srand($this->__seed + $this->__calls++);
            return pack('V', mt_rand(0, 0x7fffffff) | (mt_rand(0, 1) << 31));
        }
    }

    final class Mt19937 implements Engine {
        use SeededEngine;
        public function __construct(?int $seed = null, int $mode = MT_RAND_MT19937) { $this->__seed = $seed ?? random_int(0, PHP_INT_MAX); }
    }
    final class PcgOneseq128XslRr64 implements Engine {
        use SeededEngine;
        public function __construct(string|int|null $seed = null) { $this->__seed = is_int($seed) ? $seed : ($seed === null ? random_int(0, PHP_INT_MAX) : crc32($seed)); }
        public function jump(int $advance): void { $this->__calls += $advance; }
    }
    final class Xoshiro256StarStar implements Engine {
        use SeededEngine;
        public function __construct(string|int|null $seed = null) { $this->__seed = is_int($seed) ? $seed : ($seed === null ? random_int(0, PHP_INT_MAX) : crc32($seed)); }
        public function jump(): void { $this->__calls += 1 << 20; }
        public function jumpLong(): void { $this->__calls += 1 << 40; }
    }
}
