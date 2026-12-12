#!/usr/bin/env python3
"""Serve this packet on a stable loopback origin so browser autosave can resume."""
import argparse, functools, http.server, pathlib, urllib.parse
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--port',type=int,default=8766,help='Keep this port unchanged to preserve this browser autosave origin (default8766).')
a=p.parse_args()
if not 1024<=a.port<=65535:p.error('port must be1024..65535')
root=pathlib.Path(__file__).resolve().parent
class PacketHandler(http.server.SimpleHTTPRequestHandler):
 def interface_request(self):
  path=urllib.parse.urlsplit(self.path).path.lower()
  return path.endswith('/') or path.endswith(('.html','.js','.css'))
 def send_head(self):
  # Interface upgrades may preserve mtimes; never accept a cached interface
  # based on its timestamp. Audio caching remains unchanged.
  if self.interface_request():
   for header in ('If-Modified-Since','If-None-Match'):
    if header in self.headers:del self.headers[header]
  return super().send_head()
 def end_headers(self):
  if self.interface_request():
   self.send_header('Cache-Control','no-store, no-cache, must-revalidate')
   self.send_header('Pragma','no-cache')
   self.send_header('Expires','0')
  super().end_headers()
handler=functools.partial(PacketHandler,directory=str(root))
try:server=http.server.ThreadingHTTPServer(('127.0.0.1',a.port),handler)
except OSError as e:
 p.exit(1,'Could not bind127.0.0.1:%d: %s\nStop your previous packet server and retry. Changing --port changes the browser autosave origin.\n'%(a.port,e))
with server:
 print('Open http://127.0.0.1:%d/ — local files only; Control-C to stop.'%server.server_port,flush=True)
 print('Keep the same browser and port to resume local notes. Export JSON before closing.',flush=True)
 try:server.serve_forever()
 except KeyboardInterrupt:pass
