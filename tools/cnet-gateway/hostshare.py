"""A 9P2000.L server for directories of this computer (doc/spec_NET_IP.md §6.2).

cnet_gateway.py --share serves it to the guests, whose kernel is the client:

    mount -t 9p -o trans=tcp,version=9p2000.L,aname=NAME 10.77.0.1 /mnt

A guest must not get out of the shared directory. So the server never follows a
symbolic link (the client reads it and resolves it on its own side), guests
cannot make links to elsewhere, and a name is one component of a path, whatever
the host would read into it. All requests of a share run under one lock.

A fid stands for a path, not for a file: files that the host's programs replace
show their new contents. Only an open fid keeps its file when that is renamed or
deleted, as POSIX programs expect.
"""
import errno
import os
from pathlib import Path
import re
import shutil
import socket
import stat
import struct
import threading
import time

WINDOWS = os.name == 'nt'
PORT = 564
VERSION = '9P2000.L'
MSIZE = 65536  # also what the guest allocates for each message
READ_OVERHEAD = 11
MAX_OPEN = 1024  # of one connection
NO_FID = 0xFFFFFFFF

ACCESS, WRITE_ONLY, READ_WRITE = 3, 1, 2
EXCLUSIVE, TRUNCATE, APPEND = 0o200, 0o1000, 0o2000
AT_REMOVEDIR = 0x200
SET_MODE, SET_SIZE, SET_ATIME, SET_MTIME, SET_ATIME_TO, SET_MTIME_TO = 1, 8, 0x10, 0x20, 0x80, 0x100

# The numbers of Linux; those of the host differ for some.
LINUX = dict(EPERM=1, ENOENT=2, EIO=5, ENXIO=6, EBADF=9, EAGAIN=11, ENOMEM=12, EACCES=13, EBUSY=16, EEXIST=17,
             EXDEV=18, ENODEV=19, ENOTDIR=20, EISDIR=21, EINVAL=22, ENFILE=23, EMFILE=24, EFBIG=27, ENOSPC=28,
             EROFS=30, EMLINK=31, ENAMETOOLONG=36, ENOTEMPTY=39, ELOOP=40, EOPNOTSUPP=95, EDQUOT=122)


class Fail(Exception):
    def __init__(self, name):
        super().__init__(name)
        self.code = LINUX[name]


def linux_errno(error):
    return LINUX.get(errno.errorcode.get(error.errno), LINUX['EIO'])


# -- names --
# Windows gives a meaning to some characters. They are stored as private-use
# characters, as WSL does, so that "a:b" is a file and not a stream of "a".

SPECIAL = {c: chr(0xF000 + ord(c)) for c in [chr(n) for n in range(1, 32)] + list('"*:<>?|\\')}
RESTORE = {ord(v): k for k, v in SPECIAL.items()} | {0xF020: ' ', 0xF02E: '.'}
SPECIAL = str.maketrans(SPECIAL)


def host_name(raw):
    """The host's name for one component from the guest."""
    if not raw or raw in (b'.', b'..') or b'/' in raw or b'\0' in raw:
        raise Fail('EINVAL')
    if not WINDOWS:
        return os.fsdecode(raw)
    name = raw.decode('utf-8', 'surrogatepass').translate(SPECIAL)
    if name[-1] in ' .':
        name = name[:-1] + chr(0xF000 + ord(name[-1]))
    return name


def guest_name(name):
    if not WINDOWS:
        return os.fsencode(name)
    return name.translate(RESTORE).encode('utf-8', 'surrogatepass')


# -- the host's files --

if WINDOWS:
    import ctypes
    from ctypes import wintypes
    import msvcrt

    _kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
    _kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                      wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    _kernel32.CreateFileW.restype = wintypes.HANDLE
    _kernel32.SetFileInformationByHandle.argtypes = [wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD]
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

    def _create_file(path, access, disposition, attributes):
        # Shared for reading, writing and deleting: os.open leaves out the last,
        # and then an open file could not be deleted or renamed.
        handle = _kernel32.CreateFileW(path, access, 7, None, disposition, attributes, None)
        if handle == wintypes.HANDLE(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        return handle

    def open_file(path, access, create):
        rights = {0: 0x80000000, WRITE_ONLY: 0x40000000}.get(access, 0xC0000000)
        handle = _create_file(path, rights, 1 if create else 3, 0x80)
        try:
            return msvcrt.open_osfhandle(handle, os.O_NOINHERIT)
        except OSError:
            _kernel32.CloseHandle(handle)
            raise

    def rename(old, new):
        """With POSIX semantics, so that ``new`` may be open or read-only."""
        handle = _create_file(old, 0x10000, 3, 0x02200000)  # DELETE; a directory or link itself
        try:
            name = new.encode('utf-16-le', 'surrogatepass')
            align = struct.calcsize('P')
            info = (struct.pack('<I', 0x43).ljust(align, b'\0') + bytes(align) + struct.pack('<I', len(name))
                    + name + b'\0\0')
            done = _kernel32.SetFileInformationByHandle(handle, 22, info, len(info))  # FileRenameInfoEx
            error = ctypes.get_last_error()
        finally:
            _kernel32.CloseHandle(handle)
        if done:
            return
        if error in (1, 50, 87):  # a file system without it
            os.replace(old, new)
            return
        raise ctypes.WinError(error)

    def set_mode(path, mode, directory):
        # Only "read-only" exists here, and it means nothing for directories.
        if not directory:
            os.chmod(path, 0o666 if mode & 0o200 else 0o444)

    def remove_file(path):
        try:
            os.unlink(path)
        except PermissionError:  # read-only files too, as on Linux
            os.chmod(path, 0o666)
            os.unlink(path)

    def read_at(fd, size, offset):
        os.lseek(fd, offset, os.SEEK_SET)
        return os.read(fd, size)

    def write_at(fd, data, offset):
        os.lseek(fd, offset, os.SEEK_SET)
        return os.write(fd, data)
else:
    def open_file(path, access, create):
        flags = access | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
        return os.open(path, flags | (os.O_CREAT | os.O_EXCL if create else 0), 0o600)

    rename, remove_file, read_at, write_at = os.rename, os.unlink, os.pread, os.pwrite

    def set_mode(path, mode, directory):
        os.chmod(path, mode & 0o777)


def is_link(st):
    """A symbolic link, or a junction or other name surrogate of Windows."""
    return stat.S_ISLNK(st.st_mode) or bool(
        getattr(st, 'st_file_attributes', 0) & 0x400 and st.st_reparse_tag & 0x20000000)


def is_directory(st):
    return stat.S_ISDIR(st.st_mode) and not is_link(st)


def guest_mode(st):
    if is_link(st):
        return stat.S_IFLNK | 0o777
    if WINDOWS:
        writable = stat.S_ISDIR(st.st_mode) or st.st_mode & 0o200
        return stat.S_IFMT(st.st_mode) | (0o755 if writable else 0o555)
    return stat.S_IFMT(st.st_mode) | st.st_mode & 0o777  # never set-user-ID


def qid(st):
    kind = 2 if is_link(st) else 0x80 if stat.S_ISDIR(st.st_mode) else 0
    version = (st.st_mtime_ns // 1000 ^ st.st_size << 8) & 0xFFFFFFFF
    number = (st.st_ino ^ st.st_ino >> 64 ^ st.st_dev << 48) & 0xFFFFFFFFFFFFFFFF
    return struct.pack('<BIQ', kind, version, number)


class Share:
    def __init__(self, name, root, read_only=False):
        root = os.path.realpath(root)
        if not os.path.isdir(root):
            raise ValueError(f'{root}: not a directory')
        if WINDOWS and not root.startswith('\\\\?\\'):
            # Names are taken literally then ("aux", a final dot), at any length.
            root = '\\\\?\\UNC\\' + root[2:] if root.startswith('\\\\') else '\\\\?\\' + root
        self.name, self.root, self.read_only = name, root, read_only
        self.lock = threading.RLock()
        self.fids = set()  # of every connection

    @classmethod
    def parse(cls, text):
        """[NAME=]PATH[:ro]"""
        read_only = text.endswith(':ro')
        if read_only:
            text = text[:-3]
        name, sep, path = text.partition('=')
        if not sep or not re.fullmatch(r'[\w.-]+', name):
            path = text
            name = Path(path).resolve().name
        if not name or ',' in name:
            raise ValueError(f'{text}: give the share a name, NAME=PATH')
        return cls(name, path, read_only)

    def host(self, path):
        return os.path.join(self.root, *path)

    def stat(self, path):
        """lstat; everything on the way must be a directory, not a link."""
        for end in range(len(path)):
            if not is_directory(os.lstat(self.host(path[:end]))):
                raise Fail('ENOTDIR')
        return os.lstat(self.host(path))

    @staticmethod
    def same(a, b):
        return a == b or WINDOWS and [x.casefold() for x in a] == [x.casefold() for x in b]

    def moved(self, old, new=None):
        """Lets the fids at and below ``old`` follow it; None: it is gone."""
        for fid in self.fids:
            if fid.path is not None and self.same(fid.path[:len(old)], old):
                fid.path = None if new is None else new + fid.path[len(old):]


class Fid:
    def __init__(self, share, path):
        self.share, self.path = share, path  # components below the root; None: deleted
        self.fd = None
        self.append = False
        self.names = None  # of an open directory

    def where(self):
        if self.path is None:
            raise Fail('ENOENT')
        return self.path

    def stat(self):
        if self.path is None and self.fd is not None:
            return os.fstat(self.fd)
        return self.share.stat(self.where())


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def take(self, count):
        if count > len(self.data) - self.at:
            raise Fail('EINVAL')
        self.at += count
        return self.data[self.at - count:self.at]

    def get(self, form):
        return struct.unpack('<' + form, self.take(struct.calcsize('<' + form)))

    def string(self):
        return self.take(self.get('H')[0])


def string(raw):
    return struct.pack('<H', len(raw)) + raw


class Session:
    """One connection."""

    def __init__(self, shares, log=None):
        self.shares = {share.name: share for share in shares}
        self.log = log or (lambda text: None)
        self.fids = {}
        self.msize = MSIZE

    def close(self):
        for number in list(self.fids):
            self.clunk(number)

    def answer(self, message):
        """The reply to one message (both without the size field)."""
        kind, tag = struct.unpack('<BH', message[:3])
        handler = self.HANDLERS.get(kind)
        try:
            if not handler:
                raise Fail('EOPNOTSUPP')
            body = handler(self, Reader(message[3:])) or b''
            return struct.pack('<BH', kind + 1, tag) + body
        except Fail as error:
            code = error.code
        except OSError as error:
            code = linux_errno(error)
        except (ValueError, OverflowError):  # a name or a number the host cannot take
            code = LINUX['EINVAL']
        return struct.pack('<BHI', 7, tag, code)

    def fid(self, number):
        if number not in self.fids:
            raise Fail('EBADF')
        return self.fids[number]

    def add(self, number, fid):
        if number in self.fids or number == NO_FID:
            raise Fail('EBADF')
        with fid.share.lock:
            self.fids[number] = fid
            fid.share.fids.add(fid)

    def clunk(self, number):
        fid = self.fid(number)
        with fid.share.lock:
            del self.fids[number]
            fid.share.fids.discard(fid)
            if fid.fd is not None:
                os.close(fid.fd)

    def child(self, number, raw):
        """(share, path) of a name in the directory ``number``, to change it."""
        fid = self.fid(number)
        if fid.share.read_only:
            raise Fail('EROFS')
        path = fid.where()
        if not is_directory(fid.share.stat(path)):
            raise Fail('ENOTDIR')
        return fid.share, path + (host_name(raw),)

    # -- the requests --

    def version(self, r):
        msize, version = r.get('I')[0], r.string()
        if msize < 4096:
            raise Fail('EINVAL')
        self.close()
        self.msize = min(msize, MSIZE)
        known = version == VERSION.encode()
        return struct.pack('<I', self.msize) + string(version if known else b'unknown')

    def attach(self, r):
        number, _ = r.get('II')
        r.string()
        name = r.string().decode('utf-8', 'replace').strip('/')
        share = self.shares.get(name)
        if not name and len(self.shares) == 1:
            share = next(iter(self.shares.values()))
        if not share:
            self.log(f'no share {name!r}' if name else 'a mount names no share, and there are several')
            raise Fail('ENOENT')
        st = share.stat(())
        self.add(number, Fid(share, ()))
        self.log(f'attached {share.name!r}')
        return qid(st)

    def flush(self, r):
        """Requests are answered in order, so the old one is already."""

    def walk(self, r):
        number, new, count = r.get('IIH')
        fid = self.fid(number)
        if new != number and new in self.fids or count > 16:
            raise Fail('EINVAL')
        share = fid.share
        with share.lock:
            path, found = fid.path, []
            for _ in range(count):
                raw = r.string()
                try:
                    if path is None:
                        raise Fail('ENOENT')
                    path = path[:-1] if raw == b'..' else path + (host_name(raw),)
                    found.append(qid(share.stat(path)))
                except (Fail, OSError):
                    if not found:
                        raise
                    break  # the client sees how far it went
            if len(found) == count:
                if new != number:
                    self.add(new, Fid(share, path))
                elif fid.fd is not None or fid.names is not None:
                    raise Fail('EBADF')
                else:
                    fid.path = path
        return struct.pack('<H', len(found)) + b''.join(found)

    def open(self, fid, path, flags, create=False):
        if sum(f.fd is not None for f in self.fids.values()) >= MAX_OPEN:
            raise Fail('EMFILE')
        fid.fd = open_file(fid.share.host(path), flags & ACCESS, create)
        fid.append = bool(flags & APPEND)
        if flags & TRUNCATE and flags & ACCESS and not create:
            os.ftruncate(fid.fd, 0)

    def lopen(self, r):
        number, flags = r.get('II')
        fid = self.fid(number)
        with fid.share.lock:
            if fid.fd is not None or fid.names is not None:
                raise Fail('EBADF')
            st = fid.share.stat(fid.where())
            writes = flags & (ACCESS | TRUNCATE)
            if is_link(st):
                raise Fail('ELOOP')
            if stat.S_ISDIR(st.st_mode):
                if writes:
                    raise Fail('EISDIR')
                fid.names = []
            elif not stat.S_ISREG(st.st_mode):
                raise Fail('ENXIO')
            elif writes and fid.share.read_only:
                raise Fail('EROFS')
            else:
                self.open(fid, fid.path, flags)
        return qid(st) + bytes(4)

    def lcreate(self, r):
        number, = r.get('I')
        raw = r.string()
        flags, mode, _ = r.get('III')
        fid = self.fid(number)
        with fid.share.lock:
            if fid.fd is not None or fid.names is not None:
                raise Fail('EBADF')
            share, path = self.child(number, raw)
            try:
                self.open(fid, path, flags, create=True)
                set_mode(share.host(path), mode, False)
            except FileExistsError:
                if flags & EXCLUSIVE or not stat.S_ISREG(share.stat(path).st_mode):
                    raise
                self.open(fid, path, flags)
            fid.path = path
            return qid(share.stat(path)) + bytes(4)

    def opened(self, number):
        fid = self.fid(number)
        if fid.names is not None:
            raise Fail('EISDIR')
        if fid.fd is None:
            raise Fail('EBADF')
        return fid

    def read(self, r):
        number, offset, count = r.get('IQI')
        fid = self.opened(number)
        with fid.share.lock:
            data = read_at(fid.fd, min(count, self.msize - READ_OVERHEAD), offset)
        return struct.pack('<I', len(data)) + data

    def write(self, r):
        number, offset, count = r.get('IQI')
        fid, data = self.opened(number), r.take(count)
        with fid.share.lock:
            if fid.append:
                offset = os.fstat(fid.fd).st_size
            return struct.pack('<I', write_at(fid.fd, data, offset))

    def fsync(self, r):
        fid = self.fid(r.get('I')[0])
        if fid.fd is not None:
            try:
                os.fsync(fid.fd)
            except OSError as error:  # Windows: a file open for reading only
                if error.errno not in (errno.EBADF, errno.EACCES):
                    raise

    def readdir(self, r):
        number, offset, count = r.get('IQI')
        fid = self.fid(number)
        if fid.names is None:
            raise Fail('EBADF')
        room = min(count, self.msize - READ_OVERHEAD)
        out = b''
        with fid.share.lock:
            path = fid.where()
            if not offset:
                fid.share.stat(path)
                fid.names = ['.', '..'] + os.listdir(fid.share.host(path))
            for at in range(offset, len(fid.names)):
                name = fid.names[at]
                try:
                    if at < 2:
                        st, raw = os.lstat(fid.share.host(path[:-1] if at else path)), name.encode()
                    else:
                        st, raw = os.lstat(fid.share.host(path + (name,))), guest_name(name)
                except (OSError, ValueError):  # just deleted, or not a name for Linux
                    continue
                entry = qid(st) + struct.pack('<QB', at + 1, guest_mode(st) >> 12) + string(raw)
                if len(out) + len(entry) > room:
                    break
                out += entry
        return struct.pack('<I', len(out)) + out

    def getattr(self, r):
        fid = self.fid(r.get('I')[0])
        with fid.share.lock:
            st = fid.stat()
            size = len(self.target(fid)) if is_link(st) else st.st_size
        # Windows' ctime is the time of creation.
        changed = st.st_mtime_ns if WINDOWS else st.st_ctime_ns
        times = [part for t in (st.st_atime_ns, st.st_mtime_ns, changed, 0)
                 for part in divmod(max(t, 0), 1000000000)]
        return struct.pack('<Q', 0x7FF) + qid(st) + struct.pack(
            '<III15Q', guest_mode(st), 0, 0, st.st_nlink, 0, size, 4096, (size + 511) // 512, *times, 0, 0)

    def setattr(self, r):
        number, valid, mode, _, _, size, *times = r.get('IIIIIQQQQQ')
        fid = self.fid(number)
        if fid.share.read_only:
            raise Fail('EROFS')
        with fid.share.lock:
            st = fid.stat()
            if is_link(st):
                raise Fail('EOPNOTSUPP')
            if valid & SET_SIZE:
                if not stat.S_ISREG(st.st_mode):
                    raise Fail('EINVAL')
                if fid.path is None:
                    os.ftruncate(fid.fd, size)
                else:
                    fd = open_file(fid.share.host(fid.path), READ_WRITE, False)
                    try:
                        os.ftruncate(fd, size)
                    finally:
                        os.close(fd)
            if fid.path is None:
                return  # the rest does not matter for a deleted file
            path = fid.share.host(fid.path)
            if valid & (SET_ATIME | SET_MTIME):
                now = fid.stat()
                stamps = [now.st_atime_ns, now.st_mtime_ns]
                for at, (bit, exact) in enumerate(((SET_ATIME, SET_ATIME_TO), (SET_MTIME, SET_MTIME_TO))):
                    if valid & exact:
                        stamps[at] = times[2 * at] * 1000000000 + times[2 * at + 1]
                    elif valid & bit:
                        stamps[at] = time.time_ns()
                os.utime(path, ns=tuple(stamps))
            if valid & SET_MODE:
                set_mode(path, mode, stat.S_ISDIR(st.st_mode))
            # The owner is not kept: every file belongs to root in the guest.

    @staticmethod
    def target(fid):
        target = os.readlink(fid.share.host(fid.where()))
        if WINDOWS:
            target = re.sub(r'^\\\\\?\\', '', target).replace('\\', '/')
            return target.encode('utf-8', 'surrogatepass')
        return os.fsencode(target)

    def readlink(self, r):
        fid = self.fid(r.get('I')[0])
        with fid.share.lock:
            if not is_link(fid.stat()):
                raise Fail('EINVAL')
            return string(self.target(fid))

    def symlink(self, r):
        """Refused: they could lead the host's programs out of the share."""
        raise Fail('EPERM')

    def mknod(self, r):
        number, = r.get('I')
        raw = r.string()
        mode, = r.get('I')
        if not stat.S_ISREG(mode):
            raise Fail('EPERM')
        share, path = self.child(number, raw)
        with share.lock:
            os.close(open_file(share.host(path), READ_WRITE, True))
            set_mode(share.host(path), mode, False)
            return qid(share.stat(path))

    def mkdir(self, r):
        share, path = self.child(r.get('I')[0], r.string())
        mode, = r.get('I')
        with share.lock:
            os.mkdir(share.host(path))
            set_mode(share.host(path), mode, True)
            return qid(share.stat(path))

    def link(self, r):
        directory, number = r.get('II')
        share, path = self.child(directory, r.string())
        fid = self.fid(number)
        if fid.share is not share:
            raise Fail('EXDEV')
        with share.lock:
            st = share.stat(fid.where())
            if is_link(st) or not stat.S_ISREG(st.st_mode):
                raise Fail('EPERM')
            os.link(share.host(fid.path), share.host(path))

    def move(self, share, old, new):
        with share.lock:
            st = share.stat(old)
            try:
                there = share.stat(new)
            except FileNotFoundError:
                there = None
            if there and share.same(old, new):
                there = None  # another case of the same name
            if there and WINDOWS and is_directory(there):
                if not is_directory(st):
                    raise Fail('EISDIR')
                os.rmdir(share.host(new))  # which Windows does not replace
            rename(share.host(old), share.host(new))
            if there:
                share.moved(new)
            share.moved(old, new)

    def renameat(self, r):
        old = self.child(r.get('I')[0], r.string())
        new = self.child(r.get('I')[0], r.string())
        if old[0] is not new[0]:
            raise Fail('EXDEV')
        self.move(old[0], old[1], new[1])

    def rename(self, r):
        number, directory = r.get('II')
        share, new = self.child(directory, r.string())
        fid = self.fid(number)
        if fid.share is not share:
            raise Fail('EXDEV')
        if not fid.where():
            raise Fail('EBUSY')
        self.move(share, fid.path, new)

    def delete(self, share, path, directory):
        with share.lock:
            real = is_directory(share.stat(path))
            if directory is not None and directory != real:
                raise Fail('ENOTDIR' if directory else 'EISDIR')
            (os.rmdir if real else remove_file)(share.host(path))
            share.moved(path)

    def unlinkat(self, r):
        share, path = self.child(r.get('I')[0], r.string())
        self.delete(share, path, bool(r.get('I')[0] & AT_REMOVEDIR))

    def remove(self, r):
        number, = r.get('I')
        fid = self.fid(number)
        try:
            if fid.share.read_only:
                raise Fail('EROFS')
            if not fid.where():
                raise Fail('EBUSY')
            self.delete(fid.share, fid.path, None)
        finally:
            self.clunk(number)

    def statfs(self, r):
        usage = shutil.disk_usage(self.fid(r.get('I')[0]).share.root)
        free = usage.free // 4096
        return struct.pack('<IIQQQQQQI', 0x01021997, 4096, usage.total // 4096, free, free, 0, 0, 0, 255)

    def lock(self, r):
        """The guest's kernel keeps its own locks; other machines do not see them."""
        self.fid(r.get('I')[0])
        return b'\0'

    def getlock(self, r):
        self.fid(r.get('I')[0])
        r.get('B')
        return b'\2' + r.data[r.at:]  # unlocked

    def tclunk(self, r):
        self.clunk(r.get('I')[0])

    HANDLERS = {
        8: statfs, 12: lopen, 14: lcreate, 16: symlink, 18: mknod, 20: rename, 22: readlink, 24: getattr, 26: setattr,
        40: readdir, 50: fsync, 52: lock, 54: getlock, 70: link, 72: mkdir, 74: renameat, 76: unlinkat,
        100: version, 104: attach, 108: flush, 110: walk, 116: read, 118: write, 120: tclunk, 122: remove}


def serve(sock, shares, log=None):
    """Answers the requests on a connected socket until it closes."""
    session = Session(shares, log)

    def receive(count):
        data = bytearray()
        while len(data) < count:
            more = sock.recv(count - len(data))
            if not more:
                raise ConnectionError
            data += more
        return bytes(data)

    try:
        while True:
            size, = struct.unpack('<I', receive(4))
            if not 7 <= size <= MSIZE:
                session.log(f'bad message size {size}')
                return
            reply = session.answer(receive(size - 4))
            sock.sendall(struct.pack('<I', len(reply) + 4) + reply)
    except OSError:
        pass
    finally:
        session.close()
        sock.close()


def connect(shares, log=None):
    """A socket with a server behind it. No port stays open on this computer."""
    ours, theirs = socket.socketpair()
    threading.Thread(target=serve, args=(theirs, shares, log), daemon=True, name='9p').start()
    return ours
