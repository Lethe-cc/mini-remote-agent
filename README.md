# Mini Remote Client

A small C++20 desktop SSH terminal and SFTP client. Dear ImGui provides the UI,
GLFW/OpenGL provide the window, libssh2 handles SSH/SFTP, and libvterm interprets
terminal escape sequences. The client also supports Windows local terminals.

## Features

- Password or private-key authentication, including encrypted private keys.
- Interactive PTY shell with ANSI colors, alternate screen, UTF-8, resize,
  function/control keys, selection, clipboard and 5,000 lines of scrollback.
  A CJK font is merged into the terminal face so Chinese output is not lost.
- Independent SSH tabs, and on Windows local PowerShell and WSL tabs using
  ConPTY. Local tabs do not expose SFTP.
- Local/remote directory browsers, single-file uploads/downloads, rename,
  folder creation and deletion of files or empty directories.
- Background local directory scans with latest-request handling; failed scans
  retain the previous directory and listing.
- Sequential transfer queue with progress, average throughput and cancellation.
- Disconnecting, by button or by a dropped session, clears the entered host and
  username, empties the terminal screen, dismisses the connection dialog and
  clears the active profile. Saved server entries remain available in the
  connection dialog.
- First-use host fingerprint confirmation and persistent OpenSSH known-host
  records. A changed key is rejected before authentication.
- Separate SSH and SFTP worker threads/connections; network work is not done
  on the UI thread. Both connections independently verify the host key.
- Temporary-file transfers: cancellation does not truncate the destination.
  Existing destinations require explicit confirmation.

## Documentation

Design and implementation notes live in [docs/](docs/README.md):
[architecture](docs/architecture.md) (modules, ownership, threading, event flow),
[implementation](docs/implementation.md) (per-subsystem algorithms and trade-offs),
[build](docs/build.md) (dependency resolution, presets, offline builds, CI),
[testing](docs/testing.md) (coverage, fixtures, manual checklist) and
[roadmap](docs/roadmap.md) (boundaries and planned work). Start with the index in
[docs/README.md](docs/README.md).

## Build With CMake

Requirements: CMake 3.22+, Ninja, Perl, a C++20 toolchain with `std::jthread`
support, and OpenGL 3.2. On macOS, use Apple Clang/Xcode; Homebrew supplies
the optional system libraries:

```sh
brew install cmake ninja glfw libssh2 libvterm
```

On Linux (verified on Debian 13, GCC 14), the same dependency modules find
system packages first; install the development packages to avoid source builds:

```sh
sudo apt install cmake ninja-build pkg-config libglfw3-dev libssh2-1-dev libvterm-dev libgl1-mesa-dev xorg-dev libwayland-dev libxkbcommon-dev
```

CMake resolves GLFW, Dear ImGui, libssh2 and libvterm, looking for an installed
library first and otherwise building a pinned upstream tarball with
`FetchContent` and SHA-256 verification. Bundled libssh2 also requires a
separately installed OpenSSL development library:

| Dependency | System search | Pinned bundled version | Switch |
| --- | --- | --- | --- |
| GLFW | `find_package(glfw3 CONFIG)` | 3.5.1 | `MRC_BUNDLED_GLFW` |
| Dear ImGui | `find_package(imgui CONFIG)` | 1.92.9 | `MRC_BUNDLED_IMGUI` |
| libssh2 | `find_package(libssh2 CONFIG)`, then header + library | 1.11.1 | `MRC_BUNDLED_SSH2` |
| libvterm | header + library search | 0.3.3 (neovim commit) | `MRC_BUNDLED_VTERM` |

Homebrew has no `imgui` formula, so Dear ImGui — and its GLFW and OpenGL3
backends, which upstream does not package for installation — is normally built
from source. Setting a `MRC_BUNDLED_*` switch to `ON` forces that source build
even when a system copy exists.

```sh
cmake --preset system          # brew GLFW, libssh2 and libvterm; ImGui from source
cmake --build --preset system
ctest --preset system
./build/system/mini-remote-client
```

On Windows with MinGW, prepare the required tools and compatible OpenSSL
development files as described in [the build guide](docs/build.md), then run
from the project root in PowerShell:

```powershell
.\scripts\build-windows.ps1 -Test
.\build\windows-mingw\mini-remote-client.exe
```

The script uses the `bundled` configuration in `build\windows-mingw`; direct
`cmake --preset bundled` commands instead use `build\bundled`.

On Windows, the client runs without opening a separate console window and
follows per-monitor display scaling. Open **Appearance** to choose a terminal
font, enter a custom font file, set the terminal font size (10-32 pt), or adjust
the UI scale from 75% to 200%. These choices are saved in the application
configuration. To override the saved
terminal font at launch, set `MRC_FONT` in PowerShell:

```powershell
$env:MRC_FONT = 'C:\path\to\monospace.ttf'
.\build\windows-mingw\mini-remote-client.exe
```

The Windows font picker scans system and current-user font registrations and
the corresponding font directories. It offers supported TrueType outlines and
OpenType CFF fonts in `.ttf`, `.otf` and `.ttc` files; for collections only the
first face is used. Variable fonts use their default instance. Bitmap fonts,
WOFF/WOFF2, CFF2-only fonts and color rendering are not supported. The picker
performs basic format checks, not full validation of untrusted font files.

Three presets are provided: `system` (Debug), `release` (Release, same
dependency search) and `bundled` (Release, every dependency built from the
pinned sources with `MRC_BUNDLED_*=ON`). The `bundled` build needs OpenSSL as
libssh2's crypto backend and links GLFW, Dear ImGui, libssh2 and libvterm
statically. On macOS, install OpenSSL with `brew install openssl@3`; the
executable then depends on the OpenSSL dylib and system frameworks.

### Offline builds

`MRC_LOCAL_DEPS_DIR` defaults to `build-deps/`. If it contains
`<name>-<version>.tar.gz` and that file's digest matches the pinned one, the
tarball is used instead of the network; the directory is not part of the
checkout, so place the tarballs there yourself to build offline. Alternatively
pre-extract a dependency and pass `-DFETCHCONTENT_SOURCE_DIR_<NAME>=/path/to/source`,
or set `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` once everything is populated. To raise
a pinned version, update both `MRC_<DEP>_VERSION` and `MRC_<DEP>_SHA256`.

libssh2 1.11.0 supports normal transfers, but remote overwrite is intentionally
refused. With 1.11.1+, overwrite uses the server's `posix-rename@openssh.com`
extension; if unsupported, the original is retained and the operation fails.
There is no delete-before-rename fallback. Configuring prints the detected
version and warns when it is older than `MRC_SSH2_MINIMUM`.

Building the bundled libssh2 prints one deprecation notice from libssh2's own
`cmake_minimum_required(VERSION 3.7)`; it comes from that project, not this one.

For distribution, include the runtime libraries and third-party license files;
MinGW builds stage the required GCC runtime DLLs and, when OpenSSL is
dynamically linked, its crypto DLL next to each executable. This project does
not yet produce signed application bundles or installers, and the executable
runs directly from the build directory.

## Current Workspace Build

The verified macOS (Apple Silicon, Apple Clang 21, CMake 4.4) executables in
this workspace are `build/system/mini-remote-client` and
`build/bundled/mini-remote-client`; both pass `ctest --preset <name>`. The
`system` preset is additionally verified on Linux (Debian 13, GCC 14, CMake
3.31): `ctest --preset system` passes and `--smoke-test` runs against a real
X11 display (headless runs use `xvfb-run`, as in CI). Build directories and
downloaded sources under `build/` are not source-controlled.

## Usage

1. The app starts on an empty start page: no session tab and no connection
   dialog. Click **+ New connection** in the tab bar to open the first tab with
   its connection dialog, or pick one of the **Recent connections** rows (the
   saved server list, newest first) to open the dialog already filled in.
   Dismissing a dialog without ever starting a connect removes its tab again.
   Choose a server from Saved server,
   or enter its host,
   port, user and authentication details. Choosing an entry fills those fields;
   entries are saved when Connect is clicked. Host, port, username, auth mode
   and key path are saved, but not passwords or passphrases. If no key path is
   saved, the private-key field selects the first existing `~/.ssh/id_ed25519`,
   `id_ecdsa` or `id_rsa` file (on Windows, `%USERPROFILE%\.ssh`); enter a
   different path if needed.
   Use **+ New connection** to open another independent connection tab; switching
   tabs leaves other connections and transfers running. Close a tab with its
   close button to end that connection.
   On Windows, choose **+ Local**, then **PowerShell** or an entry under
   **WSL distributions**. WSL requires an installed distribution. Local
   terminals require Windows 10 version 1809 or later. Startup and shutdown
   run in the background, and the status indicates when shell output is still
   pending. Closing a local tab requests termination of its console session
   and Windows process tree; processes deliberately detached inside WSL may
   continue.
2. Verify a new host's SHA-256 fingerprint independently before trusting it.
   The displayed fingerprint uses hexadecimal bytes, explicitly labeled as
   such, not OpenSSH's default base64 display.
3. Click inside Terminal to focus keyboard input. Drag to select text;
   Ctrl+Shift+C copies the selection (or visible screen), Ctrl+Shift+V pastes.
   Right-click the terminal for the same Copy and Paste actions; Paste requires
   an active terminal connection.
   Cmd+C/Cmd+V also work on macOS. Mouse wheel or Shift+PageUp/PageDown accesses
   scrollback; Latest returns to the live screen.
4. In Files, double-click a directory or enter a path and press Enter. Select
   a regular file and use the arrow toward the destination pane to transfer.
   Rename/Delete operate on the selected item. Deletion is permanent and
   requires confirmation; nonempty directories are not recursively removed.
5. Use Disconnect before changing connections. Disconnecting - whether you press
   the button or the server or network drops the session - clears the entered
   host and username, empties the terminal screen and its scrollback, closes the
   connection dialog by itself and clears the active profile. Previously saved
   server entries remain available from the Saved server list. Authentication secrets are
   cleared from application buffers after use and are never saved in profiles.

Configuration is stored in `$XDG_CONFIG_HOME/mini-remote-client`, or
`~/.config/mini-remote-client` when unset; Windows uses
`%APPDATA%/mini-remote-client`. The active profile is in `connection.txt`, saved
servers are in `saved_connections.txt`, and trusted keys are in `known_hosts`.
The active profile's host and username are cleared when a session closes, but
saved server entries remain selectable. No password or passphrase is stored.
Appearance preferences are stored in `appearance.txt`. Only change a saved key
after independently verifying the server.

The app draws the terminal with a system monospace font and then merges extra
faces into it, because no single system face covers a shell prompt. Merged faces
only fill glyphs the primary font lacks, so Latin metrics stay those of the
primary font. The **Appearance** dialog lets you switch among detected system
fonts or enter a `.ttf`, `.ttc` or `.otf` font file; a monospace face is
recommended to keep terminal columns aligned. Saved font and UI scale settings
are restored on the next launch. `MRC_FONT`, when set, takes precedence at
startup:

| Tier | Provides | Candidates |
| --- | --- | --- |
| primary | Latin, box drawing, `❯` `✔` | `MRC_FONT`, DejaVu Sans Mono, Liberation Mono, Menlo, Consolas |
| CJK | Han ideographs (中 国) | `MRC_CJK_FONT`, Noto Sans/Serif CJK, WenQuanYi, PingFang, Hiragino Sans GB, STHeiti, Songti, Arial Unicode, msyh |
| icons | private-use-area icons used by starship and powerlevel10k (`` `` ``) | `MRC_ICON_FONT`, else a Nerd Font or Powerline font found in `~/Library/Fonts`, `~/.local/share/fonts` or `/Library/Fonts` |
| symbols | remaining symbol blocks (`⬆` `⚡` and a monochrome `🌐`) | Apple Symbols, DejaVu Sans, Segoe UI Emoji |

Every candidate is checked for existence first, because ImGui asserts on a
missing font file. `MRC_ICON_FONT=none` disables icon-font detection. Glyph
availability comes from these merged faces: Dear ImGui 1.92 bakes glyphs lazily,
so the ranges requested at load time (`GetGlyphRangesChineseFull` plus the arrow,
technical, box-drawing, geometric, symbol, dingbat and private-use-area blocks)
are a preloading hint rather than a filter. Colour emoji are not supported -
ImGui rasterises monochrome outlines only, so Apple Color Emoji cannot be used;
`🌐` renders from Apple Symbols instead. Not every symbol resolves on every
platform: `⏱` (U+23F1) has no glyph in any macOS system font measured here.
Emoji and complex shaping are not guaranteed.

## Verification

`terminal_test` exercises colors, alternate screen, UTF-8/wide cells, key
encoding, bracketed paste, resizing and scrollback, and `app_test` additionally
loads the real terminal font and asserts it covers 中国 plus box-drawing and Greek
cells, that the requested ranges include the private-use area and the symbol
blocks that starship and powerlevel10k prompts use, and - where a Nerd Font or
Powerline font is installed - that merging it supplies the powerline branch icon
without losing the primary monospace face. `app_test` directly injects
ImGui mouse events to verify file-tab activation and small-window rendering;
passing an output PPM path additionally renders a screenshot with OpenGL.
It also checks background local scans, directory ordering, invalid paths and
superseded requests, and that a closed session clears the entered host and
username, empties the terminal screen, dismisses the connection dialog and keeps
the identity cleared: `app_test` points `XDG_CONFIG_HOME` at a temporary profile,
connects to a port where nothing listens, waits for both workers to report the
closure, then asserts the fields are empty, the screen holds no printable
c content, no popup remains open, and a freshly constructed `App` reading
the same profile still shows no host or username. `terminal_test` already covers
the clearing primitive itself (`reset` drops screen content and scrollback).
Optional integration tests start an
isolated unprivileged OpenSSH server on a temporary loopback port, using
temporary host/client keys and files:

```sh
cmake --preset system -DMRC_SSH_INTEGRATION_TESTS=ON
cmake --build --preset system
ctest --preset system
```

On Windows, `local_terminal_test` exercises real PowerShell input/output,
Unicode, resizing, simultaneous sessions and exit, and checks that slow local
startup, resizing and shutdown do not block the UI. To exercise an installed
WSL distribution, run `local_terminal_test.exe --wsl Ubuntu`.

This needs Python 3, `sshd`, `ssh-keygen`, and a local user that OpenSSH allows
to log in. It never changes `/etc/ssh` or the user's authorized keys. Tests
cover shell I/O, trust persistence, changed-key rejection, binary/empty file
round trips, overwrite confirmation, rename/delete, special-file rejection,
source revalidation, upload/download cancellation and disconnect cleanup.
These tests cannot run unprivileged on macOS: the system `sshd` authenticates the
temporary key and starts the channel, but then refuses to set up the session as a
non-root user (`Attempt to write login records by non-root user (aborting)`, plus
`setaudit_addr failed: Operation not permitted`), so the PTY never opens and
`remote_test` times out waiting for shell output. The CI workflow therefore leaves
`MRC_SSH_INTEGRATION_TESTS` off on macOS runners.
`--smoke-test` renders five GUI
frames and exits; it needs a window server session, so run it from a logged-in
desktop rather than a headless SSH session.

macOS builds (Apple Silicon, `system`, `release` and `bundled` presets) were
executed in the development environment, with `terminal_test`, `app_test` and
`--smoke-test` passing. Default and 640x480
window layouts were checked.

CMake exports `compile_commands.json` in the selected build directory. `.clangd`
and `.vscode/settings.json` point clangd at `build/system`; change both if you
configure elsewhere. Note that a build directory records the path spelling CMake
was invoked with - here `/Users/marvin/workspace` is a symlink to
`/Volumes/workspace` - and FetchContent keeps the original spelling after a
reconfigure, so mixing the two leaves `-I` paths clangd cannot match, which shows
up as a cascade of false errors (`std::jthread`, `std::filesystem`, `ImFont`).
Always run CMake, the editor and clangd from one path, and allow the actual
compiler with `--query-driver=/usr/bin/c++` if standard C++ headers are not
detected. Do not fix language-server discovery errors by hardcoding
machine-specific standard-library paths in the source.

## Scope and Limitations

- No SSH agent, jump hosts, keyboard-interactive/2FA or automatic reconnect yet.
- File transfers are single regular files, not recursive directories,
  symlinks, synchronization or resumable transfers. Uploads use mode 0600 and
  do not preserve source permissions/timestamps. Sources are rechecked when
  jobs execute, and remote download handles are checked before reading.
  Files with unknown remote types are rejected rather than assumed regular.
- Local no-overwrite downloads publish via a hard link to avoid a race with
  newly created destinations. Filesystems without hard-link support (such as
  FAT) fail safely instead of overwriting. Temporary files are cleaned on
  handled errors/cancellation, but may remain after a crash or lost connection.
- SSH operations time out after eight seconds; cancellation can take that
  long during a blocked request. OS hostname resolution is synchronous inside
  a worker and may take longer. Local directory resolution, scanning and sorting
  run on a separate worker; only the latest request updates the UI. OS filesystem
  calls cannot be interrupted and can delay shutdown on unresponsive mounts.
  Local create/rename/delete operations still use the UI thread.
- OSC clipboard commands, mouse-reporting terminal applications, and complete
  terminal conformance are outside this first version. Common full-screen
  tools use libvterm's alternate screen and key modes, not a custom ANSI parser.
- Passwords are not persisted, but this is not a hardened secret-storage
  system: OS swap, clipboard, third-party buffers and process dumps are not
  controlled. Use a supported modern SSH library and verify fingerprints.

## Source Layout

- `src/terminal.*`: libvterm screen, input encoding and bounded scrollback.
- `src/remote.*`: worker ownership, socket connections, trust and file jobs.
- `src/app.*`: ImGui views, confirmations, profile, background local directory
  scanning and event handling.
- `src/main.cpp`: GLFW/OpenGL lifetime, fonts and styling.
- `cmake/{Glfw,Imgui,Ssh2,VTerm}.cmake`: system search plus pinned FetchContent
  builds; `cmake/PinnedSource.cmake` holds the shared download, digest and
  subproject-option helpers.
- `tests/`: terminal checks and isolated SSH/SFTP integration fixture.
