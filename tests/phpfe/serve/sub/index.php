<?php
echo "sub ", $_SERVER['SCRIPT_NAME'], " ", $_SERVER['PATH_INFO'] ?? "-", " ", $_SERVER['PHP_SELF'], "\n";
// php -S runs a script in its own directory
echo file_exists("notes.txt") ? "notes here" : "notes elsewhere", "\n";
