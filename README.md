# FluxVita

A small text-only Fluxer client for a homebrew-enabled PS Vita or PS TV.

**Status:** version 1.0.1, untested on hardware. It compiles to a VPK, and the
network and data code passes a PC test against a mock server. Version 1.0 launched
on a real Vita; sign-in onwards is still unconfirmed on hardware.

## What it does

- Signs in with a code you approve on your phone or computer (no password on the Vita)
- Lists direct messages, communities, categories and text channels
- Shows the last 40 messages, then new, edited and deleted ones live
- Sends messages with the Vita keyboard
- Reconnects and resumes after Wi-Fi drops

Not included: images, avatars, emoji pictures, reactions, replies, threads,
voice, notifications. Unread marks (`*`) only cover messages that arrive while
the app is open, and reading here does not mark anything read elsewhere. Content
warnings and 18+ gates are not shown. A message that fails to send is not kept.

## 1. Set up your computer

Use Linux, macOS, or Windows with WSL (Ubuntu). On Ubuntu or WSL:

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

## Controls

| Button | Action |
| --- | --- |
| Up / Down | Move, or scroll messages |
| L / R | Scroll a page |
| X | Open (follows your console's confirm button) |
| O | Back |
| Triangle | Write a message |
| Square | Reload messages |
| SELECT twice | Sign out (on the community list) |
| START | Quit |

## Files on the Vita

In `ux0:data/fluxvita/`:

- `token.txt`: your session token, **stored unencrypted**. Never share it. If the
  Vita is lost, end its session from your Fluxer account settings.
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
| Install fails in VitaShell | Note the error code |
| Crash on start or on READY | Send me the `psp2core` file's details (it appears in `ux0:data/`) and what was on screen |

The libraries I compiled against came from VitaSDK's older `master` package
release (curl 8.17.0). `vdpm` may give you newer ones, so a build difference is
possible. Paste me the first error if you hit one.

## Testing on a PC (optional)

Needs libcurl 8.11+ with development files and `pip install websockets`:

    tests/run.sh

It should end with `PASS`. Tracebacks about a missing close frame in the server
log after that are expected, as the test drops connections.

## Layout

| File | Purpose |
| --- | --- |
| `src/net.c` | Discovery, sign-in, Gateway, HTTP |
| `src/model.c` | Communities, channels, messages |
| `src/main.c` | Vita screens, buttons, keyboard |

Third party: cJSON (MIT, `third_party/cJSON/LICENSE`) and the Mozilla CA bundle
from the `certifi` package (MPL 2.0, `assets/cacert.pem`).
