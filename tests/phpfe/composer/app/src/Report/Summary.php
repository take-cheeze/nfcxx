<?php
declare(strict_types=1);

namespace App\Report;

final class Summary implements \Serializable, \Stringable
{
    /** @param array<string, int> $counts */
    public function __construct(private array $counts)
    {
        ksort($this->counts);
    }

    public function total(): int
    {
        return array_sum($this->counts);
    }

    public function __toString(): string
    {
        $parts = [];
        foreach ($this->counts as $k => $v) {
            $parts[] = "$k=$v";
        }
        return implode(',', $parts) . ' (' . $this->total() . ')';
    }

    public function serialize(): string
    {
        return json_encode($this->counts);
    }

    public function unserialize(string $data): void
    {
        $this->counts = json_decode($data, true);
    }

    public function __serialize(): array
    {
        return $this->counts;
    }

    public function __unserialize(array $data): void
    {
        $this->counts = $data;
    }
}
