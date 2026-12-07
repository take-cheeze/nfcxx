<?php
// The date classes (DateTimeInterface, DateTime, DateTimeImmutable, DateTimeZone, DateInterval, DatePeriod), written in
// PHP over the runtime's date functions. Compiled once like runtime/spl.php and run before the program. A moment is a
// Unix timestamp and microseconds; a zone is UTC, a fixed offset (+02:00) or a tz database name, whose offsets come from
// date() run in that zone. Wall-clock work (formatting, parsing, modify) is done in UTC on the timestamp shifted by the
// zone's offset.

interface DateTimeInterface {
    const ATOM = 'Y-m-d\TH:i:sP';
    const COOKIE = 'l, d-M-Y H:i:s T';
    const ISO8601 = 'Y-m-d\TH:i:sO';
    const ISO8601_EXPANDED = 'X-m-d\TH:i:sP';
    const RFC822 = 'D, d M y H:i:s O';
    const RFC850 = 'l, d-M-y H:i:s T';
    const RFC1036 = 'D, d M y H:i:s O';
    const RFC1123 = 'D, d M Y H:i:s O';
    const RFC7231 = 'D, d M Y H:i:s \G\M\T';
    const RFC2822 = 'D, d M Y H:i:s O';
    const RFC3339 = 'Y-m-d\TH:i:sP';
    const RFC3339_EXTENDED = 'Y-m-d\TH:i:s.vP';
    const RSS = 'D, d M Y H:i:s O';
    const W3C = 'Y-m-d\TH:i:sP';
    public function format(string $format): string;
    public function getTimezone(): DateTimeZone|false;
    public function getOffset(): int;
    public function getTimestamp(): int;
    public function diff(DateTimeInterface $targetObject, bool $absolute = false): DateInterval;
}

/** @internal */
final class __PhprtDate {
    // the offset (seconds east of UTC), abbreviation and daylight saving flag of zone Z (a tz name) at TS
    static function zone_at(string $z, int $ts): array {
        static $cache = [];
        $k = $z . '@' . intdiv($ts, 900);
        if (isset($cache[$k])) return $cache[$k];
        $save = date_default_timezone_get();
        date_default_timezone_set($z);
        $r = explode('|', date('Z|T|I', $ts));
        date_default_timezone_set($save);
        if (count($cache) > 4096) $cache = [];
        return $cache[$k] = [(int) $r[0], $r[1], (int) $r[2]];
    }

    static function known_zone(string $z): bool {
        if (strcasecmp($z, 'UTC') == 0) return true;
        if ($z === '' || $z[0] == '/' || str_contains($z, '..')) return false;
        return is_file('/usr/share/zoneinfo/' . $z);
    }

    // +02:00, -0530, +2 as seconds, or null
    static function parse_offset(string $s): ?int {
        if (!preg_match('/^([+-])(\d{1,2})(?::?(\d{2}))?(?::?(\d{2}))?$/', $s, $m)) return null;
        $o = (int) $m[2] * 3600 + (int) ($m[3] ?? 0) * 60 + (int) ($m[4] ?? 0);
        return $m[1] == '-' ? -$o : $o;
    }

    static function offset_text(int $o, bool $colon): string {
        $s = $o < 0 ? '-' : '+';
        $o = abs($o);
        return $s . sprintf('%02d', intdiv($o, 3600)) . ($colon ? ':' : '') . sprintf('%02d', intdiv($o % 3600, 60));
    }

    static function default_zone(): DateTimeZone { return new DateTimeZone(date_default_timezone_get()); }

    // the timestamp of the wall-clock moment W (seconds, as if UTC) in zone TZ
    static function from_wall(int $w, DateTimeZone $tz): int {
        $o1 = $tz->offsetAt($w);
        $o2 = $tz->offsetAt($w - $o1);
        return $w - $o2;
    }

    // DateTime's parse of TEXT relative to NOW (a [ts, us] pair) in zone TZ: [ts, us, the zone the text named or null]
    static function parse(string $text, DateTimeZone $tz, array $now): ?array {
        $t = trim($text);
        $lt = strtolower($t);
        if ($t === '' || $lt === 'now') return [$now[0], $now[1], null];
        if (preg_match('/^(first|last) day of\s*(.*)$/i', $t, $m)) {
            // the month the rest names, then its first or last day (the time of day kept)
            $r = $m[2] === '' ? [$now[0], $now[1], null] : self::parse($m[2], $tz, $now);
            if ($r === null) return null;
            $use = $r[2] ?? $tz;
            $w = $r[0] + $use->offsetAt($r[0]);
            $y = (int) gmdate('Y', $w);
            $mo = (int) gmdate('n', $w);
            $day = strtolower($m[1]) == 'first' ? 1 : self::days_in_month($y, $mo);
            $nw = gmmktime((int) gmdate('G', $w), (int) gmdate('i', $w), (int) gmdate('s', $w), $mo, $day, $y);
            return [self::from_wall($nw, $use), $r[1], $r[2]];
        }
        if (preg_match('/^@(-?\d+)(?:\.(\d{1,6}))?$/', $t, $m)) {
            return [(int) $m[1], isset($m[2]) ? (int) str_pad($m[2], 6, '0') : 0, new DateTimeZone('+00:00')];
        }
        $zone = null;
        // a zone at the end: Z, UTC, GMT, +hh:mm, a tz name
        if (preg_match('/^(.*?)(?:\s*(Z|UTC|GMT|[+-]\d{1,2}(?::?\d{2})?)|\s+([A-Za-z]+\/[A-Za-z_\/+-]+))$/', $t, $m) && $m[1] !== '' &&
            preg_match('/\d/', $m[1]) &&
            (($m[3] ?? '') !== '' || in_array(strtoupper($m[2]), ['UTC', 'GMT']) || preg_match('/\d:\d\d(:\d\d)?([.,]\d+)?$/', $m[1]))) {
            $zn = ($m[2] ?? '') !== '' ? $m[2] : $m[3];
            $zone = strtoupper($zn) == 'Z' ? new DateTimeZone('UTC') : new DateTimeZone($zn);
            $t = $m[1];
            $lt = strtolower($t);
        }
        $use = $zone ?? $tz;
        $us = 0;
        if (preg_match('/^(\d{4})-(\d{1,2})-(\d{1,2})(?:[T ]+(\d{1,2}):(\d{2})(?::(\d{2})(?:[.,](\d{1,9}))?)?)?$/i', $t, $m)) {
            $w = gmmktime((int) ($m[4] ?? 0), (int) ($m[5] ?? 0), (int) ($m[6] ?? 0), (int) $m[2], (int) $m[3], (int) $m[1]);
            if (isset($m[7]) && $m[7] !== '') $us = (int) substr(str_pad($m[7], 6, '0'), 0, 6);
            return [self::from_wall($w, $use), $us, $zone];
        }
        // the rest by strtotime, on the wall clock (UTC), from the current wall time
        $baseWall = $now[0] + $use->offsetAt($now[0]);
        $keepUs = false;
        if (preg_match('/(\d{1,2}:\d{2}(:\d{2})?)\.(\d{1,6})/', $t, $m)) {
            $us = (int) str_pad($m[3], 6, '0');
            $t = str_replace('.' . $m[3], '', $t);
        } else {
            // a relative text keeps the time of day's microseconds unless it sets a time
            $keepUs = !preg_match('/\d{1,2}:\d{2}|midnight|today|tomorrow|yesterday|noon|^\d{4}-\d{2}-\d{2}$/i', $t);
        }
        $save = date_default_timezone_get();
        date_default_timezone_set('UTC');
        $w = strtotime($t, $baseWall);
        date_default_timezone_set($save);
        if ($w === false) return null;
        return [self::from_wall($w, $use), $keepUs ? $now[1] : $us, $zone];
    }

    static function now(): array {
        $m = explode(' ', microtime());
        return [(int) $m[1], (int) round((float) $m[0] * 1000000) % 1000000];
    }

    static function days_in_month(int $y, int $m): int { return (int) gmdate('t', gmmktime(0, 0, 0, $m, 1, $y)); }
}

class DateTimeZone {
    const AFRICA = 1;
    const AMERICA = 2;
    const ANTARCTICA = 4;
    const ARCTIC = 8;
    const ASIA = 16;
    const ATLANTIC = 32;
    const AUSTRALIA = 64;
    const EUROPE = 128;
    const INDIAN = 256;
    const PACIFIC = 512;
    const UTC = 1024;
    const ALL = 2047;
    const ALL_WITH_BC = 4095;
    const PER_COUNTRY = 4096;
    private $__name;
    private $__off = null;  // a fixed offset, or null for a tz name

    public function __construct(string $timezone) {
        $o = __PhprtDate::parse_offset($timezone);
        if ($o !== null) {
            $this->__off = $o;
            $this->__name = __PhprtDate::offset_text($o, true);
            return;
        }
        if (strcasecmp($timezone, 'UTC') == 0 || strcasecmp($timezone, 'Z') == 0) { $this->__name = 'UTC'; return; }
        if (strcasecmp($timezone, 'GMT') == 0) { $this->__name = 'GMT'; return; }
        if (!__PhprtDate::known_zone($timezone)) throw new Exception("DateTimeZone::__construct(): Unknown or bad timezone ($timezone)");
        $this->__name = $timezone;
    }
    public function getName(): string { return $this->__name; }
    /** @internal */
    public function offsetAt(int $ts): int {
        if ($this->__off !== null) return $this->__off;
        if ($this->__name === 'UTC' || $this->__name === 'GMT') return 0;
        return __PhprtDate::zone_at($this->__name, $ts)[0];
    }
    /** @internal */
    public function abbrAt(int $ts): string {
        if ($this->__off !== null) return __PhprtDate::offset_text($this->__off, true);
        if ($this->__name === 'UTC' || $this->__name === 'GMT') return $this->__name;
        return __PhprtDate::zone_at($this->__name, $ts)[1];
    }
    /** @internal */
    public function dstAt(int $ts): int {
        if ($this->__off !== null || $this->__name === 'UTC' || $this->__name === 'GMT') return 0;
        return __PhprtDate::zone_at($this->__name, $ts)[2];
    }
    /** @internal 1 an offset, 3 a name (php's timezone_type) */
    public function kind(): int { return $this->__off !== null ? 1 : 3; }
    public function getOffset(DateTimeInterface $datetime): int { return $this->offsetAt($datetime->getTimestamp()); }
    public function getLocation(): array|false { return false; }
    public function getTransitions(int $timestampBegin = PHP_INT_MIN, int $timestampEnd = PHP_INT_MAX): array|false {
        $t = max($timestampBegin, -2147483648);
        return [['ts' => $t, 'time' => gmdate('Y-m-d\TH:i:sO', $t), 'offset' => $this->offsetAt($t), 'isdst' => (bool) $this->dstAt($t), 'abbr' => $this->abbrAt($t)]];
    }
    public static function listIdentifiers(int $timezoneGroup = DateTimeZone::ALL, ?string $countryCode = null): array {
        $out = [];
        // php's list: the zones of zone.tab (no backward-compatible links) and UTC
        $tab = @file('/usr/share/zoneinfo/zone.tab', FILE_IGNORE_NEW_LINES);
        if ($tab) {
            foreach ($tab as $l) {
                if ($l === '' || $l[0] === '#') continue;
                $f = explode("\t", $l);
                if (isset($f[2])) $out[] = $f[2];
            }
            $out[] = 'UTC';
            sort($out);
            return $out;
        }
        $walk = function ($dir, $prefix) use (&$walk, &$out) {
            foreach (scandir($dir) ?: [] as $e) {
                if ($e[0] == '.' || $e == 'posix' || $e == 'right' || $e == 'Etc' || $e == 'SystemV') continue;
                if (is_dir("$dir/$e")) { if (ctype_upper($e[0])) $walk("$dir/$e", "$prefix$e/"); }
                elseif (ctype_upper($e[0]) && str_contains($prefix, '/')) $out[] = $prefix . $e;
            }
        };
        $walk('/usr/share/zoneinfo', '');
        $out[] = 'UTC';
        sort($out);
        return $out;
    }
    public static function listAbbreviations(): array { return ['utc' => [['dst' => false, 'offset' => 0, 'timezone_id' => 'UTC']]]; }
    public function __serialize(): array { return ['timezone_type' => $this->kind(), 'timezone' => $this->__name]; }
    public function __unserialize(array $data): void { $this->__construct($data['timezone']); }
    public static function __set_state(array $array): DateTimeZone { return new DateTimeZone($array['timezone']); }
    public function __debugInfo() { return ['timezone_type' => $this->kind(), 'timezone' => $this->__name]; }
}

class DateInterval {
    public $y = 0;
    public $m = 0;
    public $d = 0;
    public $h = 0;
    public $i = 0;
    public $s = 0;
    public $f = 0;
    public $invert = 0;
    public $days = false;
    public $from_string = false;

    public function __construct(string $duration) {
        if (!preg_match('/^P(?:(\d+)Y)?(?:(\d+)M)?(?:(\d+)W)?(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?$/', $duration, $m) ||
            $duration === 'P' || substr($duration, -1) === 'T')
            throw new Exception('DateInterval::__construct(): Unknown or bad format (' . $duration . ')');
        $this->y = (int) ($m[1] ?? 0);
        $this->m = (int) ($m[2] ?? 0);
        $this->d = (int) ($m[4] ?? 0) + 7 * (int) ($m[3] ?? 0);
        $this->h = (int) ($m[5] ?? 0);
        $this->i = (int) ($m[6] ?? 0);
        $this->s = (int) ($m[7] ?? 0);
    }
    public static function createFromDateString(string $datetime): DateInterval|false {
        $iv = new DateInterval('PT0S');
        $iv->from_string = true;
        $s = strtolower(trim($datetime));
        $units = ['year' => 'y', 'month' => 'm', 'week' => 'w', 'fortnight' => 'f2', 'day' => 'd', 'hour' => 'h', 'minute' => 'i', 'min' => 'i',
            'second' => 's', 'sec' => 's', 'millisecond' => 'ms', 'microsecond' => 'us'];
        if (!preg_match_all('/([+-]?\s*\d+)\s*(years?|months?|weeks?|fortnights?|days?|hours?|minutes?|mins?|seconds?|secs?|milliseconds?|microseconds?)/', $s, $all, PREG_SET_ORDER))
            return $iv;
        foreach ($all as $m) {
            $n = (int) str_replace(' ', '', $m[1]);
            $u = rtrim($m[2], 's');
            if ($u == 'minute' || $u == 'min') $k = 'i';
            else $k = $units[$u] ?? null;
            if ($k == 'w') $iv->d += 7 * $n;
            elseif ($k == 'f2') $iv->d += 14 * $n;
            elseif ($k == 'ms') $iv->f += $n / 1000;
            elseif ($k == 'us') $iv->f += $n / 1000000;
            elseif ($k) $iv->$k += $n;
        }
        return $iv;
    }
    public function format(string $format): string {
        $out = '';
        $n = strlen($format);
        for ($k = 0; $k < $n; $k++) {
            $c = $format[$k];
            if ($c != '%' || $k + 1 >= $n) { $out .= $c; continue; }
            $c = $format[++$k];
            switch ($c) {
                case 'Y': $out .= sprintf('%02d', $this->y); break;
                case 'y': $out .= $this->y; break;
                case 'M': $out .= sprintf('%02d', $this->m); break;
                case 'm': $out .= $this->m; break;
                case 'D': $out .= sprintf('%02d', $this->d); break;
                case 'd': $out .= $this->d; break;
                case 'H': $out .= sprintf('%02d', $this->h); break;
                case 'h': $out .= $this->h; break;
                case 'I': $out .= sprintf('%02d', $this->i); break;
                case 'i': $out .= $this->i; break;
                case 'S': $out .= sprintf('%02d', $this->s); break;
                case 's': $out .= $this->s; break;
                case 'F': $out .= sprintf('%06d', (int) round($this->f * 1000000)); break;
                case 'f': $out .= (int) round($this->f * 1000000); break;
                case 'a': $out .= $this->days === false ? '(unknown)' : $this->days; break;
                case 'R': $out .= $this->invert ? '-' : '+'; break;
                case 'r': $out .= $this->invert ? '-' : ''; break;
                case '%': $out .= '%'; break;
                default: $out .= '%' . $c;
            }
        }
        return $out;
    }
    public function __serialize(): array { return get_object_vars($this); }
    public function __unserialize(array $data): void { foreach ($data as $k => $v) $this->$k = $v; }
    public static function __set_state(array $array): DateInterval {
        $iv = new DateInterval('PT0S');
        foreach ($array as $k => $v) $iv->$k = $v;
        return $iv;
    }
}

trait __PhprtDateTimeImpl {
    private $__ts = 0;
    private $__us = 0;
    private $__tz;

    public function __construct(string $datetime = 'now', ?DateTimeZone $timezone = null) {
        $tz = $timezone ?? __PhprtDate::default_zone();
        $r = __PhprtDate::parse($datetime, $tz, __PhprtDate::now());
        if ($r === null)
            throw new Exception(static::__base() . '::__construct(): Failed to parse time string (' . $datetime . ') at position 0 (' . ($datetime[0] ?? '') . '): The timezone could not be found in the database');
        [$this->__ts, $this->__us] = $r;
        $this->__tz = $r[2] ?? $tz;
    }
    /** @internal */
    protected static function __base(): string { return 'DateTime'; }
    /** @internal the moment set: the object itself (DateTime) or a copy (DateTimeImmutable) */
    abstract protected function __with(int $ts, int $us, ?DateTimeZone $tz = null): static;

    /** @internal */
    public function __wall(): int { return $this->__ts + $this->__tz->offsetAt($this->__ts); }
    /** @internal */
    public function __micro(): int { return $this->__us; }

    public function format(string $format): string {
        $off = $this->__tz->offsetAt($this->__ts);
        $wall = $this->__ts + $off;
        $f = '';
        $n = strlen($format);
        $lit = function (string $s): string { $o = ''; foreach (str_split($s) as $ch) $o .= '\\' . $ch; return $o; };
        for ($k = 0; $k < $n; $k++) {
            $c = $format[$k];
            switch ($c) {
                case '\\':
                    $f .= $c . ($format[$k + 1] ?? '');
                    $k++;
                    break;
                case 'u': $f .= $lit(sprintf('%06d', $this->__us)); break;
                case 'v': $f .= $lit(sprintf('%03d', intdiv($this->__us, 1000))); break;
                case 'e': $f .= $lit($this->__tz->getName()); break;
                case 'T': $f .= $lit($this->__tz->abbrAt($this->__ts)); break;
                case 'P': $f .= $lit(__PhprtDate::offset_text($off, true)); break;
                case 'p': $f .= $lit($off == 0 ? 'Z' : __PhprtDate::offset_text($off, true)); break;
                case 'O': $f .= $lit(__PhprtDate::offset_text($off, false)); break;
                case 'Z': $f .= $lit((string) $off); break;
                case 'I': $f .= $lit((string) $this->__tz->dstAt($this->__ts)); break;
                case 'U': $f .= $lit((string) $this->__ts); break;
                case 'c': $f .= 'Y-m-d\\TH:i:s' . $lit(__PhprtDate::offset_text($off, true)); break;
                case 'r': $f .= 'D, d M Y H:i:s ' . $lit(__PhprtDate::offset_text($off, false)); break;
                case 'X': case 'x': $f .= 'Y'; break;
                default: $f .= $c;
            }
        }
        return gmdate($f, $wall);
    }
    public function getTimestamp(): int { return $this->__ts; }
    public function getMicrosecond(): int { return $this->__us; }
    public function getTimezone(): DateTimeZone|false { return $this->__tz; }
    public function getOffset(): int { return $this->__tz->offsetAt($this->__ts); }
    public function getLastErrors(): array|false { return false; }
    public static function getLastErrorsStatic(): array|false { return false; }

    public function setTimestamp(int $timestamp): static { return $this->__with($timestamp, 0); }
    public function setMicrosecond(int $microsecond): static { return $this->__with($this->__ts, $microsecond); }
    public function setTimezone(DateTimeZone $timezone): static { return $this->__with($this->__ts, $this->__us, $timezone); }
    public function setDate(int $year, int $month, int $day): static {
        $w = $this->__wall();
        $nw = gmmktime((int) gmdate('H', $w), (int) gmdate('i', $w), (int) gmdate('s', $w), $month, $day, $year);
        return $this->__with(__PhprtDate::from_wall($nw, $this->__tz), $this->__us);
    }
    public function setISODate(int $year, int $week, int $dayOfWeek = 1): static {
        $w = $this->__wall();
        $jan4 = gmmktime(0, 0, 0, 1, 4, $year);
        $monday = $jan4 - ((int) gmdate('N', $jan4) - 1) * 86400;
        $day = $monday + (($week - 1) * 7 + ($dayOfWeek - 1)) * 86400;
        $nw = $day + ($w - intdiv($w, 86400) * 86400 + ($w < 0 && $w % 86400 ? 86400 : 0)) % 86400;
        return $this->__with(__PhprtDate::from_wall($nw, $this->__tz), $this->__us);
    }
    public function setTime(int $hour, int $minute, int $second = 0, int $microsecond = 0): static {
        $w = $this->__wall();
        $nw = gmmktime($hour, $minute, $second, (int) gmdate('n', $w), (int) gmdate('j', $w), (int) gmdate('Y', $w));
        return $this->__with(__PhprtDate::from_wall($nw, $this->__tz), $microsecond);
    }
    public function modify(string $modifier): static|false {
        $r = __PhprtDate::parse($modifier, $this->__tz, [$this->__ts, $this->__us]);
        if ($r === null) {
            trigger_error(static::__base() . '::modify(): Failed to parse time string (' . $modifier . ') at position 0 (' . ($modifier[0] ?? '') . ')', E_USER_WARNING);
            return false;
        }
        return $this->__with($r[0], $r[1]);
    }
    private function shift(DateInterval $iv, int $sign): static {
        if ($iv->invert) $sign = -$sign;
        $w = $this->__wall();
        $y = (int) gmdate('Y', $w);
        $mo = (int) gmdate('n', $w);
        $d = (int) gmdate('j', $w);
        $H = (int) gmdate('G', $w);
        $i = (int) gmdate('i', $w);
        $s = (int) gmdate('s', $w);
        $nw = gmmktime($H + $sign * $iv->h, $i + $sign * $iv->i, $s + $sign * $iv->s, $mo + $sign * $iv->m, $d + $sign * $iv->d, $y + $sign * $iv->y);
        $us = $this->__us + $sign * (int) round($iv->f * 1000000);
        while ($us < 0) { $us += 1000000; $nw--; }
        while ($us >= 1000000) { $us -= 1000000; $nw++; }
        return $this->__with(__PhprtDate::from_wall($nw, $this->__tz), $us);
    }
    public function add(DateInterval $interval): static { return $this->shift($interval, 1); }
    public function sub(DateInterval $interval): static { return $this->shift($interval, -1); }

    public function diff(DateTimeInterface $targetObject, bool $absolute = false): DateInterval {
        $a = [$this->__ts, $this->__us];
        $b = [$targetObject->getTimestamp(), $targetObject->getMicrosecond()];
        $invert = ($b[0] < $a[0] || ($b[0] == $a[0] && $b[1] < $a[1])) ? 1 : 0;
        // the wall clocks, both in this object's zone (php compares in the first one's zone when the zones differ)
        $tz = $this->__tz;
        [$lo, $hi] = $invert ? [$b, $a] : [$a, $b];
        $wl = $lo[0] + $tz->offsetAt($lo[0]);
        $wh = $hi[0] + $tz->offsetAt($hi[0]);
        $p = fn($w) => array_map('intval', explode(' ', gmdate('Y n j G i s', $w)));
        [$y1, $m1, $d1, $h1, $i1, $s1] = $p($wl);
        [$y2, $m2, $d2, $h2, $i2, $s2] = $p($wh);
        $us = $hi[1] - $lo[1];
        if ($us < 0) { $us += 1000000; $s2--; }
        if ($s2 < $s1) { $s2 += 60; $i2--; }
        if ($i2 < $i1) { $i2 += 60; $h2--; }
        if ($h2 < $h1) { $h2 += 24; $d2--; }
        if ($d2 < $d1) {
            $m2--;
            $pm = $m2 < 1 ? 12 : $m2;
            $py = $m2 < 1 ? $y2 - 1 : $y2;
            $d2 += __PhprtDate::days_in_month($py, $pm);
        }
        if ($m2 < $m1) { $m2 += 12; $y2--; }
        $iv = new DateInterval('PT0S');
        $iv->y = $y2 - $y1;
        $iv->m = $m2 - $m1;
        $iv->d = $d2 - $d1;
        $iv->h = $h2 - $h1;
        $iv->i = $i2 - $i1;
        $iv->s = $s2 - $s1;
        $iv->f = $us / 1000000;
        $iv->invert = $absolute ? 0 : $invert;
        $iv->days = intdiv(gmmktime(0, 0, 0, (int) gmdate('n', $wh), (int) gmdate('j', $wh), (int) gmdate('Y', $wh)) -
            gmmktime(0, 0, 0, (int) gmdate('n', $wl), (int) gmdate('j', $wl), (int) gmdate('Y', $wl)), 86400);
        if (((int) gmdate('G', $wh) * 3600 + (int) gmdate('i', $wh) * 60 + (int) gmdate('s', $wh)) * 1000000 + $hi[1] <
            ((int) gmdate('G', $wl) * 3600 + (int) gmdate('i', $wl) * 60 + (int) gmdate('s', $wl)) * 1000000 + $lo[1])
            $iv->days--;
        return $iv;
    }

    public static function createFromFormat(string $format, string $datetime, ?DateTimeZone $timezone = null): static|false {
        $tz = $timezone ?? __PhprtDate::default_zone();
        $now = __PhprtDate::now();
        $nowWall = $now[0] + $tz->offsetAt($now[0]);
        $f = ['Y' => null, 'm' => null, 'd' => null, 'H' => null, 'i' => null, 's' => null, 'us' => null, 'zone' => null, 'ts' => null, 'pm' => null];
        $reset = false;
        $p = 0;
        $n = strlen($format);
        $len = strlen($datetime);
        $months = ['jan' => 1, 'feb' => 2, 'mar' => 3, 'apr' => 4, 'may' => 5, 'jun' => 6, 'jul' => 7, 'aug' => 8, 'sep' => 9, 'oct' => 10, 'nov' => 11, 'dec' => 12];
        $num = function (int $min, int $max) use (&$p, $datetime, $len) {
            $s = $p;
            if ($p < $len && ($datetime[$p] == '-' || $datetime[$p] == '+') && $max > 4) $p++;
            while ($p < $len && $p - $s < $max && ctype_digit($datetime[$p])) $p++;
            if ($p - $s < $min) return null;
            return (int) substr($datetime, $s, $p - $s);
        };
        for ($k = 0; $k < $n; $k++) {
            $c = $format[$k];
            switch ($c) {
                case 'Y': $f['Y'] = $num(1, 4); if ($f['Y'] === null) return false; break;
                case 'y': $v = $num(2, 2); if ($v === null) return false; $f['Y'] = $v < 70 ? 2000 + $v : 1900 + $v; break;
                case 'm': case 'n': $f['m'] = $num(1, 2); if ($f['m'] === null) return false; break;
                case 'd': case 'j': $f['d'] = $num(1, 2); if ($f['d'] === null) return false; break;
                case 'H': case 'G': case 'h': case 'g': $f['H'] = $num(1, 2); if ($f['H'] === null) return false; break;
                case 'i': $f['i'] = $num(2, 2); if ($f['i'] === null) return false; break;
                case 's': $f['s'] = $num(2, 2); if ($f['s'] === null) return false; break;
                case 'u': $s0 = $p; $v = $num(1, 9); if ($v === null) return false; $f['us'] = (int) substr(str_pad(substr($datetime, $s0, $p - $s0), 6, '0'), 0, 6); break;
                case 'v': $v = $num(3, 3); if ($v === null) return false; $f['us'] = $v * 1000; break;
                case 'U': $v = $num(1, 20); if ($v === null) return false; $f['ts'] = $v; break;
                case 'A': case 'a':
                    $t = strtolower(substr($datetime, $p, 2));
                    if ($t != 'am' && $t != 'pm') return false;
                    $f['pm'] = $t == 'pm';
                    $p += 2;
                    break;
                case 'M': case 'F':
                    $t = strtolower(substr($datetime, $p, 3));
                    if (!isset($months[$t])) return false;
                    $f['m'] = $months[$t];
                    $p += 3;
                    while ($p < $len && ctype_alpha($datetime[$p])) $p++;
                    break;
                case 'D': case 'l':
                    while ($p < $len && ctype_alpha($datetime[$p])) $p++;
                    break;
                case 'e': case 'T': case 'P': case 'O': case 'p':
                    if (!preg_match('/\G(Z|[+-]\d{2}:?\d{2}|[A-Za-z_]+(?:\/[A-Za-z_+-]+)*)/', $datetime, $m, 0, $p)) return false;
                    $f['zone'] = $m[1] == 'Z' ? new DateTimeZone('UTC') : new DateTimeZone($m[1]);
                    $p += strlen($m[1]);
                    break;
                case '!': $reset = true; foreach (['Y', 'm', 'd', 'H', 'i', 's', 'us'] as $x) $f[$x] = $f[$x] ?? null; break;
                case '|': $reset = true; break;
                case '+': $p = $len; break;
                case '*': while ($p < $len && !in_array($datetime[$p], [' ', ',', ';', ':', '/', '.', '-', '(', ')'])) $p++; break;
                case '?': $p++; break;
                case '#': if ($p < $len && strpos(';:/.,-()', $datetime[$p]) !== false) $p++; else return false; break;
                case '\\': $k++; if (($datetime[$p] ?? null) !== ($format[$k] ?? null)) return false; $p++; break;
                default:
                    if (($datetime[$p] ?? null) !== $c) return false;
                    $p++;
            }
        }
        if ($p < $len) return false;
        $zone = $f['zone'] ?? $tz;
        $obj = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        if ($f['ts'] !== null) return $obj->__with($f['ts'], $f['us'] ?? 0, $f['zone'] ?? new DateTimeZone('+00:00'));
        $nw = $now[0] + $zone->offsetAt($now[0]);
        $anyTime = $f['H'] !== null || $f['i'] !== null || $f['s'] !== null;
        $Y = $f['Y'] ?? ($reset ? 1970 : (int) gmdate('Y', $nw));
        $m = $f['m'] ?? ($reset ? 1 : (int) gmdate('n', $nw));
        $d = $f['d'] ?? ($reset ? 1 : (int) gmdate('j', $nw));
        $H = $f['H'] ?? ($reset || $anyTime ? 0 : (int) gmdate('G', $nw));
        if ($f['pm'] !== null) { $H = $H % 12 + ($f['pm'] ? 12 : 0); }
        $i = $f['i'] ?? ($reset || $anyTime ? 0 : (int) gmdate('i', $nw));
        $s = $f['s'] ?? ($reset || $anyTime ? 0 : (int) gmdate('s', $nw));
        $us = $f['us'] ?? ($reset || $anyTime ? 0 : $now[1]);
        $w = gmmktime($H, $i, $s, $m, $d, $Y);
        return $obj->__with(__PhprtDate::from_wall($w, $zone), $us, $zone);
    }

    public function __serialize(): array {
        return ['date' => $this->format('Y-m-d H:i:s.u'), 'timezone_type' => $this->__tz->kind(), 'timezone' => $this->__tz->getName()];
    }
    public function __unserialize(array $data): void {
        $tz = new DateTimeZone($data['timezone']);
        $r = __PhprtDate::parse($data['date'], $tz, __PhprtDate::now());
        [$this->__ts, $this->__us] = $r;
        $this->__tz = $tz;
    }
    public function __wakeup(): void {}
    public static function __set_state(array $array): static {
        $o = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        $o->__unserialize($array);
        return $o;
    }
    public function __debugInfo() { return $this->__serialize(); }
    /** @internal */
    protected function __set_moment(int $ts, int $us, ?DateTimeZone $tz): void {
        $this->__ts = $ts;
        $this->__us = $us;
        if ($tz) $this->__tz = $tz;
        elseif (!$this->__tz) $this->__tz = __PhprtDate::default_zone();
    }
}

class DateTime implements DateTimeInterface {
    use __PhprtDateTimeImpl;
    protected function __with(int $ts, int $us, ?DateTimeZone $tz = null): static {
        $this->__set_moment($ts, $us, $tz);
        return $this;
    }
    public static function createFromImmutable(DateTimeImmutable $object): static {
        $o = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        return $o->__with($object->getTimestamp(), $object->getMicrosecond(), $object->getTimezone());
    }
    public static function createFromInterface(DateTimeInterface $object): static {
        $o = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        return $o->__with($object->getTimestamp(), $object->getMicrosecond(), $object->getTimezone());
    }
}

class DateTimeImmutable implements DateTimeInterface {
    use __PhprtDateTimeImpl;
    protected static function __base(): string { return 'DateTimeImmutable'; }
    protected function __with(int $ts, int $us, ?DateTimeZone $tz = null): static {
        $c = clone $this;
        $c->__set_moment($ts, $us, $tz);
        return $c;
    }
    public static function createFromMutable(DateTime $object): static {
        $o = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        $o->__set_moment($object->getTimestamp(), $object->getMicrosecond(), $object->getTimezone());
        return $o;
    }
    public static function createFromInterface(DateTimeInterface $object): static {
        $o = (new ReflectionClass(static::class))->newInstanceWithoutConstructor();
        $o->__set_moment($object->getTimestamp(), $object->getMicrosecond(), $object->getTimezone());
        return $o;
    }
}

class DatePeriod implements IteratorAggregate {
    const EXCLUDE_START_DATE = 1;
    const INCLUDE_END_DATE = 2;
    public $start;
    public $current;
    public $end;
    public $interval;
    public $recurrences;
    public $include_start_date;
    public $include_end_date;

    public function __construct($start, $interval = null, $end = null, $options = 0) {
        if (is_string($start)) throw new Exception('DatePeriod::__construct(): ISO 8601 periods are not supported');
        $this->start = $start;
        $this->interval = $interval;
        if (is_int($end)) { $this->recurrences = $end; $this->end = null; }
        else { $this->end = $end; $this->recurrences = null; }
        $this->include_start_date = !($options & self::EXCLUDE_START_DATE);
        $this->include_end_date = (bool) ($options & self::INCLUDE_END_DATE);
    }
    public function getStartDate(): DateTimeInterface { return $this->start; }
    public function getEndDate(): ?DateTimeInterface { return $this->end; }
    public function getDateInterval(): DateInterval { return $this->interval; }
    public function getRecurrences(): ?int { return $this->recurrences; }
    public function getIterator(): Iterator {
        $cur = DateTimeImmutable::createFromInterface($this->start);
        $cls = get_class($this->start);
        $make = function ($d) use ($cls) {
            if ($d instanceof $cls) return $d;
            return $cls::createFromInterface($d);
        };
        $k = 0;
        if (!$this->include_start_date) $cur = $cur->add($this->interval);
        $count = 0;
        while (true) {
            if ($this->end !== null) {
                $c = $cur->getTimestamp() <=> $this->end->getTimestamp();
                if ($c > 0 || ($c == 0 && !$this->include_end_date)) break;
            } elseif ($count > $this->recurrences - ($this->include_start_date ? 0 : 1)) {
                break;
            }
            yield $k++ => $make($cur);
            $cur = $cur->add($this->interval);
            $count++;
        }
    }
}

function date_create(string $datetime = 'now', ?DateTimeZone $timezone = null): DateTime|false {
    try { return new DateTime($datetime, $timezone); } catch (Exception $e) { return false; }
}
function date_create_immutable(string $datetime = 'now', ?DateTimeZone $timezone = null): DateTimeImmutable|false {
    try { return new DateTimeImmutable($datetime, $timezone); } catch (Exception $e) { return false; }
}
function date_create_from_format(string $format, string $datetime, ?DateTimeZone $timezone = null): DateTime|false {
    return DateTime::createFromFormat($format, $datetime, $timezone);
}
function date_create_immutable_from_format(string $format, string $datetime, ?DateTimeZone $timezone = null): DateTimeImmutable|false {
    return DateTimeImmutable::createFromFormat($format, $datetime, $timezone);
}
function date_diff(DateTimeInterface $baseObject, DateTimeInterface $targetObject, bool $absolute = false): DateInterval {
    return $baseObject->diff($targetObject, $absolute);
}
function date_format(DateTimeInterface $object, string $format): string { return $object->format($format); }
function date_timestamp_get(DateTimeInterface $object): int { return $object->getTimestamp(); }
function date_interval_format(DateInterval $object, string $format): string { return $object->format($format); }
function timezone_open(string $timezone): DateTimeZone|false {
    try { return new DateTimeZone($timezone); } catch (Exception $e) { return false; }
}
function timezone_identifiers_list(int $timezoneGroup = DateTimeZone::ALL, ?string $countryCode = null): array {
    return DateTimeZone::listIdentifiers($timezoneGroup, $countryCode);
}
