# Remote Master for Flipper Zero

Remote Master is a native Flipper Zero infrared remote-control app with a custom D-pad dashboard, an IR library browser, and a first in-app learning workflow.

## Current features

- Custom dashboard and directional-pad navigation
- Browse compatible `.ir` files under `/ext/infrared`
- Select saved commands in a two-column remote-style button grid
- Transmit supported decoded protocols and raw timing signals
- Learn one infrared command directly inside Remote Master
- Save the latest learned command as `/ext/infrared/RemoteMaster_Learned.ir`
- 10×10 FAP app icon

## Controls

### Dashboard
- **Up / Down:** move between dashboard rows
- **Left / Right:** move between dashboard columns
- **OK:** open the selected section
- **Back:** exit Remote Master

### IR library
- **Up / Down:** move between rows of remote buttons
- **Left / Right:** move between buttons
- **OK:** transmit the selected command
- **Back:** return to the dashboard

### Learn IR
- Select **Learn IR** from the dashboard.
- Point the original remote at the Flipper Zero infrared window.
- Press one button on the original remote.
- When the capture screen appears, press **OK** to save it.
- The saved command can then be opened from **IR Library**.

The learning screen captures one command per session. The fixed output file `RemoteMaster_Learned.ir` is overwritten each time, so move or rename a previous capture before learning another command if you want to keep it.

## Not implemented yet

- Multiple named device profiles and custom remote layouts
- Rename, reorder and delete saved commands inside the app
- Macro Studio with ordered commands and configurable delays
- Settings screen and profile management

The Macros and Setup dashboard tiles are placeholders for future work.

## Build

GitHub Actions builds a FAP using the Unleashed SDK index. Pushes to `main` and pull requests trigger a build; you can also start one manually from the Actions tab. The resulting `.fap` is uploaded as a workflow artifact.

## Compatibility and testing

Remote Master uses firmware-exported infrared worker and transmission APIs. Decoded signals are transmitted only when their protocol is supported by the installed firmware. Raw signals are replayed from stored timing data. Unsupported or malformed entries may be rejected.

A successful compile does not prove that learning or transmission works on hardware. Test on a physical Flipper Zero running Unleashed 0.97, using devices you own or are authorised to control.
