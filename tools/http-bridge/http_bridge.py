#!/usr/bin/env python3
"""CNET HTTP bridge (doc/spec_NET_http.md).

The bridge is one node on a CNET UDP segment. A CPT32 client opens an L3P
stream (doc/spec_NET_L3P.md §6, tools/l3p/l3p.py) to socket 80 and sends an
HTTP/1.0 request with an absolute URL; the bridge makes the HTTP or HTTPS
request itself (TLS, redirects, gzip and chunked decoding, text converted
to UTF-8) and answers with one plain HTTP/1.0 response, then FIN.

    python tools/http-bridge/http_bridge.py --bind 127.0.0.1:32041 \\
        --peer 127.0.0.1:32032 --net 1 --allow '*.example.org'

Nothing is reachable until --allow (or --allow-any) says so.
"""
import argparse
import http.client
import queue
import re
import socket
import ssl
import sys
import threading
import time
import urllib.parse
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'l3p'))
sys.path.insert(0, str(HERE.parent / 'cnet-bridge'))
import l3p  # noqa: E402
from l3p import Segment, Node, parse_hostport, log  # noqa: E402
from cnet_bridge import allowed, Stream, Aborted  # noqa: E402

BRIDGE_SOCKET = 80
BRIDGE_NODE = 0xFF04
MAX_HEAD = 8192
MAX_URL = 2048
MAX_REQUEST_BODY = 65536
HEAD_WAIT = 30.0
MAX_REDIRECTS = 5
USER_AGENT = 'CPT32-HTTP-Bridge/1'
FORWARD_REQUEST = ('accept', 'accept-language', 'content-type', 'referer', 'if-modified-since',
                   'if-none-match', 'user-agent')
FORWARD_RESPONSE = ('content-language', 'last-modified', 'etag')
REASONS = {200: 'OK', 400: 'Bad Request', 403: 'Forbidden', 413: 'Payload Too Large', 502: 'Bad Gateway',
           504: 'Gateway Timeout'}


class BadRequest(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status
        self.message = message


class Config:
    def __init__(self, allow=(), allow_any=False, max_body=1 << 20, timeout=15.0, ssl_context=None):
        self.allow = list(allow)
        self.allow_any = allow_any
        self.max_body = max_body
        self.timeout = timeout
        self.ssl_context = ssl_context

    def permits(self, host, port):
        return self.allow_any or allowed(self.allow, host, port)


def make_ssl_context(cafile=None):
    """The context for https:// targets: the system trust store, plus the certifi bundle when the package
    is installed (a Windows trust store often lacks roots it has not fetched yet), plus --cafile. The
    certificate is always verified."""
    context = ssl.create_default_context()
    try:
        import certifi
        context.load_verify_locations(certifi.where())
    except ImportError:
        pass
    if cafile:
        context.load_verify_locations(str(cafile))
    return context


# ---- request parsing (§4) ----

def parse_request(head):
    """head: the bytes before the empty line. Returns (method, url, headers {lower: value})."""
    try:
        text = head.decode('utf-8')
    except UnicodeDecodeError:
        raise BadRequest(400, 'the request is not UTF-8')
    lines = text.replace('\r\n', '\n').replace('\r', '\n').split('\n')
    parts = lines[0].split(' ')
    if len(parts) != 3 or not parts[2].startswith('HTTP/1.'):
        raise BadRequest(400, 'expected: METHOD URL HTTP/1.0')
    method, url = parts[0], parts[1]
    if method not in ('GET', 'HEAD', 'POST'):
        raise BadRequest(400, f'method {method} is not supported')
    if len(url.encode('utf-8')) > MAX_URL:
        raise BadRequest(400, 'the URL is too long')
    split_url(url)
    headers = {}
    for line in lines[1:]:
        if not line:
            continue
        name, sep, value = line.partition(':')
        if not sep or not name or any(c in name for c in ' \t'):
            raise BadRequest(400, 'bad header line')
        headers[name.strip().lower()] = value.strip()
    return method, url, headers


def split_url(url):
    """(scheme, host, port, target) for an absolute http(s) URL, or BadRequest."""
    try:
        parsed = urllib.parse.urlsplit(url)
        port = parsed.port
    except ValueError:
        raise BadRequest(400, 'bad URL')
    if parsed.scheme not in ('http', 'https') or not parsed.hostname:
        raise BadRequest(400, 'expected an absolute http:// or https:// URL')
    if any(c in url for c in ' \t\r\n'):
        raise BadRequest(400, 'bad URL')
    if port is None:
        port = 443 if parsed.scheme == 'https' else 80
    target = parsed.path or '/'
    if parsed.query:
        target += '?' + parsed.query
    return parsed.scheme, parsed.hostname, port, target


# ---- fetching (§1, §5) ----

class Response:
    def __init__(self, status, headers=(), body=b'', reason=None):
        self.status = status
        self.headers = list(headers)   # [(name, value)]
        self.body = body
        self.reason = reason or REASONS.get(status, 'Status')

    def encode(self):
        lines = [f'HTTP/1.0 {self.status} {self.reason}']
        lines += [f'{n}: {v}' for n, v in self.headers]
        return ('\r\n'.join(lines) + '\r\n\r\n').encode('utf-8') + self.body


def error_response(status, message):
    body = (message + '\n').encode('utf-8')
    return Response(status, [('Content-Type', 'text/plain; charset=utf-8'), ('Content-Length', str(len(body))),
                             ('Connection', 'close')], body)


META_CHARSET = re.compile(rb'<meta[^>]+?charset\s*=\s*["\']?\s*([A-Za-z0-9_.:-]+)', re.I)
CT_CHARSET = re.compile(r'charset\s*=\s*"?([A-Za-z0-9_.:-]+)', re.I)


def known_codec(name):
    import codecs
    try:
        return codecs.lookup(name).name
    except LookupError:
        return None


def to_utf8(body, content_type):
    """The body of a text/* response converted to UTF-8 (§5)."""
    name = None
    match = CT_CHARSET.search(content_type)
    if match:
        name = known_codec(match.group(1))
    if name is None and 'html' in content_type.lower():
        match = META_CHARSET.search(body[:2048])
        if match:
            name = known_codec(match.group(1).decode('ascii'))
    if name is None:
        try:
            return body.decode('utf-8').encode('utf-8')
        except UnicodeDecodeError:
            name = 'cp1252'
    if name == 'utf-8':
        return body.decode('utf-8', 'replace').encode('utf-8')
    return body.decode(name, 'replace').encode('utf-8')


def decompress(body, encoding):
    encoding = encoding.lower().strip()
    if encoding in ('', 'identity'):
        return body
    if encoding in ('gzip', 'x-gzip'):
        return zlib.decompressobj(31).decompress(body)
    if encoding == 'deflate':
        try:
            return zlib.decompressobj(15).decompress(body)
        except zlib.error:
            return zlib.decompressobj(-15).decompress(body)
    raise ValueError(f'unsupported Content-Encoding {encoding}')


def read_limited(response, limit):
    """Reads at most limit + 1 bytes of the (still encoded) body."""
    chunks, total = [], 0
    while total <= limit:
        chunk = response.read(min(65536, limit + 1 - total))
        if not chunk:
            break
        chunks.append(chunk)
        total += len(chunk)
    return b''.join(chunks)


def fetch(method, url, headers, body, config):
    """Makes the request for the client and returns a Response (never raises)."""
    out_headers = {name.title(): headers[name] for name in FORWARD_REQUEST if name in headers}
    out_headers.setdefault('User-Agent', USER_AGENT)
    out_headers['Accept-Encoding'] = 'gzip, deflate'
    out_headers['Connection'] = 'close'
    try:
        for hop in range(MAX_REDIRECTS + 1):
            scheme, host, port, target = split_url(url)
            if not config.permits(host, port):
                log(f'refused {url} (not allowed)')
                return error_response(403, f'{host}:{port} is not allowed by the bridge')
            if scheme == 'https':
                context = config.ssl_context or ssl.create_default_context()
                conn = http.client.HTTPSConnection(host, port, timeout=config.timeout, context=context)
            else:
                conn = http.client.HTTPConnection(host, port, timeout=config.timeout)
            try:
                send = dict(out_headers)
                if body is not None:
                    send['Content-Length'] = str(len(body))
                conn.request(method, target, body=body, headers=send)
                response = conn.getresponse()
                status = response.status
                location = response.getheader('Location')
                if status in (301, 302, 303, 307, 308) and location:
                    response.read(0)
                    new_url = urllib.parse.urljoin(url, location).split('#')[0]
                    if split_url_ok(new_url):
                        if hop == MAX_REDIRECTS:
                            return error_response(502, 'too many redirects')
                        if status in (301, 302, 303) and method == 'POST':
                            method, body = 'GET', None
                            out_headers.pop('Content-Type', None)
                        url = new_url
                        continue
                return build_response(method, url, response, config)
            finally:
                conn.close()
        return error_response(502, 'too many redirects')
    except BadRequest as error:
        return error_response(error.status, error.message)
    except (socket.timeout, TimeoutError):
        return error_response(504, 'the server did not answer in time')
    except ssl.SSLError as error:
        detail = getattr(error, 'verify_message', None)  # e.g. "certificate has expired"
        return error_response(502, f'TLS error: {error.reason or error}' + (f' ({detail})' if detail else ''))
    except (OSError, http.client.HTTPException, ValueError, zlib.error) as error:
        return error_response(502, f'{getattr(error, "strerror", None) or error}')


def split_url_ok(url):
    try:
        split_url(url)
        return True
    except BadRequest:
        return False


def build_response(method, url, response, config):
    content_type = response.getheader('Content-Type') or 'application/octet-stream'
    headers = []
    truncated = False
    body = b''
    if method != 'HEAD' and response.status not in (204, 304) and not 100 <= response.status < 200:
        raw = read_limited(response, config.max_body)
        encoding = response.getheader('Content-Encoding') or ''
        if len(raw) > config.max_body:
            raw = raw[:config.max_body]
            truncated = True
        try:
            body = decompress(raw, encoding)
        except (zlib.error, ValueError):
            if truncated:   # a cut compressed stream: keep what inflates
                body = zlib.decompressobj(31).decompress(raw) if encoding.lower() in ('gzip', 'x-gzip') else b''
            else:
                raise
        if len(body) > config.max_body:
            body = body[:config.max_body]
            truncated = True
        if content_type.lower().startswith('text/'):
            body = to_utf8(body, content_type)
            base = content_type.split(';')[0].strip()
            content_type = f'{base}; charset=utf-8'
    if method == 'HEAD':
        length = response.getheader('Content-Length') or '0'
    else:
        length = str(len(body))
    headers.append(('Content-Type', content_type))
    headers.append(('Content-Length', length))
    headers.append(('Content-Location', url))
    for name in FORWARD_RESPONSE:
        value = response.getheader(name)
        if value:
            headers.append((name.title(), value))
    if response.status in (300, 301, 302, 303, 307, 308) and response.getheader('Location'):
        headers.append(('Location', response.getheader('Location')))
    if truncated:
        headers.append(('X-Bridge-Truncated', '1'))
    headers.append(('Connection', 'close'))
    return Response(response.status, headers, body, response.reason or None)


# ---- the bridge ----

class Bridge:
    """Accepts L3P streams on socket 80 and answers one request per stream."""

    def __init__(self, node, config, max_sessions=8):
        self.node = node
        self.config = config
        self.endpoint = l3p.Endpoint(node, BRIDGE_SOCKET, max_assocs=max_sessions)
        self.endpoint.listen(l3p.KIND_STREAM, self)

    def close(self):
        self.endpoint.close()

    def on_open(self, assoc):
        threading.Thread(target=self.serve, args=(assoc,), name=f'http {assoc.name}', daemon=True).start()

    def read_request(self, stream):
        """(head bytes, body bytes already received) once the empty line has arrived."""
        data = bytearray()
        deadline = time.monotonic() + HEAD_WAIT
        while True:
            for sep in (b'\r\n\r\n', b'\n\n', b'\r\n\n', b'\n\r\n'):
                end = data.find(sep)
                if end >= 0:
                    return bytes(data[:end]), bytes(data[end + len(sep):])
            if len(data) > MAX_HEAD:
                raise BadRequest(400, 'the request head is too long')
            left = deadline - time.monotonic()
            if left <= 0:
                raise Aborted('request head timed out')
            try:
                chunk = stream.read(timeout=left)
            except queue.Empty:
                continue
            if not chunk:
                raise Aborted('the client closed before the end of the request head')
            data += chunk

    def read_body(self, stream, headers, have):
        length_text = headers.get('content-length')
        if length_text is None:
            return None
        if not length_text.isdigit():
            raise BadRequest(400, 'bad Content-Length')
        length = int(length_text)
        if length > MAX_REQUEST_BODY:
            raise BadRequest(413, 'the request body is too large')
        body = bytearray(have[:length])
        deadline = time.monotonic() + HEAD_WAIT
        while len(body) < length:
            left = deadline - time.monotonic()
            if left <= 0:
                raise Aborted('request body timed out')
            try:
                chunk = stream.read(timeout=left)
            except queue.Empty:
                continue
            if not chunk:
                raise BadRequest(400, 'the body is shorter than Content-Length')
            body += chunk[:length - len(body)]
        return bytes(body)

    def serve(self, assoc):
        stream = Stream(assoc)
        try:
            try:
                head, have = self.read_request(stream)
                method, url, headers = parse_request(head)
                body = self.read_body(stream, headers, have) if method == 'POST' else None
                if method == 'POST' and body is None:
                    raise BadRequest(400, 'POST needs Content-Length')
                log(assoc.name, method, url)
                reply = fetch(method, url, headers, body, self.config)
            except BadRequest as error:
                reply = error_response(error.status, error.message)
            log(assoc.name, '->', reply.status, len(reply.body), 'bytes')
            stream.write(reply.encode())
            stream.close_write()
        except Aborted as error:
            log(assoc.name, 'aborted:', error)
        except Exception as error:  # a bug must not leave the client waiting
            log(assoc.name, 'error:', repr(error))
            stream.abort(f'bridge error: {error}')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--bind', default='0.0.0.0:32032', help='UDP address of the segment (HOST:PORT)')
    parser.add_argument('--multicast', help='multicast group of the segment (GROUP:PORT)')
    parser.add_argument('--peer', action='append', default=[], help='unicast peer (HOST:PORT), repeatable')
    parser.add_argument('--segment-id', type=lambda t: int(t, 0), default=0)
    parser.add_argument('--net', type=l3p.parse_node, default=0, help='network number of the segment (hex, or decimal with a leading !)')
    parser.add_argument('--node', type=l3p.parse_node, default=BRIDGE_NODE,
                        help='bridge node number: hex, or decimal with a leading ! (default FF04)')
    parser.add_argument('--allow', action='append', default=[],
                        help='permitted target: HOST, HOST:PORT, wildcards allowed; repeatable')
    parser.add_argument('--allow-any', action='store_true', help='permit every target')
    parser.add_argument('--max-sessions', type=int, default=8)
    parser.add_argument('--max-body', type=int, default=1 << 20, help='largest response body in bytes (default 1 MiB)')
    parser.add_argument('--cafile', type=Path, help='extra CA certificates (PEM) to trust for https://')
    parser.add_argument('--timeout', type=float, default=15.0, help='seconds to wait for the server (default 15)')
    args = parser.parse_args(argv)
    if not 0 <= args.net <= 0xFFFE or not 1 <= args.node <= 0xFFFE:
        parser.error('--net or --node out of range')
    if not args.allow and not args.allow_any:
        log('warning: no --allow given; every request will be refused')
    segment = Segment(parse_hostport(args.bind), args.segment_id,
                      parse_hostport(args.multicast) if args.multicast else None,
                      [parse_hostport(p) for p in args.peer])
    node = Node(segment, args.net, args.node)
    bridge = Bridge(node, Config(args.allow, args.allow_any, args.max_body, args.timeout, make_ssl_context(args.cafile)), args.max_sessions)
    segment.start()
    log(f'CNET HTTP bridge {l3p.format_addr(args.net, args.node)} socket {BRIDGE_SOCKET} on UDP port {segment.port}')
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        pass
    finally:
        bridge.close()
        segment.close()


if __name__ == '__main__':
    main()
