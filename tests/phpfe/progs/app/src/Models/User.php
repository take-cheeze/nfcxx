<?php
namespace App\Models;

use App\Contracts\Describes;

class User implements Describes {
    use \App\Concerns\HasName;
    public function __construct(protected string $name) {}
    public function describe(): string { return static::class . "(" . $this->name() . ")"; }
}
