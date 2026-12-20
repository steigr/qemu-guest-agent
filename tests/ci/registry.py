"""A stand-in for Forgejo's generic package registry, as ci/publish-package.sh uses it.

    GET    /api/packages/<owner>/generic/<pkg>/<ver>/<file>   200 and the bytes, or 404
    PUT    /api/packages/<owner>/generic/<pkg>/<ver>/<file>   201, or 409 when the file is there
    DELETE /api/packages/<owner>/generic/<pkg>/<ver>[/<file>] 204, or 404
    POST   /api/v1/packages/<owner>/generic/<pkg>/-/link/<repo>  201
    GET    /quit                                               ends the server

Every request needs an Authorization header. Usage: registry.py <port file>; it writes the
port it listens on there and serves until killed.
"""
import http.server
import sys
import threading

store = {}  # (pkg, ver) -> {file: bytes}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def parts(self):
        p = self.path.split("/")
        # ['', 'api', 'packages', owner, 'generic', pkg, ver, file?]
        if p[1:3] != ["api", "packages"] or len(p) < 7 or p[4] != "generic":
            return None
        return p[5], p[6], (p[7] if len(p) > 7 else None)

    def reply(self, code, body=b""):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def authorized(self):
        if not self.headers.get("Authorization"):
            self.reply(401)
            return False
        return True

    def do_GET(self):
        if self.path == "/quit":
            self.reply(200)
            threading.Thread(target=self.server.shutdown).start()
            return
        if not self.authorized():
            return
        p = self.parts()
        if not p or p[2] is None or p[2] not in store.get(p[:2], {}):
            return self.reply(404)
        self.reply(200, store[p[:2]][p[2]])

    def do_PUT(self):
        if not self.authorized():
            return
        p = self.parts()
        data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        files = store.setdefault(p[:2], {})
        if p[2] in files:
            return self.reply(409, b"package file already exists")
        files[p[2]] = data
        self.reply(201)

    def do_DELETE(self):
        if not self.authorized():
            return
        p = self.parts()
        if p[2] is None:
            return self.reply(204 if store.pop(p[:2], None) is not None else 404)
        files = store.get(p[:2], {})
        self.reply(204 if files.pop(p[2], None) is not None else 404)

    def do_POST(self):
        if not self.authorized():
            return
        self.reply(201)


server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(sys.argv[1], "w") as f:
    f.write(str(server.server_address[1]))
server.serve_forever()
