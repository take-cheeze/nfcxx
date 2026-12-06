<?php
class LibError extends Exception {}
function lib_throw(): void {
    throw new LibError('from lib');
}
