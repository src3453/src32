#!/usr/bin/env python3
"""A standalone GUI for SLINK (doc/spec_SLINK.md): it runs slinkd itself.

    python tools/slink-gui/server.py                  # opens the browser
    python tools/slink-gui/server.py --port COM5      # and connects at once

Everything is bound to 127.0.0.1. The API wants the token that is made at every
start and handed to the page in the URL fragment (spec §11.4), and refuses other
origins and Host names.
"""
import argparse
import asyncio
import contextlib
import json
from pathlib import Path
import secrets
import sys
import webbrowser

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from fastapi import Depends, FastAPI, Header, HTTPException, Query, Request, WebSocket, WebSocketDisconnect  # noqa: E402
from fastapi.responses import HTMLResponse, JSONResponse, Response  # noqa: E402
from fastapi.staticfiles import StaticFiles  # noqa: E402
from pydantic import BaseModel  # noqa: E402
import uvicorn  # noqa: E402

import bridge  # noqa: E402
from manager import DEFAULTS, Manager, NotRunning  # noqa: E402
import slinkfs  # noqa: E402
import slinkinput  # noqa: E402

DIST = HERE / 'web' / 'dist'
MAX_UPLOAD = 16 * 1024 * 1024
WS_REFUSED = 1008


class Config(BaseModel):
    port: str
    baud: int = DEFAULTS['baud']
    slink: bool = DEFAULTS['slink']
    no_time: bool = DEFAULTS['no_time']
    term: int = DEFAULTS['term']
    aux: int = DEFAULTS['aux']
    api: int = DEFAULTS['api']
    input: int = DEFAULTS['input']
    peer: list[str] = []
    multicast: str = ''
    bind: str = DEFAULTS['bind']
    segment_id: int = 0
    net: str = '0'
    node: str = ''
    log_file: str = ''


class Entry(BaseModel):
    path: str


class Rename(BaseModel):
    old: str
    new: str


def serial_ports():
    try:
        from serial.tools import list_ports
    except ImportError:
        return []
    return [{'device': p.device, 'description': p.description} for p in sorted(list_ports.comports())]


def create_app(manager, token, port, dev_origins=()):
    files = bridge.Files(manager)
    hosts = {f'127.0.0.1:{port}', f'localhost:{port}'}
    origins = {f'http://{host}' for host in hosts} | set(dev_origins)

    @contextlib.asynccontextmanager
    async def lifespan(_):
        yield
        await asyncio.to_thread(manager.stop)  # the board goes back to legacy mode

    app = FastAPI(title='SLINK GUI', docs_url=None, redoc_url=None, openapi_url=None, lifespan=lifespan)

    def local(headers):
        origin = headers.get('origin')
        return headers.get('host') in hosts and (origin is None or origin in origins)

    @app.middleware('http')
    async def only_local(request: Request, call_next):
        if not local(request.headers):
            return JSONResponse({'detail': 'このオリジンからは使えません'}, status_code=403)
        response = await call_next(request)
        response.headers['X-Frame-Options'] = 'DENY'
        response.headers['Cache-Control'] = 'no-store'
        return response

    def authorized(x_slink_token: str = Header('')):
        if not secrets.compare_digest(x_slink_token.encode(), token.encode()):
            raise HTTPException(401, 'トークンが違います。サーバーが表示した URL を開いてください')

    def failure(status):
        async def handler(_, error):
            return JSONResponse({'detail': str(error)}, status_code=status)
        return handler

    app.add_exception_handler(NotRunning, failure(409))
    app.add_exception_handler(ValueError, failure(400))
    app.add_exception_handler(slinkfs.FsError, failure(400))
    app.add_exception_handler(OSError, failure(502))  # the line, a port, the file server
    app.add_exception_handler(RuntimeError, failure(500))

    guard = [Depends(authorized)]

    # -- the daemon --

    @app.get('/api/status', dependencies=guard)
    def status():
        return manager.status()

    @app.get('/api/ports', dependencies=guard)
    def ports():
        return serial_ports()

    @app.post('/api/daemon/start', dependencies=guard)
    def start(config: Config):
        manager.start(config.model_dump())
        return manager.status()

    @app.post('/api/daemon/restart', dependencies=guard)
    def restart(config: Config):
        manager.restart(config.model_dump())
        return manager.status()

    @app.post('/api/daemon/stop', dependencies=guard)
    def stop():
        manager.stop()
        return manager.status()

    @app.post('/api/daemon/switch', dependencies=guard)
    def switch():
        manager.switch()
        return manager.status()

    # -- files --

    @app.get('/api/files', dependencies=guard)
    def listing(path: str = '/'):
        with files.client() as client:
            entries = client.listdir(path)
        return sorted(({'name': name, 'dir': stat['kind'] == slinkfs.DIR, 'size': stat['size']}
                       for name, stat in entries), key=lambda e: (not e['dir'], e['name'].lower()))

    @app.get('/api/files/content', dependencies=guard)
    def download(path: str):
        with files.client() as client:
            data = client.read_file(path)
        return Response(data, media_type='application/octet-stream')

    def write(path, data):
        with files.client() as client:
            client.write_file(path, data)

    @app.put('/api/files/content', dependencies=guard)
    async def upload(request: Request, path: str = Query()):
        data = bytearray()
        async for chunk in request.stream():
            data += chunk
            if len(data) > MAX_UPLOAD:
                raise HTTPException(413, f'ファイルは {MAX_UPLOAD >> 20} MiB までです')
        await asyncio.to_thread(write, path, bytes(data))
        return {'size': len(data)}

    @app.post('/api/files/mkdir', dependencies=guard)
    def mkdir(entry: Entry):
        with files.client() as client:
            client.mkdir(entry.path)
        return {}

    @app.post('/api/files/rename', dependencies=guard)
    def rename(change: Rename):
        with files.client() as client:
            client.rename(change.old, change.new)
        return {}

    @app.delete('/api/files', dependencies=guard)
    def remove(path: str, directory: bool = False):
        if not slinkfs.split_path(path):
            raise ValueError('ルートは削除できません')
        with files.client() as client:
            client.remove(path, directory)
        return {}

    # -- websockets --
    # A browser cannot set headers on a websocket, so the token is the first message.

    async def accept(socket):
        if not local(socket.headers):
            await socket.close(WS_REFUSED)
            return False
        await socket.accept()
        try:
            first = await asyncio.wait_for(socket.receive_text(), 5)
        except (asyncio.TimeoutError, KeyError, WebSocketDisconnect):
            first = ''
        if not secrets.compare_digest(first.encode(), token.encode()):
            with contextlib.suppress(RuntimeError, WebSocketDisconnect):
                await socket.close(WS_REFUSED, 'bad token')
            return False
        return True

    async def until_first(*coroutines):
        tasks = [asyncio.create_task(c) for c in coroutines]
        done, pending = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        for task in pending:
            task.cancel()
        await asyncio.gather(*pending, return_exceptions=True)
        for task in done:
            error = task.exception()
            if error and not isinstance(error, (OSError, WebSocketDisconnect, RuntimeError)):
                raise error

    @app.websocket('/ws/events')
    async def events(socket: WebSocket):
        if not await accept(socket):
            return

        async def send():
            number = 0
            previous = None
            while True:
                lines = manager.journal.after(number)
                status = manager.status()
                traffic = {name: list(counts) for name, counts in manager.traffic.items()}
                if lines or (status, traffic) != previous:
                    if lines:
                        number = lines[-1]['n']
                    previous = status, traffic
                    await socket.send_json({'status': status, 'logs': lines, 'traffic': traffic})
                await asyncio.sleep(0.1)  # the lamps stay lit longer than this

        async def receive():
            while True:
                await socket.receive_text()

        await until_first(send(), receive())

    @app.websocket('/ws/stream/{name}')
    async def stream(socket: WebSocket, name: str):
        """Raw bytes of slinkd's terminal or AUX port."""
        if name not in ('term', 'aux') or not await accept(socket):
            return
        try:
            reader, writer = await asyncio.open_connection('127.0.0.1', manager.ports()[name])
        except (NotRunning, OSError) as error:
            await socket.close(1011, str(error)[:120])
            return

        async def from_board():
            while data := await reader.read(4096):
                await socket.send_bytes(data)

        async def to_board():
            while True:
                writer.write(await socket.receive_bytes())
                await writer.drain()

        try:
            await until_first(from_board(), to_board())
        finally:
            writer.close()
            with contextlib.suppress(RuntimeError, WebSocketDisconnect):
                await socket.close()

    @app.websocket('/ws/input')
    async def keyboard(socket: WebSocket):
        if not await accept(socket):
            return
        client = None
        try:
            manager.require(slink_mode=True)
            client = await asyncio.to_thread(
                slinkinput.InputClient, manager.ports()['input'], None, manager.token_file, 5.0)
            await socket.send_text('ready')
            encoder = bridge.InputEncoder()
            while True:
                for message in encoder.encode(json.loads(await socket.receive_text())):
                    await asyncio.to_thread(client.send, message)
        except WebSocketDisconnect:
            pass
        except (NotRunning, OSError, ValueError) as error:
            with contextlib.suppress(RuntimeError, WebSocketDisconnect):
                await socket.close(1011, str(error).encode()[:120].decode('utf-8', 'ignore'))
        finally:
            if client:
                client.close()  # slinkd releases every held key

    # -- the page --

    if (DIST / 'index.html').is_file():
        app.mount('/', StaticFiles(directory=DIST, html=True))
    else:
        @app.get('/', response_class=HTMLResponse)
        def unbuilt():
            return ('<meta charset="utf-8"><p>画面が未ビルドです。<code>tools/slink-gui/web</code> で '
                    '<code>npm install</code> と <code>npm run build</code> を実行して、サーバーを再起動してください。</p>')

    return app


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--http', type=int, default=8760, help='port of the GUI (127.0.0.1)')
    p.add_argument('--port', help='connect at once: serial port, or tcp:HOST:PORT for the emulator')
    p.add_argument('--no-browser', action='store_true')
    p.add_argument('--dev', action='store_true', help="also accept the Vite dev server's origin")
    args = p.parse_args(argv)

    manager = Manager()
    token = secrets.token_urlsafe(24)
    dev = ('http://localhost:5173', 'http://127.0.0.1:5173') if args.dev else ()
    app = create_app(manager, token, args.http, dev)
    url = f'http://127.0.0.1:{args.http}/#token={token}'
    print(f'SLINK GUI: {url}', flush=True)
    if args.dev:
        print(f'Vite dev: http://127.0.0.1:5173/#token={token}', flush=True)
    if args.port:
        try:
            manager.start({'port': args.port})
        except Exception as error:  # noqa: BLE001 - the page shows it too
            print(f'slink-gui: {error}', file=sys.stderr)
    server = uvicorn.Server(uvicorn.Config(app, host='127.0.0.1', port=args.http, log_level='warning',
                                           timeout_graceful_shutdown=2))
    if not args.no_browser:
        async def serve():
            task = asyncio.create_task(server.serve())
            while not server.started and not task.done():
                await asyncio.sleep(0.05)
            if server.started:
                webbrowser.open(url)
            await task
    else:
        serve = server.serve
    try:
        asyncio.run(serve())
    except KeyboardInterrupt:
        pass
    finally:
        manager.stop()


if __name__ == '__main__':
    main()
