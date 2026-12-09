#!/usr/bin/env python3
"""Serve web/www (application/wasm for .wasm) at http://localhost:8000/."""

import functools
import http.server
import pathlib
import socketserver

HERE = pathlib.Path(__file__).resolve().parent
WWW = HERE / "www"
PORT = 8000


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".wasm": "application/wasm",
        ".js": "text/javascript",
        ".mjs": "text/javascript",
    }


def main() -> None:
    handler = functools.partial(Handler, directory=str(WWW))
    with socketserver.TCPServer(("127.0.0.1", PORT), handler) as server:
        print(f"http://127.0.0.1:{PORT}/")
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
