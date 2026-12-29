# Checkpoint Autosync

<p align="center"><img src="docs/how-it-works.svg" alt="Two consoles sync their saves with one WebDAV server at power-on, then open the HOME Menu; the server can share the saves with other devices through Syncthing" width="880"></p>

A fork of [Checkpoint](https://github.com/BernardoGiordano/Checkpoint) 5.3.0, the 3DS save manager, that keeps game saves the same on every console you own. Switch a console on, it syncs, and the HOME Menu appears. No lists to maintain, no buttons to press.

> This is a modified version of Checkpoint by Bernardo Giordano and FlagBrew. It is not made, supported or endorsed by them. Report problems with this fork here, not upstream.

## How it works

Each console runs the sync at power-on: Luma autoboots it as `/boot.3dsx`, and it hands over to the HOME Menu when done. It can also run from its own HOME Menu icon (the CIA). All consoles share one WebDAV server that you run yourself, for example with `rclone serve webdav`.

For every game, the console compares its save with the last sync and with the copy on the server:

| Situation | What happens |
| --- | --- |
| Changed on this console only | pushed to the server |
| Changed on the server only | pulled to this console |
| Changed nowhere | nothing, and nothing is read |
| Different on both sides | a merge, judged by the console's Activity Log |

**How a merge is judged.**

- At a game's first sync on a console, the copy with more play time wins. A game started for the first time never beats a real save.
- Later, when both consoles changed the same game since the last sync, the copy played most recently wins. That holds as long as the two consoles' clocks agree, otherwise play time decides.
- Play time comes from the Activity Log. It leaves out sleep, shutdowns and clock changes, and counts a single session as 5 hours at most.

**The losing copy is always kept**, either on the server as `save-conflict-<console>-<time>.zip`, or on the console as a Checkpoint backup:

- `autosync-previous`, after a pull,
- `autosync-replaced`, after a first-sync merge.

**What is synced:** every installed game with a save. It also covers games that keep their save in extdata, such as Fantasy Life.

**What is not synced:**

- cartridges, whose save travels with the cartridge,
- DS, DSiWare and GBA Virtual Console titles,
- DLC entries,
- games never started on that console, which have no save yet. Start one once and it joins at the next sync.

## Server

Any WebDAV server with a login works. With rclone and Docker:

```sh
docker run -d --name 3ds-sync --restart unless-stopped -p 8080:8080 \
  -v /srv/3ds-saves:/data rclone/rclone:1.75.2 \
  serve webdav /data --addr :8080 --user 3ds --pass '<password>'
```

Notes from the setup this was built on:

- **Put it behind HTTPS.** The console does not verify certificates, so use a server you control.
- **On EasyPanel**, the command field needs the program name: `rclone serve webdav /data --addr :8080`. Pass the login as the environment variables `RCLONE_USER` and `RCLONE_PASS`.
- **Behind Cloudflare's proxy** it works: WebDAV methods pass, and requests that carry a login skip the cache. The console identifies itself as `Checkpoint-curl`.
- **Inside a Syncthing share**, the saves also reach your other devices. Set that folder to Send Only on the server.

## Console setup

On the SD card:

```
/boot.3dsx                              the fork, run by Luma at power-on
/3ds/hbmenu.3dsx                        the original hbmenu, moved here
/3ds/Checkpoint-autosync.3dsx           the fork, for hbmenu
/cia/Checkpoint-autosync.cia            optional HOME Menu icon, install with FBI
/3ds/Checkpoint/config/autorun.json     turns the sync on
/3ds/Checkpoint/config/autosync.json    this console's name and options
/3ds/Checkpoint/config/webdav.json      the server login, first run only
```

`autorun.json`:

```json
{ "autorun": "autosync.c", "autorun_linger": 3 }
```

`autosync.json`. Give each console its own `name`. `all` defaults to true; `titles` and `wins` are optional lists that override it:

```json
{ "name": "o2ds", "all": true, "extdata": false }
```

`webdav.json`:

```json
{ "url": "https://sync.example.com", "user": "3ds", "password": "<password>" }
```

The first sync seals the login into `config/webdav.vault`, which only that console can open, and deletes the plain file. To move a console to another server, drop a new `webdav.json` in the same folder.

**Power-on sync.** Set `autoboot_mode = 3ds` in `/luma/config.ini`, or hold SELECT at power-on and set **Hbmenu autoboot** to **3DS**. After the sync, the app opens the HOME Menu and stays suspended behind it, shown as the Homebrew Launcher. Starting a game asks to close it.

**Luma3DS 13.5 or later.** Also set `autoboot_3ds_use_ns = 1` in the `[autoboot]` section of `/luma/config.ini`. Since 13.5, Luma starts homebrew through the HOME Menu, so the app takes a power-on for a tap on the Homebrew Launcher icon and opens the Homebrew Menu instead of syncing. This setting brings back the direct start. Leave `autoboot_3ds_app_mem_type` at `0`, and restart the console before you change anything in Rosalina, or Luma writes the old value back.

**Updating Luma3DS.** Copy only `boot.firm` from its zip. The zip also contains a `boot.3dsx`, which would replace the fork and stop the sync.

**Set the clock.** A merge picks the copy played last only when both consoles' clocks agree; otherwise play time decides. Taking the battery out resets the clock. To set it from the network, open Rosalina (L + Down + Select), then **Miscellaneous options** → **Update time and date via NTP**, and enter your UTC offset. It does not follow summer time: run it again with the new offset when the clocks change. **System Settings** → **Other Settings** → **Date & Time** works too.

**Buttons:**

| When | Hold | Result |
| --- | --- | --- |
| at launch | Y | plain Checkpoint, no sync |
| at power-on | L | hbmenu instead of the sync |
| during a sync | B | aborts it |
| tapping the Homebrew Launcher, with the HOME Menu running | | opens hbmenu, no sync |
| at power-on | SELECT | Luma's menu, where autoboot can be turned off |

**Undoing a wrong call:**

1. Hold Y at power-on to open plain Checkpoint.
2. Pick the game and restore `autosync-previous` or `autosync-replaced`.
3. Run the sync. It pushes the restored save, and the other consoles pull it.

**Keep Checkpoint's own auto-update off.** It would install stock Checkpoint beside the fork.

## On the server

```
Checkpoint/autosync/index.txt                  one line per game, read once per sync
Checkpoint/autosync/<title id>/save.zip        the save
Checkpoint/autosync/<title id>/save.sha        fingerprint, console, last played, play time, clock
Checkpoint/autosync/<title id>/extdata.zip     extdata, same rules
Checkpoint/autosync/<title id>/save-conflict-<console>-<time>.zip
```

## Building

The 3dsx, in the devkitARM image:

```sh
docker run --rm -v "$PWD":/work -w /work devkitpro/devkitarm bash -lc \
  'make -C 3ds /work/3ds/out/Checkpoint.3dsx VERSION_MAJOR=5 VERSION_MINOR=3 VERSION_MICRO=0 GIT_REV=$(git rev-parse --short HEAD) -j8'
```

The CIA needs `makerom` and `bannertool`, which `tools/Dockerfile.cia` builds from source, including on arm64:

```sh
docker build -t checkpoint-cia-tools -f tools/Dockerfile.cia tools
docker run --rm -v "$PWD":/work -w /work checkpoint-cia-tools bash -lc 'make 3ds -j8'
```

Host tests: `make -C tests`.

The fork has its own title ID, `000400000BCFFE00`, and product code `CTR-HB-CKAS`, so it installs beside stock Checkpoint.

## More documentation

- [CHECKPOINT.md](CHECKPOINT.md): the original Checkpoint documentation, plus the autorun keys.
- [scripts/README.md](scripts/README.md): the scripting API, including the natives this fork adds.
- [AUTOSYNC.md](AUTOSYNC.md): development notes from the first hardware tests. Parts describe a bench setup that is no longer used.

## License and credits

GPLv3 with Additional Terms 7.b and 7.c, like Checkpoint: see [LICENSE](LICENSE). Credit for Checkpoint goes to Bernardo Giordano, FlagBrew and the contributors listed in [CHECKPOINT.md](CHECKPOINT.md#credits). The fork is maintained by [djaysan](https://github.com/djaysan).

More 3DS, DS and handheld projects and guides on [RetroModLab](https://www.retromodlab.com).

If this saved you time, you can support my work:

[<img src="https://storage.ko-fi.com/cdn/kofi2.png?v=6" alt="Buy Me a Coffee at ko-fi.com" height="36">](https://ko-fi.com/H2H81I6YY1)
