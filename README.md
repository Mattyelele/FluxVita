# FluxVita

A small Fluxer client for a homebrew-enabled PS Vita or PS TV.

**Status:** version 2.4. It compiles to a VPK and passes PC tests against a mock
server. Version 1.5 worked on a real Vita; the read-only markers have not run on
hardware yet.

**It is built as "unsafe" homebrew**, because that is what lets it read your
picture and video folders. Turn on *Settings > HENkaku Settings > Enable Unsafe
Homebrew*, and expect VitaShell to warn about extended permissions when you
install. An unsafe app can reach the whole system, so only run builds you made or
trust. The code reads `ux0:picture`, `ux0:video` and its own `ux0:data/fluxvita`.

## What it does

- Signs in with a code you approve on your phone or computer (no password on the Vita)
- Lists direct messages, communities, categories and text channels
- Shows the last 40 messages, then new, edited and deleted ones live
- Loads earlier messages as you scroll up, 40 at a time, holding up to 400
- Syncs read state with your other devices, and respects muted channels
- Shows mention counts, highlights messages that mention you and marks where new ones start
- Sends messages with the Vita keyboard
- Marks channels you can't post in as read-only (or timed out), and hides file
  sending where attachments aren't allowed
- Shows when messages were sent, in your Vita's time zone and date and time format
- Sends pictures and videos from the Vita, or a new photo from either camera
- Shows avatars, community icons and a small preview of the first image in a message
- Reconnects and resumes after Wi-Fi drops

Not included: full-size image viewing, animation, link previews, emoji pictures, reactions, replies, threads,
voice, notifications. Content
warnings and 18+ prompts are not shown. Spoiler and explicit-flagged images, and
all previews in 18+ or content-warning channels, are left out (the message text
still appears). A message that fails to send is not kept.

Reconnecting or pressing Square goes back to the newest 40.

A channel is marked read when its newest messages are on screen, including if
you leave the Vita sitting on it. `*` means unread and `(3)` counts mentions.
A timed mute that runs out while the app is open may stay dimmed until you
restart it.

## 1. Set up your computer

Use Linux, macOS, or Windows with WSL (Ubuntu). On Arch or CachyOS:

    sudo pacman -S --needed base-devel git cmake curl wget tar bzip2 xz unzip

CachyOS uses the fish shell: instead of the `export` lines in step 2, run
`set -Ux VITASDK $HOME/vitasdk` before the bootstrap script, and
`fish_add_path $HOME/vitasdk/bin` after it.

On Ubuntu or WSL:

    sudo apt update
    sudo apt install git curl cmake make tar bzip2 xz-utils

On macOS, install Apple's command line tools, then `brew install cmake`.

## 2. Install VitaSDK

    cd ~
    git clone https://github.com/vitasdk/vdpm
    cd vdpm
    ./bootstrap-vitasdk.sh --install-dir "$HOME/vitasdk"

Add these two lines to `~/.bashrc` (`~/.zshrc` on macOS), then open a new terminal:

    export VITASDK="$HOME/vitasdk"
    export PATH="$VITASDK/bin:$PATH"

Check it with `arm-vita-eabi-gcc --version`.

## 3. Install the libraries

    vdpm install zlib zstd openssl curl freetype libpng libjpeg-turbo libvita2d

## 4. Build

Unzip the project, then:

    cd fluxvita
    cmake -S . -B build
    cmake --build build

The result is `build/fluxvita.vpk`. A linker warning about `.note.GNU-stack` is
harmless.

## 5. Install on the Vita

Your Vita needs homebrew enabled (see https://vita.hacks.guide) and VitaShell.

1. In VitaShell press SELECT to start USB or FTP transfer.
2. Copy `fluxvita.vpk` to `ux0:`.
3. In VitaShell, select the file, press X and confirm the install.

Check that the Vita's date and time are correct, or secure connections will fail.

## 6. Sign in

1. Start FluxVita with Wi-Fi on. It shows a web address and a 12-character code.
2. Open that address on a phone or computer, signed in to Fluxer.
3. Enter the code and approve. The code lasts 5 minutes.

Only ever approve a code that is on your own screen: approving gives that device
full access to your account. Use a spare test account for your first runs.

## Look

The interface follows Fluxer / Discord: a dark theme, a strip of round community
icons on the left (unread marker, red mention counts), the channel list beside
it with `#` names, read-only markers and mention counts, and in a channel round
avatars, a dim quote line above replies, a tinted bar on messages that mention
you, a red NEW divider, and a message box at the bottom. Channels you cannot
write in show the usual "no permission" text in the box.

## Controls

| Button | Action |
| --- | --- |
| Up / Down | Move, or scroll messages |
| L / R | Scroll a page |
| X | Open (follows your console's confirm button) |
| O | Back |
| X (in a channel) | Select a message; then X replies, Triangle views its picture, R edits it (yours), SELECT deletes it |
| Triangle | Write a message |
| Square | Reload messages (while replying: toggle pinging the author) |
| SELECT | In a channel: send a file, or cancel a running upload |
| SELECT twice | Sign out (on the community list) |
| L + R | Show or hide the debug log |
| START | Quit |

## Replies and touch

In a channel, press X to pick a message (Up/Down move the pick, O cancels), then
X to type the reply. Replies show a dim "> author: text" line above them. Square
toggles whether the reply pings the author. Needs permission to send there.

The front touchscreen works too: tap the heading to go back, tap a row to open
it, drag to scroll or move through lists, tap a message to pick it and tap it
again to reply, and use the buttons at the bottom of the screen (Write, File,
Reply, Ping, Cancel). The file picker and photo preview have touch buttons.
Touch is new in 1.7 and untested on hardware.

## Notices

Messages from the server itself, such as "Welcome in, Matty!" when someone joins,
are shown as a small dot and a dim line instead of "[unsupported message]".
Group chat changes, pins and calls get a line too.

## Joining with an invite

When a message contains an invite link (`.../invite/CODE` or `fluxer.gg/CODE`),
select it with X and press Triangle, or tap the green Join button. A card shows
the community's icon, name, member count and how many are online; X (or the Join
button) joins and O cancels. You can also press Triangle on the home screen, or
tap "+ Join a server", and type a link or code. Problems such as an expired
invite, a ban or the community limit are explained on the card.

## Editing, typing and status

Select one of your own messages (X), then press R or tap Edit: the keyboard opens
with the old text, and OK saves the change. Edited messages say "(edited)" after
the time.

When someone is typing in the open channel a line above the message box says so,
and FluxVita tells the others when you open the keyboard to write. Round avatars
get a coloured dot for online (green), idle (yellow), do not disturb (red) or
offline (grey), in chat and in the direct message list. Friends and
direct message contacts get their status when you connect. For community
members FluxVita asks Fluxer for the status of everyone in the open channel
(and again as new people appear), so dots fill in a moment after a channel
opens. People you share nothing with except a direct message may have no dot.

### Your own status

On the server list or channel list press SQUARE (or tap the status chip next to
"+ Join a server") to open the status menu. Choose Online, Idle, Do not disturb
or Invisible (you appear offline but can still read and write), set a status
text of up to 128 characters, or clear it. The change is saved with your account
and sent to the open connection, so it also shows on your other devices.

## Pictures and deleting

Tap a picture, or press X on its message and then Triangle (or the View button),
to see it full screen. Square or the Save button writes the original file to
`ux0:picture/FluxVita` (an existing name is never overwritten, up to 40 MB).
Triangle or a tap hides the bars, O closes.

Press X on a message and then SELECT, or tap Delete, to delete it after a "Are
you sure?" box (X deletes, O cancels). You can delete your own messages; other
people's only where you have the Manage Messages permission (owners and
administrators always do). Delete is simply not offered otherwise.

## Sending files

Press SELECT in a channel. Choose a file, or "Take a photo with the camera"
(Triangle switches between the back and front cameras). On the preview, X sends
and Triangle adds a caption first. Chat keeps working while it uploads.

- Files are listed from `ux0:picture`, `ux0:video`, `ux0:data/fluxvita/camera`
  and `ux0:data/fluxvita/upload`, newest first (up to 400).
- JPEG photos are shrunk to at most 1280 pixels and re-encoded, which removes
  their metadata. PNGs are sent unchanged (up to 8 MB).
- Videos (`.mp4`, `.m4v`, `.mov`, `.webm`) are sent unchanged, **including any
  metadata**, up to 25 MB. There is no video preview or playback on the Vita.
- Camera photos are 640x480 and are kept in `ux0:data/fluxvita/camera`.

## Home screen art

The icon, splash screen and LiveArea images are in `sce_sys`. To change them,
edit `tools/make_art.py` (needs Python with Pillow) and run it. Your own PNGs
must be 8-bit palette, non-interlaced, at the same sizes, or installing fails.
If the old icon still shows after updating, restart the Vita; if that does not
help, delete the app and install again (`ux0:data/fluxvita`, with your sign-in,
stays).

## Files on the Vita

In `ux0:data/fluxvita/`:

- `token.txt`: your session token, **stored unencrypted**. Never share it. If the
  Vita is lost, end its session from your Fluxer account settings.
- `log.txt`: the debug log from the last run. It holds no token or message text,
  but does include server addresses and channel IDs.
- `instance.txt` (optional): one line with the address of another Fluxer
  instance, for example `https://chat.example.org`. The default is
  `https://fluxer.com`.

## Troubleshooting

| Problem | What to try |
| --- | --- |
| `Set the VITASDK environment variable` | Redo the two `export` lines in step 2 |
| Header not found | Rerun step 3 |
| `undefined reference` when linking | Your curl package may need other libraries. Run `sh $VITASDK/arm-vita-eabi/bin/curl-config --static-libs` and add any missing ones after `curl` in `CMakeLists.txt` |
| `Gateway: Unsupported protocol` | Your libcurl lacks WebSocket support; update it to 8.11 or newer |
| `SSL peer certificate` errors | Check the Vita's clock. For a self-hosted server with a private certificate, add its CA to `assets/cacert.pem` and rebuild |
| `jpeglib.h` or `SceCamera_stub` not found | Rerun step 3 and update the SDK |
| App will not start after installing 1.3 | Turn on Enable Unsafe Homebrew in HENkaku Settings |
| Install fails in VitaShell | Note the error code |
| Crash on start or on READY | Send me the `psp2core` file's details (it appears in `ux0:data/`) and what was on screen |

The libraries I compiled against came from VitaSDK's older `master` package
release (curl 8.17.0). `vdpm` may give you newer ones, so a build difference is
possible. Paste me the first error if you hit one.

## Testing on a PC (optional)

Needs libcurl 8.11+, zlib and libjpeg with development files and `pip install websockets`:

    tests/run.sh

It should end with `PASS`. Tracebacks about a missing close frame in the server
log after that are expected, as the test drops connections.

## Layout

| File | Purpose |
| --- | --- |
| `src/net.c` | Discovery, sign-in, Gateway, HTTP |
| `src/images.c` | Downloading, decoding and caching pictures |
| `src/model.c` | Communities, channels, messages |
| `src/main.c` | Vita screens, buttons, keyboard |

libpng 1.6.58 is built from `third_party/libpng` instead of the SDK's copy: the
SDK's prebuilt one reserves less room for `setjmp` than the current compiler
needs, which crashed 1.2 as soon as it decoded a picture.

Third party: libpng (`third_party/libpng/LICENSE`), cJSON (MIT, `third_party/cJSON/LICENSE`) and the Mozilla CA bundle
from the `certifi` package (MPL 2.0, `assets/cacert.pem`).
