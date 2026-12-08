import http.server
import ssl
import sys


class Handler(http.server.BaseHTTPRequestHandler):
    def respond(self, status, body, headers=()):
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/redirect":
            self.respond(302, b"", [("Location", "/data")])
        elif self.path == "/data":
            self.respond(200, b"TLS reply", [("Content-Type", "text/plain")])
        else:
            self.send_error(404)

    def do_POST(self):
        data = self.rfile.read(int(self.headers["Content-Length"]))
        self.respond(200, self.headers["X-Curl-Test"].encode() + b":" + data)

    do_PUT = do_POST


server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(sys.argv[1], sys.argv[2])
server.socket = context.wrap_socket(server.socket, server_side=True)
print(server.server_port, flush=True)
server.serve_forever()
