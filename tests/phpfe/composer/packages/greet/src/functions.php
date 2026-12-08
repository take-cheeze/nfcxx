<?php
if (!function_exists('greet_shout')) {
    function greet_shout(string $s): string
    {
        return strtoupper($s) . '!';
    }
}
