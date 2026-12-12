#!/usr/bin/env python3
import http.server, pathlib, functools
root=pathlib.Path(__file__).resolve().parent
handler=functools.partial(http.server.SimpleHTTPRequestHandler,directory=str(root))
with http.server.ThreadingHTTPServer(('127.0.0.1',0),handler) as server:
 print('Open http://127.0.0.1:%d/ — local files only; Control-C to stop.'%server.server_port,flush=True)
 try:server.serve_forever()
 except KeyboardInterrupt:pass
