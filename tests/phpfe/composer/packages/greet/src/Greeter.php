<?php
namespace Greet;

class Greeter
{
    private static ?array $messages = null;

    public function __construct(private string $lang)
    {
    }

    public function greet(string $who): string
    {
        // a file of the package outside its autoload paths, included by path
        self::$messages ??= require __DIR__ . '/../resources/messages.php';
        return sprintf(self::$messages[$this->lang] ?? self::$messages['en'], $who);
    }
}
