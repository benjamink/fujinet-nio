# MS-DOS serial bootstrap

FujiNet can put files onto an MS-DOS PC that has nothing but `COMMAND.COM`
(no `DEBUG`, no BASIC, no `MODE`, no floppy with the driver on it), over the
RS-232 line it normally speaks FujiBus on. That is how `FUJINET.SYS` gets onto
a bare PC the first time.

It is the host side of the serial bootstrap whose DOS side lives in
fujinet-nio-driver's `msdos/bootstrap/` (`stage2.asm`, the generator
`sendfile.py` and its emulator test), built into the firmware: FujiNet
replaces the Linux machine running `sendfile.py`.

## On the PC

| Step | On the PC | What FujiNet does |
|---|---|---|
| 1 | (nothing yet) | hold button A until the Wi-Fi LED blinks, or `msdos.bootstrap FUJINET.SYS` on the FujiNet console |
| 2 | `COPY COM1 MKLOAD.BAT` (within `preamble_seconds`) | sends blank lines, then `MKLOAD.BAT` and Ctrl-Z, at 2400 baud |
| 3 | `MKLOAD` (builds `LOAD.COM`, 1584 bytes) | waits at 9600 baud |
| 4 | `LOAD FUJINET.SYS` | sends the file in checksummed 1 KB blocks |
| 5 | `ECHO DEVICE=FUJINET.SYS FUJI_PORT=1 FUJI_BPS=115200>>CONFIG.SYS`, then reboot | gives the line back to FujiBus at the bus rate |

### Button A

On the FN-RS232 boards no console is needed. Hold button A for about a second:
it does what `msdos.bootstrap FUJINET.SYS` does. The Wi-Fi LED, otherwise
steady, blinks (half a second on, half a second off) for as long as the PC has
the line, however the bootstrap was started, and is steady again once FujiBus
has it back.

The time to type `COPY COM1 MKLOAD.BAT` runs from the moment the LED starts to
blink. It is easiest to type the command first, hold the button, and press
Enter when the LED blinks.

Hold button A again to stop the bootstrap, for example to start over after
missing the `COPY`. If the LED does not blink, the bootstrap did not start:
`FUJINET.SYS` or `MKLOAD.BAT` is not in flash, or the TRS-80 loader or Palm
cradle has the line. `msdos.bootstrap FUJINET.SYS` on the console says which;
so does the log of an `FN_DEBUG` build.

Press the button only while the FujiNet is running. Button A is GPIO 0: held
during power-up or reset, it puts the ESP32 into its flash download mode.

### Files and order

Each `LOAD` takes the next file named on `msdos.bootstrap`, in order. Once
every one has gone, FujiBus has the line again. `LOAD.COM` stays on the PC;
`msdos.load <file ...>` serves more files later without sending the batch
file again.

A loader that names its file (`?NAME\r` before its first `N`) gets that file
from `msdos_bootstrap.dir`, whatever the queue holds, or an `X` when there is
none. `msdos.bootstrap` or `msdos.load` with no files serves only such
requests, until nothing has asked for `idle_seconds`. The `LOAD.COM` built by
the current `MKLOAD.BAT` does not name its file yet: it gets the next file in
the queue and saves it under the name typed after `LOAD` (a bare `LOAD` prints
its usage and receives nothing). So type the same name the queue holds next,
`LOAD FUJINET.SYS` for `msdos.bootstrap FUJINET.SYS`.

## The utility disk

Once `FUJINET.SYS` is loaded, the FujiNet mounts the MS-DOS utility disk,
`flash:/boot/msdos/autorun.img` (label `FNBOOT`): `CONFIG.EXE` (config-nio)
and the `F` tools (`FHOST`, `FLS`, `FMOUNT`, `FDRIVE`, ...). `FUJINET.SYS`
mounts it into slot 0 when it starts, and its first unit shows slot 0, so the
disk is on the first drive letter DOS has free: `C:` on a PC without a hard
disk, `D:` with one. `C:CONFIG` (or `D:CONFIG`) starts the config app.

The firmware picks this disk in MS-DOS mode, that is when the MS-DOS bootstrap
has the serial line (`msdos.status` says `enabled: yes`; the TRS-80 loader is
off), while `boot.mode` is `config` and `boot.config_uri` is still the generic
default, `persist:/boot/autorun.img`, with no file there. It does so only when
`flash:/boot/msdos/autorun.img` exists, so builds for other platforms keep
their boot settings. A `boot.config_uri`
set on the console or in `fujinet.yaml` wins, so does a disk at the generic
path, and `boot.mode normal` mounts nothing. The choice is not saved:
`boot.get` and `fujinet.yaml` keep the generic default, and the startup log
says `MS-DOS mode: boot disk flash:/boot/msdos/autorun.img`.

The disk is built by `nio-core-apps` (`scripts/build.sh msdos-boot-disk` in the
workspace, which builds config-nio first) and installed into
`distfiles/esp32-data/boot/msdos/`; `boot_images = msdos` packs it into flash.
On POSIX, put it at `fujinet-data/boot/autorun.img`.

## Files

`msdos_bootstrap.dir` (default `flash:/boot/msdos/bootstrap`) holds
`MKLOAD.BAT` and the files `LOAD` may fetch. File names are bare DOS names
(no path; the name as given, upper case or lower case on the FujiNet side).
`scripts/build.sh msdos-bootstrap-files` in the workspace (also run by
`msdos-boot-disk`) builds `FUJINET.SYS` and `MKLOAD.BAT` and puts them in
`distfiles/esp32-data/boot/msdos/bootstrap/`, which `boot_images = msdos`
packs into flash. `MKLOAD.BAT` comes from fujinet-nio-driver's
`make -C msdos bootstrap`, that is:

```sh
python3 sendfile.py --com 1 --baud 9600 --write-bat MKLOAD.BAT
```

Its COM port and `--baud` are baked into `LOAD.COM`: `load_baud` must be the
same rate. On POSIX the directory is under `fujinet-data` (`host:/msdos`, for
example).

## The line

- `msdos.bootstrap` asks for the line, and FujiBus keeps it until the
  transport's next idle point (`state: claiming` in `msdos.status`): every
  request it has delivered has been answered and its framer holds nothing.
  That is at once on a quiet line. A frame still arriving is waited for; one
  that gets no new bytes for 500 ms has stalled, and is dropped as the
  bootstrap takes the line. So the hand-over never cuts into a FujiBus request
  or response ([architecture](architecture.md), "Sharing the line").
- FujiBus writes are dropped while the bootstrap holds the line
  (`fujibus_writes_dropped` in `msdos.status`).
- Where the line can change rate (the ESP32 UART, a POSIX serial port) the
  bootstrap sets `batch_baud`, then `load_baud`, and puts the bus rate back
  afterwards. On a pty or TCP serial bridge the rate means nothing and is left
  alone.
- Batch characters are paced: each one's own time on the wire plus
  `char_delay_ms`. Slow PCs (the AT&T 6300) overrun in DOS's COM driver on
  back-to-back characters. The ESP32 main loop sends at most one character per
  pass (about 10 ms), so the batch file takes about 20-40 s there.
- It shares the line with nothing else: with a Palm cradle
  (`hotsync.cradle`) or the TRS-80 loader (`trs80_loader.enabled`) on, there
  is no bootstrap: `msdos.status` says `enabled: no` and why (`trs80.set
  enabled false`, `trs80.save` and a restart free the line from the TRS-80
  loader). It needs a byte-stream FujiBus channel; a packet link has none.

### Cable

The PC BIOS and DOS's COM driver only receive while DSR is asserted. The
FN-RS232 boards assert DSR from start-up (the ESP32 UART drives the board's
DSR pin, as the legacy firmware does), so a straight DB9 cable carries it to
the PC. `LOAD.COM` drives the UART itself and needs no CTS; DOS sending to
COM1 (`ECHO ...>COM1`) does. If `COPY COM1` never ends, check DSR at the PC
first: see the bootstrap repo's README, "Cable".

## Settings

`fujinet.yaml`:

```yaml
msdos_bootstrap:
  dir: "flash:/boot/msdos/bootstrap"
  batch: "MKLOAD.BAT"
  batch_baud: 2400        # the PC's COM port at boot
  load_baud: 9600         # what MKLOAD.BAT was made for
  char_delay_ms: 5        # extra gap between batch characters
  preamble_seconds: 20    # blank lines first: time to type COPY
  idle_seconds: 600       # give the line back after this long without a LOAD
```

`msdos.get`, `msdos.set <field> <value>` and `msdos.save` view, change and
save them from the console; a change is used from the next `msdos.bootstrap`,
no restart needed.

## Console

| Command | |
|---|---|
| `msdos.bootstrap [file ...]` | send `MKLOAD.BAT`, then serve the files |
| `msdos.load [file ...]` | serve the files; `LOAD.COM` is already on the PC |
| `msdos.status` | enabled or not (and why), state, batch and file progress, queue, resends |
| `msdos.cancel` | give the line back to FujiBus now |
| `msdos.get` / `msdos.set` / `msdos.save` | the settings above |

## Wire format

From the PC: `?NAME\r` (optional, before `N`), `N` (ready, or resend the
block), `K` (block received), `X` (aborted).

To the PC: `02h, seq, lenlo, lenhi, data[len], sumlo, sumhi`. The sum is the
16-bit sum of `seq`, `lenlo`, `lenhi` and every data byte; `seq` counts from 0
per file; a block with `len` 0 ends the file. `X` answers a request for a
file that is not there.

The implementation is `io::MsdosBootstrapSender`
(`include/fujinet/io/msdos_bootstrap_sender.h`). Its tests are
`tests/test_msdos_bootstrap.cpp`.
