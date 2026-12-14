"""Assemble a dual-boot StickS3 image without writing to a connected device."""

import argparse
import hashlib
import struct
from pathlib import Path

from littlefs import LittleFS, UserContext


SECTOR = 0x1000
FLASH_SIZE = 0x800000
PARTITION_TABLE = 0x8000
IR_OLD_OFFSET, IR_OLD_SIZE = 0x670000, 0x180000
NVS_OLD_OFFSET, NVS_OLD_SIZE = 0x9000, 0x5000

LAYOUT = (
    ('nvs',        1, 0x02, 0x009000, 0x006000),
    ('phy_init',   1, 0x01, 0x00F000, 0x001000),
    ('factory',    0, 0x00, 0x010000, 0x4C0000),
    ('app0',       0, 0x10, 0x4D0000, 0x230000),
    ('sys',        1, 0x81, 0x700000, 0x0BB000),
    ('vfs',        1, 0x81, 0x7BB000, 0x01F000),
    ('custom_nvs', 1, 0x02, 0x7DA000, 0x005000),
    ('spiffs',     1, 0x82, 0x7DF000, 0x01F000),
    ('otadata',    1, 0x00, 0x7FE000, 0x002000),
)

BRUCE_LAYOUT = (
    ('nvs',        1, 0x02, 0x009000, 0x006000),
    ('phy_init',   1, 0x01, 0x00F000, 0x001000),
    ('factory',    0, 0x00, 0x010000, 0x490000),
    ('app0',       0, 0x10, 0x4A0000, 0x22B000),
    ('irfs',       1, 0x82, 0x6CB000, 0x01D000),
    ('spiffs',     1, 0x82, 0x6E8000, 0x101000),
    ('custom_nvs', 1, 0x02, 0x7E9000, 0x005000),
    ('coredump',   1, 0x03, 0x7EE000, 0x010000),
    ('otadata',    1, 0x00, 0x7FE000, 0x002000),
)

RETURN_HOOK = b'''\n# Hold side B to return to the custom firmware.
try:
    import stick_dual as _stick_dual
    _stick_dual.install()
except ImportError as _stick_error:
    print('Custom firmware shortcut unavailable:', _stick_error)
'''


def get_partitions(image):
    partitions = {}
    entries = bytearray()
    for pos in range(PARTITION_TABLE, PARTITION_TABLE + SECTOR, 32):
        entry = image[pos:pos + 32]
        if entry[:2] == b'\xeb\xeb':
            if hashlib.md5(entries).digest() != entry[16:32]:
                raise ValueError('Partition table checksum mismatch')
            return partitions
        magic, kind, subtype, offset, size, label, flags = struct.unpack('<HBBII16sI', entry)
        if magic != 0x50AA or flags or offset + size > FLASH_SIZE:
            raise ValueError('Unsupported partition table')
        partitions[label.rstrip(b'\0').decode()] = (kind, subtype, offset, size)
        entries.extend(entry)
    raise ValueError('Partition table checksum missing')


def region(image, table, name):
    offset, size = table[name][2:]
    part = image[offset:offset + size]
    if len(part) not in (size, size - SECTOR):
        raise ValueError(f'Truncated partition {name}')
    return part.ljust(size, b'\xff')


def read_tree(image):
    if not image.rstrip(b'\xff'):
        return [], {}
    fs = LittleFS(context=UserContext(buffer=bytearray(image)), block_size=SECTOR, block_count=len(image) // SECTOR)
    folders, files = [], {}
    for folder, children, names in fs.walk('/'):
        base = folder.rstrip('/') + '/'
        folders.extend(base + child for child in children)
        for name in names:
            path = base + name
            with fs.open(path, 'rb') as source:
                files[path] = source.read()
    return folders, files


def pack_tree(folders, files, size):
    context = UserContext(buffsize=size)
    fs = LittleFS(context=context, block_size=SECTOR, block_count=size // SECTOR, mount=False)
    fs.format()
    fs.mount()
    for folder in folders:
        fs.mkdir(folder)
    for path, data in files.items():
        with fs.open(path, 'wb') as output:
            if output.write(data) != len(data):
                raise ValueError(f'Incomplete write to {path}')
    fs.unmount()
    image = bytes(context.buffer)
    if read_tree(image)[1] != files:
        raise ValueError('Filesystem verification failed')
    return image


def prepare_uiflow_vfs(stock, stock_table, clean, clean_table, size):
    folders, original = read_tree(region(stock, stock_table, 'vfs'))
    _, clean_files = read_tree(region(clean, clean_table, 'vfs'))
    files = {path: data for path, data in original.items()
             if not path.startswith('/res/') or path in clean_files}
    anchor = b'import esp32\n'
    boot = files['/boot.py']
    if boot.count(anchor) != 1:
        raise ValueError('Unsupported UiFlow boot.py')
    files['/boot.py'] = boot.replace(anchor, anchor + RETURN_HOOK, 1)
    if '/libs' not in folders:
        folders.append('/libs')
    files['/libs/stick_dual.py'] = Path(__file__).with_name('stick_dual.py').read_bytes()
    compile(files['/boot.py'], 'boot.py', 'exec')
    return pack_tree(folders, files, size), len(original.keys() - files.keys())


def image_length(data):
    if len(data) < 24 or data[0] != 0xE9:
        raise ValueError('Invalid ESP application image')
    offset = 24
    for _ in range(data[1]):
        length = struct.unpack_from('<I', data, offset + 4)[0]
        offset += 8 + length
    length = (offset + 16) & ~15
    if data[23]:
        digest = hashlib.sha256(data[:length]).digest()
        if data[length:length + 32] != digest:
            raise ValueError('Invalid ESP application SHA-256')
        length += 32
    if length > len(data):
        raise ValueError('Truncated ESP application')
    return length


def assemble(stock, clean, custom, custom_nvs, custom_ir, boot_selector):
    stock_table, clean_table = get_partitions(stock), get_partitions(clean)
    layout = {name: (kind, subtype, offset, size) for name, kind, subtype, offset, size in LAYOUT}
    end = 0x9000
    for _, kind, _, offset, size in LAYOUT:
        if offset < end or offset % (0x10000 if kind == 0 else SECTOR) or size % SECTOR or offset + size > FLASH_SIZE:
            raise ValueError('Invalid dual-boot layout')
        end = offset + size
    if len(stock) != FLASH_SIZE or stock_table['factory'][2] != 0x10000:
        raise ValueError('Expected the original 8 MiB StickS3 backup')
    if len(custom_nvs) != NVS_OLD_SIZE or len(custom_ir) != IR_OLD_SIZE or len(boot_selector) != 2 * SECTOR:
        raise ValueError('Truncated custom backup or boot selection data')

    firmware = region(stock, stock_table, 'factory')
    firmware = firmware[:image_length(firmware)]
    custom = custom[:image_length(custom)]
    output = bytearray(b'\xff' * FLASH_SIZE)
    output[:PARTITION_TABLE] = stock[:PARTITION_TABLE]
    entries = b''.join(struct.pack('<HBBII16sI', 0x50AA, kind, sub, off, size, name.encode(), 0)
                       for name, kind, sub, off, size in LAYOUT)
    table = entries + b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(entries).digest()
    output[PARTITION_TABLE:PARTITION_TABLE + len(table)] = table

    system = pack_tree(*read_tree(region(stock, stock_table, 'sys')), layout['sys'][3])
    data, omitted = prepare_uiflow_vfs(stock, stock_table, clean, clean_table, layout['vfs'][3])
    custom_tree = pack_tree(*read_tree(custom_ir), layout['spiffs'][3])
    images = {'nvs': region(stock, stock_table, 'nvs'), 'phy_init': region(stock, stock_table, 'phy_init'),
              'factory': firmware, 'app0': custom, 'sys': system, 'vfs': data, 'custom_nvs': custom_nvs,
              'spiffs': custom_tree, 'otadata': boot_selector}
    for name, part in images.items():
        offset, size = layout[name][2:]
        if len(part) > size:
            raise ValueError(f'{name} does not fit ({len(part)} > {size} bytes)')
        output[offset:offset + len(part)] = part

    if get_partitions(output) != layout:
        raise ValueError('Generated partition table did not round-trip')
    return output, omitted


def assemble_bruce(bruce, stock, custom, custom_nvs, custom_ir, boot_selector):
    stock_table = get_partitions(stock)
    layout = {name: (kind, subtype, offset, size) for name, kind, subtype, offset, size in BRUCE_LAYOUT}
    end = 0x9000
    for _, kind, _, offset, size in BRUCE_LAYOUT:
        if offset < end or offset % (0x10000 if kind == 0 else SECTOR) or size % SECTOR or offset + size > FLASH_SIZE:
            raise ValueError('Invalid dual-boot layout')
        end = offset + size
    if len(stock) != FLASH_SIZE:
        raise ValueError('Expected the original 8 MiB StickS3 backup')
    if len(bruce) <= 0x10000 or bruce[0] != 0xE9:
        raise ValueError('Expected a merged Bruce firmware image')
    if len(custom_nvs) != NVS_OLD_SIZE or len(custom_ir) != IR_OLD_SIZE or len(boot_selector) != 2 * SECTOR:
        raise ValueError('Truncated custom backup or boot selection data')

    firmware = image_length(bruce[0x10000:0x4F0000])
    custom = custom[:image_length(custom)]
    output = bytearray(b'\xff' * FLASH_SIZE)
    output[:PARTITION_TABLE] = bruce[:PARTITION_TABLE]
    entries = b''.join(struct.pack('<HBBII16sI', 0x50AA, kind, sub, off, size, name.encode(), 0)
                       for name, kind, sub, off, size in BRUCE_LAYOUT)
    table = entries + b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(entries).digest()
    output[PARTITION_TABLE:PARTITION_TABLE + len(table)] = table

    custom_tree = pack_tree(*read_tree(custom_ir), layout['irfs'][3])
    bruce_tree = pack_tree([], {}, layout['spiffs'][3])
    images = {'nvs': bruce[0x9000:0x9000 + layout['nvs'][3]],
              'phy_init': region(stock, stock_table, 'phy_init'),
              'factory': bruce[0x10000:0x10000 + firmware],
              'app0': custom,
              'irfs': custom_tree,
              'spiffs': bruce_tree,
              'custom_nvs': custom_nvs,
              'coredump': b'\xff' * layout['coredump'][3],
              'otadata': boot_selector}
    for name, part in images.items():
        offset, size = layout[name][2:]
        if len(part) > size:
            raise ValueError(f'{name} does not fit ({len(part)} > {size} bytes)')
        output[offset:offset + len(part)] = part

    if get_partitions(output) != layout:
        raise ValueError('Generated partition table did not round-trip')
    return output, 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for value in ('stock', 'clean', 'custom_app', 'boot_selector', 'output'):
        parser.add_argument(value, metavar=value.replace('_', '-'), type=Path)
    parser.add_argument('--custom-nvs', type=Path)
    parser.add_argument('--custom-ir', type=Path)
    parser.add_argument('--bruce', type=Path, help='merged Bruce image replacing UiFlow2 in the factory partition')
    parser.add_argument('--prototype', action='store_true', help='use empty custom storage for offline layout validation')
    args = parser.parse_args()
    if not args.prototype and not (args.custom_nvs and args.custom_ir):
        parser.error('provide both current custom storage backups')
    nvs = args.custom_nvs.read_bytes() if args.custom_nvs else b'\xff' * NVS_OLD_SIZE
    ir = args.custom_ir.read_bytes() if args.custom_ir else b'\xff' * IR_OLD_SIZE
    custom_app = args.custom_app.read_bytes()
    boot_selector = args.boot_selector.read_bytes()
    if args.bruce:
        result, omitted = assemble_bruce(args.bruce.read_bytes(), args.stock.read_bytes(),
                                         custom_app, nvs, ir, boot_selector)
    else:
        result, omitted = assemble(args.stock.read_bytes(), args.clean.read_bytes(), custom_app,
                                   nvs, ir, boot_selector)
    with args.output.open('xb') as destination:
        destination.write(result)
    print(f'{args.output.name}: {len(result)} bytes, SHA-256 {hashlib.sha256(result).hexdigest()}')
    print(f'{omitted} old UiFlow resource files remain in the original backup' if omitted
          else 'Bruce gets its own spiffs partition; IR files live in irfs')


if __name__ == '__main__':
    main()
