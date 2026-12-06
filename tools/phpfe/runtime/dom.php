<?php
// The DOM extension's core, as PHP code compiled into every program (see scripts/php-build.sh, "preludes"): the node
// tree (DOMNode, DOMElement, DOMText, DOMComment, DOMDocument, DOMNodeList) and DOMDocument::loadHTML with an HTML
// parser that follows libxml2's (lowercased names, void elements, implicit html/body, the blank text it drops with
// LIBXML_NOBLANKS). No XML parsing, XPath or namespaces.

class DOMException extends Exception {}

class DOMNodeList implements IteratorAggregate, Countable {
    public int $length;
    public function __construct(private array $__items) { $this->length = count($__items); }
    public function item(int $index): ?DOMNode { return $this->__items[$index] ?? null; }
    public function count(): int { return $this->length; }
    public function getIterator(): Iterator { return new ArrayIterator($this->__items); }
}

class DOMNamedNodeMap implements IteratorAggregate, Countable {
    public int $length;
    public function __construct(private array $__items) { $this->length = count($__items); }
    public function getNamedItem(string $name): ?DOMAttr { return $this->__items[$name] ?? null; }
    public function item(int $index): ?DOMAttr { return array_values($this->__items)[$index] ?? null; }
    public function count(): int { return $this->length; }
    public function getIterator(): Iterator { return new ArrayIterator($this->__items); }
}

class DOMNode {
    public string $nodeName = '';
    public int $nodeType = 0;
    public ?DOMDocument $ownerDocument = null;
    /** @internal the children and the parent */
    public array $__kids = [];
    public ?DOMNode $__parent = null;

    public function __get(string $name): mixed {
        switch ($name) {
            case 'childNodes': return new DOMNodeList($this->__kids);
            case 'firstChild': return $this->__kids[0] ?? null;
            case 'lastChild': return $this->__kids ? $this->__kids[count($this->__kids) - 1] : null;
            case 'parentNode': return $this->__parent;
            case 'previousSibling': return $this->__sibling(-1);
            case 'nextSibling': return $this->__sibling(1);
            case 'nodeValue': return $this->__value();
            case 'textContent': return $this->__text();
            case 'localName': return $this instanceof DOMElement ? $this->nodeName : null;
            case 'attributes': return null;
        }
        trigger_error('Undefined property: ' . static::class . '::$' . $name, E_USER_WARNING);
        return null;
    }
    public function __set(string $name, mixed $value): void {
        if ($name === 'nodeValue' || $name === 'textContent') {
            if ($this instanceof DOMCharacterData) {
                $this->data = (string) $value;
                return;
            }
            foreach ($this->__kids as $k) $k->__parent = null;
            $this->__kids = [];
            if ((string) $value !== '') $this->appendChild(new DOMText((string) $value));
            return;
        }
        $this->$name = $value;
    }
    public function __isset(string $name): bool { return $this->__get($name) !== null; }

    protected function __sibling(int $d): ?DOMNode {
        if (!$this->__parent) return null;
        $kids = $this->__parent->__kids;
        $i = array_search($this, $kids, true);
        return $kids[$i + $d] ?? null;
    }
    protected function __value(): ?string { return null; }
    public function __text(): string {
        $s = '';
        foreach ($this->__kids as $k) if (!($k instanceof DOMComment)) $s .= $k->__text();
        return $s;
    }

    public function hasChildNodes(): bool { return (bool) $this->__kids; }
    public function hasAttributes(): bool { return false; }
    public function appendChild(DOMNode $node): DOMNode {
        if ($node->__parent) $node->__parent->removeChild($node);
        $node->__parent = $this;
        $node->ownerDocument ??= $this instanceof DOMDocument ? $this : $this->ownerDocument;
        $this->__kids[] = $node;
        return $node;
    }
    public function insertBefore(DOMNode $node, ?DOMNode $child = null): DOMNode {
        if ($child === null) return $this->appendChild($node);
        if ($node->__parent) $node->__parent->removeChild($node);
        $i = array_search($child, $this->__kids, true);
        if ($i === false) throw new DOMException('Not Found Error');
        $node->__parent = $this;
        $node->ownerDocument ??= $this instanceof DOMDocument ? $this : $this->ownerDocument;
        array_splice($this->__kids, $i, 0, [$node]);
        return $node;
    }
    public function removeChild(DOMNode $child): DOMNode {
        $i = array_search($child, $this->__kids, true);
        if ($i === false) throw new DOMException('Not Found Error');
        array_splice($this->__kids, $i, 1);
        $child->__parent = null;
        return $child;
    }
    public function replaceChild(DOMNode $node, DOMNode $child): DOMNode {
        $this->insertBefore($node, $child);
        return $this->removeChild($child);
    }
    public function cloneNode(bool $deep = false): DOMNode {
        $c = clone $this;
        $c->__parent = null;
        $c->__kids = [];
        if ($deep) foreach ($this->__kids as $k) $c->appendChild($k->cloneNode(true));
        return $c;
    }
    public function isSameNode(DOMNode $other): bool { return $this === $other; }
    public function getNodePath(): ?string {
        if ($this instanceof DOMDocument) return '/';
        $p = $this->__parent;
        $name = $this instanceof DOMText ? 'text()' : ($this instanceof DOMComment ? 'comment()' : $this->nodeName);
        $same = 0;
        $index = 0;
        foreach ($p ? $p->__kids : [] as $k) {
            if ($k->nodeName === $this->nodeName) {
                $same++;
                if ($k === $this) $index = $same;
            }
        }
        $step = $same > 1 ? "$name[$index]" : $name;
        return ($p && !($p instanceof DOMDocument) ? $p->getNodePath() : '') . '/' . $step;
    }
    /** @internal the descendants named NAME ('*': all), in document order */
    public function __byTag(string $name, array &$out): void {
        foreach ($this->__kids as $k) {
            if ($k instanceof DOMElement) {
                if ($name === '*' || $k->nodeName === strtolower($name) || $k->nodeName === $name) $out[] = $k;
                $k->__byTag($name, $out);
            }
        }
    }
}

class DOMAttr extends DOMNode {
    public function __construct(string $name, public string $value = '') {
        $this->nodeName = $name;
        $this->nodeType = XML_ATTRIBUTE_NODE;
    }
    public function __get(string $name): mixed {
        if ($name === 'name') return $this->nodeName;
        return parent::__get($name);
    }
    protected function __value(): ?string { return $this->value; }
}

class DOMElement extends DOMNode {
    public string $tagName;
    /** @internal name => value, in order */
    public array $__attrs = [];
    public function __construct(string $qualifiedName, ?string $value = null) {
        $this->nodeName = $this->tagName = $qualifiedName;
        $this->nodeType = XML_ELEMENT_NODE;
        if ($value !== null && $value !== '') $this->appendChild(new DOMText($value));
    }
    public function __get(string $name): mixed {
        if ($name === 'attributes') {
            $m = [];
            foreach ($this->__attrs as $k => $v) $m[$k] = new DOMAttr($k, $v);
            return new DOMNamedNodeMap($m);
        }
        if ($name === 'id') return $this->__attrs['id'] ?? '';
        if ($name === 'className') return $this->__attrs['class'] ?? '';
        return parent::__get($name);
    }
    protected function __value(): ?string { return $this->__text(); }
    public function hasAttributes(): bool { return (bool) $this->__attrs; }
    public function getAttribute(string $qualifiedName): string { return $this->__attrs[$qualifiedName] ?? ''; }
    public function hasAttribute(string $qualifiedName): bool { return array_key_exists($qualifiedName, $this->__attrs); }
    public function setAttribute(string $qualifiedName, string $value): bool {
        $this->__attrs[$qualifiedName] = $value;
        return true;
    }
    public function removeAttribute(string $qualifiedName): bool {
        $had = array_key_exists($qualifiedName, $this->__attrs);
        unset($this->__attrs[$qualifiedName]);
        return $had;
    }
    public function getAttributeNames(): array { return array_keys($this->__attrs); }
    public function getElementsByTagName(string $qualifiedName): DOMNodeList {
        $out = [];
        $this->__byTag($qualifiedName, $out);
        return new DOMNodeList($out);
    }
}

class DOMCharacterData extends DOMNode {
    public string $data = '';
    protected function __value(): ?string { return $this->data; }
    public function __text(): string { return $this->data; }
    public function __get(string $name): mixed {
        if ($name === 'wholeText') return $this->data;
        if ($name === 'length') return mb_strlen($this->data);
        return parent::__get($name);
    }
    public function appendData(string $data): bool { $this->data .= $data; return true; }
}

class DOMText extends DOMCharacterData {
    public function __construct(string $data = '') {
        $this->data = $data;
        $this->nodeName = '#text';
        $this->nodeType = XML_TEXT_NODE;
    }
    public function isWhitespaceInElementContent(): bool { return trim($this->data, " \t\r\n") === ''; }
}

class DOMComment extends DOMCharacterData {
    public function __construct(string $data = '') {
        $this->data = $data;
        $this->nodeName = '#comment';
        $this->nodeType = XML_COMMENT_NODE;
    }
}

class DOMDocumentType extends DOMNode {
    public function __construct(public string $name) {
        $this->nodeName = $name;
        $this->nodeType = XML_DOCUMENT_TYPE_NODE;
    }
}

class DOMProcessingInstruction extends DOMNode {
    public function __construct(public string $target, public string $data = '') {
        $this->nodeName = $target;
        $this->nodeType = XML_PI_NODE;
    }
    protected function __value(): ?string { return $this->data; }
}

class DOMDocument extends DOMNode {
    public bool $preserveWhiteSpace = true;
    public bool $formatOutput = false;
    public ?string $encoding = null;
    public function __construct(public string $version = '1.0', string $encoding = '') {
        $this->nodeName = '#document';
        $this->nodeType = XML_HTML_DOCUMENT_NODE;
        if ($encoding !== '') $this->encoding = $encoding;
    }
    public function __get(string $name): mixed {
        if ($name === 'documentElement') {
            foreach ($this->__kids as $k) if ($k instanceof DOMElement) return $k;
            return null;
        }
        if ($name === 'doctype') {
            foreach ($this->__kids as $k) if ($k instanceof DOMDocumentType) return $k;
            return null;
        }
        return parent::__get($name);
    }
    public function createElement(string $localName, string $value = ''): DOMElement {
        $e = new DOMElement($localName, $value);
        $e->ownerDocument = $this;
        return $e;
    }
    public function createTextNode(string $data): DOMText {
        $t = new DOMText($data);
        $t->ownerDocument = $this;
        return $t;
    }
    public function createComment(string $data): DOMComment {
        $c = new DOMComment($data);
        $c->ownerDocument = $this;
        return $c;
    }
    public function getElementsByTagName(string $qualifiedName): DOMNodeList {
        $out = [];
        $this->__byTag($qualifiedName, $out);
        return new DOMNodeList($out);
    }
    public function getElementById(string $elementId): ?DOMElement {
        foreach ($this->getElementsByTagName('*') as $e) if (($e->__attrs['id'] ?? null) === $elementId) return $e;
        return null;
    }
    public function loadHTML(string $source, int $options = 0): bool {
        if ($source === '') throw new ValueError('DOMDocument::loadHTML(): Argument #1 ($source) must not be empty');
        $this->__kids = [];
        __PhprtHtml::parse($this, $source, ($options & LIBXML_NOBLANKS) !== 0, ($options & LIBXML_HTML_NOIMPLIED) !== 0);
        return true;
    }
    public function loadHTMLFile(string $filename, int $options = 0): bool {
        $s = @file_get_contents($filename);
        if ($s === false) return false;
        return $this->loadHTML($s, $options);
    }
    public function saveHTML(?DOMNode $node = null): string|false {
        if ($node !== null) return __PhprtHtml::serialize($node);
        $s = '';
        foreach ($this->__kids as $k) $s .= __PhprtHtml::serialize($k) . ($k instanceof DOMElement || $k instanceof DOMDocumentType ? "\n" : '');
        return $s;
    }
}

/** @internal the HTML parser and serializer */
final class __PhprtHtml {
    const VOID = ['area' => 1, 'base' => 1, 'br' => 1, 'col' => 1, 'embed' => 1, 'hr' => 1, 'img' => 1, 'input' => 1,
        'link' => 1, 'meta' => 1, 'param' => 1, 'source' => 1, 'track' => 1, 'wbr' => 1, 'basefont' => 1, 'frame' => 1,
        'isindex' => 1];
    const RAW = ['script' => 1, 'style' => 1, 'textarea' => 1, 'title' => 1, 'xmp' => 1];
    // libxml2's allowPCData (as 2.9's behaves: not ul and ol): elements whose blank text is kept
    const PCDATA = ['a' => 1, 'abbr' => 1, 'acronym' => 1, 'address' => 1, 'applet' => 1, 'b' => 1, 'bdo' => 1,
        'big' => 1, 'blockquote' => 1, 'body' => 1, 'button' => 1, 'caption' => 1, 'center' => 1, 'cite' => 1,
        'code' => 1, 'dd' => 1, 'del' => 1, 'dfn' => 1, 'div' => 1, 'dt' => 1, 'em' => 1, 'font' => 1, 'form' => 1,
        'h1' => 1, 'h2' => 1, 'h3' => 1, 'h4' => 1, 'h5' => 1, 'h6' => 1, 'i' => 1, 'iframe' => 1, 'ins' => 1,
        'kbd' => 1, 'label' => 1, 'legend' => 1, 'li' => 1, 'map' => 1, 'menu' => 1, 'object' => 1,
        'p' => 1, 'pre' => 1, 'q' => 1, 's' => 1, 'samp' => 1, 'small' => 1, 'span' => 1, 'strike' => 1,
        'strong' => 1, 'td' => 1, 'th' => 1, 'tt' => 1, 'u' => 1, 'var' => 1];
    // a start tag of these closes an open <p>
    const CLOSES_P = ['address' => 1, 'blockquote' => 1, 'center' => 1, 'dir' => 1, 'div' => 1, 'dl' => 1,
        'fieldset' => 1, 'form' => 1, 'h1' => 1, 'h2' => 1, 'h3' => 1, 'h4' => 1, 'h5' => 1, 'h6' => 1, 'hr' => 1,
        'menu' => 1, 'ol' => 1, 'p' => 1, 'pre' => 1, 'table' => 1, 'ul' => 1, 'li' => 1, 'dd' => 1, 'dt' => 1];
    const HEAD = ['meta' => 1, 'link' => 1, 'title' => 1, 'style' => 1, 'script' => 1, 'base' => 1];

    private static function decode(string $s): string {
        return str_contains($s, '&') ? html_entity_decode($s, ENT_QUOTES | ENT_HTML5, 'UTF-8') : $s;
    }

    public static function parse(DOMDocument $doc, string $s, bool $noBlanks, bool $noImplied): void {
        $n = strlen($s);
        $i = 0;
        $stack = [$doc];
        $html = $body = $head = null;
        // the node new content goes in: html and body made when content needs them (libxml's implied elements)
        $cur = function (bool $forText, string $tag = '') use (&$stack, &$html, &$body, &$head, $doc, $noImplied): DOMNode {
            $top = $stack[count($stack) - 1];
            if ($noImplied) return $top;
            if ($top === $doc) {
                if ($tag === 'html') return $doc;
                if (!$html) {
                    $html = new DOMElement('html');
                    $doc->appendChild($html);
                    $stack[] = $html;
                }
                $top = $html;
            }
            if ($top === $html) {
                if ($tag === 'head' || $tag === 'body') return $html;
                if (!$forText && isset(self::HEAD[$tag]) && !$body) {
                    if (!$head) {
                        $head = new DOMElement('head');
                        $html->appendChild($head);
                    }
                    return $head;
                }
                if (!$body) {
                    $body = new DOMElement('body');
                    $html->appendChild($body);
                }
                $stack[] = $body;
                return $body;
            }
            return $top;
        };
        while ($i < $n) {
            if ($s[$i] === '<') {
                if (substr_compare($s, '<!--', $i, 4) === 0) {
                    $e = strpos($s, '-->', $i + 4);
                    $text = $e === false ? substr($s, $i + 4) : substr($s, $i + 4, $e - $i - 4);
                    $cur(true)->appendChild(new DOMComment($text));
                    $i = $e === false ? $n : $e + 3;
                    continue;
                }
                if ($i + 1 < $n && $s[$i + 1] === '!') {
                    $e = strpos($s, '>', $i);
                    $decl = $e === false ? substr($s, $i + 2) : substr($s, $i + 2, $e - $i - 2);
                    if (stripos($decl, 'doctype') === 0 && !$html) {
                        $name = strtolower(trim(substr($decl, 7)));
                        $name = preg_split('/\s+/', $name)[0] ?: 'html';
                        $doc->appendChild(new DOMDocumentType($name));
                    }
                    $i = $e === false ? $n : $e + 1;
                    continue;
                }
                if ($i + 1 < $n && $s[$i + 1] === '?') {
                    $e = strpos($s, '>', $i);
                    $body_ = $e === false ? substr($s, $i + 2) : substr($s, $i + 2, $e - $i - 2);
                    if (!preg_match('/^xml\b/i', $body_)) {
                        $parts = preg_split('/\s+/', rtrim($body_, '?'), 2);
                        $cur(true)->appendChild(new DOMProcessingInstruction($parts[0], $parts[1] ?? ''));
                    } else {
                        $doc->encoding = 'UTF-8';
                    }
                    $i = $e === false ? $n : $e + 1;
                    continue;
                }
                if ($i + 1 < $n && $s[$i + 1] === '/') {
                    if (preg_match('/\G<\/([A-Za-z][A-Za-z0-9:_-]*)[^>]*>/', $s, $m, 0, $i)) {
                        $name = strtolower($m[1]);
                        $i += strlen($m[0]);
                        for ($k = count($stack) - 1; $k > 0; $k--) {
                            if ($stack[$k]->nodeName === $name) {
                                // html and body stay open (libxml ignores their end tags until the end)
                                if ($name !== 'html' && $name !== 'body') array_splice($stack, $k);
                                break;
                            }
                        }
                        continue;
                    }
                    $e = strpos($s, '>', $i);
                    $i = $e === false ? $n : $e + 1;
                    continue;
                }
                if (preg_match('/\G<([A-Za-z][A-Za-z0-9:_-]*)/', $s, $m, 0, $i)) {
                    $name = strtolower($m[1]);
                    $i += strlen($m[0]);
                    $attrs = [];
                    while ($i < $n) {
                        if (preg_match('/\G\s*(\/?>)/', $s, $am, 0, $i)) {
                            $i += strlen($am[0]);
                            break;
                        }
                        if (preg_match('/\G\s*([^\s"\'>\/=]+)(?:\s*=\s*(?:"([^"]*)"|\'([^\']*)\'|([^\s>]+)))?/', $s, $am, 0, $i)) {
                            $i += strlen($am[0]);
                            $an = strtolower($am[1]);
                            if (!array_key_exists($an, $attrs)) {
                                $v = isset($am[4]) && $am[4] !== '' ? $am[4] : (isset($am[3]) && $am[3] !== '' ? $am[3] : ($am[2] ?? ''));
                                $attrs[$an] = self::decode($v);
                            }
                            continue;
                        }
                        $i++;
                    }
                    if ($name === 'html' && $html) {
                        foreach ($attrs as $k => $v) if (!$html->hasAttribute($k)) $html->setAttribute($k, $v);
                        continue;
                    }
                    if ($name === 'body' && $body) continue;
                    if ($name === 'head' && ($head || $body)) continue;
                    $parent = $cur(false, $name);
                    if (isset(self::CLOSES_P[$name])) {
                        for ($k = count($stack) - 1; $k > 0 && $stack[$k] !== $body; $k--) {
                            if ($stack[$k]->nodeName === 'p' || (($name === 'li') && $stack[$k]->nodeName === 'li')) {
                                array_splice($stack, $k);
                                $parent = $stack[count($stack) - 1];
                                break;
                            }
                        }
                    }
                    $el = new DOMElement($name);
                    foreach ($attrs as $k => $v) $el->__attrs[$k] = $v;
                    $parent->appendChild($el);
                    if ($name === 'html') $html = $el;
                    elseif ($name === 'body') $body = $el;
                    elseif ($name === 'head') $head = $el;
                    if (isset(self::VOID[$name])) continue;
                    if (isset(self::RAW[$name])) {
                        $e = stripos($s, "</$name", $i);
                        $text = $e === false ? substr($s, $i) : substr($s, $i, $e - $i);
                        if ($text !== '') $el->appendChild(new DOMText($name === 'textarea' || $name === 'title' ? self::decode($text) : $text));
                        $i = $e === false ? $n : (($g = strpos($s, '>', $e)) === false ? $n : $g + 1);
                        continue;
                    }
                    $stack[] = $el;
                    continue;
                }
                // a '<' that starts no tag is text
            }
            $e = strpos($s, '<', $i + 1);
            if ($e === false) $e = $n;
            while ($e < $n && !preg_match('/\G<[A-Za-z\/!?]/', $s, $mm, 0, $e)) {
                $e = strpos($s, '<', $e + 1);
                if ($e === false) $e = $n;
            }
            $raw = substr($s, $i, $e - $i);
            $i = $e;
            if (trim($raw, " \t\r\n") === '') {
                $top = $stack[count($stack) - 1];
                if (self::blank($top, $i >= $n, $noBlanks || $top === $doc || $top === $html || $top === $head)) continue;
            }
            $parent = $cur(true);
            $last = $parent->__kids ? $parent->__kids[count($parent->__kids) - 1] : null;
            $text = self::decode($raw);
            if ($last instanceof DOMText) $last->data .= $text;
            else $parent->appendChild(new DOMText($text));
        }
    }

    // libxml2's areBlanks: whether blank text in TOP is dropped
    private static function blank(DOMNode $top, bool $atEnd, bool $drop): bool {
        if (!$drop) return false;
        if ($atEnd) return true;
        if ($top instanceof DOMDocument || $top->nodeName === 'html' || $top->nodeName === 'head') return true;
        $last = null;
        for ($k = count($top->__kids) - 1; $k >= 0; $k--) {
            if (!($top->__kids[$k] instanceof DOMComment)) {
                $last = $top->__kids[$k];
                break;
            }
        }
        if ($last === null) return !isset(self::PCDATA[$top->nodeName]);
        if ($last instanceof DOMText) return false;
        return !isset(self::PCDATA[$last->nodeName]);
    }

    public static function serialize(DOMNode $node): string {
        if ($node instanceof DOMText) {
            $p = $node->__parent;
            if ($p && isset(self::RAW[$p->nodeName]) && $p->nodeName !== 'textarea' && $p->nodeName !== 'title') return $node->data;
            return htmlspecialchars($node->data, ENT_NOQUOTES | ENT_HTML401, 'UTF-8', false);
        }
        if ($node instanceof DOMComment) return '<!--' . $node->data . '-->';
        if ($node instanceof DOMDocumentType) return '<!DOCTYPE ' . $node->nodeName . '>';
        if ($node instanceof DOMProcessingInstruction) return '<?' . $node->nodeName . ' ' . $node->data . '>';
        if ($node instanceof DOMDocument) return $node->saveHTML();
        $s = '<' . $node->nodeName;
        foreach ($node->__attrs as $k => $v) $s .= ' ' . $k . '="' . str_replace(['&', '"'], ['&amp;', '&quot;'], $v) . '"';
        $s .= '>';
        if (isset(self::VOID[$node->nodeName])) return $s;
        foreach ($node->__kids as $k) $s .= self::serialize($k);
        return $s . '</' . $node->nodeName . '>';
    }
}
