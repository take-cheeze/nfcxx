<?php

foreach ([
    "8.8.8.8", "10.0.0.1", "172.15.0.1", "172.16.0.1", "172.32.0.1",
    "192.168.0.1", "127.0.0.1", "169.254.1.1", "192.0.2.1", "100.64.0.1",
    "240.0.0.1", "2001:4860::1", "fd00::1", "fe80::1", "2001:db8::1",
    "::", "::1", "::ffff:192.0.2.1", " 8.8.8.8", "::1\n", "8.8.8.8\0suffix",
    "008.8.8.8", "fe80::1%eth0",
] as $address) {
    foreach ([
        0, FILTER_FLAG_IPV4, FILTER_FLAG_IPV6, FILTER_FLAG_IPV4 | FILTER_FLAG_IPV6,
        FILTER_FLAG_NO_PRIV_RANGE, FILTER_FLAG_NO_RES_RANGE, FILTER_FLAG_GLOBAL_RANGE,
    ] as $flags) {
        var_dump(filter_var($address, FILTER_VALIDATE_IP, $flags));
    }
}
var_dump(filter_var("127.0.0.1", FILTER_VALIDATE_IP, [
    "flags" => FILTER_FLAG_NO_RES_RANGE | FILTER_NULL_ON_FAILURE,
]));
var_dump(filter_var("127.0.0.1", FILTER_VALIDATE_IP, [
    "flags" => FILTER_FLAG_NO_RES_RANGE,
    "options" => ["default" => "blocked"],
]));

foreach ([
    "Example.com.", "xn--bcher-kva.example", "localhost", "a..b", ".example",
    "a_b.example", "-a.example", "a-.example", "a-", "a-.", " example.com",
    "a\0b.example", "", str_repeat("a", 63) . ".example",
    str_repeat("a", 64) . ".example", str_repeat(str_repeat("a", 63) . ".", 3) . str_repeat("a", 61) . ".",
    str_repeat(str_repeat("a", 63) . ".", 3) . str_repeat("a", 62),
] as $domain) {
    var_dump(filter_var($domain, FILTER_VALIDATE_DOMAIN));
    var_dump(filter_var($domain, FILTER_VALIDATE_DOMAIN, FILTER_FLAG_HOSTNAME));
}

var_dump(in_array("gethostbyname", get_defined_functions()["internal"], true));
var_dump(gethostbyname(hostname: "localhost"), gethostbyname("127.0.0.1"), gethostbyname("::1"));
var_dump(@gethostbyname(str_repeat("a", 256)) === str_repeat("a", 256));
try {
    gethostbyname("localhost\0suffix");
} catch (ValueError $error) {
    echo $error->getMessage(), "\n";
}
