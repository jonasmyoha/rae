"""Write example 161's splash picture, without third-party packages: 1280 x 720, a dusk sky over a
row of hills and the word-free mark of a sun, as a placeholder a program swaps for its own.

    python3 examples/161_splash/makeSplash.py examples/161_splash/assets/splash.png
"""
import math
import struct
import sys
import zlib

WIDTH, HEIGHT = 1280, 720


def pixel(x, y):
    t = y / HEIGHT
    sky = (int(40 + 150 * t), int(60 + 90 * t), int(120 + 40 * (1 - t)))
    sun = math.hypot(x - WIDTH * 0.68, y - HEIGHT * 0.42)
    if sun < 90:
        return (255, 214, 120)
    hill = HEIGHT * (0.72 + 0.06 * math.sin(x / 140.0) + 0.03 * math.sin(x / 47.0))
    if y > hill:
        return (34, int(70 + 30 * math.sin(x / 90.0)), 52)
    glow = max(0.0, 1.0 - sun / 400.0) * 60
    return tuple(min(255, int(c + glow)) for c in sky)


def write(path):
    rows = b''.join(b'\0' + b''.join(struct.pack('BBB', *pixel(x, y)) for x in range(WIDTH)) for y in range(HEIGHT))
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', WIDTH, HEIGHT, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)
    print(f'{path}: {len(png)} bytes')


if __name__ == '__main__':
    write(sys.argv[1])
