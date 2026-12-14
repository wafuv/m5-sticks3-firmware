"""Transfer .ir files between a Cardputer with UiFlow2 and StickS3 over Wi-Fi."""

import os

try:
    import requests
except ImportError:
    import urequests as requests

LIMIT = 32768


def _name(name):
    if not name.endswith('.ir') or not 4 <= len(name) <= 32:
        raise ValueError('Enter an .ir filename')
    valid = 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-'
    if any(char not in valid for char in name[:-3]):
        raise ValueError('Use letters, numbers, underscores or dashes in the filename')
    return name


def _url(ip, key, path):
    octets = ip.split('.')
    if len(octets) != 4 or any(not part.isdigit() or int(part) > 255 for part in octets):
        raise ValueError('Enter the IPv4 address shown on StickS3')
    if len(key) != 8 or not key.isdigit():
        raise ValueError('Enter the eight-digit key shown on StickS3')
    return 'http://' + ip + '/' + path + '?key=' + key


def list_files(ip, key):
    response = requests.get(_url(ip, key, 'list'))
    try:
        if response.status_code != 200:
            raise OSError('StickS3 returned HTTP %d' % response.status_code)
        return response.text.splitlines()
    finally:
        response.close()


def receive(ip, key, name, directory='/flash'):
    name = _name(name)
    target = directory.rstrip('/') + '/' + name
    temp = target + '.part'
    if name in os.listdir(directory) or name + '.part' in os.listdir(directory):
        raise OSError('Destination already exists: ' + target)
    response = requests.get(_url(ip, key, 'file') + '&name=' + name)
    try:
        if response.status_code != 200:
            raise OSError('StickS3 returned HTTP %d' % response.status_code)
        data = response.content
        if not 0 < len(data) <= LIMIT or not data.startswith(b'Filetype: IR signals file'):
            raise ValueError('Unexpected IR file')
        try:
            with open(temp, 'wb') as output:
                output.write(data)
            os.rename(temp, target)
        except Exception:
            try:
                os.remove(temp)
            except OSError:
                pass
            raise
        return target
    finally:
        response.close()


def send(ip, key, path):
    name = _name(path.rsplit('/', 1)[-1])
    with open(path, 'rb') as source:
        data = source.read(LIMIT + 1)
    if not 0 < len(data) <= LIMIT:
        raise ValueError('Maximum IR file size is 32 KiB')
    boundary = 'StickS3IrTransferBoundary'
    body = ('--%s\r\nContent-Disposition: form-data; name="ir"; filename="%s"\r\n'
            'Content-Type: application/octet-stream\r\n\r\n' % (boundary, name)).encode()
    body += data + ('\r\n--%s--\r\n' % boundary).encode()
    response = requests.post(_url(ip, key, 'upload'), data=body,
                             headers={'Content-Type': 'multipart/form-data; boundary=' + boundary})
    try:
        if response.status_code not in (200, 303):
            raise OSError('StickS3 returned HTTP %d' % response.status_code)
        return name
    finally:
        response.close()
