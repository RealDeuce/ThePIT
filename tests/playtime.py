"""Exercise the real OpenDoors countdown and PIT player save over a local socket."""

import datetime
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile


def expect(peer, prompt):
    output = bytearray()
    while prompt not in output:
        chunk = peer.recv(8192)
        if not chunk:
            raise AssertionError(f"Missing {prompt!r}, last output {output[-200:]!r}")
        output.extend(chunk)


def play(directory, seconds, expire=False):
    profile = directory / "PLAYER.DAT"
    deadline = ""
    if seconds:
        end = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=seconds)
        deadline = end.strftime("%Y-%m-%dT%H:%M:%SZ")
    peer, door = socket.socketpair()
    with peer, door:
        drop = directory / "BBSDEV.DRP"
        fields = ["1.0", "socket", str(door.fileno()), "Player", "1", "80", "24",
                  "Y", "N", "2.0", deadline, "UTF-8", "und", "Test BBS", "Test",
                  "Operator", "sysop", "1", "N"]
        drop.write_bytes(("\r\n".join(fields) + "\r\n").encode())
        peer.settimeout(15)
        with subprocess.Popen([sys.argv[1], "/NODE=1", "/PATH=."], cwd=directory,
                              env=dict(os.environ, BBSDEV_DRP=str(drop)),
                              stdin=subprocess.DEVNULL, pass_fds=(door.fileno(),)) as game:
            door.close()
            try:
                expect(peer, b"<Space Bar>")
                peer.sendall(b" ")
                if not profile.exists():
                    expect(peer, b"COLOR MONITOR")
                    peer.sendall(b"yne\r\r\r")
                    expect(peer, b"<PRESS ANY KEY>")
                    peer.sendall(b" ")
                expect(peer, b"FAST LOGON")
                peer.sendall(b"y")
                expect(peer, b"<?>Menu?")
                if not expire:
                    peer.sendall(b"x")
                expect(peer, b"RETURNING YOU TO THE SYSTEM")
                status = game.wait(timeout=5)
                if status != (3 if expire else 0):
                    raise AssertionError(f"Unexpected PIT exit status {status}")
            finally:
                if game.poll() is None:
                    game.kill()
    # PIT417_PROFILE_MINUTES in the first 4.17 player record.
    return int.from_bytes(profile.read_bytes()[0xc9:0xcb], "little")


with tempfile.TemporaryDirectory(dir=os.getcwd()) as work:
    directory = Path(work) / "game"
    shutil.copytree(sys.argv[2], directory)
    # Stock daily allowance is 60 minutes. A deadline within the next
    # minute consumes one OpenDoors tick when the BBS ends the session.
    for seconds, expire, expected in [(0, False, 60), (6000, False, 60),
                                      (600, False, 60), (5, True, 59)]:
        saved = play(directory, seconds, expire)
        if saved != expected:
            raise AssertionError(f"BBS limit {seconds}s: saved {saved}, expected {expected}")
