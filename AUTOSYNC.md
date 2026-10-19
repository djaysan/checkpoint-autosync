# 3DS save autosync: install and first run

One binary, `checkpoint/3ds/out/Checkpoint.3dsx` (Checkpoint 5.3.0 fork, branch
`autosync`), two ways to run it. Both sync on open, then leave by themselves.

Escape hatches, held while the app starts:

- **Y**: no sync, plain Checkpoint.
- **L**: only when the app is the `/boot.3dsx`: open `/3ds/hbmenu.3dsx` instead.
- **B**, held for under a second while the sync runs: abort it and stay in
  Checkpoint.

## SD card layout

### Launcher mode (start here)

Nothing about the boot changes. Open the fork from the Homebrew Launcher.

```
/boot.3dsx                                 stock hbmenu, untouched
/3ds/Checkpoint-autosync.3dsx              the fork (any name in /3ds/ works)
/3ds/Checkpoint/config/autorun.json        the autorun keys (drop-in, see below)
/3ds/Checkpoint/config/autosync.json       which titles, this console's name
/3ds/Checkpoint/config/webdav.json         server login, first run only
```

### Autoboot mode

Luma starts the fork instead of the HOME Menu on a cold boot. It syncs, exits,
and the HOME Menu appears.

```
/boot.3dsx                                 the fork (Checkpoint.3dsx renamed)
/3ds/hbmenu.3dsx                           the old /boot.3dsx (hbmenu), moved here
/3ds/Checkpoint/...                        same files as launcher mode
```

The HOME Menu's Homebrew Launcher also opens `/boot.3dsx`. The fork sees that
the HOME Menu is running (it is not at power-on) and hands over to hbmenu at
once, without syncing again. Hold **Y** while opening it for plain Checkpoint;
hold **L** at power-on to get hbmenu instead of the sync.

Luma configuration (hold SELECT while powering on):

- `Hbmenu autoboot: 3DS`
- leave `autoboot_3ds_app_mem_type` in `/luma/config.ini` at its default.

Luma autoboots on a cold boot and on a reboot alike, and when the autobooted
app exits the system starts `/boot.3dsx` again. So after the sync the fork
opens the HOME Menu the way the HOME button does and stays suspended behind
it, shown as the Homebrew Launcher (launching a game asks to close it).
Tapping that suspended icon resumes Checkpoint; close it from the HOME Menu
first if you want hbmenu. To turn autoboot off: hold SELECT at
power-on, set `Hbmenu autoboot` to Off, START to save.

## Configuration

### `/3ds/Checkpoint/config/autorun.json` (or keys in `config.json`)

The simplest way: drop this file next to `autosync.json`. It needs no edit of
Checkpoint's own `config.json` and the whole `config/` folder can be copied
to every card as is:

```json
{ "autorun": "autosync.c", "autorun_leave": "exit", "autorun_linger": 3, "autoboot": "auto" }
```

When `autorun.json` exists it replaces `config.json` for these four keys (a
key it lacks takes its default). Without it, the same keys can be added to
the object in `config.json` (mind the commas, it must stay valid JSON).

| Key | Values |
| --- | --- |
| `autorun` | script in the universal scripts folder to run at launch. `autosync.c` is bundled; an SD copy at `/3ds/Checkpoint/scripts/universal/autosync.c` wins. Empty or missing = stock Checkpoint. |
| `autorun_leave` | no longer used. In launcher mode the app quits like START; under Luma autoboot it opens the HOME Menu, the way the HOME button does, because an exit or a reboot would start `/boot.3dsx` again. |
| `autorun_linger` | seconds the log stays up after a clean sync, default 2. A sync with problems stays on the result screen: START leaves the same way, A or B goes back to Checkpoint's title list (to restore by hand). |
| `autoboot` | `"auto"` (default): the app counts as `/boot.3dsx` when the HOME Menu is not running or it was started as `boot.3dsx`. `"on"` / `"off"` force it. Only decides whether L opens hbmenu. |

While an autorun is configured the update check is skipped, so no update
prompt can block an unattended boot.

### `/3ds/Checkpoint/config/autosync.json`

```json
{ "name": "o2ds", "all": true, "extdata": false }
```

- `name`: this console's label, used in conflict file names. Give each console
  its own (`o3ds`, `o3dsxl`, `o2ds`).
- `all`: `true` (the normal setting, and the default when there is no
  `titles` list) syncs every installed title with a save; game cards are left
  out. A game never played on a console has no save there, so Checkpoint does
  not list it and the sync skips it until it has been started once. Games not
  played since the last sync (per the console's Activity Log) are not read
  again, so this stays fast.
- `extdata`: `true` also syncs extdata, same rules.
  A game with extdata and no regular save, such as Fantasy Life, keeps its
  save in extdata, so its extdata is always synced.
  Each run also writes `/3ds/Checkpoint/autosync/playlog.txt`: every title in
  the console's Activity Log as `<title id> <last played> <minutes played>`.
- `titles` (optional): only these 16-hex title ids instead of all. FBI's
  Titles list shows them. Checkpoint's backup folder name has the middle of
  one: `0x0055D Pokemon X` is `0004000000055D00` (`00040000` + `0` + the five
  digits + `00`) for a cartridge or eShop game.
- `wins` (optional, same form): titles whose save on THIS console always
  wins a merge.

Two consoles holding different saves of a game are a merge, judged by the
console's Activity Log (sleep, shutdown and clock changes do not count as
play):

- **First sync of a game on a console** (no record of it yet): the copy with
  more play time wins, `first sync, judged by play time: here N min, server
  N min`. A game just started for the first time therefore never beats a
  real save, and a save with recorded play beats one with none.
- **Later**, when both consoles changed the game since the last sync: the
  copy played last wins, e.g. `judged by last played: here 2026-10-17 20:14,
  server 2026-10-12 09:30`, provided the server copy's clock and this
  console's agree within a day; otherwise `console clocks differ by N days;
  judged by play time`. If that is equal or unknown too, the server's copy
  wins.

**Undoing a wrong call.** Every pull keeps the save it replaces on that
console as a Checkpoint backup: `autosync-previous` for an ordinary pull,
`autosync-replaced` for a first-sync merge the server won. To undo: open
Checkpoint (hold Y at launch), pick the game, restore that backup, then run
the sync; it pushes the restored save and the other consoles pull it. The
other side of a merge is kept on the server as `save-conflict-<console>-<time>.zip`.

Play time comes from the Activity Log with sleep (lid closed or sleep
switch), shutdowns and clock changes left out, and a single session counts
at most 5 hours (a console left on is not a marathon). A console's log only
reaches back as far as its own history: play from before that does not
count, which is why the undo above exists.

**Set every console's clock right** (System Settings → Other Settings → Date
& Time): with the 2DS at 2036, every later merge it takes part in falls back
to play time.

- This console wins: the server's copy is kept as
  `save-conflict-<other console>-<time>.zip`, this console's becomes the main
  copy (`CONFLICT`), and the other console pulls it at its next sync.
- The server wins: this console's own save is kept first as the Checkpoint
  backup `autosync-replaced` (in the game's backup list), then the server's
  is restored. If that backup fails, nothing is replaced and the title is
  reported as FAILED.

### `/3ds/Checkpoint/config/webdav.json` (bootstrap)

```json
{ "url": "http://192.168.1.20:8086", "user": "3ds", "password": "test" }
```

The first run seals this into `config/webdav.vault` (encrypted, bound to this
console) and deletes the plaintext file. It is the same vault the bundled
`webdav` script uses. The vault does not work on another console, so each
console gets its own `webdav.json` once. A vault protected by a passphrase
(set up through the `webdav` script) cannot run unattended: delete
`webdav.vault` and drop a `webdav.json` instead.

## Bench server on the Mac

```sh
./bench/webdav.sh
```

Serves `bench/webdav/` on port 8086 (`rclone serve webdav`, user `3ds`, password
`test`) and prints the Mac's LAN IP. Use `http://<that IP>:8086` as the `url`.
Ctrl-C stops it. Synced files land in
`bench/webdav/Checkpoint/autosync/<TID>/`: `save.zip`, `save.sha` (five
lines, from the console that pushed: the fingerprint, its name, the title's
last played and its play time there, and that console's clock at the push,
all times in Activity Log minutes since 2000; an older `.sha` gets the missing
lines added at the next sync that finds it unchanged), and after a conflict
`save-conflict-<other>-<unixtime>.zip`, the copy the server held, named after
the console that had uploaded it.

Next to the title folders, `bench/webdav/Checkpoint/autosync/index.txt` holds
one line per `.sha` (`<TID> <kind> <sha> <name> <last> <play> <clock>`). Each
run reads it first: a title whose line matches this console's record and
whose save is unchanged costs nothing more, so a boot where nothing was played
is one request. Every `.sha` a console writes updates its line. If the index is
missing or damaged, the next run asks every title and writes a fresh one;
deleting it is always safe.

## First run

`bench/sd-stage/` holds the exact tree for the card: `3ds/Checkpoint-autosync.3dsx`
and `3ds/Checkpoint/config/` with `autorun.json`, `autosync.json` (`all: true`,
name `o2ds`) and `webdav.json` pointing at the Mac bench server.

1. Start the bench server (`./bench/webdav.sh`, or the detached container
   `webdav-3ds`) and check the IP in `webdav.json` is the Mac's.
2. Copy `bench/sd-stage/3ds/` onto the card's `3ds/` folder (Finder; the config
   files merge into the existing `Checkpoint/` folder).
3. Open `Checkpoint-autosync` from hbmenu. The top screen shows the sync log:
   the vault is sealed, `webdav.json` deleted, every save pushed. It leaves
   after 3 s.
4. Check `bench/webdav/Checkpoint/autosync/<TID>/` on the Mac.
5. Later, replace `all: true` with a `titles` list, and give each console its
   own `name`.

Records on the console: `/3ds/Checkpoint/autosync/state.txt` (one line per synced
title), the backup folder `autosync` under the game's own backup folder (visible
in Checkpoint's backup list), and the app log in `/3ds/Checkpoint/logs`.
Each `state.txt` line also records the title's last played at that sync, which
is what lets the next run skip titles not played since. Deleting `state.txt`
loses nothing but is not neutral: every title is at its first sync again, and
a save that differs from the server's goes to the judge above.

## HOME Menu icon (CIA)

- Copy `Checkpoint-autosync.cia` (staged in `bench/sd-stage*/cias/`) to
  `/cias/` on the card and install it with FBI. It appears on the HOME Menu
  as "Checkpoint Autosync".
- It runs in launcher mode: it syncs on open and leaves on its own, like the
  3dsx opened from hbmenu. Hold Y while it starts for plain Checkpoint.
- It installs beside stock Checkpoint rather than replacing it: its own title
  id `000400000BCFFE00` (unique id 0xBCFFE) and product code `CTR-HB-CKAS`,
  where stock Checkpoint is 0xBCFFF / `CTR-HB-CKPT`.
- It cannot be the autoboot target: Luma autoboots a 3dsx, so autoboot mode
  stays the 3dsx as `/boot.3dsx`.
- Leave `auto_update` off in `config.json` for the fork (3dsx or CIA): the
  updater fetches upstream Checkpoint's releases. Against the 3dsx it would
  replace the fork with stock Checkpoint; the CIA it downloads is stock
  Checkpoint's own title, so it would install or update that one instead.

## Building the CIA

Tools (makerom, ctrtool, bannertool) are built into a derived image from
`bench/Dockerfile.cia`, from the folder above `checkpoint/`:

```sh
docker build -t checkpoint-cia-tools -f bench/Dockerfile.cia bench
```

Then, from `checkpoint/`, the full build (3dsx and CIA, both in `3ds/out/`)
and a check of the CIA's identity:

```sh
docker run --rm -v "$PWD":/work -w /work checkpoint-cia-tools bash -lc 'make 3ds -j8'
docker run --rm -v "$PWD":/work -w /work checkpoint-cia-tools ctrtool 3ds/out/Checkpoint.cia
```

The image builds natively on the Mac's arm64 Docker: makerom v0.19.0,
ctrtool v1.3.0, bannertool v1.2.2. bannertool needs one edit, which the
Dockerfile makes with `sed` after cloning: its build helper
`buildtools/make_base` only recognises x86_64 and i686 hosts and otherwise
stops with `"Unsupported host architecture."`, so an `aarch64` case
(`HOST_ARCH := aarch64`) is added to that block. Nothing else in the helper
depends on the host architecture for a native Linux build (plain gcc/g++,
`-m32`/`-m64` only for the two x86 targets), and a `grep` in the Dockerfile
fails the build if the edit stops applying.

ctrtool lists the CIA's title id (`000400000bcffe00`), product code
(`CTR-HB-CKAS`) and services (`ptm:sysm` among them); the SMDH inside it
(ExeFS `icon`) has the short title "Checkpoint Autosync".

## Hardware test order

1. **Launcher mode, Mac LAN.** rclone on the Mac, `"all": true` on both.
   Then:
   - console 1 syncs: `pushed` for each, and the log's first lines say
     `Activity Log: N title(s)` (if it says unreadable, merges all go to the
     server and nothing is skipped).
   - console 2 syncs: for each game both consoles have with different saves,
     the merge is a first sync, judged by play time (the log line gives both
     figures). Where console 1 played longer, console 2 pulls and keeps its own
     save as an `autosync-replaced` backup (check one in Checkpoint's backup
     list); where console 2 played longer (or the title is in its `wins`), console 2's copy
     becomes the main one (`CONFLICT`; console 1's copy is kept on the
     server as `save-conflict-<console 1>-<time>.zip`).
   - console 1 syncs: `pulled` for the games console 2 won; the rest are only
     counted (`N not played since last sync`).
   - play on console 1, sync it: `pushed`; then console 2: `pulled`, a clean
     pull.
2. **Autoboot mode on the 2DS.** Luma `Hbmenu autoboot: 3DS`, the fork as
   `/boot.3dsx`, hbmenu moved to `/3ds/hbmenu.3dsx`. Check that Wi-Fi comes up
   (it waits up to 15 s and asks for a connection once after 5 s; the app log
   in `/3ds/Checkpoint/logs` has an `[autorun] Wi-Fi up` or `[autorun] no
   Wi-Fi` line), the sync runs, and the plain exit reaches the HOME Menu. If
   it does not, tell Claude (2026-10-19: a plain exit looped, so the fork now opens the HOME Menu instead). Also check that holding L at
   a cold boot opens hbmenu, and that START on the title list (after holding Y,
   or after A on a failed sync) leaves the same way.
3. **Conflict.** Play the same title on two consoles without syncing in
   between, console 1 first and console 2 last, then boot console 1 (it
   pushes) and console 2. Console 2 logs `judged by last played` with both
   dates, and since it played last it wins: `CONFLICT`, and the run
   still ends as a clean one (the log stays up, then the app leaves). The server's copy is
   moved to `save-conflict-<console 1>-<time>.zip` (if the server refuses
   `MOVE`, the log says so and the copy is made by download and upload
   instead) and console 2's becomes `save.zip`. Boot console 1 again: it
   pulls console 2's copy. Boot console 2 again: nothing to report, nothing
   flips back. Then repeat with the order of play reversed: console 2 now
   takes the server's copy and keeps its own as the `autosync-replaced`
   backup.
