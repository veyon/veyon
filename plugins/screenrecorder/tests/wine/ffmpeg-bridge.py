#!/usr/bin/env python3
"""Test helper: runs the native ffmpeg for the Windows stand-in (see ffmpeg-standin.c)."""
import socket, struct, subprocess, sys, threading, time

LOG = sys.argv[1]

def log(text):
    with open(LOG, "a") as f:
        f.write(time.strftime("%H:%M:%S ") + text + "\n")

def recv_exact(conn, size):
    data = b""
    while len(data) < size:
        chunk = conn.recv(size - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data

def handle(conn):
    try:
        size = struct.unpack("!I", recv_exact(conn, 4))[0]
        args = [a.decode("utf-8", "replace") for a in recv_exact(conn, size).split(b"\0")[:-1]]
        log("ARGS " + repr(args))
        # the output file is a Windows path on Wine's Z: drive
        out = args[-1]
        if out[:2].lower() == "z:":
            out = out[2:]
        args[-1] = out.replace("\\", "/")
        start = time.time()
        process = subprocess.Popen(["/usr/bin/ffmpeg"] + args, stdin=subprocess.PIPE, stderr=subprocess.PIPE)
        total = 0
        try:
            while True:
                chunk = conn.recv(1 << 20)
                if not chunk:
                    break
                total += len(chunk)
                process.stdin.write(chunk)
        except (BrokenPipeError, ConnectionError) as e:
            log("input ended with " + repr(e))
        process.stdin.close()
        err = process.stderr.read()
        code = process.wait()
        log("DONE code=%d bytes=%d seconds=%.1f stderr=%r" % (code, total, time.time() - start, err[-300:]))
        try:
            conn.sendall(struct.pack("!I", code & 0xffffffff) + err)
        except OSError as e:
            log("reply failed " + repr(e))
    except Exception as e:
        log("ERROR " + repr(e))
    finally:
        conn.close()

server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", 17999))
server.listen(16)
log("bridge listening")
while True:
    conn, _ = server.accept()
    threading.Thread(target=handle, args=(conn,), daemon=True).start()
