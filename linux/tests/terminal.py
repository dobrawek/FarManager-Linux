"""Exercise the read-only preview through a real pseudo-terminal."""
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import tempfile
import termios
import time


def expect(text):
    data = b""
    deadline = time.monotonic() + 4
    while text.encode() not in data:
        if not select.select([master], [], [], max(0, deadline - time.monotonic()))[0]:
            raise AssertionError((text, data[-500:]))
        data += os.read(master, 8192)


with tempfile.TemporaryDirectory() as root:
    left = Path(root, "left")
    right = Path(root, "right")
    (left / "alpha").mkdir(parents=True)
    (left / "alpha" / "inside-first").touch()
    (left / "żółć").mkdir()
    (left / "żółć" / "inside-left").touch()
    (right / "child").mkdir(parents=True)
    (right / "child" / "inside-right").touch()
    (left / "name\x1b[31m").touch()
    master, slave = pty.openpty()
    termios.tcsetwinsize(slave, (24, 120))
    original = termios.tcgetattr(slave)
    proc = subprocess.Popen(["./bin/far-preview", left, right], stdin=slave,
                            stdout=slave, stderr=slave, env=dict(os.environ, TERM="xterm-256color"))
    try:
        expect("name?[31m")
        os.write(master, b"\x1bOP")
        expect("Any key to close")
        os.write(master, b"\x1b")
        os.write(master, b"\x1b[F\x1b[H\r")
        expect("inside-first")
        os.write(master, b"\x7f")
        expect("alpha")
        os.write(master, b"\x1b[B\r")
        expect("inside-left")
        os.write(master, b"\x7f")
        expect("alpha")
        os.write(master, b"\t\r")
        expect("inside-right")
        os.write(master, b"?")
        expect("Any key to close")
        for size, label in [((3, 25), "Resize terminal"), ((20, 100), "inside-right")]:
            termios.tcsetwinsize(slave, size)
            proc.send_signal(signal.SIGWINCH)
            expect(label)
        os.write(master, b"q")
        assert proc.wait(timeout=3) == 0
        assert original == termios.tcgetattr(slave)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(slave)
        os.close(master)
