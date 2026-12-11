#!/usr/bin/env python3
"""wss_echo – Echo über TLS für die Tests von net.websocket und net.tls.

Erzeugt mit dem openssl-Werkzeug ein frisches, selbst signiertes Zertifikat
für "localhost" (nur für diesen Lauf, im Temp-Ordner), startet einen Echo-
Server auf einem freien Port (IPv4 und IPv6) und ruft das Testprogramm mit
  NHAL_WSS_URL=wss://localhost:<port>/echo   NHAL_WSS_CA=<zertifikat.pem>
sowie NHAL_TLS_PORT=<port>, NHAL_TLS_CA=<zertifikat.pem> und NHAL_TLS_DIR=<ordner>
auf. Im Ordner liegen für den Server-Test von net.tls außerdem key.pem
(PKCS#8), key_pkcs1.pem, ec_cert.pem mit ec_key.pem (P-256, PKCS#8) und
ec_key_sec1.pem. Beginnt die
erste Anfrage nicht mit "GET ", schickt der Server einfach alle Bytes zurück
(für net.tls). Ohne openssl läuft das Programm ohne diese Variablen (TLS-Teil
übersprungen).

Aufruf: wss_echo.py <testprogramm> [argumente …]
"""
from __future__ import annotations

import base64
import hashlib
import os
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def make_cert(folder: str) -> tuple[str, str] | None:
    tool = shutil.which("openssl")
    if not tool:
        return None
    cert, key = os.path.join(folder, "cert.pem"), os.path.join(folder, "key.pem")
    conf = os.path.join(folder, "req.cnf")
    with open(conf, "w", encoding="ascii") as f:
        f.write("[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n[dn]\nCN=localhost\n"
                "[ext]\nsubjectAltName=DNS:localhost\nbasicConstraints=critical,CA:TRUE\n"
                "keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign\nextendedKeyUsage=serverAuth\n")
    r = subprocess.run([tool, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256", "-days", "2",
                        "-keyout", key, "-out", cert, "-config", conf],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if r.returncode != 0:
        return None
    # Für den Server-Test von net.tls: EC-Schlüssel und die älteren PEM-Formen
    ec_cert, ec_key = os.path.join(folder, "ec_cert.pem"), os.path.join(folder, "ec_key.pem")
    steps = [
        [tool, "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-sha256", "-days", "2",
         "-keyout", ec_key, "-out", ec_cert, "-config", conf],
        [tool, "pkey", "-in", key, "-traditional", "-out", os.path.join(folder, "key_pkcs1.pem")],
        [tool, "pkey", "-in", ec_key, "-traditional", "-out", os.path.join(folder, "ec_key_sec1.pem")],
    ]
    for step in steps:
        subprocess.run(step, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return cert, key


def recv_exact(conn, n: int) -> bytes:
    data = b""
    while len(data) < n:
        part = conn.recv(n - len(data))
        if not part:
            raise ConnectionError
        data += part
    return data


def frame(b0: int, payload: bytes) -> bytes:
    n = len(payload)
    if n < 126:
        head = bytes([b0, n])
    elif n < 65536:
        head = bytes([b0, 126]) + struct.pack(">H", n)
    else:
        head = bytes([b0, 127]) + struct.pack(">Q", n)
    return head + payload


def serve_one(conn) -> None:
    try:
        req = b""
        while b"\r\n\r\n" not in req:
            part = conn.recv(65536)
            if not part:
                return
            req += part
            if len(req) >= 4 and not req.startswith(b"GET "):
                data = req  # reines Echo
                while data:
                    conn.sendall(data)
                    data = conn.recv(65536)
                return
        key = b""
        for line in req.split(b"\r\n"):
            if line.lower().startswith(b"sec-websocket-key:"):
                key = line.split(b":", 1)[1].strip()
        acc = base64.b64encode(hashlib.sha1(key + GUID).digest())
        conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     b"Sec-WebSocket-Accept: " + acc + b"\r\n\r\n")
        while True:
            b0, b1 = recv_exact(conn, 2)
            n = b1 & 127
            if n == 126:
                n = struct.unpack(">H", recv_exact(conn, 2))[0]
            elif n == 127:
                n = struct.unpack(">Q", recv_exact(conn, 8))[0]
            mask = recv_exact(conn, 4)
            data = bytes(c ^ mask[i & 3] for i, c in enumerate(recv_exact(conn, n)))
            op = b0 & 15
            if op == 8:
                conn.sendall(frame(0x88, data[:2]))
                return
            if op in (1, 2):
                conn.sendall(frame(0x80 | op, data))
    except (OSError, ConnectionError, ValueError):
        pass
    finally:
        conn.close()


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    env = dict(os.environ)
    with tempfile.TemporaryDirectory() as folder:
        made = make_cert(folder)
        if made:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(*made)
            sock = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
            sock.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
            sock.bind(("::", 0))
            sock.listen(8)
            port = sock.getsockname()[1]

            def accept_loop() -> None:
                while True:
                    try:
                        raw, _ = sock.accept()
                    except OSError:
                        return
                    def handle(raw=raw) -> None:
                        try:
                            serve_one(ctx.wrap_socket(raw, server_side=True))
                        except (OSError, ssl.SSLError):
                            raw.close()
                    threading.Thread(target=handle, daemon=True).start()

            threading.Thread(target=accept_loop, daemon=True).start()
            env["NHAL_WSS_URL"] = f"wss://localhost:{port}/echo"
            env["NHAL_WSS_CA"] = made[0]
            env["NHAL_TLS_PORT"] = str(port)
            env["NHAL_TLS_CA"] = made[0]
            env["NHAL_TLS_DIR"] = folder
        else:
            print("wss_echo: kein openssl-Werkzeug – wss:// wird übersprungen", flush=True)
        return subprocess.run(sys.argv[1:], env=env).returncode


if __name__ == "__main__":
    sys.exit(main())
