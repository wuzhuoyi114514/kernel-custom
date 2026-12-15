"""Local single-executable packages. An ELF trailer keeps metadata and payload atomic."""
import os
import re
import struct
import sys
from _sha2 import sha256

BIN = '/opt/bin'
FOOTER = struct.Struct('<8s32sI32s')
MAGIC = b'AGPKG1\0\0'
LIMIT = 8 << 20


def require(ok, message):
    if not ok:
        raise ValueError(message)


def valid(name):
    require(re.fullmatch('[a-z][a-z0-9_-]{0,29}', name), 'invalid package name')
    return name


def package(name, version, payload):
    require(0 < version < 2**32 and 20 <= len(payload) <= LIMIT, 'invalid version or size')
    require(payload[:6] == b'\x7fELF\x02\x01' and payload[18:20] == b'>\0', 'expected x86-64 ELF')
    header = FOOTER.pack(MAGIC, valid(name).encode(), version, b'')[:-32]
    return payload + header + sha256(payload + header).digest()


def read(path):
    with open(path, 'rb') as fp:
        data = fp.read(LIMIT + FOOTER.size + 1)
    require(len(data) >= FOOTER.size, 'truncated package')
    _, name, version, _ = FOOTER.unpack(data[-FOOTER.size:])
    name = valid(name.rstrip(b'\0').decode('ascii'))
    require(data == package(name, version, data[:-FOOTER.size]), 'invalid package or SHA-256 mismatch')
    return name, version, data


def main(op='', *args):
    if op == 'build' and len(args) == 4:
        name, version, source, dest = args
        with open(source, 'rb') as fp:
            data = package(name, int(version), fp.read(LIMIT + 1))
        with open(dest, 'xb') as fp:
            fp.write(data)
        return
    if op in ('list', 'verify') and not args:
        for entry in sorted(os.listdir(BIN)):
            if entry.startswith('.'):
                continue
            name, version, _ = read(BIN + '/' + entry)
            require(name == entry, 'unexpected package filename')
            print(name, version, 'OK' if op == 'verify' else BIN + '/' + entry)
        return
    require(op in ('install', 'upgrade', 'remove') and len(args) == 1,
            'usage: pkg build NAME INTEGER ELF FILE | install FILE | upgrade FILE | remove NAME | list | verify')
    require(os.getuid() == 0, 'root required')
    lock = BIN + '/.lock'
    with open(lock, 'xb'):
        pass
    tmp = BIN + '/.pending'
    try:
        if op == 'remove':
            name = valid(args[0])
            path = BIN + '/' + name
            require(read(path)[0] == name, 'foreign file')
            os.unlink(path)
            print('removed', name)
            return
        name, version, data = read(args[0])
        path = BIN + '/' + name
        if op == 'upgrade':
            previous, old, _ = read(path)
            require(previous == name and version > old, 'upgrade requires a newer version')
        else:
            for directory in (BIN, '/bin', '/usr/bin', '/sbin', '/usr/sbin', '/usr/local/bin', '/usr/local/sbin'):
                require(not os.path.exists(directory + '/' + name), 'command already exists')
        with open(tmp, 'wb') as fp:
            fp.write(data)
            fp.flush()
            os.fchmod(fp.fileno(), 0o755)
            os.fsync(fp.fileno())
        require(read(tmp)[2] == data, 'read-back failed')
        os.rename(tmp, path)
        print('installed', name, version)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)
        os.unlink(lock)


if __name__ == '__main__':
    try:
        main(*sys.argv[1:])
    except (OSError, ValueError) as exc:
        sys.exit('pkg: ' + str(exc))
