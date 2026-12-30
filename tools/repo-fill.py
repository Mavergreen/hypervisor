# platform: host-agnostic
# usage: /usr/bin/python repo-fill.py PORTFILE UPSTREAM   (Python 2, as 10.9 has it)
# Like www.py, but a file that is not here yet is first fetched from
# UPSTREAM/PATH and kept. For tests/alpine-install.sh --record.
import BaseHTTPServer, SimpleHTTPServer, os, subprocess, sys

class Handler(SimpleHTTPServer.SimpleHTTPRequestHandler):
    def send_head(self):
        path = self.translate_path(self.path)
        if not os.path.exists(path):
            if not os.path.isdir(os.path.dirname(path)):
                os.makedirs(os.path.dirname(path))
            if subprocess.call(["curl", "-fsSL", "-o", path + ".part", sys.argv[2] + self.path]) == 0:
                os.rename(path + ".part", path)
        return SimpleHTTPServer.SimpleHTTPRequestHandler.send_head(self)

s = BaseHTTPServer.HTTPServer(("127.0.0.1", 0), Handler)
with open(sys.argv[1] + ".new", "w") as f:
    f.write("%d\n" % s.server_port)
os.rename(sys.argv[1] + ".new", sys.argv[1])
s.serve_forever()
