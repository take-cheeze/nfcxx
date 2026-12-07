<?php

$entries = [
    'first' => 'page.html',
    'parts' => ['template' => 'header.html', 'ignored' => 'readme.txt'],
    'empty' => [],
    'ignored' => 'note.txt',
    'last' => 'index.html',
];
$regex = new RecursiveRegexIterator(
    new RecursiveArrayIterator($entries), '/[a-z]+\.html$/', RecursiveRegexIterator::GET_MATCH
);
$regex->setPregFlags(PREG_OFFSET_CAPTURE);
$regex->rewind();
var_dump($regex->current(), $regex->hasChildren());
$regex->next();
var_dump($regex->key(), $regex->current(), $regex->hasChildren());
$child = $regex->getChildren();
var_dump($child->getRegex(), $child->getMode(), $child->getFlags(), $child->getPregFlags());
var_dump(iterator_to_array($child));
var_dump(iterator_to_array(new RecursiveIteratorIterator($regex)));
$keys = new RecursiveRegexIterator(new RecursiveArrayIterator($entries), '/^first$/',
    RecursiveRegexIterator::MATCH, RecursiveRegexIterator::USE_KEY | RecursiveRegexIterator::INVERT_MATCH);
var_dump(array_keys(iterator_to_array($keys)));
$all = new RegexIterator(new ArrayIterator(['readme.txt', 'a.html b.html']), '/[a-z]+\.html/',
    RegexIterator::ALL_MATCHES, 0, PREG_SET_ORDER);
var_dump(iterator_to_array($all));
