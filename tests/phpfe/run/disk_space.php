<?php
var_dump(disk_free_space('/') > 0, is_float(disk_total_space('/')), disk_total_space('/') >= disk_free_space('/'), @disk_free_space('/nonexistent'));
