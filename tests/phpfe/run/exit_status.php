<?php
// exit() with a status ends the program; output written before it is kept.
function stop($code) { echo "stopping with $code\n"; exit($code); }
echo "start\n";
stop(3);
echo "not reached\n";
