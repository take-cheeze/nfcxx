<?php
declare(strict_types=1);
// PHPStan's comments that silence an error.
strlen(1); // @phpstan-ignore-line
// @phpstan-ignore-next-line
strlen(2);
strlen(3); // @phpstan-ignore argument.type
strlen(4); // error: strlen(): Argument #1 ($string) must be of type string, int given
