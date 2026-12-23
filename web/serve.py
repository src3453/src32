#!/usr/bin/env python3
"""Serve web/www (application/wasm for .wasm) at http://localhost:8000/."""

import functools
import http.server
import pathlib

HERE = pathlib.Path(__file__).resolve().parent
WWW = HERE / "www"
PORT = 8000


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".wasm": "application/wasm",
        ".js": "text/javascript",
        ".mjs": "text/javascript",
        ".wgsl": "text/plain; charset=utf-8",
    }

    def translate_path(self, path: str) -> str:
        # The browser tests live beside www.
        if path.startswith("/tests/"):
            self.directory = str(HERE)
        return super().translate_path(path)

    def end_headers(self) -> None:
        # SharedArrayBuffer, which the WebGPU back end waits on, needs these.
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()


def main() -> None:
    handler = functools.partial(Handler, directory=str(WWW))
    with http.server.ThreadingHTTPServer(("127.0.0.1", PORT), handler) as server:
        print(f"http://127.0.0.1:{PORT}/")
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
