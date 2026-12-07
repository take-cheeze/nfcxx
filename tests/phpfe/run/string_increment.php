<?php

foreach (['8', '9', '0099', 'z', 'Z9', 'zz', 'aZ9', '1e9', 'zZ9'] as $value) {
    echo $value, ' -> ', str_increment(string: $value), "\n";
}
foreach (['1', '10', '100', '1a', 'aa', 'AA', 'aA0', 'B0a', '1e0'] as $value) {
    echo $value, ' -> ', str_decrement($value), "\n";
}
echo str_increment(99), ' ', str_decrement(100), "\n";
foreach (['', 'a-b', "a\0b", 'é', '0a', 'A'] as $value) {
    foreach (['str_increment', 'str_decrement'] as $function) {
        try {
            var_dump($function($value));
        } catch (ValueError $error) {
            echo $error->getMessage(), "\n";
        }
    }
}
