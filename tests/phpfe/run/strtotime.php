<?php
date_default_timezone_set('UTC');
$b = 1705000000;
foreach (["this month", "next month", "last month", "midnight", "today", "tomorrow", "noon", "+1 week 2 days", "next monday", "last friday", "monday next week", "-3 hours", "+1 month", "2024-05-06", "10:30", "yesterday 14:00", "1 year ago", "saturday this week", "first monday of january 2025", "May 5, 2023", "5 May 2023 10:00", "Sat, 05 May 2023 10:00:00 GMT", "next year", "+90 minutes", "this week", "last day of february", "@123", "next week","last week","+1 week","february","first day of next month","last day of this month","monday","thursday","next thursday","this thursday","friday 10:00","sat","5 may","may 2023","dec 25","first monday of next month","last sunday of march 2024","third friday of this month","noon tomorrow","tomorrow noon","june 1st","1st june 2020", "next month first day", "2024-01-31 +1 month","last year","2 days 3 hours ago", "10:30pm", "2024-02-01 10:00:00 +3 days", "garbage words"] as $s) {
    $r = strtotime($s, $b);
    echo str_pad($s, 32), $r === false ? 'false' : gmdate('D Y-m-d H:i:s', $r), "\n";
}
