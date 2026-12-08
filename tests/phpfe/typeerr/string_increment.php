<?php
declare(strict_types=1);
str_increment(42); // error: str_increment(): Argument #1 ($string) must be of type string, int given
str_decrement([]); // error: str_decrement(): Argument #1 ($string) must be of type string, array given
