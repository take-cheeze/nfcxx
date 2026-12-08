<?php

class mysqli_sql_exception extends RuntimeException {
    private string $sqlstate = '00000';

    public function getSqlState(): string {
        return $this->sqlstate;
    }

    public static function fromError(array $error): mysqli_sql_exception {
        $exception = new mysqli_sql_exception($error[1], $error[0]);
        $exception->sqlstate = $error[2];
        return $exception;
    }
}

class mysqli {
    private static int $reportMode = MYSQLI_REPORT_ERROR | MYSQLI_REPORT_STRICT;
    private static array $lastConnectError = [0, null];
    private $handle = null;
    private bool $connected = false;
    public int $connect_errno = 0;
    public ?string $connect_error = null;

    public function __construct(?string $hostname = null, ?string $username = null,
                                ?string $password = null, ?string $database = null,
                                ?int $port = null, ?string $socket = null) {
        $this->handle = __phprt_mysqli('init');
        if (func_num_args()) {
            $this->real_connect($hostname, $username, $password, $database, $port, $socket);
        }
    }

    public function __destruct() {
        if ($this->handle !== null) {
            __phprt_mysqli('close', $this->handle);
        }
    }

    public static function report(int $flags): bool {
        self::$reportMode = $flags;
        return true;
    }

    public static function connectError(): array {
        return self::$lastConnectError;
    }

    private static function reportError(string $function, array $error): void {
        if (self::$reportMode & MYSQLI_REPORT_ERROR) {
            if (self::$reportMode & MYSQLI_REPORT_STRICT) {
                throw mysqli_sql_exception::fromError($error);
            }
            trigger_error($function . '(): (' . $error[2] . '/' . $error[0] . '): ' . $error[1], E_USER_WARNING);
        }
    }

    public function real_connect(?string $hostname = null, ?string $username = null,
                                 ?string $password = null, ?string $database = null,
                                 ?int $port = null, ?string $socket = null, int $flags = 0): bool {
        if ($this->handle === null) {
            throw new Error('mysqli object is already closed');
        }
        if ($this->connected) {
            throw new Error('mysqli object is already connected');
        }
        $hostname ??= ini_get('mysqli.default_host') ?: null;
        $username ??= ini_get('mysqli.default_user') ?: null;
        $password ??= ini_get('mysqli.default_pw') ?: null;
        $port ??= (int)ini_get('mysqli.default_port');
        $socket ??= ini_get('mysqli.default_socket') ?: null;
        $this->connected = __phprt_mysqli('connect', $this->handle, $hostname, $username,
                                          $password, $database, $port, $socket, $flags);
        $error = __phprt_mysqli('error', $this->handle);
        $this->connect_errno = $error[0];
        $this->connect_error = $this->connected ? null : $error[1];
        self::$lastConnectError = [$this->connect_errno, $this->connect_error];
        if (!$this->connected) {
            self::reportError('mysqli_real_connect', $error);
        }
        return $this->connected;
    }

    public function close(): bool {
        $closed = __phprt_mysqli('close', $this->handle);
        $this->handle = null;
        $this->connected = false;
        return $closed;
    }

    private function connection() {
        if ($this->handle === null) {
            throw new Error('mysqli object is already closed');
        }
        if (!$this->connected) {
            throw new Error('mysqli object is not fully initialized');
        }
        return $this->handle;
    }

    public function query(string $query, int $result_mode = MYSQLI_STORE_RESULT): mysqli_result|bool {
        if ($result_mode !== MYSQLI_STORE_RESULT) {
            if ($result_mode === MYSQLI_USE_RESULT) {
                throw new Error('mysqli_query(): Unbuffered results are not supported');
            }
            throw new ValueError('mysqli_query(): Argument #3 ($result_mode) must be either MYSQLI_USE_RESULT or MYSQLI_STORE_RESULT');
        }
        $result = __phprt_mysqli('query', $this->connection(), $query);
        if ($result === false) {
            self::reportError('mysqli_query', $this->errorInfo());
        }
        return is_resource($result) ? new mysqli_result($result) : $result;
    }

    private function transactionQuery(string $query, ?string $report = null): bool {
        $ok = __phprt_mysqli('query', $this->connection(), $query);
        if (!$ok && $report !== null) self::reportError($report, $this->errorInfo());
        return $ok;
    }

    private static function transactionComment(?string $name): string {
        if ($name === null) return '';
        $name = explode("\0", $name, 2)[0];
        // The label is a SQL comment. Keep comment delimiters out of user-supplied names.
        $safe = preg_replace('/[^A-Za-z0-9 _=\x2d]/', '', $name);
        if ($safe !== $name) {
            trigger_error('Transaction name has been truncated because it contains unsupported characters', E_USER_WARNING);
        }
        return ' /*' . $safe . '*/';
    }

    public function autocommit(bool $enable): bool {
        return $this->transactionQuery($enable ? 'SET AUTOCOMMIT=1' : 'SET AUTOCOMMIT=0', 'mysqli_autocommit');
    }

    public function begin_transaction(int $flags = 0, ?string $name = null): bool {
        if ($flags < 0) {
            throw new ValueError('mysqli::begin_transaction(): Argument #1 ($flags) must be one of the MYSQLI_TRANS_* constants');
        }
        if ($name === '') throw new ValueError('mysqli::begin_transaction(): Argument #2 ($name) cannot be empty');
        $options = [];
        if ($flags & MYSQLI_TRANS_START_WITH_CONSISTENT_SNAPSHOT) $options[] = 'WITH CONSISTENT SNAPSHOT';
        if ($flags & MYSQLI_TRANS_START_READ_WRITE) {
            $options[] = 'READ WRITE';
        } elseif ($flags & MYSQLI_TRANS_START_READ_ONLY) {
            $options[] = 'READ ONLY';
        }
        return $this->transactionQuery('START TRANSACTION' . self::transactionComment($name) . ' ' . implode(', ', $options));
    }

    private function finishTransaction(string $command, int $flags, ?string $name, string $report): bool {
        $chain = $flags & (MYSQLI_TRANS_COR_AND_CHAIN | MYSQLI_TRANS_COR_AND_NO_CHAIN);
        $release = $flags & (MYSQLI_TRANS_COR_RELEASE | MYSQLI_TRANS_COR_NO_RELEASE);
        $query = $command . self::transactionComment($name);
        if ($chain === MYSQLI_TRANS_COR_AND_CHAIN) $query .= ' AND CHAIN';
        elseif ($chain === MYSQLI_TRANS_COR_AND_NO_CHAIN) $query .= ' AND NO CHAIN';
        if ($release === MYSQLI_TRANS_COR_RELEASE) $query .= ' RELEASE';
        elseif ($release === MYSQLI_TRANS_COR_NO_RELEASE) $query .= ' NO RELEASE';
        return $this->transactionQuery($query, $report);
    }

    public function commit(int $flags = 0, ?string $name = null): bool {
        return $this->finishTransaction('COMMIT', $flags, $name, 'mysqli_commit');
    }

    public function rollback(int $flags = 0, ?string $name = null): bool {
        return $this->finishTransaction('ROLLBACK', $flags, $name, 'mysqli_rollback');
    }

    private static function savepointIdentifier(string $name): string {
        return '`' . str_replace('`', '``', explode("\0", $name, 2)[0]) . '`';
    }

    public function savepoint(string $name): bool {
        if ($name === '') throw new ValueError('mysqli::savepoint(): Argument #1 ($name) cannot be empty');
        return $this->transactionQuery('SAVEPOINT ' . self::savepointIdentifier($name));
    }

    public function release_savepoint(string $name): bool {
        if ($name === '') throw new ValueError('mysqli::release_savepoint(): Argument #1 ($name) cannot be empty');
        return $this->transactionQuery('RELEASE SAVEPOINT ' . self::savepointIdentifier($name));
    }

    public function set_charset(string $charset): bool {
        $ok = __phprt_mysqli('charset', $this->connection(), $charset);
        if (!$ok) {
            self::reportError('mysqli_set_charset', $this->errorInfo());
        }
        return $ok;
    }

    public function select_db(string $database): bool {
        $ok = __phprt_mysqli('select_db', $this->connection(), $database);
        if (!$ok) {
            self::reportError('mysqli_select_db', $this->errorInfo());
        }
        return $ok;
    }

    public function real_escape_string(string $string): string {
        return __phprt_mysqli('escape', $this->connection(), $string);
    }

    public function character_set_name(): string {
        return __phprt_mysqli('charset_name', $this->connection());
    }

    public function more_results(): bool {
        return __phprt_mysqli('more', $this->connection());
    }

    public function next_result(): bool {
        if (!$this->more_results()) {
            return false;
        }
        $ok = __phprt_mysqli('next', $this->connection());
        if (!$ok && $this->errno) {
            self::reportError('mysqli_next_result', $this->errorInfo());
        }
        return $ok;
    }

    public function store_result(): mysqli_result|false {
        $result = __phprt_mysqli('store', $this->connection());
        return $result === false ? false : new mysqli_result($result);
    }

    private function errorInfo(): array {
        return __phprt_mysqli('error', $this->connection());
    }

    public function __get(string $property) {
        switch ($property) {
            case 'errno': return $this->errorInfo()[0];
            case 'error': return $this->errorInfo()[1];
            case 'sqlstate': return $this->errorInfo()[2];
            case 'affected_rows': return __phprt_mysqli('affected_rows', $this->connection());
            case 'insert_id': return __phprt_mysqli('insert_id', $this->connection());
            case 'server_info': return __phprt_mysqli('server_info', $this->connection());
        }
        trigger_error('Undefined property: mysqli::$' . $property, E_USER_WARNING);
        return null;
    }
}

class mysqli_result implements IteratorAggregate {
    private $handle;

    public function __construct($handle) {
        $this->handle = $handle;
    }

    public function __destruct() {
        if ($this->handle !== null) {
            $this->free();
        }
    }

    public function free(): void {
        __phprt_mysqli('free', $this->handle);
        $this->handle = null;
    }

    public function fetch_array(int $mode = MYSQLI_BOTH): ?array {
        if ($mode !== MYSQLI_BOTH && $mode !== MYSQLI_ASSOC && $mode !== MYSQLI_NUM) {
            throw new ValueError('mysqli_fetch_array(): Argument #2 ($mode) must be one of MYSQLI_NUM, MYSQLI_ASSOC, or MYSQLI_BOTH');
        }
        return __phprt_mysqli('row', $this->handle, $mode);
    }

    public function fetch_assoc(): ?array { return $this->fetch_array(MYSQLI_ASSOC); }
    public function fetch_row(): ?array { return $this->fetch_array(MYSQLI_NUM); }

    public function getIterator(): Iterator {
        return new __PhprtMysqliResultIterator($this);
    }

    public function fetch_all(int $mode = MYSQLI_NUM): array {
        if ($mode !== MYSQLI_NUM && $mode !== MYSQLI_ASSOC && $mode !== MYSQLI_BOTH) {
            $this->field_count;
            throw new ValueError('mysqli_result::fetch_all(): Argument #1 ($mode) must be one of MYSQLI_NUM, MYSQLI_ASSOC, or MYSQLI_BOTH');
        }
        $rows = [];
        while (($row = __phprt_mysqli('row', $this->handle, $mode)) !== null) $rows[] = $row;
        return $rows;
    }

    public function fetch_column(int $column = 0): mixed {
        $count = $this->field_count;
        if ($column < 0) {
            throw new ValueError('mysqli_result::fetch_column(): Argument #1 ($column) must be greater than or equal to 0');
        }
        if ($column >= $count) {
            throw new ValueError('mysqli_result::fetch_column(): Argument #1 ($column) must be less than the number of fields for this result set');
        }
        return __phprt_mysqli('column', $this->handle, $column);
    }

    public function data_seek(int $offset): bool {
        if ($offset < 0) throw new ValueError('mysqli_result::data_seek(): Argument #1 ($offset) must be greater than or equal to 0');
        return __phprt_mysqli('data_seek', $this->handle, $offset);
    }

    public function field_seek(int $index): bool {
        if ($index < 0) throw new ValueError('mysqli_result::field_seek(): Argument #1 ($index) must be greater than or equal to 0');
        if (!__phprt_mysqli('field_seek', $this->handle, $index)) {
            throw new ValueError('mysqli_result::field_seek(): Argument #1 ($index) must be less than the number of fields for this result set');
        }
        return true;
    }

    public function fetch_object(): ?object {
        $row = $this->fetch_assoc();
        return $row === null ? null : (object)$row;
    }

    public function fetch_field(): object|false {
        $field = __phprt_mysqli('field', $this->handle);
        return $field === false ? false : (object)$field;
    }

    public function fetch_field_direct(int $index): object|false {
        if ($index < 0) {
            throw new ValueError('mysqli_result::fetch_field_direct(): Argument #1 ($index) must be greater than or equal to 0');
        }
        if ($index >= $this->field_count) {
            throw new ValueError('mysqli_result::fetch_field_direct(): Argument #1 ($index) must be less than the number of fields for this result set');
        }
        $field = __phprt_mysqli('field_direct', $this->handle, $index);
        return $field === false ? false : (object)$field;
    }

    public function fetch_fields(): array {
        $fields = __phprt_mysqli('fields', $this->handle);
        foreach ($fields as $i => $field) {
            $fields[$i] = (object)$field;
        }
        return $fields;
    }

    public function __get(string $property) {
        switch ($property) {
            case 'num_rows': return __phprt_mysqli('num_rows', $this->handle);
            case 'field_count': return __phprt_mysqli('num_fields', $this->handle);
            case 'current_field': return __phprt_mysqli('field_tell', $this->handle);
            case 'lengths': return __phprt_mysqli('lengths', $this->handle) ?: null;
        }
        trigger_error('Undefined property: mysqli_result::$' . $property, E_USER_WARNING);
        return null;
    }
}

final class __PhprtMysqliResultIterator implements Iterator {
    private bool $started = false;
    private int $position = -1;
    private ?array $row = null;

    public function __construct(private mysqli_result $result) {}

    private function start(): void {
        if (!$this->started) $this->rewind();
    }

    private function advance(): void {
        $this->row = $this->result->fetch_assoc();
        if ($this->row !== null) $this->position++;
    }

    public function rewind(): void {
        $this->result->data_seek(0);
        $this->position = -1;
        $this->advance();
        $this->started = true;
    }

    public function next(): void {
        $this->start();
        $this->advance();
    }

    public function valid(): bool {
        $this->start();
        return $this->row !== null;
    }

    public function key(): int {
        $this->start();
        return $this->position;
    }

    public function current(): ?array {
        $this->start();
        return $this->row;
    }
}

function mysqli_init(): mysqli { return new mysqli(); }
function mysqli_report(int $flags): bool { return mysqli::report($flags); }
function mysqli_connect(?string $hostname = null, ?string $username = null, ?string $password = null,
                        ?string $database = null, ?int $port = null, ?string $socket = null): mysqli|false {
    $mysql = mysqli_init();
    return $mysql->real_connect($hostname, $username, $password, $database, $port, $socket) ? $mysql : false;
}
function mysqli_real_connect(mysqli $mysql, ?string $hostname = null, ?string $username = null,
                             ?string $password = null, ?string $database = null, ?int $port = null,
                             ?string $socket = null, int $flags = 0): bool {
    return $mysql->real_connect($hostname, $username, $password, $database, $port, $socket, $flags);
}
function mysqli_connect_errno(): int { return mysqli::connectError()[0]; }
function mysqli_connect_error(): ?string { return mysqli::connectError()[1]; }
function mysqli_close(mysqli $mysql): bool { return $mysql->close(); }
function mysqli_query(mysqli $mysql, string $query, int $result_mode = MYSQLI_STORE_RESULT): mysqli_result|bool {
    return $mysql->query($query, $result_mode);
}
function mysqli_autocommit(mysqli $mysql, bool $enable): bool { return $mysql->autocommit($enable); }
function mysqli_begin_transaction(mysqli $mysql, int $flags = 0, ?string $name = null): bool {
    if ($flags < 0) {
        throw new ValueError('mysqli_begin_transaction(): Argument #2 ($flags) must be one of the MYSQLI_TRANS_* constants');
    }
    if ($name === '') throw new ValueError('mysqli_begin_transaction(): Argument #3 ($name) cannot be empty');
    return $mysql->begin_transaction($flags, $name);
}
function mysqli_commit(mysqli $mysql, int $flags = 0, ?string $name = null): bool { return $mysql->commit($flags, $name); }
function mysqli_rollback(mysqli $mysql, int $flags = 0, ?string $name = null): bool { return $mysql->rollback($flags, $name); }
function mysqli_savepoint(mysqli $mysql, string $name): bool {
    if ($name === '') throw new ValueError('mysqli_savepoint(): Argument #2 ($name) cannot be empty');
    return $mysql->savepoint($name);
}
function mysqli_release_savepoint(mysqli $mysql, string $name): bool {
    if ($name === '') throw new ValueError('mysqli_release_savepoint(): Argument #2 ($name) cannot be empty');
    return $mysql->release_savepoint($name);
}
function mysqli_set_charset(mysqli $mysql, string $charset): bool { return $mysql->set_charset($charset); }
function mysqli_select_db(mysqli $mysql, string $database): bool { return $mysql->select_db($database); }
function mysqli_real_escape_string(mysqli $mysql, string $string): string { return $mysql->real_escape_string($string); }
function mysqli_character_set_name(mysqli $mysql): string { return $mysql->character_set_name(); }
function mysqli_get_server_info(mysqli $mysql): string { return $mysql->server_info; }
function mysqli_errno(mysqli $mysql): int { return $mysql->errno; }
function mysqli_error(mysqli $mysql): string { return $mysql->error; }
function mysqli_sqlstate(mysqli $mysql): string { return $mysql->sqlstate; }
function mysqli_affected_rows(mysqli $mysql): int|string { return $mysql->affected_rows; }
function mysqli_insert_id(mysqli $mysql): int|string { return $mysql->insert_id; }
function mysqli_more_results(mysqli $mysql): bool { return $mysql->more_results(); }
function mysqli_next_result(mysqli $mysql): bool { return $mysql->next_result(); }
function mysqli_store_result(mysqli $mysql, int $mode = 0): mysqli_result|false { return $mysql->store_result(); }
function mysqli_free_result(mysqli_result $result): void { $result->free(); }
function mysqli_num_fields(mysqli_result $result): int { return $result->field_count; }
function mysqli_num_rows(mysqli_result $result): int|string { return $result->num_rows; }
function mysqli_fetch_array(mysqli_result $result, int $mode = MYSQLI_BOTH): ?array { return $result->fetch_array($mode); }
function mysqli_fetch_assoc(mysqli_result $result): ?array { return $result->fetch_assoc(); }
function mysqli_fetch_row(mysqli_result $result): ?array { return $result->fetch_row(); }
function mysqli_fetch_all(mysqli_result $result, int $mode = MYSQLI_NUM): array {
    if ($mode !== MYSQLI_NUM && $mode !== MYSQLI_ASSOC && $mode !== MYSQLI_BOTH) {
        $result->field_count;
        throw new ValueError('mysqli_fetch_all(): Argument #2 ($mode) must be one of MYSQLI_NUM, MYSQLI_ASSOC, or MYSQLI_BOTH');
    }
    return $result->fetch_all($mode);
}
function mysqli_fetch_column(mysqli_result $result, int $column = 0): mixed {
    $count = $result->field_count;
    if ($column < 0) {
        throw new ValueError('mysqli_fetch_column(): Argument #2 ($column) must be greater than or equal to 0');
    }
    if ($column >= $count) {
        throw new ValueError('mysqli_fetch_column(): Argument #2 ($column) must be less than the number of fields for this result set');
    }
    return $result->fetch_column($column);
}
function mysqli_fetch_object(mysqli_result $result): ?object { return $result->fetch_object(); }
function mysqli_fetch_field(mysqli_result $result): object|false { return $result->fetch_field(); }
function mysqli_fetch_field_direct(mysqli_result $result, int $index): object|false {
    if ($index < 0) {
        throw new ValueError('mysqli_fetch_field_direct(): Argument #2 ($index) must be greater than or equal to 0');
    }
    if ($index >= $result->field_count) {
        throw new ValueError('mysqli_fetch_field_direct(): Argument #2 ($index) must be less than the number of fields for this result set');
    }
    return $result->fetch_field_direct($index);
}
function mysqli_fetch_fields(mysqli_result $result): array { return $result->fetch_fields(); }
function mysqli_fetch_lengths(mysqli_result $result): array|false { return $result->lengths ?? false; }
function mysqli_field_tell(mysqli_result $result): int { return $result->current_field; }
function mysqli_data_seek(mysqli_result $result, int $offset): bool {
    if ($offset < 0) throw new ValueError('mysqli_data_seek(): Argument #2 ($offset) must be greater than or equal to 0');
    return $result->data_seek($offset);
}
function mysqli_field_seek(mysqli_result $result, int $index): bool {
    if ($index < 0) throw new ValueError('mysqli_field_seek(): Argument #2 ($index) must be greater than or equal to 0');
    if ($index >= $result->field_count) {
        throw new ValueError('mysqli_field_seek(): Argument #2 ($index) must be less than the number of fields for this result set');
    }
    return $result->field_seek($index);
}
