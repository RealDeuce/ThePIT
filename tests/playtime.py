"""Exercise OpenDoors PTERM output, the countdown and PIT player saves over a local socket."""

import binascii
from contextlib import contextmanager
import datetime
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile


DROP_TYPES = {"door.sys": 0, "door32.sys": 9, "BBSDEV.DRP": 10, "DOORDROP.INI": 11}
WILDCAT = 12  # Same DOOR.SYS filename, with companion discovery enabled.
DROP_ENV = {"BBSDEV.DRP": "BBSDEV_DRP", "DOORDROP.INI": "DOORDROP_INI"}

# Keep socket tests off the desktop unless a display was explicitly selected.
os.environ.setdefault("OPENDOORS_LOCAL_DISPLAY", "off")


def expect(peer, prompt):
    output = bytearray()
    while prompt not in output:
        chunk = peer.recv(8192)
        if not chunk:
            raise AssertionError(f"Missing {prompt!r}, last output {output[-200:]!r}")
        output.extend(chunk)
    return output


def select_drop(directory, name, wildcat=False):
    path = directory / "CONFIG" / "DEFAULT.CFG"
    config = bytearray(path.read_bytes())
    config[0x56] = WILDCAT if wildcat else DROP_TYPES[name]
    # Preserve the signed-byte PIT record checksum used by CONTROL.
    crc = 0xffff
    for byte in memoryview(config)[:-2].cast("b"):
        crc = binascii.crc_hqx(b"\0", crc) ^ (byte & 0xffff)
    config[-2:] = (crc ^ 0xffff).to_bytes(2, "little")
    path.write_bytes(config)


def launcher_env(directory):
    env = os.environ.copy()
    for filename, variable in DROP_ENV.items():
        env[variable] = str(directory / filename)
    return env


def check_missing_drop(directory, name):
    select_drop(directory, name)
    # Leave competing launcher paths set to catch unintended fallback.
    env = launcher_env(directory)
    if name in DROP_ENV:
        del env[DROP_ENV[name]]
    expect_drop_error(directory, env, DROP_ENV.get(name, name))


def expect_drop_error(directory, env, expected):
    result = subprocess.run([sys.argv[1], "/NODE=1", "/PATH=."], cwd=directory,
                            env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
    if result.returncode != 1 or expected.upper().encode() not in result.stderr.upper():
        raise AssertionError(f"Expected a {expected} error, got {result.stderr!r}")


@contextmanager
def call(directory, seconds, name, sockets=None, *, wildcat=False, drop_dir=None):
    select_drop(directory, name, wildcat)
    deadline = ""
    if seconds:
        end = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=seconds)
        deadline = end.strftime("%Y-%m-%dT%H:%M:%SZ")
    peer, door = socket.socketpair() if sockets is None else sockets
    with peer, door:
        # Only the selected format has a usable socket. Leave the others
        # present, including the environment variable OpenDoors checks first.
        for filename in DROP_TYPES:
            (directory / filename).write_bytes(b"")
        drop = (drop_dir or directory) / name
        handle = str(door.fileno())
        if name == "door.sys":
            fields = ["COM0:SOCKET" + handle, "38400", "8", "1", "38400", "Y", "Y",
                      "Y", "Y", "Player", "Here", "", "", "", "20", "1", "01/01/26",
                      "3600", "60", "NG", "24", "N", "1", "1", "01/01/27", "1",
                      "Z", "0", "0", "0", "0"]
            if (directory / "USERINFO.DAT").exists():
                # A full Wildcat layout has 52 fields, with the alias at 36.
                fields.extend(["0"] * (52 - len(fields)))
                fields[35] = "Player"
        elif name == "door32.sys":
            fields = ["2", handle, "38400", "Test BBS", "1", "Player", "Player",
                      "20", "60", "1", "1"]
        elif name == "DOORDROP.INI":
            fields = ["FILE_TIME=2026-01-01T00:00:00Z", "SYS_SOFTWARE=Fixture",
                      "SYS_NAME=Test BBS", "SYS_OP=Operator", "SYS_NODE_NUM=1",
                      "COMM_TYPE=socket", "COMM_HANDLE=" + handle, "COMM_CHARSET=UTF-8",
                      "USER_ALIAS=Player", "USER_NUMBER=1", "USER_KEY=Player",
                      "TERM_TYPE=ansi", "TERM_COLS=80", "TERM_ROWS=24", "IDLE_LIMIT=2"]
        else:
            fields = ["1.0", "socket", handle, "Player", "1", "80", "24",
                      "Y", "N", "2.0", deadline, "UTF-8", "und", "Test BBS", "Test",
                      "Operator", "sysop", "1", "N"]
        drop.write_bytes(("\r\n".join(fields) + "\r\n").encode())
        peer.settimeout(15)
        with subprocess.Popen([sys.argv[1], "/NODE=1", f"/PATH={drop_dir or '.'}"], cwd=directory,
                              env=dict(launcher_env(directory), OPENDOORS_TELNET_BINARY="BOTH"),
                              stdin=subprocess.DEVNULL, pass_fds=(door.fileno(),)) as game:
            door.close()
            try:
                yield peer, game
            finally:
                if game.poll() is None:
                    game.kill()


def read_packet(stream, sequence, telnet=False):
    if stream.read(1) != b"\x18":
        raise AssertionError("Missing 421 packet")
    packet = bytearray()
    while True:
        byte = stream.read(1)
        if not byte or byte == b"\x18":
            raise AssertionError("Incomplete 421 packet")
        if byte == b"\x04":
            break
        if byte == b"\x10":
            byte = stream.read(1)
            if byte not in (b"\x24", b"\x30", b"\x38"):
                raise AssertionError("Unexpected packet escape")
            byte = bytes([byte[0] ^ 0x20])
        if telnet and byte == b"\xff" and stream.read(1) != byte:
            raise AssertionError("Undoubled Telnet IAC in 421 packet")
        packet.extend(byte)
    if (len(packet) < 7 or packet[0] != sequence
            or binascii.crc32(packet[:-4]) != int.from_bytes(packet[-4:], "little")):
        raise AssertionError(f"Invalid 421 packet {packet.hex()}")
    entries = []
    pos = 1
    while pos < len(packet) - 4:
        tag = int.from_bytes(packet[pos:pos+2], "little")
        pos += 2
        size = tag & 0x7fff
        if size > 512 or pos + size > len(packet) - 4:
            raise AssertionError("Invalid 421 entry size")
        entries.append((bool(tag & 0x8000), bytes(packet[pos:pos+size])))
        pos += size
    return entries


def play_packets(peer, game, stream, telnet=False):
    ack = b"\x06\x06"
    ack1 = b"\x16\x16"

    def key(value):
        # Unchanged client-to-door one-byte frames, including ENQ.
        peer.sendall(b"\x05\x18\x01\x00" + bytes([value, value ^ 15, 0x1e, 4]))
        if stream.read(2) != ack:
            raise AssertionError(f"Missing ACK for key {value}")

    startup = read_packet(stream, 0, telnet)
    if (len(startup) != 13 or startup[0] != (False, b"\0\0")
            or [len(data) for raw, data in startup if not raw][-3:] != [43, 48, 32]):
        raise AssertionError("Expected startup and equipment together")
    peer.sendall(b"\x15\x15")
    if read_packet(stream, 0, telnet) != startup:
        raise AssertionError("421 startup changed on retry")
    peer.sendall(ack)
    key(ord("Y"))
    music = read_packet(stream, 1, telnet)
    if len(music) != 1 or not music[0][0] or not music[0][1].startswith(b"\x1b[M"):
        raise AssertionError("Expected a raw music entry")
    peer.sendall(ack1)
    key(ord("N"))
    key(ord("E"))
    peer.sendall(b"Caf\x82\r")
    alias = read_packet(stream, 0, telnet)
    if alias != [(True, b"\x05"), (False, b"\x06"), (False, b"\x0f"), (False, b"\0\0")]:
        raise AssertionError("Missing alias event or duplicate check")
    peer.sendall(ack + b"\r\r")
    key(32)
    registration = read_packet(stream, 1, telnet)
    if len(registration) != 6 or registration[0][1][2:7] != b"Caf\x82\0":
        raise AssertionError("Missing 421 player registration or accented alias")
    raw, countdown = registration[1]
    limit = 3600 if telnet else 70
    if raw or len(countdown) != 4 or not limit - 5 <= int.from_bytes(countdown, "little") <= limit:
        raise AssertionError(f"Unexpected 421 time record {countdown!r}")
    peer.sendall(ack1)
    key(ord("Y"))
    if len(read_packet(stream, 0, telnet)) != 6:
        raise AssertionError("Missing fast login records")
    peer.sendall(ack)
    key(ord("X"))
    if b"RETURNING YOU TO THE SYSTEM" not in stream.readline() or game.wait(timeout=5) != 0:
        raise AssertionError("Failed 421 handoff")


def check_pterm(directory):
    # Exercise both protocol versions on TCP connections. The first startup
    # record is the single-node flag (zero) with two high-bit CRC bytes.
    ack = b"\x06\x06"
    yes = bytes.fromhex("18 01 00 59 56 1e 04")
    request = bytes.fromhex("05 18 01 00 05 0a 1e 04 18 02 00 01 00 f0 e3 04 "
                            "18 02 00 50 00 f0 b2 04")
    negotiate = bytes.fromhex("18 01 00 58 57 1e 04")
    legacy = bytes.fromhex("18 02 00 9f 01 01 63 04")
    packets = bytes.fromhex("18 02 00 a5 01 01 59 04")
    newer = bytes.fromhex("18 02 00 a6 01 01 5a 04")
    no = bytes.fromhex("18 01 00 4e 41 1e 04")
    flag = bytes.fromhex("18 02 00 00 00 f0 e2 04")
    opening = ack * 3 + yes
    for name, version in (("BBSDEV.DRP", legacy), ("door32.sys", legacy),
                          ("BBSDEV.DRP", packets), ("door32.sys", packets)):
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            caller = socket.create_connection(listener.getsockname())
            door, _ = listener.accept()
        # Keep the BBS copy open to check its settings across the handoff.
        door.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 0)
        path = directory if version == legacy else directory.parent / ("packets-" + name)
        if version == packets:
            shutil.copytree(directory, path)
        # Check a partial-minute BBS deadline in the existing 421 time record.
        seconds = 70 if name == "BBSDEV.DRP" and version == packets else 0
        with door, call(path, seconds, name, sockets=(caller, door.dup())) as (peer, game):
            expect(peer, b"\x1b[1;1H\x1b[1;1H")
            if not door.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY):
                raise AssertionError(f"Nagle still enabled at the {name} ANSI prompt")
            peer.sendall(request + ack * 2 + version + ack)
            expected = opening + negotiate + ack + yes
            with peer.makefile("rb") as stream:
                if stream.read(len(expected)) != expected:
                    raise AssertionError(f"Missing PTERM activation over {name}")
                if version == packets:
                    play_packets(peer, game, stream, name == "door32.sys")
                else:
                    # 415 must start the header without waiting for the flag ACK.
                    if stream.read(len(flag) + 3) != flag + b"\x18\x1b\x00":
                        raise AssertionError(f"Missing windowed PTERM startup over {name}")
                    peer.sendall(b"\x15\x15")
                    if game.wait(timeout=5) != 1:
                        raise AssertionError("Expected PIT to stop on a mid-window NAK")
            if door.getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY):
                raise AssertionError(f"TCP_NODELAY not restored on return to {name}")

    # Local streams have no TCP_NODELAY. After version fallback, withhold
    # all 13 startup and equipment ACKs, then reject armor.
    with call(directory, 0, "BBSDEV.DRP") as (peer, game):
        expect(peer, b"\x1b[1;1H\x1b[1;1H")
        peer.sendall(request)
        with peer.makefile("rb") as stream:
            if stream.read(len(opening)) != opening:
                raise AssertionError("Missing PTERM opening reply")
            peer.sendall(ack)
            if stream.read(len(negotiate)) != negotiate:
                raise AssertionError("Missing PTERM version negotiation")
            peer.sendall(ack + newer)
            if stream.read(len(ack + no)) != ack + no:
                raise AssertionError("Expected rejection of protocol 422")
            peer.sendall(ack + legacy)
            if stream.read(len(ack + yes)) != ack + yes:
                raise AssertionError("Expected fallback to protocol 415")
            peer.sendall(ack)
            for _ in range(13):
                header = stream.read(3)
                if len(header) != 3 or header[0] != 0x18:
                    raise AssertionError(f"Missing startup record {header.hex()}")
                record = header + stream.read(int.from_bytes(header[1:], "little") + 3)
            if len(record) != 32 + 6:
                raise AssertionError("Missing armor record")
            peer.sendall(ack * 12)
            for _ in range(2):
                peer.sendall(b"\x15\x15")
                if stream.read(len(record)) != record:
                    raise AssertionError("Expected the same armor record on retry")
            peer.sendall(b"\x15\x15")
            if game.wait(timeout=5) != 1:
                raise AssertionError("Expected PIT to stop after three rejections")


def check_long_path(directory):
    drop_dir = directory / ("node-" + "x" * 65)
    drop_dir.mkdir()
    # The working directory also contains an invalid DOOR32.SYS.
    with call(directory, 0, "door32.sys", drop_dir=drop_dir) as (peer, game):
        expect(peer, b"<Space Bar>")


def check_wildcat(directory):
    # Player already has a profile. The companion alias has none.
    companion = directory / "USERINFO.DAT"
    fields = ["Player", "38400", "8", "Y", "Y", "14:22 02/22/91", "14:28 02/22/91",
              "60", "N", "11", "2", "NEWUSER", "60", "1", "Other", "N", "0", "0"]
    original = ("\r\n".join(fields) + "\r\n").encode()
    companion.write_bytes(original)
    play(directory, 0, name="door.sys")
    if companion.read_bytes() != original:
        raise AssertionError("Generic DOOR.SYS changed USERINFO.DAT")
    with call(directory, 0, "door.sys", wildcat=True) as (peer, game):
        expect(peer, b"<Space Bar>")
        peer.sendall(b" ")
        expect(peer, b"COLOR MONITOR")
    # Reject a malformed companion before adopting the saved socket.
    companion.write_bytes(b"invalid\r\n")
    expect_drop_error(directory, launcher_env(directory), "USERINFO.DAT")
    companion.unlink()


def play(directory, seconds, expire=False, name="BBSDEV.DRP"):
    profile = directory / "PLAYER.DAT"
    with call(directory, seconds, name) as (peer, game):
        expect(peer, b"<Space Bar>")
        peer.sendall(b" ")
        if not profile.exists():
            expect(peer, b"COLOR MONITOR")
            # Move left over the extra x and use OpenDoors' Ctrl-G to
            # delete it. The UTF-8 accent should occupy one CP437 cell.
            peer.sendall("yne\rCaféx".encode("utf-8") + b"\x1b[D\x07!\r\r")
            expect(peer, b"<PRESS ANY KEY>")
            attack = profile.read_bytes()[0x7e:0xa2].split(b"\0", 1)[0]
            if attack != b"Caf\x82!":
                raise AssertionError(f"Unexpected saved attack phrase {attack!r}")
            peer.sendall(b" ")
        expect(peer, b"FAST LOGON")
        peer.sendall(b"y")
        menu = expect(peer, b"<?>Menu?")
        if seconds:
            clock = re.search(rb"<TL:(\d+):(\d+):(\d+)>", menu)
            if not clock:
                raise AssertionError("Missing menu countdown")
            hours, minutes, secs = map(int, clock.groups())
            shown = hours * 3600 + minutes * 60 + secs
            limit = min(seconds, 3600)  # Stock daily PIT allowance.
            if not limit - 5 <= shown <= limit:
                raise AssertionError(f"Expected at most {limit}s, menu showed {shown}s")
        if not expire:
            peer.sendall(b"x")
        departure = expect(peer, b"RETURNING YOU TO THE SYSTEM")
        if expire and b"YOU RAN OUT OF TIME" not in departure:
            raise AssertionError("Missing timeout notice")
        status = game.wait(timeout=5)
        if status != (3 if expire else 0):
            raise AssertionError(f"Unexpected PIT exit status {status}")
    if name == "door.sys" and (directory / name).read_bytes().splitlines()[19] != b"NG":
        raise AssertionError("PIT changed the BBS graphics setting")
    record = profile.read_bytes()
    if record[0xdb]:  # PIT417_PROFILE_HUNGUP
        raise AssertionError("Clean exit or timeout marked as a caller hangup")
    return int.from_bytes(record[0xc9:0xcb], "little")  # PIT417_PROFILE_MINUTES


def check_forced_exit(directory, disconnect):
    name = "BBSDEV.DRP" if disconnect else "DOORDROP.INI"
    with call(directory, 0, name) as (peer, game):
        expect(peer, b"<Space Bar>")
        peer.sendall(b" ")
        expect(peer, b"FAST LOGON")
        peer.sendall(b"y")
        expect(peer, b"<?>Menu?")
        if disconnect:
            peer.close()
        else:
            departure = expect(peer, b"RETURNING YOU TO THE SYSTEM")
            if b"THE GAME TIMED OUT" not in departure:
                raise AssertionError("Missing inactivity notice")
        if game.wait(timeout=5) != (1 if disconnect else 4):
            raise AssertionError("Wrong exit status for carrier loss or inactivity")
    if bool((directory / "PLAYER.DAT").read_bytes()[0xdb]) != disconnect:
        raise AssertionError("Only carrier loss should set the hangup flag")


with tempfile.TemporaryDirectory(dir=os.getcwd()) as work:
    directory = Path(work) / "game"
    shutil.copytree(sys.argv[2], directory)
    check_pterm(directory)
    if play(directory, 0) != 60:
        raise AssertionError("Expected 60 minutes after signup")
    check_wildcat(directory)
    check_long_path(directory)
    for name in ("door.sys", "door32.sys"):
        play(directory, 0, name=name)
        (directory / name).unlink()
        check_missing_drop(directory, name)
    play(directory, 0, name="DOORDROP.INI")
    # Neither launcher format may use a file in /PATH without its variable.
    check_missing_drop(directory, "DOORDROP.INI")
    check_missing_drop(directory, "BBSDEV.DRP")

    # Stock daily allowance is 60 minutes. A deadline within the next
    # minute consumes one OpenDoors tick when the BBS ends the session.
    for seconds, expire, expected in [(6000, False, 60), (70, False, 60), (5, True, 59)]:
        saved = play(directory, seconds, expire)
        if saved != expected:
            raise AssertionError(f"BBS limit {seconds}s: saved {saved}, expected {expected}")
    check_forced_exit(directory, disconnect=False)
    check_forced_exit(directory, disconnect=True)
