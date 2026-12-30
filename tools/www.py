# platform: host-agnostic
# usage: /usr/bin/python www.py PORTFILE   (Python 2, as 10.9 has it)
# Serves the current directory to this machine only, on a free port, whose
# number goes to PORTFILE. QEMU's user networking shows it to a guest as
# http://10.0.2.2:PORT/.
import BaseHTTPServer, SimpleHTTPServer, os, sys
s = BaseHTTPServer.HTTPServer(("127.0.0.1", 0), SimpleHTTPServer.SimpleHTTPRequestHandler)
with open(sys.argv[1] + ".new", "w") as f:
    f.write("%d\n" % s.server_port)
os.rename(sys.argv[1] + ".new", sys.argv[1])
s.serve_forever()
