<?php
// DOMDocument::loadHTML and the node tree (the runtime's dom prelude against php's libxml2).
function dump(DOMNode $n, int $d = 0): void {
    $pad = str_repeat('  ', $d);
    if ($n instanceof DOMText) { echo $pad, '#text ', json_encode($n->nodeValue), "\n"; return; }
    if ($n instanceof DOMComment) { echo $pad, '#comment ', json_encode($n->nodeValue), "\n"; return; }
    $attrs = '';
    if ($n instanceof DOMElement) foreach (['class', 'href', 'id', 'title', 'colspan'] as $a) if ($n->hasAttribute($a)) $attrs .= " $a=" . json_encode($n->getAttribute($a));
    echo $pad, $n->nodeName, ' (', $n->nodeType, ')', $attrs, "\n";
    foreach ($n->childNodes as $c) dump($c, $d + 1);
}
$cases = [
    '<div class="mx-2 mb-1">  <span class="px-1 bg-blue text-white">INFO</span> The application environment is [production]. </div>',
    "<div>\n  <ul>\n    <li>One &amp; two</li>\n    <li>Three&nbsp;&lt;3</li>\n  </ul>\n</div>",
    '<p>first<p>second <b>bold</b> <i>it</i></p><br><hr/><a href="x?a=1&amp;b=2" title=\'t\'>link</a>',
    '<table border="1"><thead><tr><th>A</th><th colspan=2>B</th></tr></thead><tbody><tr><td>1</td> <td>2</td></tr></tbody></table>',
    'text <!-- note --> <code>$x = 1;</code> <pre>  keep
  spaces</pre>',
];
foreach ($cases as $html) {
    $dom = new DOMDocument;
    $dom->loadHTML('<?xml encoding="UTF-8"><!DOCTYPE html><html><body>' . trim($html) . '</body></html>', LIBXML_NOERROR | LIBXML_COMPACT | LIBXML_HTML_NODEFDTD | LIBXML_NOBLANKS | LIBXML_NOXMLDECL);
    $body = $dom->getElementsByTagName('body')->item(0);
    dump($body);
    echo $body->textContent, "|\n";
    $first = $body->firstChild;
    echo get_class($first), ' ', $first->parentNode->nodeName, ' ', $first->ownerDocument instanceof DOMDocument ? 'doc' : '-', ' ', var_export($first->previousSibling, true), "\n";
    echo count($dom->getElementsByTagName('*')), " elements\n";
}
$d = new DOMDocument;
$d->loadHTML('<div>a</div>  <span>b</span>');
dump($d->documentElement);
$e = $d->createElement('em', 'new');
$d->getElementsByTagName('div')->item(0)->appendChild($e);
echo $d->getElementsByTagName('div')->item(0)->nodeValue, "\n";
echo $d->saveHTML($d->getElementsByTagName('div')->item(0)), "\n";
$cases = ["<ul>\n<li>a</li></ul>", "<div>\n<span>a</span></div>", "<div><ul><li>a</li></ul>\n</div>", "<div><span>a</span>\n</div>",
 "<div><p>a</p>\n</div>", "<div><div>a</div>\n</div>", "<div><ul><li>a</li></ul>\nx</div>", "<ul><li>a</li>\n<li>b</li>\n</ul>",
 "<div><table><tr><td>a</td></tr></table>\n</div>", "<p><b>x</b>\n</p>", "<div>\n</div>", "<span>\n</span>", "<div><br>\n</div>", "<div><em>a</em>\n<em>b</em></div>",
 "<ul>\n</ul>", "<table>\n<tr>\n<td>a</td>\n</tr>\n</table>", "<div><ol><li>a</li></ol>\n</div>", "<div><dl><dt>a</dt></dl>\n</div>", "<div><h1>a</h1>\n</div>", "<div><pre>a</pre>\n</div>", "<div><blockquote>a</blockquote>\n</div>", "<div><form>a</form>\n</div>"];
foreach ($cases as $c) {
  $d = new DOMDocument;
  $d->loadHTML('<?xml encoding="UTF-8"><!DOCTYPE html><html><body>'.$c.'</body></html>', LIBXML_NOERROR|LIBXML_COMPACT|LIBXML_HTML_NODEFDTD|LIBXML_NOBLANKS|LIBXML_NOXMLDECL);
  echo json_encode($c), " => ", str_replace("\n", "\\n", $d->saveHTML($d->getElementsByTagName('body')->item(0))), "\n";
}
