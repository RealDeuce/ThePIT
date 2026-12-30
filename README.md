# The PIT! 4.21

This source tree contains the 4.21 port of James R. Berry's BBS door game,
based on the surviving 3.53 source and compatible with the 4.17 game data
and PIT terminal protocol. The [PTERM receive branches and call-site index](docs/pterm-protocol.md)
document compatibility with the original graphics terminal and the 4.21 door.

Version 4.21 adds `DOORDROP.INI` support and fixes a Telnet stall during
PIT Terminal signup. Terminals that negotiate protocol 421 can receive
multiple records per packet and send accented Latin letters. Older
terminals continue to use protocol 415.

See [WHATSNEW.421](data/WHATSNEW.421) for upgrade instructions and changes
since 4.20. If you're upgrading from 4.19 or earlier, also check the
[door file settings required since 4.20](data/WHATSNEW.420).

Full installs include the manuals and `README.1ST` in [`DOCS/`](data/DOCS/).
Start with `PLAYER.DOC` for gameplay or `SYSOP.DOC` for BBS administration.

The PIT source and game data are licensed under the GNU General Public
License, version 2 or any later version (`GPL-2.0-or-later`). See [COPYING](COPYING) and
[LICENSE.DOC](data/LICENSE.DOC). Third-party components carry their own
license terms and copyright notices. See [THIRDPAR.TXT](THIRDPAR.TXT).

## Release downloads

Tagged releases include ready-to-extract game directories for Windows
(x86 and x64), macOS (Intel and Apple Silicon), and 32-bit DOS. The DOS ZIP
includes `DOS4GW.EXE` in the game directory.
The corresponding `pit-source.zip` includes source for The PIT and
OpenDoors. Use it to build for other platforms with the instructions
below.

## History

James R. Berry first released The PIT through Midas Touch Software in
1990. The original DOS releases continued through version 4.17 in 1995,
which is the reference for this port.
[Original releases and background](https://breakintochat.com/wiki/The_Pit)

The readme for the 2004 BBSFiles.com release credits Doug Rhea of
A.S.S.I.S.T., Inc. with recovering Berry's source code after Berry's death.
The surviving development disks include a May 1993 snapshot of the 3.53
door and companion source archives for local EGA and the remote ANSI and
EGA terminals. Chris Johnson used the recovered 3.53 code to make version
3.6, which shipped with registered play enabled. See `_README.txt` in
`PIT36.ZIP`. [BBSFiles 3.6 listing](https://web.archive.org/web/20070318021025/http://www.bbsfiles.com/ftp/misc/)
· [Vertrauen mirror](https://synchro.net/files/bbsfiles.com/MISC/)

By February 2007, BBSFiles.com listed a Unix port of The PIT as in progress
and named Stephen Hurd as the contact for the game.
[Archived BBSFiles home page](https://web.archive.org/web/20070227162241/http://www.bbsfiles.com/main.html)

## OpenDoors dependency

By default, CMake uses Git to fetch the [pinned OpenDoors revision](https://github.com/RealDeuce/OpenDoors/tree/24bc64e3695e457f41bfbf1d32bd60c77c07a339)
and builds it with the same toolchain as PIT.
Keep a separate build directory for each target.

To configure offline, add `-DFETCHCONTENT_SOURCE_DIR_OPENDOORS=/path/to/OpenDoors`
to the CMake command and point it at a checkout of the pinned revision.
If you unpacked `pit-source.zip`, use the included `opendoors/` directory.

## FreeBSD and Linux

Use CMake 3.22 or newer and a C compiler.

```sh
cmake -S . -B build/native
cmake --build build/native
ctest --test-dir build/native --output-on-failure
```

The OpenDoors local display is enabled by default on Unix. It uses Wayland
or X11 on FreeBSD and Linux, and Quartz on macOS. The SDL display backend
is reserved for targets without a native display backend. On an SDL-only
build, select it with `OPENDOORS_LOCAL_DISPLAY=sdl`. The installer puts
`opendoors-local-display` next to `pit` on builds that need a helper.
For an ANSI-only build on a machine without desktop development headers,
configure with `-DOPENDOORS_BUILD_LOCAL_DISPLAY=OFF`.

## Windows with MinGW-w64

For a FreeBSD-hosted x64 cross-build with Ninja, use the following commands.
For x86, set `pit_mingw` to `$HOME/mingw-w32/bin/i686-w64-mingw32` and
`pit_target` to `mingw32`.

```sh
pit_mingw="$HOME/mingw-w64/bin/x86_64-w64-mingw32"
pit_target=mingw64
cmake -S . -B "build/$pit_target" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER="$pit_mingw-gcc" \
  -DCMAKE_RC_COMPILER="$pit_mingw-windres"
cmake --build "build/$pit_target"
```

For a native MinGW CMake build, run the suite with CTest. To run the
record checks manually, run `pit417_records_test.exe`, then run it with
`single` and `multiline` in an empty writable directory.

## Windows with MSVC

Run these commands in PowerShell on Windows with Visual Studio 2022 and
its C++ desktop development tools installed. For x86, set `$platform`
to `Win32`. Each build uses the standard dynamic MSVC runtime.

```powershell
$platform = "x64"
cmake -S . -B "build/msvc-$platform" -G "Visual Studio 17 2022" -A $platform
cmake --build "build/msvc-$platform" --config Release
ctest --test-dir "build/msvc-$platform" -C Release --output-on-failure
```

## 32-bit DOS with Open Watcom

This example cross-builds from FreeBSD with Ninja. Set `WATCOM` to your
Open Watcom installation directory. The example uses `$HOME/watcom`.

```sh
export WATCOM="$HOME/watcom"
export INCLUDE="$WATCOM/h"
export PATH="$WATCOM/binb64:$WATCOM/binw:$PATH"
cmake -S . -B build/dos32 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/WatcomDOS.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/dos32
```

Use `build/dos32` in the install commands below. The DOS installer copies
`DOS4GW.EXE` from the Open Watcom installation into the game directory.
In DOSBox or on a DOS machine, run `PIT417T.EXE`, `PIT417T.EXE single`,
and `PIT417T.EXE multiline` in separate empty writable directories.

## Install into a game directory

Pass the build directory you configured with `cmake -B` to `cmake --install`.
If you're already in the build directory, use `cmake --install .`. Use
`--prefix` to choose a new or empty writable game directory. CMake puts the
game, utilities, and stock resources there and sets up `CONFIG/`, `GAME/`,
and `BATTLE/`. For MSVC, add `--config Release` or specify the configuration
you built.

```sh
cmake --install build/native --prefix "$PWD/run"
cd run
./pit /LOCAL
```

To update an existing game directory, including a writable copy of a 4.17
installation, stop the door and install the `Runtime` component. It updates
the executables and license notices and preserves the configuration,
game data, and player files.

```sh
cmake --install build/native --prefix /path/to/existing-pit --component Runtime
```

Run the door and utilities with the game directory as their working directory.
Use `/TEXT` for local ANSI, `/NODE=1` for a BBS call on node 1, or
`/STDIO` on POSIX for a SyncTERM shell entry. Press Space at the opening
screen to play in ANSI. Copy additional stock resources from `data/` as
needed when setting up graphics or editors in an existing installation.

Run `control`, `pedit`, `pitedit`, and `pitbuild` while the door is offline.
Run `pbull /ANSI PIT10.ANS` to generate an ANSI Top 10 bulletin. The door
and utilities have the `.EXE` suffix on DOS and Windows.

In CONTROL, choose **Edit Pit Configuration** and open **Door File Settings**.
Set **BBS Door File Type** to match the file your BBS supplies for each
configuration. For `DOORDROP.INI` and `BBSDEV.DRP`, the BBS must supply the
absolute file path in `DOORDROP_INI` and `BBSDEV_DRP`, respectively. CONTROL
shows the variable name and PIT ignores `/PATH` for these formats.

Choose **GENERIC** for `DOOR.SYS` alone. Choose **WILDCAT v3/4** to let
OpenDoors read and update a companion file beside a full `DOOR.SYS`.
It looks for `SYSINFO.DAT` first, then `USERINFO.DAT` if the first file
is absent. If neither is present, PIT uses `DOOR.SYS` alone. Check the
alias in `USERINFO.DAT` before switching. PIT uses the alias to find the
player's saved game.

## Synchronet

Install the native build into Synchronet's `xtrn/pit` directory. New native
packages include `install-xtrn.ini` alongside the game. For an existing 4.18
installation, save [install-xtrn.ini](synchronet/install-xtrn.ini) in the game
directory.

Choose **The PIT!** in Synchronet's External Program Setup menu, or run this
from Synchronet's `exec` directory and select a program section when prompted.

```sh
jsexec install-xtrn ../xtrn/pit
```

The PIT uses ANSI for its opening screen, including the PTERM invitation.
The recipe sets **Execution Requirements** to `ANSI AND (CP437 OR UTF8)`.
If you already registered the door, set that field in SCFG.

The recipe uses `BBSDEV.DRP` when Synchronet supports it. The drop file tells
OpenDoors whether the terminal uses CP437 or UTF-8. For UTF-8 callers,
OpenDoors converts ANSI text input to CP437 and the display back to UTF-8.
The recipe requires Synchronet's Untranslated I/O mode so PTERM frames pass
through intact. Builds with that mode but without `BBSDEV.DRP` use
`DOOR32.SYS` with CP437 input and output.

In CONTROL, change the default `DOOR.SYS` setting to match SCFG. Synchronet
supplies the full path to `BBSDEV.DRP` in `BBSDEV_DRP`. For `DOOR32.SYS`,
the recipe passes the node directory in `/PATH`.

If you already registered The PIT with `DOOR32.SYS` on a Synchronet version
that supports `BBSDEV.DRP`, change the door's **BBS Drop File Type** to
**BBSDEV.DRP** in SCFG and leave **Translate Character Set** set to **No**.

The stock game is configured for BBS node 1. To open the game to more nodes,
use `control` to enable multiline play, set the node count to cover your BBS
node numbers, and assign an active configuration to each node that can launch
the door.
