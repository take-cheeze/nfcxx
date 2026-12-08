<?php
class Legacy_Thing
{
    public static function describe(): string
    {
        return __CLASS__ . ' from ' . basename(__FILE__);
    }
}
