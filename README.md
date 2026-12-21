# FEterm

**Website:** https://faheeme.gitlab.io/feterm-site/

A GPU-accelerated terminal emulator in C23 that runs natively on Wayland and X11 through SDL3,
and on Windows 10 (1809) and 11.
The name lives in two Makefile variables: `NAME` (binary, config and data directory, app-id)
and `DISPLAY_NAME` (window title, `--version`, `TERM_PROGRAM`).

**Status:** the core terminal is complete. It has PCRE2 network highlighting (Cisco, Arista,
Juniper and a shared network profile), click-to-position, selection and copy, mouse
reporting, links, scrollback search, reflow, configurable keys, live reload, tabs and split
panes, the kitty keyboard protocol, desktop notifications, drawn box characters, cursor
animation, 15 themes, true transparency, and inline images (sixel and kitty graphics).
The sidebar has a session manager (SSH, Telnet, serial and local sessions in folders, with
keepalives, anti-idle and reconnect), a remote file explorer (SFTP, with an SCP fallback) and
saved command snippets.

## Install

### Fedora, Rocky, AlmaLinux and RHEL

FEterm is packaged in [COPR](https://copr.fedorainfracloud.org/coprs/faheeme/feterm/) for
Fedora 43, 44, 45 and Rawhide, and for Rocky, AlmaLinux and RHEL 10 (x86_64 and aarch64).

Fedora:

```sh
sudo dnf copr enable faheeme/feterm
sudo dnf install feterm
```

Rocky / AlmaLinux / RHEL 10 (EPEL and CRB are not needed):

```sh
sudo dnf install dnf-plugins-core
sudo dnf copr enable faheeme/feterm
sudo dnf install feterm
```

Updates arrive with `sudo dnf upgrade`. On Fedora, the package tells dnf to check FEterm's
repo for new versions every hour, so `--refresh` isn't needed. Rocky, AlmaLinux and RHEL 10
use the older dnf, which checks every day or two; to make it hourly there too, run once:

```sh
sudo dnf config-manager --save --setopt='copr:copr.fedorainfracloud.org:faheeme:feterm.metadata_expire=1h'
```

To remove FEterm and the repo:

```sh
sudo dnf remove feterm
sudo dnf copr remove faheeme/feterm
```

### Ubuntu

FEterm is packaged in a [PPA](https://launchpad.net/~faheeme/+archive/ubuntu/feterm) for
Ubuntu 26.04 LTS and 26.10 (amd64 and arm64). Ubuntu 24.04 has no SDL3, so it isn't supported.

```sh
sudo add-apt-repository ppa:faheeme/feterm
sudo apt install feterm
```

Updates arrive with `sudo apt update && sudo apt upgrade`. To remove FEterm and the PPA:

```sh
sudo apt remove feterm
sudo add-apt-repository --remove ppa:faheeme/feterm
```

### Alpine Linux

FEterm has its own signed apk repository for Alpine 3.23, 3.24 and edge (x86_64 and
aarch64). As root:

```sh
wget -O /etc/apk/keys/feterm-20261028.rsa.pub https://faheeme.gitlab.io/feterm-apk/keys/feterm-20261028.rsa.pub
sha256sum /etc/apk/keys/feterm-20261028.rsa.pub
echo "https://faheeme.gitlab.io/feterm-apk/v$(cut -d. -f1,2 /etc/alpine-release)/feterm" >> /etc/apk/repositories
apk update && apk add feterm
```

The key's SHA-256 fingerprint must be
`fb1f9164296b37022329269b9edb8eb76b43581d4b12d305d606a4a9e3563ae1`. On edge, use
`https://faheeme.gitlab.io/feterm-apk/edge/feterm` as the repository. Updates arrive with
`apk upgrade`. Details and removal: <https://faheeme.gitlab.io/feterm-apk/>.

### Other distributions

Build it from source as described below.

### Windows

Windows 10 (version 1809 or newer) and 11, x64. Download from the
[releases page](https://gitlab.com/faheeme/feterm/-/releases):

- `feterm-X.Y.Z-windows-x64-setup.exe`: an installer (per user without admin rights, or
  for all users) with a Start-menu entry and, optionally, "Open FEterm here" on folders.
- `feterm-X.Y.Z-windows-x64.zip`: portable. Unzip anywhere and run `feterm.exe`.

The files are not code-signed yet, so SmartScreen may warn the first time: choose
**More info → Run anyway**. Settings and sessions live in `%APPDATA%\FEterm`.
Until 0.7.2 the name was spelled FEterm. The first start of 0.7.2 renames the old
`%APPDATA%\FEterm` folder to `FEterm`, and everything in it is kept.

**Updates.** Each time it starts, FEterm looks at gitlab.com for a newer release (a single small request, 15 seconds in). When one exists it
asks first. **Update now** downloads the installer into `%LOCALAPPDATA%\FEterm\updates`,
checks it against the release's `SHA256SUMS`, then closes FEterm, installs the update and
opens FEterm again. Your settings and sessions are kept. It asks before closing connected
sessions. **Skip this version** stops it offering that release; **Cancel** asks again the
next time FEterm starts. The portable zip only offers to open the release page. To turn the check off, set
`[terminal] check_updates = false`. To check at any time, bind the `check_updates` action,
e.g. `check_updates = ctrl+shift+u` under `[keys]`.

If Microsoft Defender blocks or quarantines FEterm instead:

1. **Allow it from Protection history.** Open **Windows Security → Virus & threat
   protection → Protection history**, select the entry for FEterm and choose **Actions →
   Allow on device**.
2. **If it's still blocked, add an exclusion.** In **Virus & threat protection settings →
   Manage settings → Exclusions**, choose **Add or remove exclusions** and add FEterm's
   folder (or just `feterm.exe`).

An exclusion stops Defender scanning that folder at all, so keep it to FEterm's own folder.

SSH sessions and the Files tab use the OpenSSH client that comes with Windows. If `ssh -V`
says "not recognized", add it under **Settings → System → Optional features → OpenSSH
Client**. Telnet and serial sessions need nothing extra.

New tabs start PowerShell 7 (`pwsh`) if it is installed, else Windows PowerShell, else cmd.
To pick another shell, set `shell` under `[terminal]` in `%APPDATA%\FEterm\config.ini`:

| `shell =` | starts |
|---|---|
| `auto` (or empty) | PowerShell 7, else Windows PowerShell 5.1, else cmd |
| `pwsh` | PowerShell 7 |
| `powershell` | Windows PowerShell 5.1 |
| `cmd` | Command Prompt |
| `gitbash` | Git Bash (Git for Windows) |
| `wsl` or `wsl:Ubuntu` | WSL: the default distribution, or the one named |
| `msys2` | MSYS2 bash (UCRT64) from `C:\msys64` |
| `cygwin` | Cygwin bash from `C:\cygwin64` |
| `nu` | Nushell |
| a full path | that program; give it arguments with `shell_args =` (use "double quotes" for spaces) |

If the shell isn't installed, FEterm says so and starts the default one.

Differences from Linux:
- **The Files tab and cloned sessions ask for the password again.** Windows' OpenSSH can't
  share one login between connections (no ControlMaster), so the Files tab and each clone
  (Ctrl+Shift+Alt+T / E / O) log in separately. With SSH keys or certificates and the agent
  (the "OpenSSH Authentication Agent" service, then `ssh-add`) none of these logins ask.
- `ssh` typed by hand in a PowerShell or cmd tab doesn't open the Files tab (the same as on
  Linux). Use a session or Quick Connect.

### macOS

macOS 15 Sequoia or newer, on Apple Silicon (every M1, M2, M3, M4 and M5 Mac) or Intel. On
macOS 14 Sonoma, install with Homebrew, which builds FEterm from source there.

**With Homebrew** (no Gatekeeper prompt, updates with `brew upgrade`; prebuilt for Apple
Silicon on macOS 15 and 26; on Intel Macs and macOS 14 Homebrew builds from source, so on
Intel the disk image below is quicker):

```
brew install faheeme/tap/feterm
ln -sf "$(brew --prefix)/opt/feterm/FEterm.app" /Applications/FEterm.app   # optional: Launchpad and Dock
```

`feterm` also runs from any terminal. The formula lives in
[faheeme/homebrew-tap](https://github.com/faheeme/homebrew-tap).

**Or download a disk image** from the [releases page](https://gitlab.com/faheeme/feterm/-/releases):
`feterm-X.Y.Z-macos-arm64.dmg` (Apple Silicon) or `feterm-X.Y.Z-macos-x86_64.dmg` (Intel).
Open the image and drag **FEterm** to Applications.

The disk image is not signed with an Apple Developer ID yet, so macOS blocks the first launch.
On macOS 15 and newer: open FEterm once, dismiss the warning, then go to **System
Settings → Privacy & Security** and choose **Open Anyway**. Or, in Terminal: `xattr -dr com.apple.quarantine /Applications/FEterm.app`.

Differences from Linux:
- **Shortcuts use Cmd**, like Terminal.app and iTerm2 (see the table below).
- **Option types characters** (Option+3 is # on a UK keyboard, Option+e e is é). To use
  Option as Alt/Meta for word jumps in the shell, set `[keyboard] macos_option_as_alt =
  left` (or `right` / `both`).
- **Cmd+click opens links** (Ctrl+click is a right-click on a Mac).
- Settings live in `~/.config/feterm`, as on Linux. Serial adapters appear as
  `/dev/cu.usbserial-*` or `/dev/cu.usbmodem*`.

## Build

Fedora:

```sh
sudo dnf install gcc make pkgconf-pkg-config SDL3-devel pcre2-devel freetype-devel \
                 fontconfig-devel libglvnd-devel
```

EL10 / Rocky 10: run `sudo dnf config-manager --set-enabled crb` first, then the same command.

Arch / Omarchy:

```sh
sudo pacman -S --needed base-devel sdl3 pcre2 freetype2 fontconfig libglvnd
```

Ubuntu 26.04 / Debian (SDL3 is not packaged in Ubuntu 24.04):

```sh
sudo apt install build-essential pkgconf libsdl3-dev libpcre2-dev libfreetype-dev \
                 libfontconfig-dev libgles-dev
```

```sh
make            # ./feterm
make test       # headless core tests under ASan + UBSan
make debug      # ./feterm built with ASan + UBSan
make analyze    # GCC -fanalyzer over all sources
sudo make install PREFIX=/usr/local
```

`make install` also installs the man page (`man feterm`), `config.ini.example` in the data
directory, the launcher entry (`io.gitlab.faheeme.feterm.desktop`) and the icons
into the hicolor theme: PNGs from 16 to 512 px, a scalable SVG and a symbolic panel icon.
The window's app-id matches the launcher's name, so docks and task switchers show the icon
on Wayland and X11.

Run from the source tree with `./feterm`: themes are found in `./data` next to the binary.

The Windows build is cross-compiled on Linux in Docker: `packaging/windows/build.sh` (see
`packaging/README.md`; `--label NAME` makes a test build of uncommitted changes).

Warnings are errors by default. `make WERROR=` turns that off, for example when a newer
compiler adds a warning. The distribution packages in `packaging/` (AUR, COPR, PPA) build
this way.

## Usage

```
feterm [-d DIR] [-c CONFIG] [-T TITLE] [--class ID] [--hold] [-e command args...]
```

| Shortcut (default) | Action |
|---|---|
| Ctrl+Shift+C / Ctrl+Shift+V | copy selection / paste clipboard |
| Shift+Insert, middle click | paste the primary selection (on Windows, selecting text also copies it to the clipboard, and this pastes whichever is newer). `[mouse] mouse_paste = middle \| right \| none` picks the button |
| drag, double-click, triple-click | select text, a word (IPs, paths, URLs), a whole line |
| Alt+drag | rectangular selection |
| Shift+drag / Shift+click | select even when a program uses the mouse |
| Ctrl+click (hover shows the link) | open a URL or OSC 8 hyperlink |
| Ctrl+Shift+F | search the scrollback (regex; Enter older, Shift+Enter newer, Esc close) |
| Ctrl+Shift+Z / X | jump to the previous / next shell prompt (needs [shell integration](#shell-integration)) |
| Ctrl+Shift+= / - / 0 | zoom the focused pane's text in / out / reset (Ctrl+0 also resets) |
| Shift+PgUp / PgDn, Shift+Home / End | scroll through history |
| Ctrl+Shift+Up / Down, mouse wheel | scroll by line |
| Drag the scrollbar (right edge; appears on hover) | scroll through history; click the track to jump there |
| Ctrl+Shift+H | highlighting: auto → off → each profile → auto |
| Ctrl+Shift+R | reload configuration (also automatic when files change) |
| Ctrl+Shift+T / Ctrl+Shift+W | new tab / close pane (closing the last pane closes the tab) |
| Ctrl+Shift+E / Ctrl+Shift+O | split right / split down (new panes start in the current directory) |
| Ctrl+Shift+Alt+T / E / O | clone the focused session into a new tab / split right / split down (SSH reuses the login: no second password, except on Windows) |
| Ctrl+Tab, Ctrl+PgDn / Ctrl+Shift+Tab, Ctrl+PgUp, Alt+1..9 | next / previous / numbered tab |
| Ctrl+Shift+PgUp / PgDn, drag a tab | move the tab left / right |
| Double-click a tab | rename it in place (Enter saves, Esc cancels, empty = automatic title) |
| Right-click a tab | tab menu (see below) |
| Ctrl+Shift+] / [ , click | focus next / previous pane |
| Ctrl+Shift+Alt+arrows, drag a divider | resize panes |
| Alt+Shift+arrows | move the focused pane left / right / up / down (it swaps places with its neighbour) |
| Ctrl+Shift+Alt+] / [ , Ctrl+Shift+Alt+drag a pane onto another | swap the focused pane with the next / previous pane, or with the one you drop it on |
| Right-click in a pane | pane menu (see below); Shift+right-click when a program uses the mouse or `mouse_paste = right` |
| Ctrl+Shift+Enter | zoom the focused pane to the whole tab (and back) |
| Ctrl+Shift+. | switch to the next installed theme |
| Click in the line you are typing | move the cursor there |
| Ctrl+Shift+B | show / hide the sidebar |
| Ctrl+Shift+1 / 2 / 3 | Sessions / Files / Snippets tab (keyboard goes to the sidebar; Esc returns) |
| Ctrl+Shift+N | quick connect (SSH, Telnet or serial without saving) |
| Ctrl+Shift+Pause, Ctrl+Pause | send a Break (serial and Telnet sessions) |

On macOS the defaults use Cmd instead:

| macOS shortcut | Action |
|---|---|
| Cmd+C / Cmd+V | copy / paste |
| Cmd+click | open a link |
| Cmd+F | search the scrollback |
| Cmd+Up / Cmd+Down | previous / next shell prompt |
| Cmd+= / Cmd+- / Cmd+0 | zoom the focused pane's text in / out / reset |
| Cmd+Option+Up / Down, Cmd+Home / End | scroll by line / to the top or bottom |
| Cmd+T / Cmd+W | new tab / close pane |
| Cmd+D / Cmd+Shift+D | split right / split down |
| Cmd+Option+T / Cmd+Option+D / Cmd+Option+Shift+D | clone the focused session into a new tab / split right / split down |
| Cmd+Shift+] / [ , Ctrl+Tab, Cmd+1..9 | next / previous / numbered tab |
| Drag a tab, double-click a tab, right-click a tab | move it / rename it / tab menu |
| Cmd+] / Cmd+[ | focus next / previous pane |
| Ctrl+Cmd+arrows | resize panes |
| Ctrl+Cmd+Shift+arrows | move the focused pane left / right / up / down |
| Cmd+Option+] / [ , Cmd+Option+drag a pane onto another | swap the focused pane with the next / previous pane, or with the one you drop it on |
| Cmd+Shift+Enter | zoom the focused pane |
| Cmd+Shift+H / Cmd+Shift+R / Cmd+Shift+. | highlighting / reload configuration / next theme |
| Cmd+B, Cmd+Shift+1 / 2 / 3 | sidebar, Sessions / Files / Snippets tab |
| Cmd+Shift+N | quick connect |
| Cmd+Option+B | send a Break (serial and Telnet sessions) |
| Cmd+Q, Cmd+H, Cmd+M, Ctrl+Cmd+F | quit, hide, minimise, full screen (the standard Mac menu) |

Every shortcut can be changed in the `[keys]` section of `config.ini` (`cmd` and `option`
are accepted as names for super and alt).

**Tabs.** Right-clicking a tab only opens its menu; nothing happens until you pick an
item. The menu has Rename and Reset name; Split right and Split down (the tab's session
again, like the clone keys); Split all tabs and Revert to tabs (see below); Duplicate tab; Reconnect (for a saved session; Reconnect all when the tab has several);
Move left / right; and Close tab, Close other tabs and Close tabs to the right (the last
two ask first). A renamed tab keeps its name until you reset it or clear the name.
`rename_tab`, `move_tab_left` and `move_tab_right` can be bound in `[keys]`.

**Split all tabs** (tab or pane menu, with more than one tab open) puts every tab into one
tab as a grid of panes, in tab order, row by row from the top left: two tabs sit side by
side, four make a 2×2 grid (1 top left, 2 top right, 3 bottom left, 4 bottom right). With
other counts FEterm picks the number of rows that gives each pane the most room for an
80×24 terminal in the current window, and spreads the panes evenly over the rows, the top
rows taking one more when they don't divide (3 → 2 + 1, 5 → 3 + 2, 7 → 3 + 2 + 2 in a
typical window; a tall window gets more rows). A tab that was already split keeps its
splits inside its cell. One tab holds at most 16 panes, so the item is greyed out beyond
that. **Revert to tabs** turns each cell back into its own tab with its name and splits, the
focused pane's tab active; panes you split off inside a cell go back with it. In a tab you
split by hand, Revert to tabs gives every pane its own tab. Both can be bound in `[keys]` as
`split_all_tabs` and `revert_to_tabs` (no default keys).

**Rearranging panes.** Panes trade places rather than reshaping the splits: moving a pane
swaps it with its neighbour on that side, and both take over each other's size. Do it with
the keys above, by holding Ctrl+Shift+Alt (Cmd+Option on a Mac) and dragging one pane onto
another (Esc cancels), or from the pane menu. Right-clicking a pane opens that menu: Move
left / right / up / down, Swap with next / previous pane, Split right / down, Split all tabs, Revert to tabs, Zoom pane,
Reconnect (a saved session) and Close pane. It never acts by itself. The actions are `move_pane_left`, `move_pane_right`,
`move_pane_up`, `move_pane_down`, `swap_next_pane` and `swap_prev_pane` in `[keys]`.

The window title is `FEterm | <name>`: the focused pane's session name, or for a plain local
shell the title the shell sets (` (disconnected)` is added once a session drops). Closing the
window (or Cmd+Q, Alt+F4) asks first while SSH, Telnet or serial sessions are still connected;
local shells and ended sessions don't hold it up.

New local shells start with a small banner: the FEterm logo, the version and the author.
Turn it off with `[terminal] banner = false`. The name, author and email come from the
Makefile (`DISPLAY_NAME`, `AUTHOR`, `EMAIL`).

Programs can send desktop notifications (OSC 9, OSC 777, OSC 99); by default they are
shown only when you are not looking at that pane, at most one every two seconds, via
`notify-send`. Images use sixel or the kitty graphics protocol with raw RGB/RGBA data
(`f=24` / `f=32`); PNG data (`f=100`) is answered with an error.

Pasting several lines into a program that does not use bracketed paste asks for
confirmation first, because each line would run as a command as soon as it arrived.
Links open through `xdg-open` without a shell, and only for http(s), ftp, sftp, ssh,
file and mailto links.

## Sessions

The sidebar (left by default; `[sidebar] position = right` moves it) holds your saved
sessions in folders, like SecureCRT or MobaXterm. Drag its edge to resize it, and click «
or press Ctrl+Shift+B to collapse it to a thin strip.

- **Types:** SSH, Telnet, serial console and local shell.
  - SSH runs your system's OpenSSH, so keys, the ssh agent, `~/.ssh/config`, jump hosts and
    known_hosts all work as usual.
  - Telnet and serial are built in, so no extra programs are needed.
- **Serial:** any speed from 300 to 4000000 baud, plus custom rates (e.g. 250000), with data
  bits, parity, stop bits and flow control. Ctrl+Shift+Pause sends a Break for ROMMON and
  password recovery. If the port says permission denied, join the `dialout` group:
  `sudo usermod -aG dialout $USER`, then log in again.
- **Managing sessions:** right-click opens a menu (it never acts by itself). You can connect,
  connect in a split, edit, duplicate, rename, copy the host, and delete (it always asks
  first). Folders have New session here, New folder here, Folder settings, Rename and
  Delete. Drag a session onto a folder to move it.
- **Keyboard:** type in the filter box to find sessions by name, host or folder. Up/Down
  select, Enter connects (Shift+Enter in a split to the right; the right-click menu also splits down), Left/Right close and open folders, F2
  renames, Delete deletes (after asking) and Shift+F10 opens the menu.
- **Folder settings:** a folder's colour, vendor logo, default user and anti-idle setting
  apply to everything inside it unless a session sets its own. A session's colour shows as
  a stripe on its tab (e.g. red for production).
- **Vendor logos:** pick a "Vendor / OS" (Cisco, Arista, Juniper, FortiGate, Palo Alto,
  Fedora, RHEL, Rocky, Alpine, Arch, Ubuntu, Windows and more; type a letter to jump) and
  its logo shows before the session's name. The dot on the logo shows the connection:
  green while connected, red when the connection dropped or failed, grey when not open.
- **Staying connected:**
  - SSH and TCP keepalives stop firewalls from dropping idle sessions.
  - Anti-idle stops the device's own idle logout (Cisco `exec-timeout`, Linux `TMOUT`):
    after 4 minutes without typing, FEterm sends a space and a backspace, which leave the
    line as it was. Nothing is sent while a full-screen program such as vim or less is open,
    or while a device shows a `--More--` prompt.
  - If a connection drops, the tab stays open with its history. Press Enter to reconnect, or
    set `reconnect = auto`.
- **Passwords:** FEterm never stores passwords itself. Use SSH keys or the agent, or type
  the password when asked. For devices that need a typed login (Telnet, TACACS/RADIUS
  accounts, `enable`), the optional FeLogin below reads them from a file you keep.
- **Shared logins:** SSH sessions share one login per host (OpenSSH connection sharing).
  Opening a second tab to the same host is instant, and the file explorer will reuse it. If
  an old device refuses shared connections, untick "Share login" for that session.
- **Agent forwarding:** tick "Forward agent" on an SSH session to use your local SSH agent's
  keys on the server (e.g. `git` or a further `ssh` from there) without copying them to it.
  Only enable it for servers you trust: their admins can use your agent while you are
  connected. Unticked, `ForwardAgent` in `~/.ssh/config` still applies. On Windows, start
  the "OpenSSH Authentication Agent" service and `ssh-add` your key first.
- **Fixed width:** some network devices (FortiGate, for one) ignore the message that the
  window changed size and keep wrapping and redrawing for the width they logged in with, so
  after a split or a resize the line you recall with Up lands over the prompt. Tick "Fixed
  width" on such an SSH or Telnet session: the pane keeps the width it logged in with and the
  device is never told about size changes. In a narrower pane the view scrolls sideways to
  follow the cursor; in a wider one the extra space stays empty. Reconnecting (Reconnect in
  the tab or pane menu, even while connected) logs in again at the pane's current width. In the session file it is `fixed_width = true`.

Sessions are plain files: `~/.config/feterm/sessions/<folder>/<name>.ini` (mode 0600). You
can back them up, sync them, or edit them by hand.

### FeLogin (automatic login, off by default)

FeLogin logs in to SSH and Telnet devices for you, like RANCID's `clogin`: it answers the
username and password prompts and, where an enable password is set, runs `enable`. Turn it
on in `config.ini`:

```ini
[sessions]
felogin = true
; felogin_file = ~/creds/feloginrc   ; default: .feloginrc beside config.ini
```

Then right-click an SSH or Telnet session and choose **Connect with FeLogin** (or
**Connect with FeLogin in split right** / **in split down** to open it next to the focused
pane). Plain Connect never uses the file.

The credentials go in `.feloginrc` in the same folder as `config.ini`
(`~/.config/feterm/.feloginrc`, or `%APPDATA%\FEterm\.feloginrc` on Windows). It uses a
subset of RANCID's `.cloginrc` syntax, so existing entries can be copied in:

```tcl
# For each kind of line, the first one whose pattern matches the session's host wins.
add user        core-*.lab   netops
add password    core-*.lab   {Login pass} {Enable pass}
add autoenable  fw-*         1          ;# the login already lands in enable mode
add noenable    lab-*        1          ;# never run enable
add user        *            admin
add password    10.1.*       {S3cret}   ;# the management network
```

Patterns match the session's host (case-insensitive `*`, `?`, `[a-z]`). Put values with
spaces or special characters in `{braces}`. `#` at the start of a line, or `;#` or a lone `#`
after the values, starts a comment; a password that begins with `#` or `;#` must be in braces. Other `.cloginrc` lines (`add method`,
`include`, ...) are ignored. A user name set on the session (or its folder) wins over
`add user`.

How it keeps your passwords safe:

- **The file must be private.** On Linux and macOS it must be yours, a regular file (not a
  link), with mode 0600 (or 0400, read-only: `chmod 600` it to edit, then back). On
  Windows it must be owned by your account and its permissions must list no other account
  (not even SYSTEM or Administrators). The file lives in the same folder as `config.ini`,
  `%APPDATA%\FEterm\.feloginrc` (that is `C:\Users\<you>\AppData\Roaming\FEterm`).
  Set its permissions in **Command Prompt** with:

  ```
  icacls "%APPDATA%\FEterm\.feloginrc" /inheritance:r /grant:r "%USERNAME%:F"
  icacls "%APPDATA%\FEterm\.feloginrc" /remove:g SYSTEM Administrators Users "Authenticated Users" Everyone
  icacls "%APPDATA%\FEterm\.feloginrc"
  ```

  or in **PowerShell** (which does not expand `%...%`):

  ```powershell
  icacls "$env:APPDATA\FEterm\.feloginrc" /inheritance:r /grant:r "${env:USERNAME}:F"
  icacls "$env:APPDATA\FEterm\.feloginrc" /remove:g SYSTEM Administrators Users "Authenticated Users" Everyone
  icacls "$env:APPDATA\FEterm\.feloginrc"
  ```

  The first command drops inherited entries, the second removes entries copied onto the file
  itself (names that are not there are skipped), and the last should list only your own
  account with `(F)`. Otherwise FEterm refuses the file, names the account that can still
  open it, and does not connect.
- The file is read again for every login and never kept in memory; every copy of a
  password is wiped as soon as it was typed. With FeLogin on, FEterm writes no core dumps.
- A **host key question is never answered**: FeLogin stops and leaves it to you. Connect
  with FeLogin again once you have checked and accepted the key.
- **Each password is typed once.** If the device asks again or reports an error, FeLogin
  stops, so a wrong or changed password can't lock the account.
- Typing anything yourself, or 30 seconds without a prompt, stops it.
- Reconnecting a FeLogin tab logs in again from the file.

The file holds passwords in plain text, protected only by its permissions, so prefer SSH
keys wherever a device supports them and keep FeLogin for the rest. Don't sync or back the
file up anywhere less private than your own account.

## Snippets

The Snippets tab (Ctrl+Shift+3) keeps commands you send often, in folders.
- **Sending:** double-click a snippet or press Enter to send it to the focused pane; a single
  click only selects it. Right-click offers Send to all panes in the tab and Send to all tabs,
  which ask first and say how many panes will get it. Panes that have exited or lost their
  connection are skipped. Every line is sent, and Enter after the last one unless you untick
  "Press Enter".
- **Placeholders:** write `{name}` where a value changes, e.g. `interface {if}`. Before
  sending, a small form asks for each one; the values are remembered until FEterm closes.
  `{{` and `}}` send a literal brace. A value can't add a line or an escape sequence.
- **Editing:** "+ Snippet", or right-click → Edit. The Command(s) box takes one or more
  commands, one per line (Enter starts a new one, Ctrl+Enter or Cmd+Enter saves). Paste with
  Ctrl+V, Shift+Insert, Ctrl+Shift+V or the paste mouse button. Select text by dragging,
  Shift+click, Shift with the arrows, Home or End, or Ctrl+A for everything; then type or paste
  over it, Delete it, or copy (Ctrl+C) or cut (Ctrl+X) it. This works in every sidebar dialog. Type in the tab to filter by name,
  description or command.

Snippets are plain files, the same on every system: `~/.config/feterm/snippets/<folder>/<name>.ini`
on Linux and macOS, `%APPDATA%\FEterm\snippets\` on Windows (mode 0600). Names that Windows
can't store (`: * ? " < > |`, `CON`, `NUL`, ...) are refused, so the folder can be copied
between systems.

```ini
[snippet]
description = Set an interface description
command = conf t
command = interface {if}
command = description {desc}
command = end
enter = true
```

## Files

The Files tab (Ctrl+Shift+2) browses the focused SSH session's server over SFTP.
- **Logging in:** it reuses the terminal's login, so there's no second password. If it can't,
  it asks in a dialog; the answer goes straight to ssh and is wiped from memory. On Windows
  it always logs in separately, so password logins are asked twice (see *Windows* above).
- **Right-click:** opens a menu and never acts by itself.
  - On a file: Download, Download to..., Edit locally, Rename, Copy path, Permissions,
    Properties and Delete.
  - On a folder: Open, Download folder (recursive), Rename, Delete (recursive, after asking).
  - On empty space: Upload files, Upload folder, New folder, Refresh, Show hidden files, Go to
    folder and Home.
  - Ctrl+click and Shift+click select several items.
- **Keyboard:** Enter opens a folder or downloads a file, Backspace goes up, F2 renames, F5
  refreshes, Delete deletes (after asking) and Shift+F10 opens the menu.
- **Uploading:** drag files from your desktop onto the window, or use Upload files.... If a
  name already exists, you're asked whether to keep both (adding a number), replace or skip.
- **Downloads:** they go to `[files] download_dir` (default `~/Downloads`). Each one is written
  to a hidden temporary file and renamed when complete, and an existing file is never replaced
  unless you chose that.
- **Transfers:** shown at the bottom of the tab with progress. Right-click there to cancel,
  retry or clear them.
- **Edit locally:** downloads the file to a private folder, opens it in `[files] editor` (or
  your desktop's default), and uploads it again every time you save.
- **Follow terminal folder** (the ⇵ button): the tab follows the folder of the remote shell.
  The server's shell has to report it: add the [shell integration](#shell-integration)
  lines to `~/.bashrc` on the server.
- **No SFTP** (e.g. Cisco IOS): the tab offers Upload a file / Download a file using
  `scp -O`, the classic protocol those devices speak.

File dialogs use xdg-desktop-portal, or zenity if there's no portal (tiling window managers),
so install one of them. Drag and drop works either way.

## Transparency

The terminal area is see-through by default (`opacity = 0.90` in the `[window]` section of
`config.ini`). The title bar, tab bar, search bar, pop-ups and text always stay solid, and
so do selection and search highlights. 0.90 reads cleanly over busy wallpapers. With a
compositor that blurs, 0.85 gives a frosted-glass look, and 1.0 turns transparency off.
Changes apply when the file is saved, without a restart.

| Desktop | Transparency |
|---|---|
| GNOME, KDE Plasma, Cinnamon, Xfce (compositing on) | yes |
| Sway, Hyprland, niri, river, Wayfire and other Wayland compositors | yes |
| i3, bspwm, awesome, dwm, Openbox, herbstluftwm (X11) | with picom running |
| X11 without a compositor | drawn opaque (detected automatically) |

On X11, FEterm checks for a compositor at startup and on every config reload, so you can
start picom and press Ctrl+Shift+R. Window-manager opacity rules (Hyprland `windowrule`,
Sway `opacity`, picom `opacity-rule`) multiply with FEterm's own setting. FEterm doesn't ask
for blur itself. Hyprland's `decoration:blur`, picom's blur (`--backend glx`) and GNOME's
Blur my Shell extension blur it automatically.

Programs that paint their own background colour, such as vim colour schemes and tmux status
lines, stay solid. Set `transparent_cell_backgrounds = true` to make them see-through too.

## Network highlighting

Profiles are `.ini` files in `data/highlight/` (bundled) and `~/.config/feterm/highlight/`
(yours; a file with the same profile name replaces the bundled one). In `auto` mode the
profile is chosen from what appears on screen: banners such as `Cisco IOS XE Software`,
`Arista DCS-…` or `JUNOS`, Junos `{master:0}` / `[edit]` lines, and prompt shapes. When the
local shell prompt comes back (shells that send OSC 133 marks), it returns to the fallback.

```ini
[profile]
name = my-vendor
inherits = network-common
detect = My Vendor OS
[rule.interface]
regex = \bport\d+/\d+\b
fg = blue
priority = 50
```

A rule with the same name as an inherited one replaces it; `enabled = false` turns one
off. Colours can be palette names (`blue`, `bright-red`, `color208`) so they follow the
theme, or `#rrggbb`. With `#rrggbb`, add `fg_light` (and `bg_light`) for a darker shade that
is used when the theme's background is light. The bundled profiles use a truecolor "Ocean"
palette this way: gold addresses, blue interfaces, green for up, red for down and errors,
ochre for warnings. Addresses glued to a BGP or route status letter (`*>i10.0.0.0/8`) are
highlighted too. Values are literal: no quoting, and comments go on their own line.
Rules that backtrack catastrophically are stopped by PCRE2 match limits and disabled.

## Click-to-position

Click inside the command you are typing and the cursor moves there. The terminal sends
the Left/Right keys you would have pressed (or Ctrl-B/Ctrl-F with `click_keys = emacs`),
so it works in bash, zsh and fish, and over ssh in Cisco, Arista and Juniper CLIs. It only
acts on the line being edited, including soft-wrapped continuation rows, and is inactive
in full-screen apps, while scrolled back, or when a program has enabled mouse reporting.
With [shell integration](#shell-integration) it knows exactly where input starts and
ignores clicks while a command is running.

## Shell integration

Shells don't tell the terminal where their prompts are or which folder they're in unless
you ask them to. Two invisible escape codes do it:

- **OSC 133** marks where each prompt and each typed command starts. It enables prompt
  jumping (Ctrl+Shift+Z / X), exact click-to-position, and lets highlighting return to the
  fallback when you leave a network device.
- **OSC 7** reports the current folder. It lets the Files tab follow the remote shell.

For bash, add this to `~/.bashrc`, locally and on servers you ssh to, then open a new shell:

```bash
# FEterm shell integration: prompt marks (OSC 133) + current folder (OSC 7)
if [[ $- == *i* ]]; then
    __feterm_cwd() { printf '\e]7;file://%s%s\e\\' "$HOSTNAME" "$PWD"; }
    PROMPT_COMMAND="__feterm_cwd${PROMPT_COMMAND:+;$PROMPT_COMMAND}"
    PS1='\[\e]133;A\e\\\]'"$PS1"'\[\e]133;B\e\\\]'
fi
```

Put it after any line that sets `PS1`. It adds to an existing `PROMPT_COMMAND` (Fedora's
sets the window title) instead of replacing it. Only output from after the snippet is
loaded has prompt marks, and Ctrl+Shift+X (next prompt) only moves once you have
scrolled back. Until a pane has sent a mark, the prompt-jump shortcuts just say they need
shell integration.

## Icons

The icons in `data/icons/` and the window icon compiled into the binary
(`src/platform/icon_data.h`) are pre-rendered and committed, so building and installing
need no extra tools. X11 and Wayland compositors that support xdg-toplevel-icon (KDE, for
example) show the window icon; GNOME takes the icon from the launcher entry instead. The
"FEterm>_" lettering is JetBrains Mono Bold (SIL Open Font License) converted to outlines.
The 24 and 32 px icons show "FE>_" instead, and the 16 px one is drawn on the pixel grid.

The vendor logos (`src/ui/logo_data.h`, also pre-rendered and committed) are monochrome marks from
[Simple Icons](https://simpleicons.org), plus drawn generic icons and letter badges for brands
Simple Icons does not carry. They are trademarks of their owners, shown only to identify a
session's platform. Sources and licences: [data/logos/NOTICE](data/logos/NOTICE).

Configuration: copy `data/config.ini.example` to `~/.config/feterm/config.ini`.
Themes: `data/themes/*.ini`, or your own in `~/.config/feterm/themes/`.

## License

MIT. Copyright © 2026 Faheem Essack. See [LICENSE](LICENSE).
