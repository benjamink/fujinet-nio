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
| 2 | `COPY COM1 BOOTSTRP.BAT` (within `preamble_seconds`) | sends filler, then `BOOTSTRP.BAT` and Ctrl-Z, at 2400 baud |
| 3 | `BOOTSTRP` (builds `LOAD.COM` and runs it) | sends `FUJINET.SYS` in checksummed 1 KB blocks at 9600 baud, then gives the line back to FujiBus at the bus rate |
| 4 | reboot | |

Do this on the drive the PC boots from. `BOOTSTRP` saves `FUJINET.SYS` in the
root directory of the current drive and then looks at `CONFIG.SYS` there:

- No `DEVICE` (or `DEVICEHIGH`) line loads `FUJINET.SYS`: it adds
  `DEVICE=FUJINET.SYS FUJI_PORT=1 FUJI_BPS=115200` at the end, creating the
  file if there is none, and says `CONFIG.SYS updated.`
- One does, whatever its path and options: it changes nothing and says
  `CONFIG.SYS is already up to date.`
- The file cannot be changed (read-only, disk full): it shows the line to add.

`COPY COM1` works at the speed DOS gave COM1 at boot. `LOAD.COM` puts that back
when it exits, but once `FUJINET.SYS` is loaded, or another program has used
the port, `COPY` hears only garbage and never ends: press Ctrl-Break and reboot
(without `FUJINET.SYS`), or set the port with `MODE COM1:2400,N,8,1`. A PC that
still has `BOOTSTRP.BAT` needs no `COPY`: `msdos.load FUJINET.SYS` on the
console and `BOOTSTRP` on the PC fetch the driver again.

`CONFIG.SYS` is only touched once the whole driver has arrived. If `BOOTSTRP`
stops before that, start again from step 1, or type `BOOTSTRP` again while the
FujiNet is still waiting.

### Button A

On the FN-RS232 boards no console is needed. Hold button A for about a second:
it does what `msdos.bootstrap FUJINET.SYS` does. The Wi-Fi LED, otherwise
steady, blinks (half a second on, half a second off) for as long as the PC has
the line, however the bootstrap was started, and is steady again once FujiBus
has it back.

The time to type `COPY COM1 BOOTSTRP.BAT` runs from the moment the LED starts to
blink. It is easiest to type the command first, hold the button, and press
Enter when the LED blinks.

The activity LED (blue) blinks fast while a file is on its way to the PC, so
the two LEDs show how far the bootstrap is:

| Wi-Fi LED | Activity LED | |
|---|---|---|
| blinks | off | first: press Enter on `COPY COM1 BOOTSTRP.BAT` |
| blinks | blinks fast | `BOOTSTRP.BAT` is being sent |
| blinks | off again | sent: type `BOOTSTRP` once `COPY` is done |
| blinks | blinks fast | `FUJINET.SYS` is being sent |
| steady | off | finished; FujiBus has the line |

Network or SD card traffic can still flash the activity LED briefly. It keeps
blinking while a block is being resent, too: `msdos.status` counts those.

Hold button A again to stop the bootstrap, for example to start over after
missing the `COPY`. If the LED does not blink, the bootstrap did not start:
`FUJINET.SYS` or `BOOTSTRP.BAT` is not in flash, or the TRS-80 loader or Palm
cradle has the line. `msdos.bootstrap FUJINET.SYS` on the console says which;
so does the log of an `FN_DEBUG` build.

Press the button only while the FujiNet is running. Button A is GPIO 0: held
during power-up or reset, it puts the ESP32 into its flash download mode.

### Files and order

`msdos.bootstrap` always serves `FUJINET.SYS`, which `BOOTSTRP` fetches, and
any other files named on it. `LOAD <name>` on the PC fetches each of those.
Once every one has gone, FujiBus has the line again. `LOAD.COM` stays on the
PC; `msdos.load <file ...>` serves more files later without sending the batch
file again.

`LOAD.COM` asks for its file by name (`?NAME\r` before its first `N`) and gets
that file from `msdos_bootstrap.dir`, whatever the queue holds, or an `X` when
there is none (`The FujiNet has no such file.`). `msdos.load` with no files
serves only such requests, until nothing has asked for `idle_seconds`. A
loader that does not name its file gets the next one in the queue.

`LOAD [path]name [line]` is the whole command: with a line after the name, it
adds that line to `\CONFIG.SYS` unless a `DEVICE` line there loads the file.
`BOOTSTRP.BAT` ends with such a command.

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

## Date and time

When `FUJINET.SYS` starts, it sets the DOS date and time to the FujiNet's local
time. The FujiNet gets UTC from the network; tell it your timezone once, on its
console:

```text
clock.set timezone EST5EDT,M3.2.0,M11.1.0
clock.save
```

Until a timezone is chosen, the driver leaves the PC's clock alone. See
[`clock`](diagnostics.md#provider-clock) for the zone format, and
fujinet-nio-driver's README for the driver's `FUJI_CLOCK` option.

## Files

`msdos_bootstrap.dir` (default `flash:/boot/msdos/bootstrap`) holds
`BOOTSTRP.BAT` and the files `LOAD` may fetch. File names are bare DOS names
(no path; the name as given, upper case or lower case on the FujiNet side).
`scripts/build.sh msdos-bootstrap-files` in the workspace (also run by
`msdos-boot-disk`) builds `FUJINET.SYS` and `BOOTSTRP.BAT` and puts them in
`distfiles/esp32-data/boot/msdos/bootstrap/`, which `boot_images = msdos`
packs into flash. `BOOTSTRP.BAT` comes from fujinet-nio-driver's
`make -C msdos bootstrap`, that is:

```sh
python3 sendfile.py --com 1 --baud 9600 --bps 115200 --write-bat BOOTSTRP.BAT
```

Its COM port and `--baud` are baked into `LOAD.COM`: `load_baud` must be the
same rate. The COM port and `--bps`, the FujiBus rate, go into the
`CONFIG.SYS` line (`BOOTSTRAP_COM` and `BOOTSTRAP_BPS` for `make`). On POSIX
the directory is under `fujinet-data` (`host:/msdos`, for example).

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
- The filler that leaves time to type `COPY` is lines of `:`, which end up at
  the top of `BOOTSTRP.BAT` and which `COMMAND.COM` skips as labels. DOS adds
  NUL characters to the file while the line is quiet; on a line of their own
  each would be a `Bad command or file name`.
- Filler and batch characters are paced: each one's own time on the wire plus
  `char_delay_ms`. Slow PCs (the AT&T 6300) overrun in DOS's COM driver on
  back-to-back characters. The ESP32 main loop sends at most one character per
  pass (about 10 ms), so the batch file takes about 40 s there.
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
  batch: "BOOTSTRP.BAT"
  batch_baud: 2400        # the PC's COM port at boot
  load_baud: 9600         # what BOOTSTRP.BAT was made for
  char_delay_ms: 5        # extra gap between batch characters
  preamble_seconds: 20    # filler first: time to type COPY
  idle_seconds: 600       # give the line back after this long without a LOAD
```

`msdos.get`, `msdos.set <field> <value>` and `msdos.save` view, change and
save them from the console; a change is used from the next `msdos.bootstrap`,
no restart needed.

## Console

| Command | |
|---|---|
| `msdos.bootstrap [file ...]` | send `BOOTSTRP.BAT`, then serve the files |
| `msdos.load [file ...]` | serve the files; `LOAD.COM` is already on the PC |
| `msdos.status` | enabled or not (and why), state, batch and file progress, queue, resends |
| `msdos.cancel` | give the line back to FujiBus now |
| `msdos.get` / `msdos.set` / `msdos.save` | the settings above |

## Wire format

From the PC: `?NAME\r` (optional, before each `N` until the first block is
received), `N` (ready, or resend the block), `K` (block received), `X`
(aborted).

To the PC: `02h, seq, lenlo, lenhi, data[len], sumlo, sumhi`. The sum is the
16-bit sum of `seq`, `lenlo`, `lenhi` and every data byte; `seq` counts from 0
per file; a block with `len` 0 ends the file. `X` answers a request for a
file that is not there.

The implementation is `io::MsdosBootstrapSender`
(`include/fujinet/io/msdos_bootstrap_sender.h`). Its tests are
`tests/test_msdos_bootstrap.cpp`.
