#!/usr/bin/env python3
"""Serve this packet on a stable loopback origin so browser autosave can resume."""
import argparse, functools, http.server, pathlib
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--port',type=int,default=8766,help='Keep this port unchanged to preserve this browser autosave origin (default8766).')
a=p.parse_args()
if not 1024<=a.port<=65535:p.error('port must be1024..65535')
root=pathlib.Path(__file__).resolve().parent
handler=functools.partial(http.server.SimpleHTTPRequestHandler,directory=str(root))
try:server=http.server.ThreadingHTTPServer(('127.0.0.1',a.port),handler)
except OSError as e:
 p.exit(1,'Could not bind127.0.0.1:%d: %s\nStop your previous packet server and retry. Changing --port changes the browser autosave origin.\n'%(a.port,e))
with server:
 print('Open http://127.0.0.1:%d/ — local files only; Control-C to stop.'%server.server_port,flush=True)
 print('Keep the same browser and port to resume local notes. Export JSON before closing.',flush=True)
 try:server.serve_forever()
 except KeyboardInterrupt:pass
