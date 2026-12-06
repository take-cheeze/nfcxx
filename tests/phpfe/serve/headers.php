<?php
setcookie("a", "b c", ["expires" => 1000, "path" => "/", "httponly" => true, "samesite" => "Lax"]);
setcookie("z");
setcookie("y", "v", 2000, "/p", "ex.com", true, true);
setrawcookie("r", "a%b");
header("X-A: 1");
header("X-A: 2", false);
header("x-b: 3");
header("X-B: 4");
$l1 = headers_list();
header_remove("x-a");
$c1 = http_response_code();
switch ($_GET['case'] ?? '') {
  case 'redirect': header("Location: /elsewhere"); break;
  case 'created': http_response_code(201); header("Location: /new"); break;
  case 'status': header("HTTP/1.0 404 Nope"); break;
  case 'code': header("X-C: 1", true, 418); break;
  case 'type': header("content-TYPE: text/plain"); header("Content-Type: application/json", false); break;
  case 'json': header("Content-Type: application/json"); echo json_encode(['ok' => true]); exit;
  case 'exit': echo "bye"; exit(3);
  case 'late': echo "x"; header("X-Late: 1"); var_dump(headers_sent(), http_response_code(500)); break;
  case 'throw': throw new RuntimeException("boom");
  case 'clear': header_remove(); break;
}
var_dump($l1, headers_list(), $c1, http_response_code());
