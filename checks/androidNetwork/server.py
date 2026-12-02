#!/usr/bin/env python3
# The local server checks/androidNetwork talks to: GET answers a small JSON body, POST answers
# with the length it read, and GET /ws is a WebSocket that echoes each text message. Standard
# library only. Usage: python3 server.py [port] (default 8765); on Android the app reaches it
# through `adb reverse tcp:8765 tcp:8765`.
import base64
import hashlib
import http.server
import socketserver
import struct
import sys

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def read_exact(stream, count):
    data = b""
    while len(data) < count:
        chunk = stream.read(count - len(data))
        if not chunk:
            raise ConnectionError("closed")
        data += chunk
    return data


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, body):
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.close_connection = True

    def do_GET(self):
        if self.path.startswith("/ws") and self.headers.get("Upgrade", "").lower() == "websocket":
            self.web_socket()
            return
        self.reply('{"ok":true,"path":"%s"}' % self.path)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length) if length > 0 else b""
        self.reply('{"ok":true,"read":%d}' % len(body))

    def web_socket(self):
        key = self.headers.get("Sec-WebSocket-Key", "")
        accept = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        try:
            while True:
                first, second = read_exact(self.rfile, 2)
                opcode = first & 0x0F
                length = second & 0x7F
                if length == 126:
                    length = struct.unpack(">H", read_exact(self.rfile, 2))[0]
                elif length == 127:
                    length = struct.unpack(">Q", read_exact(self.rfile, 8))[0]
                mask = read_exact(self.rfile, 4) if second & 0x80 else b"\0\0\0\0"
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(read_exact(self.rfile, length)))
                if opcode == 8:
                    self.wfile.write(b"\x88\x02" + payload[:2])
                    self.wfile.flush()
                    break
                if opcode == 9:
                    self.wfile.write(bytes([0x8A, len(payload)]) + payload)
                elif opcode in (1, 2):
                    head = bytes([0x80 | opcode])
                    if len(payload) < 126:
                        head += bytes([len(payload)])
                    else:
                        head += bytes([126]) + struct.pack(">H", len(payload))
                    self.wfile.write(head + payload)
                self.wfile.flush()
        except (ConnectionError, OSError):
            pass
        self.close_connection = True


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    Server(("127.0.0.1", port), Handler).serve_forever()
