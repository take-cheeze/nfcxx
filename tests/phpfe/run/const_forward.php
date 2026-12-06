<?php
// a class constant naming constants written after it (php evaluates them when first used)
class R {
  private const ADDONS = ['a' => self::HEART, 'b' => self::PLUS . '!', 'c' => Other::X];
  private const HEART = 'h';
  private const PLUS = self::HEART . '+';
  public static $s = [self::PLUS, self::ADDONS['a']];
  public static function get() { return [self::ADDONS, isset(self::ADDONS['b']), self::$s]; }
}
class Other { const X = self::Y * 2; const Y = 21; }
var_dump(R::get(), Other::X);
