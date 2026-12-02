#!/usr/bin/env python3
# Rewrites etc2comp's ETC2 RGBA8 output (a KTX1 file: the image's real size, then whole 4x4 blocks)
# as KTX2, the container the 2D canvas reads (docs/compressed-textures.md, Gpu2dCanvasImage
# Compressed.rae): the same blocks, one level, no supercompression. Standard library only.
#
#   python3 tools/ktx1ToKtx2.py <in.ktx> <out.ktx2>
import struct
import sys

vkFormatEtc2Rgba8Unorm = 151
ktx1Identifier = bytes((0xAB, 0x4B, 0x54, 0x58, 0x20, 0x31, 0x31, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A))
glEtc2Rgba8 = 0x9278
blockSide = 4
blockBytes = 16


def dataFormatDescriptor():
    # Khronos Data Format: one basic descriptor block for ETC2 RGBA (EAC alpha in the block's first
    # 8 bytes, the ETC2 color in the last 8), linear transfer (UNORM), BT.709 primaries
    samples = [
        # bitOffset, bitLength - 1, channel (15 = ETC2 alpha, 2 = ETC2 color), lower, upper
        (0, 63, 15),
        (64, 63, 2),
    ]
    blockSize = 24 + 16 * len(samples)
    body = struct.pack("<I", 0)  # vendorId 0 (Khronos), descriptorType 0 (basic)
    body += struct.pack("<HH", 2, blockSize)  # versionNumber 2, descriptorBlockSize
    body += bytes((161, 1, 1, 0))  # colorModel ETC2, primaries BT709, transfer linear, flags
    body += bytes((blockSide - 1, blockSide - 1, 0, 0))  # texel block dimensions minus one
    body += bytes((blockBytes, 0, 0, 0, 0, 0, 0, 0))  # bytesPlane0..7
    for offset, lengthMinusOne, channel in samples:
        body += struct.pack("<HBB", offset, lengthMinusOne, channel)
        body += bytes(4)  # samplePosition 0..3
        body += struct.pack("<II", 0, 0xFFFFFFFF)  # sampleLower, sampleUpper
    return struct.pack("<I", 4 + len(body)) + body


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: ktx1ToKtx2.py <in.ktx> <out.ktx2>")
    source, destination = sys.argv[1], sys.argv[2]
    data = open(source, "rb").read()
    if data[:12] != ktx1Identifier:
        sys.exit(f"ktx1ToKtx2: {source} is not a KTX1 file")
    # KTX1: 64 bytes of header, the key/value data, then level 0's byte count and its blocks
    glInternalFormat, = struct.unpack_from("<I", data, 28)
    width, height, depth = struct.unpack_from("<III", data, 36)
    keyValueBytes, = struct.unpack_from("<I", data, 60)
    if glInternalFormat != glEtc2Rgba8 or depth != 0 or width < 1 or height < 1:
        sys.exit(f"ktx1ToKtx2: {source} is not a 2D ETC2 RGBA8 KTX1 file")
    blocksAcross = (width + blockSide - 1) // blockSide
    blocksDown = (height + blockSide - 1) // blockSide
    levelBytes = blocksAcross * blocksDown * blockBytes
    start = 64 + keyValueBytes + 4
    blocks = data[start:start + levelBytes]
    if len(blocks) != levelBytes:
        sys.exit(f"ktx1ToKtx2: {source} is cut short")
    descriptor = dataFormatDescriptor()
    headerBytes = 80
    levelIndexBytes = 24
    descriptorOffset = headerBytes + levelIndexBytes
    levelOffset = descriptorOffset + len(descriptor)
    levelOffset += (-levelOffset) % blockBytes  # the level starts on a whole block
    out = bytes((0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A))
    # vkFormat, typeSize, width, height, depth, layers, faces, levels, supercompression
    out += struct.pack("<9I", vkFormatEtc2Rgba8Unorm, 1, width, height, 0, 0, 1, 1, 0)
    # the descriptor's offset and length, no key/value data, no supercompression data
    out += struct.pack("<IIIIQQ", descriptorOffset, len(descriptor), 0, 0, 0, 0)
    out += struct.pack("<QQQ", levelOffset, levelBytes, levelBytes)
    out += descriptor
    out += bytes(levelOffset - len(out))
    out += blocks
    open(destination, "wb").write(out)


main()
