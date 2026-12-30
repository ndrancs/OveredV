#!/usr/bin/env python3
"""Inspect and unpack FromSoftware files (Python 3; standard library only).

Usage:
  python3 scripts/fs_unpack.py info FILE
  python3 scripts/fs_unpack.py dcx INPUT OUTPUT
  python3 scripts/fs_unpack.py bnd3 INPUT.bnd[.dcx] OUTPUT_DIRECTORY
  python3 scripts/fs_unpack.py fmg INPUT.fmg > strings.tsv

Supports DCX/DCP DFLT and EDGE, BND3, and 32/64-bit FMG tables.
BHD5 and TPF are identified for inspection only. Extraction preserves relative
binder names, rejects traversal, and refuses to overwrite existing files.
TSV strings escape backslashes, tabs, carriage returns, and newlines.
"""
import argparse
from pathlib import Path
import struct
import zlib


class FormatError(ValueError):
    pass


def take(data, offset, size):
    if offset < 0 or size < 0 or offset + size > len(data):
        raise FormatError('out-of-bounds range: offset=0x%x size=0x%x' % (offset, size))
    return data[offset:offset + size]


def num(data, offset, endian='>', kind='I'):
    return struct.unpack(endian + kind, take(data, offset, struct.calcsize(kind)))[0]


def cstring(data, offset, encoding='shift_jis'):
    take(data, offset, 1)
    end = data.find(b'\0', offset)
    if end < 0:
        raise FormatError('unterminated filename')
    return data[offset:end].decode(encoding, errors='replace')


def dcx_header(data):
    if data[:4] not in (b'DCX\0', b'DCP\0'):
        raise FormatError('expected DCX or DCP')
    dcp = data.find(b'DCP\0', 0, 128)
    dcs = data.find(b'DCS\0', 0, 128)
    dca = data.find(b'DCA\0', 0, 160)
    if min(dcp, dcs, dca) < 0:
        raise FormatError('missing DCP/DCS/DCA header')
    method = take(data, dcp + 4, 4).decode('ascii', errors='replace')
    raw, packed = num(data, dcs + 4), num(data, dcs + 8)
    payload = dca + num(data, dca + 4)
    return dict(method=method, uncompressed_size=raw, compressed_size=packed,
                payload_offset=payload, dca_offset=dca)


def inflate(data, raw=False):
    obj = zlib.decompressobj(-15 if raw else 15)
    result = obj.decompress(data) + obj.flush()
    if not obj.eof:
        raise FormatError('truncated deflate stream')
    return result


def decompress(data):
    h = dcx_header(data)
    if h['method'] == 'DFLT':
        result = inflate(take(data, h['payload_offset'], h['compressed_size']))
    elif h['method'] == 'EDGE':
        table = h['dca_offset'] + 8
        if take(data, table, 4) != b'EgdT':
            raise FormatError('missing EDGE EgdT table')
        header_size = num(data, table + 8)
        stride = num(data, table + 12)
        count = num(data, table + 28)
        if stride != 16 or header_size < 36:
            raise FormatError('unsupported EDGE table layout')
        take(data, table + header_size, count * stride)
        chunks = []
        for i in range(count):
            row = table + header_size + i * stride
            offset, size, flag = (num(data, row + n) for n in (4, 8, 12))
            block = take(data, h['payload_offset'] + offset, size)
            if flag not in (0, 1):
                raise FormatError('unknown EDGE block flag %d' % flag)
            chunks.append(inflate(block, raw=True) if flag else block)
        result = b''.join(chunks)
    else:
        raise FormatError('unsupported DCX compression: ' + h['method'])
    if len(result) != h['uncompressed_size']:
        raise FormatError('DCX size mismatch: got %d, expected %d' %
                          (len(result), h['uncompressed_size']))
    return result


def unwrap(data):
    return decompress(data) if data[:4] in (b'DCX\0', b'DCP\0') else data


def binder(data):
    if data[:4] != b'BND3':
        raise FormatError('expected BND3')
    take(data, 0, 32)
    endian = '>' if data[13] else '<'
    fmt = data[12] if data[14] else int(format(data[12], '08b')[::-1], 2)
    count = num(data, 16, endian)
    headers_end = num(data, 20, endian)
    entries = []
    pos = 32
    for index in range(count):
        flags = data[pos] if data[14] else int(format(data[pos], '08b')[::-1], 2)
        size = num(data, pos + 4, endian)
        pos += 8
        offset = num(data, pos, endian, 'Q' if fmt & 0x10 else 'I')
        pos += 8 if fmt & 0x10 else 4
        ident = num(data, pos, endian, 'i') if fmt & 2 else index
        pos += 4 if fmt & 2 else 0
        name = None
        if fmt & 0x0c:
            name = cstring(data, num(data, pos, endian))
            pos += 4
        raw_size = num(data, pos, endian) if fmt & 0x20 else size
        pos += 4 if fmt & 0x20 else 0
        take(data, offset, size)
        entries.append(dict(id=ident, name=name, offset=offset, size=size,
                            uncompressed_size=raw_size, flags=flags))
    if pos > headers_end or headers_end > len(data):
        raise FormatError('invalid BND3 header extent')
    return dict(version=data[4:12].rstrip(b'\0').decode('ascii', 'replace'),
                endian=endian, format=fmt, count=count, headers_end=headers_end), entries


def fmg_header(data):
    take(data, 0, 28)
    if data[:1] != b'\0' or data[1] not in (0, 1) or data[2] not in (0, 1, 2):
        raise FormatError('unrecognized FMG header')
    e = '>' if data[1] else '<'
    return dict(endian=e, version=data[2], file_size=num(data, 4, e),
                groups=num(data, 12, e), strings=num(data, 16, e),
                offsets=num(data, 24 if data[2] == 2 else 20, e,
                            'Q' if data[2] == 2 else 'I'))


def fmg_rows(data):
    h = fmg_header(data)
    e, wide = h['endian'], h['version'] == 2
    pos = 40 if wide else 28
    width = 8 if wide else 4
    take(data, h['offsets'], h['strings'] * width)
    for group in range(h['groups']):
        row = pos + group * (16 if wide else 12)
        index, first, last = (num(data, row + n, e) for n in (0, 4, 8))
        if last < first or index + last - first >= h['strings']:
            raise FormatError('invalid FMG ID range')
        for ident in range(first, last + 1):
            off = num(data, h['offsets'] + (index + ident - first) * width,
                      e, 'Q' if wide else 'I')
            if off == 0:
                yield ident, ''
                continue
            end = off
            while take(data, end, 2) != b'\0\0':
                end += 2
            yield ident, take(data, off, end - off).decode('utf-16-be' if e == '>' else 'utf-16-le')


def info(data):
    magic = data[:4]
    if magic in (b'DCX\0', b'DCP\0'):
        print(magic.rstrip(b'\0').decode(), dcx_header(data))
    elif magic == b'BND3':
        h, entries = binder(data)
        print('BND3', h)
        for entry in entries:
            print(entry)
    elif magic == b'BHD5':
        e = '<' if data[4] == 0xff else '>'
        print('BHD5', dict(endian=e, flags=data[4:8].hex(),
                           file_size=num(data, 8, e), buckets=num(data, 12, e),
                           buckets_offset=num(data, 16, e)))
    elif magic == b'TPF\0':
        take(data, 0, 16)
        e = '>' if data[12] in (1, 2) else '<'
        print('TPF', dict(endian=e, data_size=num(data, 4, e),
                          textures=num(data, 8, e), platform=data[12],
                          flags=data[13], encoding=data[14]))
    else:
        print('FMG', fmg_header(data))


def safe_target(root, name):
    parts = name.replace('\\', '/').split('/')
    if any(p == '..' or ':' in p for p in parts) or name.startswith(('/', '\\')):
        raise FormatError('unsafe binder path: ' + name)
    target = root.joinpath(*(p for p in parts if p not in ('', '.')))
    if target == root or not target.resolve().is_relative_to(root.resolve()):
        raise FormatError('unsafe binder path: ' + name)
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)
    for command in ('info', 'dcx', 'bnd3', 'fmg'):
        p = sub.add_parser(command)
        p.add_argument('input', type=Path)
        if command in ('dcx', 'bnd3'):
            p.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        data = args.input.read_bytes()
        if args.command == 'info':
            info(data)
        elif args.command == 'dcx':
            result = decompress(data)
            with args.output.open('xb') as stream:
                stream.write(result)
            print('Wrote %d bytes to %s' % (len(result), args.output))
        elif args.command == 'fmg':
            for ident, value in fmg_rows(unwrap(data)):
                value = value.replace('\\', '\\\\').replace('\t', '\\t').replace('\r', '\\r').replace('\n', '\\n')
                print('%d\t%s' % (ident, value))
        else:
            data = unwrap(data)
            header, entries = binder(data)
            print('BND3', header)
            targets = set()
            prepared = []
            for entry in entries:
                target = safe_target(args.output, entry['name'] or ('%08d.bin' % entry['id']))
                if target.resolve() in targets or target.exists():
                    raise FormatError('duplicate or existing output: ' + str(target))
                targets.add(target.resolve())
                payload = take(data, entry['offset'], entry['size'])
                if entry['flags'] & 1:
                    payload = unwrap(payload) if payload[:4] in (b'DCX\0', b'DCP\0') else inflate(payload)
                    if len(payload) != entry['uncompressed_size']:
                        raise FormatError('BND3 entry size mismatch')
                prepared.append((entry, target, payload))
            for entry, target, payload in prepared:
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open('xb') as stream:
                    stream.write(payload)
                print('%d\t%d\t%s' % (entry['id'], len(payload), target))
    except (OSError, ValueError, struct.error, zlib.error, IndexError) as exc:
        parser.exit(1, 'error: %s\n' % exc)


if __name__ == '__main__':
    main()
