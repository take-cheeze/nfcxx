const http = require('_http_common');
const req = 'POST /submit?x=1 HTTP/1.1\r\nHost: example.com\r\nContent-Length: 3\r\nX-Multi: a b\r\n\r\nabc';
console.log(JSON.stringify(http.parseRequest(req)));
console.log(JSON.stringify(http.parseRequest('GARBAGE\r\n\r\n').error !== ''));
