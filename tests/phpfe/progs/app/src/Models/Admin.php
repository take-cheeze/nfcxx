<?php
namespace App\Models;

final class Admin extends User {
    public function describe(): string { return 'admin ' . parent::describe(); }
}
