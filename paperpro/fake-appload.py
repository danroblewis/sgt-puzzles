#!/usr/bin/env python3
"""A stand-in for AppLoad's qtfb server, to test the front end's socket
protocol off the tablet. It serves /tmp/qtfb.sock, hands the client a
shared-memory framebuffer, sends it the input events in a script, logs the
updates it gets back and saves the framebuffer as PNG (via Qt's own format:
raw RGB888 -> a binary PPM, converted later).

Usage: fake-appload.py OUTDIR CMD...   (CMD runs with QTFB_KEY set)
Script (stdin): tap X Y | pen X Y | long X Y | drag X1 Y1 X2 Y2 | wait S | shot NAME
"""
import os, socket, struct, subprocess, sys, time, mmap

W, H = 1620, 2160
out = sys.argv[1]
cmd = sys.argv[2:]
os.makedirs(out, exist_ok=True)
path = "/tmp/qtfb.sock"
if os.path.exists(path):
    os.unlink(path)
srv = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
srv.bind(path)
srv.listen(1)
env = dict(os.environ, QTFB_KEY="1234")
proc = subprocess.Popen(cmd, env=env)
srv.settimeout(20)
c, _ = srv.accept()
msg = c.recv(64)
assert len(msg) == 24, len(msg)
mtype, = struct.unpack_from("<B", msg, 0)
key, fmt, w, h = struct.unpack_from("<iBxHH", msg, 4)
print(f"init: type={mtype} key={key} fmt={fmt} size={w}x{h}")
assert (mtype, key, fmt, w, h) == (2, 1234, 1, W, H)
shmkey = 4242
size = W * H * 3
fd = os.open(f"/dev/shm/qtfb_{shmkey}", os.O_RDWR | os.O_CREAT, 0o666)
os.ftruncate(fd, size)
fb = mmap.mmap(fd, size)
c.send(struct.pack("<B7xiiQ", 0, shmkey, 0, size))   # 32 bytes
c.settimeout(0.05)

updates = []
def drain(t=0.3):
    end = time.time() + t
    while time.time() < end:
        try:
            m = c.recv(64)
        except socket.timeout:
            continue
        if not m:
            return False
        t_ = m[0]
        if t_ == 1:
            ut, x, y, w_, h_ = struct.unpack_from("<iiiii", m, 4)
            updates.append(("all",) if ut == 0 else (x, y, w_, h_))
        elif t_ == 6:
            updates.append(("full-refresh",))
        else:
            updates.append(("msg", t_))
    return True

def send_input(kind, dev, x, y):
    c.send(struct.pack("<B7xiiiii4x", 4, kind, dev, x, y, 0))

TP, TR, TU, PP, PR, PU = 0x10, 0x11, 0x12, 0x20, 0x21, 0x22
drain(2.0)
print("start:", updates); updates.clear()
for line in sys.stdin:
    a = line.split()
    if not a or a[0].startswith("#"):
        continue
    n = list(map(int, a[1:])) if a[0] != "shot" else []
    if a[0] == "tap":
        send_input(TP, 3, *n); send_input(TR, 3, *n)
    elif a[0] == "pen":
        send_input(PP, 0, *n); send_input(PR, 0, *n)
    elif a[0] == "long":
        send_input(TP, 3, *n); time.sleep(0.7); send_input(TR, 3, *n)
    elif a[0] == "drag":
        x1, y1, x2, y2 = n
        send_input(TP, 3, x1, y1)
        for i in range(1, 9):
            send_input(TU, 3, x1 + (x2 - x1) * i // 8, y1 + (y2 - y1) * i // 8)
            time.sleep(0.03)
        send_input(TR, 3, x2, y2)
    elif a[0] == "wait":
        time.sleep(float(a[1]))
    elif a[0] == "shot":
        drain(0.5)
        with open(os.path.join(out, a[1] + ".ppm"), "wb") as f:
            f.write(b"P6 %d %d 255\n" % (W, H)); f.write(fb[:])
        continue
    alive = drain(1.0)
    print(f"{line.strip():28s} -> {updates}"); updates.clear()
    if not alive:
        print("client closed"); break
c.close()
proc.wait(timeout=5)
print("client exit code:", proc.returncode)
os.unlink(f"/dev/shm/qtfb_{shmkey}")
