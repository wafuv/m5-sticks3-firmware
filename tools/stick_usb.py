import argparse
import getpass
import re
import time
from pathlib import Path

import serial


FILE_LIMIT = 32768


def load_profile(path):
    data = path.read_bytes()
    if not 0 < len(data) <= FILE_LIMIT or b'\0' in data:
        raise ValueError(f'{path.name}: expected a text IR file of at most 32 KiB')
    data = data.removeprefix(b'\xef\xbb\xbf')
    if not data.startswith(b'Filetype: IR signals file'):
        raise ValueError(f'{path.name}: expected a Flipper IR signals file')
    stem = re.sub(r'[^a-zA-Z0-9_-]+', '_', path.stem)[:29].strip('_') or 'remote'
    return f'{stem}.ir', data


def response(port):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        line = port.readline().strip()
        if line and not re.match(rb'\[\s*\d+\]\[[A-Z]\]', line):
            return line.decode()
    raise TimeoutError('No response from StickS3')


def expect(port, wanted):
    result = response(port)
    if result != wanted:
        raise ValueError(f'StickS3 responded: {result}')


def send(port, command):
    port.write(command.encode() + b'\n')


def main():
    parser = argparse.ArgumentParser(description='Transfer IR files or configure Wi-Fi over StickS3 USB')
    parser.add_argument('--port', default='COM10')
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('list')
    upload = commands.add_parser('put')
    upload.add_argument('file', type=Path)
    export = commands.add_parser('get')
    export.add_argument('name')
    export.add_argument('--output', type=Path)
    delete = commands.add_parser('delete')
    delete.add_argument('name')
    buttons = commands.add_parser('buttons')
    buttons.add_argument('name')
    wifi = commands.add_parser('wifi')
    wifi.add_argument('ssid')
    weather = commands.add_parser('weather')
    weather.add_argument('latitude', type=float)
    weather.add_argument('longitude', type=float)
    weather.add_argument('city')
    args = parser.parse_args()
    try:
        profile = load_profile(args.file) if args.command == 'put' else None
        password = getpass.getpass('Wi-Fi password: ') if args.command == 'wifi' else ''
        with serial.Serial() as port:
            port.port = args.port
            port.baudrate = 115200
            port.timeout = 9
            port.write_timeout = 4
            port.dtr = False
            port.rts = False
            port.open()
            time.sleep(0.25)
            if args.command == 'list':
                send(port, 'IR LIST')
                while (name := response(port)) != 'END':
                    print(name)
            elif args.command == 'put':
                name, data = profile
                send(port, f'IR PUT {name} {len(data)}')
                expect(port, 'READY')
                for offset in range(0, len(data), 512):
                    port.write(data[offset:offset + 512])
                    time.sleep(0.008)
                expect(port, 'OK')
                print(name)
            elif args.command in ('get', 'delete', 'buttons'):
                if not re.fullmatch(r'[a-zA-Z0-9_-]{1,29}\.ir', args.name):
                    raise ValueError('Invalid .ir filename')
                if args.command == 'delete':
                    send(port, f'IR DELETE {args.name}')
                    expect(port, 'OK')
                    return
                if args.command == 'buttons':
                    send(port, f'IR BUTTONS {args.name}')
                    while (label := response(port)) != 'END':
                        if label == 'ERR':
                            raise ValueError(f'IR file not found: {args.name}')
                        if not label.startswith('BUTTON '):
                            raise ValueError('Unexpected IR button response')
                        print(label[7:])
                    return
                send(port, f'IR GET {args.name}')
                status = response(port)
                if not status.startswith('DATA '):
                    raise ValueError(f'StickS3 responded: {status}')
                length = int(status[5:])
                if not 0 < length <= FILE_LIMIT:
                    raise ValueError('Unexpected IR file length')
                data = port.read(length)
                if len(data) != length:
                    raise TimeoutError('Incomplete IR file')
                target = args.output or Path(args.name)
                with target.open('xb') as output:
                    output.write(data)
                print(target)
            elif args.command == 'weather':
                if any(c in args.city for c in '\r\n'):
                    raise ValueError('City contains a line break')
                send(port, f'WEATHER {args.latitude} {args.longitude} {args.city}')
                expect(port, 'OK')
                print('Weather location saved')
            else:
                if any(c in args.ssid + password for c in '\t\r\n'):
                    raise ValueError('Wi-Fi credentials contain an unsupported control character')
                send(port, f'WIFI {args.ssid}\t{password}')
                expect(port, 'OK')
                print('Connection requested. Check the Wi-Fi screen on StickS3.')
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()
