<?php
$l = timezone_identifiers_list();
echo count($l) > 300 ? "many\n" : "few\n";
foreach (['Africa/Timbuktu', 'America/Montreal', 'US/Eastern', 'Europe/Paris', 'America/New_York', 'UTC', 'Asia/Tokyo'] as $z)
    echo $z, ' ', in_array($z, $l, true) ? 'listed' : 'not listed', "\n";
echo $l === DateTimeZone::listIdentifiers() ? "same\n" : "differ\n";
$s = $l;
sort($s);
echo $s === $l ? "sorted\n" : "unsorted\n";
