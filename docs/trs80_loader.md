# TRS-80 Model 4P serial loader

A FujiNet on a TRS-80 Model 4P's RS-232 port can start the machine with no
disk. The 4P's boot ROM has a serial loader: hold Right-Shift and press Reset,
and the ROM waits for a load module on the RS-232 port. With the loader
enabled, the FujiNet notices the waiting ROM by itself and sends it the module
named in `fujinet.yaml`, over the line it otherwise uses for FujiBus.

The implementation is `io::Trs80LoaderSender`
(`include/fujinet/io/trs80_loader_sender.h`), connected in the POSIX and ESP32
mains by `io::make_trs80_loader_sender` (`trs80_loader_setup.h`). Its tests
are `tests/test_trs80_loader_sender.cpp` and `tests/test_trs80_loader_config.cpp`.

## What happens on the line

| State | What the FujiNet does | Leaves it when |
|---|---|---|
| Idle | FujiBus as normal | no valid FujiBus frame for `idle_seconds` |
| Probing | sends `0x55` every `probe_interval_ms`, never while bytes are waiting to be read | a valid FujiBus frame (back to Idle), or the ROM's `Found Baud Rate` |
| Syncing | after 300 ms sends `0xFF` | the ROM's `Loading ` (to Sending); nothing for 2 s or `Error` (back to Probing) |
| Sending | streams the module, at least 2 ms between bytes | the last byte (to Idle); `Error` from the ROM (back to Probing) |

- The ROM works out the line's rate from the `0x55` probes. It answers
  `Found Baud Rate` once it has heard about 20, so the FujiNet's bus rate
  needs no change.
- **A running 4P is still served.** While probing, every byte from the line
  still goes to the FujiBus transport, so a 4P that is already running and
  sends a request gets its answer, and that valid frame ends the probing. The
  ROM's text is only watched for on the side.
- **FujiBus payloads are never taken for the ROM.** The ROM never sends `0xC0`,
  and every FujiBus frame is delimited by it. Once a `0xC0` has been seen while
  probing, text in the stream (a sector that happens to contain
  `Found Baud Rate`, say) is data, until the line has been quiet for 1 s.
- While the ROM is talking (Syncing and Sending), FujiBus reads see nothing.
- **ESP32:** FreeRTOS ticks at 100 Hz, slower than the 2 ms byte gap, so the ESP32 main
  sends the whole module in one `poll()`, sleeping between bytes. The core task
  is busy for about 2 ms per byte of the module (about 16 s for 8 KB). Nothing
  else can use the line then anyway.

The sender is the transport's `IBusLineCoordinator`
([architecture](architecture.md), "Sharing the line"). It learns from
`frame_received(true)` that the 4P is alive, and it never asks the transport to
drop a partial frame.

## Settings

`fujinet.yaml`, off by default:

```yaml
trs80_loader:
  enabled: false
  path: ""                # the load module, e.g. flash:/boot/trs80/nioboot.cmd
  probe_interval_ms: 100  # between 0x55 probes
  idle_seconds: 10        # no valid FujiBus frame this long: start probing
```

`path` is any storage URI. The file is a TRSDOS load module (`/CMD`), sent as
it is. When it can't be read at startup, the loader stays off and the log says
so (tag `trs80loader`). A change takes effect at the next start.

## Sharing the line

The transport has one coordinator slot. When the Palm cradle
([hotsync.md](hotsync.md), "Cradle") also wants the line, the cradle wins and
the loader is not installed: the log says `trs80_loader ignored: the HotSync
cradle owns the FujiBus line`. While the loader is installed, the MS-DOS serial
bootstrap ([msdos_bootstrap.md](msdos_bootstrap.md)) is not, and
`msdos.status` says why.

The ROM needs a plain serial line, so in a build whose FujiBus line is a packet
link the loader is not installed either: the log and `trs80.status` say so.

## Console

`trs80.get`, `trs80.set <field> <value>`, `trs80.save` and `trs80.status`
([diagnostics](diagnostics.md)).
