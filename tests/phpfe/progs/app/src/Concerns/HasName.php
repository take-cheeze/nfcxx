<?php
namespace App\Concerns;

trait HasName {
    public function name(): string { return ucfirst($this->name); }
}
