# FeiyuOS (肥鱼 OS)

A small AI-native operating system for the M5Stack Cardputer Adv. Hold a key and say what you want: 大肥鱼, "the big fat fish" (the community nickname of DeepSeek, the model behind it), turns it into operations on resources: the device's own screen, LED, buzzer, sensors, TF-card files, reminders, infrared, Bluetooth, GPS and LoRa, places and routes (AMap), web search and any HTTP API, and remote hosts over SSH with their tmux / Codex / Pi / Claude sessions.

Things worth repeating become **Lua programs** on the card that 大肥鱼 writes; run them again whenever you like, on a schedule, at boot or when an event happens. A program shows its output and reads the keyboard on its own **program page**. Capabilities are **extension packages** under one URI namespace: besides the twenty-odd built in, Lua files on the card can be packages too, installed and updated from an **online catalog**. Writes, physical actions and sending data over the network ask for `Y` on the device first.

[中文](README.md) · [Changelog](CHANGELOG.md) · [Download (Releases)](https://github.com/hedykan/FeiyuOS/releases) · [Documentation](docs/README.zh-CN.md)

## What it is

FeiyuOS is an application layer on top of ESP-IDF / FreeRTOS; FreeRTOS stays the kernel. What it adds is the user-space side of an operating system:

| Operating-system idea | Here |
|:--|:--|
| File-system namespace | URI resources: `device://` `file://` `sensor://` `timer://` `device://local/ir/` `device://local/ble/` `device://local/lora/` `device://local/wifi/` `place://` `https://` `ssh://<host>` `memory://` `prog://` `ui://`… |
| Drivers / system calls | Extension packages claim resources; seven generic tools (`discover` `read` `write` `exec` `observe` `input` `session`) reach them |
| man pages | `discover` |
| Programs | `prog://`: Lua 5.4 programs on the card (`.lua`), written by 大肥鱼 and run by the device, reaching every capability through `vat.*` |
| Terminal / graphical interface | The program page (text in and out) and the graphics page (pictures), like a Linux tty and X |
| Package manager | `pkg://`: the programs and packages on the card; install, update and roll back from the online catalog |
| Scheduling and interrupts | `trigger://`: programs started by time, at boot or by an event; the event bus |
| Permissions | Policy: reversible local actions run at once; writes, physical actions and the like ask for `Y` on the device; a program's declared permissions are confirmed once when it is saved |
| Shell | A large language model |

Recording, the agent loop, programs, SSH, the interface and the settings all run on the device; speech recognition (Qwen) and the model (DeepSeek) are cloud services the device calls directly. A computer is only needed to build and flash the firmware, never at run time. The old name, Voice Agent Terminal, survives in a few places (the hotspot `VAT-XXXX`, `tools/vat_e2e.py`, the card's `/vat` folder).

## Hardware and constraints

| Item | Baseline |
|:--|:--|
| Device | M5Stack Cardputer Adv (ESP32-S3FN8, dual core 240 MHz); optional Cap LoRa-1262 (GPS + LoRa, see the [hardware baseline](docs/TECHNICAL_RESEARCH.zh-CN.md#硬件基线)). The original Cardputer can run the same firmware, but we have none and it is **untested**; it has no IMU and cannot take the Cap LoRa-1262. Please [open an issue](https://github.com/hedykan/FeiyuOS/issues) for any problem |
| Flash / PSRAM | 8 MB / none |
| Screen | 240×135 |
| Input | 56-key keyboard, G0 button (Btn0), SPM1423 microphone |
| Storage | A microSD card is recommended (programs, packages and long conversations live there); without one, the on-board LittleFS |
| Network | 2.4 GHz Wi-Fi |

There is no PSRAM, so the memory-hungry stages run strictly one after another: record to storage → stream the upload to speech recognition → close TLS → ask the model → close TLS → SSH. Recordings never sit in RAM: the request body is built from the PCM file as it is read, wrapped as WAV, Base64-encoded and written straight into the TLS connection. Each Lua program runs in a private heap that is handed back whole when it ends.

## Installing

**From a release** (recommended): download `feiyuos-vX-cardputer-adv.bin` and `feiyuos-vX-sd.zip` from [Releases](https://github.com/hedykan/FeiyuOS/releases):

```sh
pip install esptool
# the same line installs and upgrades, at 0x0; the TF card and on-board storage are left alone
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 921600 write_flash 0x0 feiyuos-vX-cardputer-adv.bin
# the card's assets (boot animation, mascot, air-conditioner codes): unzip to the TF card's root
unzip -o feiyuos-vX-sd.zip -d /Volumes/CARD
```

On Windows the port is usually `COMx`, on macOS `/dev/cu.usbmodem*`. You can also search for "FeiyuOS" in M5Burner and flash it from there.

**Building it yourself**: `arduino-cli`, the board package `m5stack:esp32 3.2.5`, the libraries `M5Cardputer`, `LibSSH-ESP32 5.7.0` and `RadioLib 7.8.1`. Releases are built with our own ESP-IDF libraries (thirty to forty KB more free memory), see [firmware/README.md](firmware/README.md).

```sh
make build              # build firmware/standalone_agent
make upload PORT=/dev/ttyACM0
make monitor            # optional: watch runtime events (also written to /vat/logs/runtime.jsonl on the device)
```

## First setup

When it starts without a usable Wi-Fi network, the device opens the **settings page** and starts the hotspot `VAT-XXXX`. After that, `Fn+W` opens the settings page at any time.

1. **Wi-Fi**: scan for nearby networks on the settings page, pick one by number, type the password on the keyboard for a protected network. The device connects first and saves only on success, so a wrong password does not lose the network you had.
2. **Keys**. **Only two are required**; the optional ones only add their features:

   | Key | Required / optional | Where to get it |
   |:--|:--|:--|
   | Qwen key (speech recognition) | **Required** | [Alibaba Cloud Model Studio (Bailian)](https://bailian.console.aliyun.com/), "API-KEY" page, Beijing region |
   | DeepSeek key (大肥鱼) | **Required** | [DeepSeek platform](https://platform.deepseek.com/), "API keys" page; needs a top-up |
   | AMap key (places, weather, routes) | Optional | [AMap open platform](https://console.amap.com/): create an app, platform "Web 服务" (web service) |
   | API tokens (GitHub and others) | Optional | Nothing to fill in beforehand: the first call asks for it on the device, and it is sent only to that site |

   What each key is for and what happens without it: [configuration](docs/CONFIGURATION.zh-CN.md#需要哪些-key去哪里申请).
3. **SSH hosts** (optional, only for a development machine): on the settings page, "SSH 主机" (SSH hosts) asks for name, address, user and port; the "设备公钥" (device public key) page shows the public key as a QR code to add to the host's `authorized_keys` (the device makes a private key when it has none).

Keys and hosts can come from any of three places: the device's keyboard; a phone ("手机设置（扫码）", phone setup by QR code, on the settings page: scan to join the device's hotspot and its setup page opens); a computer (open `http://<device IP>` on the same network, with the web token the settings page shows). Every field is described in [configuration](docs/CONFIGURATION.zh-CN.md). Keys are stored on the device in plain text; use it only on a network you trust, see [SECURITY](SECURITY.md).

## Interface

Four pages, switched in turn with `Btn0`; the top left says which one is showing; dark theme.

- **Agent page = a conversation with 大肥鱼**: what you said sits on the right, the newest at the bottom; 大肥鱼 talks as she thinks, one bubble per sentence rising from her in the bottom-right corner and typed out letter by letter, and each finished bubble floats up, pops, and settles into this answer's box. Sentences that come faster than they can be shown wait their turn; `Enter` to speak, `` ` ``, or a new task puts the rest straight into the box (the "动画" (animation) setting can reduce or turn off the animation). While she thinks, works or waits for you, a small hint bubble shows at the bottom; when a step needs confirmation its line turns orange and shows the command; a password prompt opens a masked input box. `/` opens the details: what you said, the answer, every step taken (updated live while it runs) and the raw output. The top bar can show the time, battery, Wi-Fi, free memory and Bluetooth on its right.
- **SSH page**: the remote terminal the agent is attached to (`tmux capture-pane`, refreshed every 5 seconds). "Connect to the dev machine" attaches to or creates `vat-shell`; "have Codex/Pi … in some project" switches to that session. When the remote side asks for a password, typing turns masked by itself.
- **Program page** (`Fn+A`): the programs and local apps on the card; Enter runs or opens one. While a program runs this page is its console: `print` shows at once, an input line appears at the bottom when it asks for input, `` ` `` stops it; afterwards you can scroll back through the output. It also comes up by itself when 大肥鱼 runs a program.
- **Graphics page**: big text, QR codes, pictures, panels and canvases show here, without covering the conversation; it comes up when there is something new, and any key closes it and goes back. Say "draw a spinning ellipse" or "draw a battery gauge", and 大肥鱼 draws with the M5GFX drawing calls under their own names (rotation, looping animation, Lua computing each frame, data bound and refreshed on a timer); panels have choices that can start programs. Canvases and panels can be saved as local apps.
- **Help (`Fn+H`)**: three pages: the keys, the settings (current values and things to say) and what it can do. The last two are generated from the extension packages.
- **Air-conditioner codes** (for air conditioners): IRext's air-conditioner infrared codes (MIT), in the release's `sd.zip` (`/vat/ir/ac.irdb`). Say "set the living-room air conditioner to 26 degrees, cooling, it's an AUX": the first time it tries the code sets one by one and asks whether the air conditioner reacted.
- **Bluetooth** (optional, settings → Bluetooth, then restart): scan nearby devices, broadcast a beacon, connect to read, write and subscribe, type into a computer as a Bluetooth keyboard.
- **Boot animation and mascot** (optional): a pixel 大肥鱼; the art is in `assets/boot/` and `assets/mascot/` (fan art, not under the MIT license, see the `NOTICE.md` there) and in `sd.zip`.

## Programs and extension packages

- **Programs**: "write a program that checks the weather every morning and reminds me to take an umbrella if it rains"; 大肥鱼 writes `/vat/things/lua/<name>.lua`, declaring its parameters and the permissions it needs in comments at the top (`-- @uses write ssh://开发机/*`), and you confirm once when it is saved. To run one, say "run …" or pick it on the program page and press Enter; it can also be bound to a trigger (`trigger://`). How to write them: [programs and triggers](docs/PROGRAMS.zh-CN.md).
- **Packages on the card**: a `.lua` file that declares `@package` and `@target weather://` at the top is an extension package; once enabled, 大肥鱼 and programs can use `weather://`.
- **Online catalog**: say "what can I install?" (`read pkg://catalog`) and "install 发布"; the download is checked against the catalog's size, SHA-256 and declared permissions before it is installed; newer versions can be installed and rolled back. The catalog is [packages/](packages/README.md) in this repository.
- **Web APIs**: `read https://…` (GET) runs at once, `write https://…` (POST and others) asks first; tokens are written as `{secret:name}`, typed once on the device, and sent only to the site they were entered for.
- The built-in packages and how to write one: [extension package guide](docs/EXTENSION_PACKAGE_GUIDE.zh-CN.md).

## Keys

| Page | Key | What it does |
|:--|:--|:--|
| Everywhere | `Btn0` | Switch pages: Agent → SSH → program → graphics (when there is a picture) |
| Everywhere | `` ` `` (Esc) | Cancel the running task or program; close details and help; cancel a password prompt |
| Everywhere | `Fn+A` | Program page |
| Lists | Hold `;` / `.` | Keep scrolling (settings, conversation, help, program page; not the SSH page) |
| Everywhere | `Fn+H` | Help (`,` `/` turn pages) |
| Everywhere | `Fn+W` | Settings (Wi-Fi, keys, SSH hosts, top bar, animation, LoRa, Bluetooth, font size, storage, phone setup, web token) |
| Everywhere | `Fn+Space`, `Opt+,`/`Opt+.` | Screen off now, change the screen timeout |
| Agent | Hold `Enter` | Record; on release it goes to the agent; the bottom shows a level meter and seconds |
| Agent | Hold `Fn+Enter` | Record a piece into the draft (as many as you like); with a draft, `Enter` sends it, `Del` deletes a character, `` ` `` clears it |
| Agent | `;` `.` | Move up and down the conversation |
| Agent | `/` or `Fn+L` | Open the details (`;` `.` scroll, `,` back) |
| Agent | `,` | Back to the newest |
| Agent | `Y` / `N` / `A` | Run / cancel / run every later step of this task (when a step waits for confirmation) |
| Agent | `Fn+Tab` | Transcribe only (nothing is run) |
| Agent | `Fn+Del` | Clear the conversation memory |
| Password prompt | Typing, `Enter`, `` ` ``, `Fn+S` | Type, confirm, cancel, show/hide the text |
| SSH | Typing | Edit the draft; `Enter` sends the draft and a newline, or just Enter when the draft is empty |
| SSH | Hold `Fn+Enter` | Speak a draft (not sent by itself) |
| SSH | `Tab`, `Ctrl+C`, `` ` ``, `Del` | Send Tab, C-c, Esc, Backspace to the terminal |
| SSH | `Fn+;` / `Fn+.` | Send the up / down arrow |
| SSH | `Fn+R` / `Fn+V` | Refresh / paste the device's clipboard into the draft |
| Program | `;` `.`, `Enter`, `/`, `Del` | Choose (most recently used first), run / open, see the last output, delete (`Y` to confirm) |
| Program (running) | Typing, `Enter`, `Del`, `` ` `` | Type when the program asks, submit, delete a character; stop the program |
| Graphics | Any key | Close the picture (panels: `;` `.` choose, `Enter` confirm; while a program runs, keys go to the program) |

**Never say a password out loud**: joining a new Wi-Fi network, connecting to a host for the first time, sudo, API tokens and the like open an input box; type it on the keyboard. What you type there never goes to speech recognition or the model, and is not recorded.

## Layout

```text
.
├── Makefile                # build / upload / monitor / e2e / release
├── firmware/
│   ├── standalone_agent/   # the product firmware (see firmware/README.md)
│   │   └── src/packages/   # built-in extension packages (new ones: docs/EXTENSION_PACKAGE_GUIDE.zh-CN.md)
│   ├── hardware_probe/     # keyboard / screen / microphone diagnostics
│   └── sd_probe/           # TF card diagnostics
├── packages/               # the online catalog: installable Lua programs and packages (index.json from tools/pkg_index.py)
├── docs/                   # design, architecture, runtime, configuration, programs, E2E, evidence (start at docs/README.zh-CN.md)
├── tests/                  # E2E and test-bench cases, test programs, voice samples (see tests/README.md)
├── tools/                  # automated acceptance, prompt test bench, release and catalog tools (see tools/README.md)
└── CHANGELOG.md            # what changed in each version
```

The automated acceptance runs on the SSH target host and talks to the device only over Wi-Fi: `VAT_DEVICE=http://<device IP> python3 tools/vat_e2e.py --phases all` (see [E2E](docs/E2E.zh-CN.md)).

## License

[MIT](LICENSE). Third-party libraries, models and services keep their own licenses and terms. The infrared decoder in `firmware/standalone_agent/src/third_party/irext/` and the air-conditioner codes in `assets/irdb/` come from [IRext](https://github.com/irext) (MIT); `firmware/standalone_agent/src/third_party/lua/` is [Lua 5.4](https://www.lua.org/) (MIT). The mascot and boot animation in `assets/mascot/` and `assets/boot/` are fan art and not under the MIT license, see [NOTICE](assets/mascot/NOTICE.md), [NOTICE](assets/boot/NOTICE.md).

Most documentation under `docs/` is in Chinese.
