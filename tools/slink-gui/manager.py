"""The slinkd daemon that the GUI owns.

``slinkd.Daemon`` runs on a thread of this process. The GUI uses it the way any
other host tool does, through its 127.0.0.1 ports, so slinkfs.py and
slinkinput.py keep working beside the GUI. From the daemon object itself only
its state is read.
"""
import collections
from pathlib import Path
import sys
import threading
import time

SLINK = Path(__file__).resolve().parent.parent / 'slink'
sys.path.insert(0, str(SLINK))
import slink  # noqa: E402
import slinkd  # noqa: E402

CHANNEL_NAMES = ('LINK', 'CONSOLE', 'LOG', 'CNET', 'MONITOR', 'FILE', 'AUX', 'PERIPH')
ROLE_NAMES = {slink.ROLE_BIOS: 'BIOS', slink.ROLE_FOUNDATION: 'Foundation'}
LOG_LINES = 2000
# The serial line itself (both modes), then SLINK's channels.
LAMPS = ('UART', *CHANNEL_NAMES)
DEFAULTS = {
    'port': '', 'baud': 3_000_000, 'slink': True, 'no_time': False,
    'term': 5760, 'aux': 5761, 'api': 5762, 'input': 5763,
    'peer': [], 'multicast': '', 'bind': '0.0.0.0:32032', 'segment_id': 0, 'net': '0', 'node': '',
    'log_file': '',
}


class NotRunning(Exception):
    pass


class Journal:
    """The newest log lines, numbered so a reader can ask for what is new."""

    def __init__(self, size=LOG_LINES):
        self.lines = collections.deque(maxlen=size)
        self.number = 0
        self.lock = threading.Lock()

    def add(self, source, text):
        with self.lock:
            self.number += 1
            self.lines.append({'n': self.number, 'time': time.strftime('%H:%M:%S'), 'source': source, 'text': text})

    def last(self):
        with self.lock:
            return self.lines[-1] if self.lines else None

    def after(self, number):
        with self.lock:
            return [line for line in self.lines if line['n'] > number]


def arguments(config):
    """slinkd's command line for a GUI configuration."""
    config = DEFAULTS | config
    if not config['port']:
        raise ValueError('ポートを指定してください')
    # --name=value: a value that starts with "-" stays a value.
    argv = [f'--{name.replace("_", "-")}={config[name]}'
            for name in ('port', 'baud', 'term', 'aux', 'api', 'input', 'bind', 'segment_id', 'net')]
    argv += [f'--peer={peer}' for peer in config['peer'] if peer]
    for name in ('multicast', 'node', 'log_file'):
        if config[name]:
            argv.append(f'--{name.replace("_", "-")}={config[name]}')
    argv += [f'--{name.replace("_", "-")}' for name in ('slink', 'no_time') if config[name]]
    return argv


class Manager:
    def __init__(self, token_file=slinkd.DEFAULT_TOKEN):
        self.token_file = Path(token_file)
        self.journal = Journal()
        self.lock = threading.RLock()  # start and stop
        self.daemon = None
        self.thread = None
        self.config = dict(DEFAULTS)
        self.error = ''
        self.started = 0.0
        self.stopping = False
        self.traffic = self._no_traffic()
        slinkd.log = self._daemon_log

    def _daemon_log(self, *args):
        text = ' '.join(map(str, args))
        last = self.journal.last()
        if last and (last['source'], last['text']) == ('slinkd', text):
            return  # slinkd repeats itself while the board does not answer
        self.journal.add('slinkd', text)
        print(time.strftime('%H:%M:%S'), text, file=sys.stderr, flush=True)

    @property
    def running(self):
        return bool(self.thread and self.thread.is_alive())

    def start(self, config):
        with self.lock:
            if self.running:
                raise ValueError('slinkd は起動中です')
            self.config = DEFAULTS | config
            argv = arguments(config) + [f'--token-file={self.token_file}']
            self.error = ''
            try:
                try:
                    daemon = slinkd.Daemon(slinkd.parser().parse_args(argv))
                except SystemExit:  # argparse or l3p refused a value
                    raise ValueError('設定値が不正です') from None
            except Exception as error:
                self.error = str(error)
                self.journal.add('gui', f'起動できません: {error}')
                raise
            self._observe(daemon)
            self.daemon, self.stopping, self.started = daemon, False, time.monotonic()
            self.thread = threading.Thread(target=self._run, args=(daemon,), daemon=True)
            self.thread.start()
            self.journal.add('gui', f'slinkd を起動しました ({self.config["port"]})')

    @staticmethod
    def _no_traffic():
        """[TX, RX] counts: bytes on UART, frames on a channel. TX is host to board."""
        return {name: [0, 0] for name in LAMPS}

    def _observe(self, daemon):
        # A new table each start, so a stopped daemon cannot count into it.
        traffic = self.traffic = self._no_traffic()
        read, write = daemon.line.read, daemon.line.write

        def line_read():
            data = read()
            traffic['UART'][1] += len(data)
            return data

        def line_write(data):
            write(data)
            traffic['UART'][0] += len(data)

        def frame(direction, chan):
            if chan < len(CHANNEL_NAMES):
                traffic[CHANNEL_NAMES[chan]][direction == 'rx'] += 1

        daemon.line.read, daemon.line.write = line_read, line_write
        daemon.session.link.on_frame = frame
        log = daemon.session.on_log

        def board_log(payload):
            for line in payload.decode('utf-8', 'replace').splitlines():
                self.journal.add('board', line)
            log(payload)

        daemon.session.on_log = board_log

    def _run(self, daemon):
        try:
            daemon.run()
            if not self.stopping:
                self.error = '回線が閉じました'
        except Exception as error:  # noqa: BLE001 - shown to the user
            self.error = f'{type(error).__name__}: {error}'
        self.journal.add('gui', f'slinkd が停止しました{f": {self.error}" if self.error else ""}')

    def stop(self):
        with self.lock:
            if not self.running:
                return
            self.stopping = True
            self.daemon.stop.set()  # sends BYE
            self.thread.join(timeout=10)
            if self.thread.is_alive():
                raise RuntimeError('slinkd が停止しません')

    def restart(self, config):
        with self.lock:
            self.stop()
            self.start(config)

    def switch(self):
        """Ask for SLINK mode (slinkd itself stays in legacy mode until needed)."""
        self.require().session.want = True

    def require(self, slink_mode=False):
        daemon = self.daemon
        if not self.running:
            raise NotRunning('slinkd が起動していません')
        if slink_mode and daemon.session.mode != 'slink':
            raise NotRunning('SLINK モードで接続していません')
        return daemon

    def ports(self):
        daemon = self.require()
        return {'term': daemon.term.port, 'aux': daemon.aux.port, 'api': daemon.api.port, 'input': daemon.input.port}

    def status(self):
        status = {'running': self.running, 'error': self.error, 'config': self.config, 'mode': None,
                  'role': None, 'channels': [], 'ports': None, 'uptime': 0}
        if status['running']:
            daemon = self.daemon
            status.update(mode=daemon.session.mode, ports=self.ports(), uptime=int(time.monotonic() - self.started))
            if status['mode'] == 'slink':
                link = daemon.session.link
                status['role'] = ROLE_NAMES.get(link.peer_role, str(link.peer_role))
                status['channels'] = [name for bit, name in enumerate(CHANNEL_NAMES) if link.peer_channels >> bit & 1]
        return status
