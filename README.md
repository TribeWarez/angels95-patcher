# Angels95 Patcher

A **slim launcher / patcher** for [Angels95](https://github.com/TribeWarez/Angels-95) — the
MMO-style "open the launcher, it checks the news and patch notes, pulls the newest build,
then you hit PLAY" experience, in one small native executable.

This repository is the **`AngelPatcher/` submodule** of the main game repo (same pattern as
the `setup/` NSIS installer submodule). The main repo's CI builds it, bundles it into
`System/` (so the `System-<tag>.zip`, Linux bundle and `Angels95-Setup-<tag>.exe` installer
all ship it), and attaches standalone assets to each tagged release:

- `Angels95Patcher-<tag>-windows-x86_64.exe` (Windows GUI, also supports `--cli`)
- `Angels95Patcher-<tag>-linux-x86_64` (Linux console; uses system `curl` + `tar`)

## What it does

- **Update check** on launch: asks the website manifest first
  (`https://angels95.tribewarez.com/patcher/manifest.json`) and falls back to the
  **GitHub Releases API** (`https://api.github.com/repos/TribeWarez/Angels-95/releases`).
  A newer `bNNN` build than `System/BUILD_VERSION` is downloaded automatically (or on
  `--update` / the big button), verified and installed.
- **Patch notes**: the Patch Notes tab lists recent releases (newest first) and renders the
  selected release's notes. With the GitHub fallback these come from the release list
  (`body`); a website manifest can supply richer markdown in `notes`.
- **News**: the News tab shows manifest-curated news items (if any) followed by the latest
  **AetherNet forum** threads from `https://angels95.tribewarez.com/api/threads`.
  Double-click a thread (or use *Open Selected Thread* / *Forum*) to open it in the browser.
- **Install / update**: downloads the official full bundle for the platform
  (`System-<tag>.zip` on Windows, `System-<tag>-linux-x86_64.tar.gz` on Linux), verifies
  its **SHA-256** (manifest `sha256` or GitHub asset `digest` when published), extracts to a
  staging directory and **overlays** it onto the install root.
  - Preserves user settings: `System/Angels95.ini`, `System/AngelEd.ini`,
    `System/OzServer.ini` (and anything under `GameData/Saves/`).
  - Preserves editor imports `System/Data/imported_*`.
  - Prunes stale `.oz*` packages in `System/Data` that the new release no longer ships
    (same rule as `build-data.ps1`, so a removed/renamed package cannot shadow a new one).
  - Writes `System/BUILD_VERSION` with the installed tag.
  - Rolls back replaced files if a write fails mid-update.
  - Handles **self-update** (the running patcher inside `System/` is renamed to `.old`,
    replaced, and the old image cleaned up next launch).
- **First install works too**: run the standalone patcher with no game installed (it
  defaults to `%LOCALAPPDATA%\Angels95` on Windows) and it installs the latest bundle,
  creating `System/` and `GameData/Saves/`. On a fresh first run the **Settings** window
  opens first so the install folder can be changed before installing.
- **Settings / install path**: the **Settings** button on the tab strip or
  *START -> Settings / Install Path* opens a settings window with an editable path field,
  a folder browser, **Use Default** and **Save & Apply**. The chosen install root is
  persisted in `%APPDATA%\Angels95\patcher.ini` (Linux: `$XDG_CONFIG_HOME/angels95/patcher.ini`)
  and used on later launches for update checks, installs, **PLAY** and the folder button;
  an explicit `--dir` still overrides it.
- **Play**: launches `System/Angels95.exe` (or `System/Angels95` on Linux) with the install
  root as working directory.

## Sources

Resolution order for the update itself:

1. **Website manifest** (preferred when it exists). URL:
   `https://angels95.tribewarez.com/patcher/manifest.json`. The website currently returns
   404 for this path, so the patcher silently falls back to GitHub; once the site serves a
   manifest it takes priority (it can mirror the bundle on `angels95.tribewarez.com`).
2. **GitHub Releases API** — `GET /repos/TribeWarez/Angels-95/releases?per_page=12`.
   Drafts and prereleases are ignored. The newest published release is the target; its
   full-bundle asset (`System-<tag>.zip` / `System-<tag>-linux-x86_64.tar.gz`) is downloaded
   from the asset's `browser_download_url`. The asset `digest` field (`sha256:...`) is
   verified when present.

News comes from the manifest's `news` array plus `GET https://angels95.tribewarez.com/api/threads`.

### Optional manifest format

See [`manifest.example.json`](manifest.example.json). Minimal shape:

```json
{
  "version": "b170",
  "name": "Angels95 b170",
  "published_at": "2026-12-21T12:00:00Z",
  "notes": "## Angels95 b170\n- changes...",
  "news": [
    {"title": "Event this weekend", "url": "/forum/event", "date": "2026-12-20"}
  ],
  "assets": {
    "windows-x86_64": {"url": "/files/System-b170.zip", "sha256": "<hex>", "size": 123456789},
    "linux-x86_64":   {"url": "/files/System-b170-linux-x86_64.tar.gz", "sha256": "<hex>", "size": 123456789}
  }
}
```

- `version` (or `tag`/`tag_name`) is required.
- Asset URLs may be relative (`/files/...`) — they resolve against the manifest origin.
- `sha256` may be prefixed with `sha256:`; missing checksum logs a warning but proceeds.
- `notes` / `body` / `changelog` and `news[].date` / `createdAt` are accepted aliases.

## Building

Prerequisites:

- Windows: MinGW-w64 `g++`, `gcc`, `windres`, GNU make (MSYS2 MINGW64 or w64devkit).
  The result is a single statically-linked GUI-subsystem exe (no DLL dependencies beyond
  Windows system DLLs: `winhttp`, `comctl32`, `shell32`, `advapi32`, `user32`, `gdi32`,
  `gdiplus`).
- Linux: `g++`/`gcc`, make, and `curl` + `tar` available at runtime for HTTPS and `.tar.gz`.

```bash
make                 # -> Angels95Patcher.exe (Windows) / Angels95Patcher (Linux)
make test            # unit tests + local-HTTP integration test
make clean
```

Cross-compiling for Windows from Linux is possible with `CXX=x86_64-w64-mingw32-g++ CC=x86_64-w64-mingw32-gcc`
(plus `windres` on PATH) by passing `OS=Windows_NT`.

## Usage

### GUI (Windows)

Double-click `Angels95Patcher.exe` (installed by the bundle/installer into
`<install root>\System\`). It checks on startup, auto-starts patching when an update is
available, shows progress, patch notes and news, and turns the action button into **PLAY**
when up to date. The big button reads `UPDATE NOW` / `INSTALL GAME` / `PLAY` / `RETRY`
depending on state; secondary buttons: *Check for Updates*, *Forum*, *GitHub*, *Folder*.
The tab strip also carries a *Settings* button, and the START menu has
*Settings / Install Path*; both open the install-path settings window.

The GUI is also a first install launcher: if no game is found, the button says
`INSTALL GAME` and pulls the latest bundle. On a fresh machine with no install and no
saved path, the settings window opens automatically before the first update check so the
install folder can be adjusted first.

The window is custom-drawn to match the <https://angels95.tribewarez.com> "ANGELS95 OS"
theme (dark cyan-grid desktop, beveled silver chrome, teal gradient title bar, AetherNet
terminal status box, taskbar/start menu). It skins itself with the game's PS1 menu
textures from `GameData/Tex/Menu` (`BlueMenu*` 9-slice frames, `BlueButton`/`GoldButton`
action faces, `BlueBar*` progress bar, `BlueActiveFrame` icon, `TempBG` desktop) when they
are present, and falls back to drawn primitives for first installs / packaged-only
installs without `GameData/Tex/Menu`. The layout also supports maximizing and keyboard
navigation (arrows select releases/news, left/right switch tabs, Enter triggers the main
action, Esc closes the start menu).

**Background slideshow.** Behind the window and its panels the launcher shows the map
previews compiled into the exe (`src/patcher.rc`, RCDATA 3-5: `assets/slide_silent_pines.jpg`,
`assets/slide_northwind.jpg`, `assets/slide_moonlit_hill.jpg`). Each holds for 8 s and then
crossfades into the next over 1.5 s; a 33 ms repaint timer runs only during a fade. The
panels are darkened windows onto the same cover-fit picture. `assets/patcher_bg.jpg`
(RCDATA 2) is used only if no slide loads. To change the slides, replace the JPGs
(1280x720) and the names in `initTextures()`.

`--gui --no-auto-update` opens the launcher in check-only mode.

### CLI (Windows `--cli`, Linux default)

```text
Angels95Patcher [mode] [options] [-- game-args...]

Modes:
  --gui                 Open the launcher window (Windows; default with no args)
  --cli                 Terminal mode (defaults to --check)
  --check               Check for updates and print patch notes/news
  --update              Download and apply the newest release if available
  --play                Launch the game (after --update if both are given)
  --version             Print patcher version
  --help                Show help

Options:
  --dir <path>          Install root (folder containing System/ and GameData/)
  --manifest <url>      Website manifest URL
  --github-api <url>    GitHub API repo base (e.g. https://api.github.com/repos/TribeWarez/Angels-95)
  --forum-api <url>     AetherNet threads API URL
  --json                Machine-readable output for --check
  --no-auto-update      (GUI) only check; do not start patching automatically
  -- <game args>        Arguments passed to Angels95 when launching
```

Examples:

```powershell
# Check only, JSON (scriptable)
.\Angels95Patcher.exe --cli --check --json
# Update a specific install root, then launch it
.\Angels95Patcher.exe --cli --update --play --dir "C:\Users\me\AppData\Local\Angels95"
# Show current / latest / notes / news
.\Angels95Patcher.exe --cli --check
```

Exit codes: `0` success, `1` command failed, `2` invalid arguments.

> Windows note: the Windows binary is a GUI-subsystem executable so double-clicking it
> never flashes a console. `--cli` writes directly to the inherited stdout/stderr handles,
> so `cmd`, `python subprocess`, CI and `> file` redirection capture it. Windows PowerShell
> 5.1 does not wait for GUI-subsystem apps when invoked with `&`; use `Start-Process -Wait`
> or run from `cmd` for CLI output there.

### Install root detection

Resolution order for the install root:

1. An explicit `--dir <path>` option.
2. The saved GUI setting (`install_root=` in `%APPDATA%\Angels95\patcher.ini` on Windows,
   `$XDG_CONFIG_HOME/angels95/patcher.ini` / `~/.config/angels95/patcher.ini` on Linux).
3. Its own location: `<root>/System/Angels95Patcher.exe` → `<root>`; or
   `<root>/Angels95Patcher.exe` where `<root>/System` exists; or the parent of a dev
   `AngelPatcher/` build dir.
4. Windows uninstall registry `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Angels95\InstallLocation`
   (written by the NSIS installer).
5. Default: `%LOCALAPPDATA%\Angels95` on Windows, `$HOME/Angels95` on Linux.

## Updating flow / safety

1. Fetch feed → choose latest non-draft/non-prerelease release → pick platform bundle.
2. Download to `<root>/.patcher-tmp-<pid>/` on the same volume as the install.
3. Verify size and SHA-256 when the feed published one.
4. Validate the archive: ZIP members are read through miniz with per-entry path checks
   (no absolute paths, drive letters, `..`, symlinks); `.tar.gz` members are checked with
   `tar -tzf`/`tar -tvzf` before extraction.
5. Stage into `.../stage/`, require a `System/` payload, then transactionally move files
   into place, keeping replaced files in `.../backup/`. Any failure rolls everything back.
6. Prune stale non-imported `System/Data/*.oz*`, write `System/BUILD_VERSION`, ensure
   `GameData/Saves/`, delete staging/backup.
7. Self-update: the running exe is renamed to `<exe>.old` and replaced; `.old` is removed
   on the next launch (if the rename is refused, the new exe is staged as `<exe>.new` and
   swapped + relaunched on next start).

TLS is verified end-to-end: WinHTTP/Schannel on Windows, `curl` (without `-k`) on Linux.
An HTTPS → HTTP redirect is refused.

## Layout

```text
AngelPatcher/
  src/
    main.cpp          entry point, CLI mode, GUI/CLI dispatch, self-update swap
    core.hpp/.cpp     feed parsing (manifest/GitHub/forum), versions, update apply/rollback
    http.hpp/.cpp     WinHTTP (Windows) / curl (POSIX) GET + streaming download
    json.hpp/.cpp     minimal strict JSON parser + string escaping
    sha256.hpp/.cpp   self-contained SHA-256
    zip.hpp/.cpp      miniz ZIP extraction + tar.gz extraction, path-safety guards
    platform.hpp/.cpp filesystem, install-root detection, process launch, URLs
    ui_win32.cpp      native Win32 launcher window (custom-drawn Win95/cyber-goth UI)
    patcher.rc        icon + manifest + version resource
    patcher.manifest  common controls v6
  third_party/miniz/  vendored miniz 3.1.2 (MIT/public domain, see LICENSE)
  assets/angels95.ico
  tests/unit_tests.cpp        standalone core tests
  tests/integration_test.py   local HTTP server end-to-end test
  manifest.example.json       optional website manifest reference
```

## Main-repo integration

The main repo adds this repository as submodule `AngelPatcher/` and its CI:

- checks out submodules in both Linux and Windows jobs;
- runs `make -C AngelPatcher` and copies `Angels95Patcher(.exe)` into `System/` before
  packaging `System-<tag>.zip`, `System-<tag>-linux-x86_64.tar.gz` and the NSIS installer;
- writes `System/BUILD_VERSION` from the release tag;
- attaches standalone `Angels95Patcher-<tag>-{windows-x86_64.exe,linux-x86_64}` assets to
  the GitHub release.

## Limitations

- Updates are full-bundle downloads (the official release format); there is no delta/file
  diffing yet. A website manifest with per-file URLs could add that without changing the
  apply transaction.
- Linux build is console-only (the main distribution is Windows + the Linux server bundle).
- The manifest endpoint is optional; without it patch notes are the GitHub release bodies
  (the main repo's release body is the download instructions; put the changelog in the
  release body or host the manifest to make the Patch Notes tab richer).
