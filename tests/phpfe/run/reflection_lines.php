<?php
// Reflection of methods (their end line, doc comment and attributes, trait methods included) and of the closures made
// of methods: Laravel's model:show reads a relation method's source between its lines, event:list a listener's place.
#[Attribute]
class Tag
{
    public function __construct(public string $v = '')
    {
    }
}

trait HasNotes
{
    /** The notes. */
    public function notes()
    {
        return ['a', 'b'];
    }
}

class Model
{
    use HasNotes;

    /**
     * The owner.
     */
    #[Tag('owner')]
    public function owner(
        int $id
    ): int {
        return $id;
    }

    public function onEvent($e)
    {
        return $e;
    }

    public function listener(): Closure
    {
        return $this->onEvent(...);
    }
}

function helper()
{
}

foreach (['notes', 'owner', 'onEvent'] as $name) {
    $m = new ReflectionMethod(Model::class, $name);
    echo $name, ': ', $m->getStartLine(), '-', $m->getEndLine(), ' ', var_export($m->getDocComment(), true), ' ',
        basename($m->getFileName()), "\n";
    foreach ($m->getAttributes() as $a) {
        echo '  #[', $a->getName(), '(', implode(', ', $a->getArguments()), ')] ', $a->newInstance()->v, "\n";
    }
    // the method's source, as Laravel's model:show reads it
    $lines = array_slice(file(__FILE__), $m->getStartLine() - 1, $m->getEndLine() - $m->getStartLine() + 1);
    echo '  ', trim(implode('', array_map('trim', $lines))), "\n";
}

foreach ([(new Model)->listener(), Closure::fromCallable([new Model, 'notes']), helper(...), function () {
}] as $c) {
    $r = new ReflectionFunction($c);
    echo $r->getName(), ' at ', basename($r->getFileName()), ':', $r->getStartLine(), '-', $r->getEndLine(), "\n";
}
