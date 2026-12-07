<?php

define('ABSPATH', getenv('PHPFE_WORDPRESS_DIR') . '/');
define('WP_CONTENT_DIR', getenv('PHPFE_WORDPRESS_CONTENT'));
define('SHORTINIT', true);
define('WP_DEBUG', false);
define('DB_HOST', (getenv('PHPFE_MYSQL_HOST') ?: '127.0.0.1') . ':' . (getenv('PHPFE_MYSQL_PORT') ?: '3306'));
define('DB_NAME', getenv('PHPFE_MYSQL_DATABASE'));
define('DB_USER', getenv('PHPFE_MYSQL_USER'));
define('DB_PASSWORD', getenv('PHPFE_MYSQL_PASSWORD'));
define('DB_CHARSET', 'utf8mb4');
define('DB_COLLATE', '');
$table_prefix = 'phpfe_';

require ABSPATH . 'wp-settings.php';

function check_wpdb(bool $success, string $operation): void {
    if (!$success) {
        throw new RuntimeException('wpdb failed: ' . $operation);
    }
    echo $operation, "\n";
}

check_wpdb($wpdb->ready && $wpdb->check_connection(false), 'connection');
check_wpdb($wpdb->query('CREATE TEMPORARY TABLE phpfe_wpdb_probe (
    id INT AUTO_INCREMENT PRIMARY KEY,
    title VARCHAR(100) NOT NULL,
    hits INT NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4') !== false, 'create temporary table');

$title = "A title with 'quotes', a backslash \\ and 日本語";
check_wpdb($wpdb->insert('phpfe_wpdb_probe', ['title' => $title, 'hits' => 1], ['%s', '%d']) === 1, 'insert');
$id = $wpdb->insert_id;
check_wpdb($id > 0, 'insert ID');
$row = $wpdb->get_row($wpdb->prepare('SELECT title, hits FROM phpfe_wpdb_probe WHERE id = %d', $id), ARRAY_A);
check_wpdb($row === ['title' => $title, 'hits' => '1'], 'lookup with wpdb placeholders');
check_wpdb($wpdb->update('phpfe_wpdb_probe', ['hits' => 3], ['id' => $id], ['%d'], ['%d']) === 1, 'update');
check_wpdb($wpdb->get_var($wpdb->prepare('SELECT hits FROM phpfe_wpdb_probe WHERE id = %d', $id)) === '3', 'read updated row');
check_wpdb($wpdb->get_col_info('name') === ['hits'], 'column metadata');
check_wpdb($wpdb->delete('phpfe_wpdb_probe', ['id' => $id], ['%d']) === 1, 'delete');
check_wpdb($wpdb->get_var('SELECT COUNT(*) FROM phpfe_wpdb_probe') === '0', 'read after delete');
check_wpdb(mysqli_begin_transaction($wpdb->dbh), 'begin transaction on wpdb connection');
check_wpdb($wpdb->insert('phpfe_wpdb_probe', ['title' => $title, 'hits' => 2], ['%s', '%d']) === 1, 'insert within transaction');
check_wpdb(mysqli_rollback($wpdb->dbh), 'roll back on wpdb connection');
check_wpdb($wpdb->get_var('SELECT COUNT(*) FROM phpfe_wpdb_probe') === '0', 'read after rollback');
