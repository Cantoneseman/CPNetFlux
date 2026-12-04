"""Static-only loopback preview. Does not implement a real transfer API."""
import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
class Handler(SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control","no-store")
        self.send_header("X-Content-Type-Options","nosniff")
        self.send_header("Referrer-Policy","no-referrer")
        self.send_header("Content-Security-Policy","default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; object-src 'none'; base-uri 'none'")
        super().end_headers()
    def do_GET(self):
        if self.path.startswith("/api/"):
            self.send_response(503); self.send_header("Content-Type","application/json");self.end_headers()
            self.wfile.write(b'{"error":{"code":"service_unavailable","message":"Preview server has no real backend"}}')
        else: super().do_GET()
if __name__=="__main__":
    p=argparse.ArgumentParser();p.add_argument("--port",type=int,default=8765);a=p.parse_args()
    server=ThreadingHTTPServer(("127.0.0.1",a.port),partial(Handler,directory=str(Path(__file__).parent)))
    print(f"CPNetFlux static preview http://127.0.0.1:{a.port}/?mode=mock",flush=True)
    server.serve_forever()
