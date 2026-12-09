<?php
// Under the package's psr-4 path, in a newer PHP's syntax (a property hook) that php 8.3 cannot parse: a package
// includes such a file only behind a PHP_VERSION_ID test, so the build leaves it out instead of failing.
namespace Greet;

final class Hooked
{
    public string $name { get => 'hooked'; }
}
