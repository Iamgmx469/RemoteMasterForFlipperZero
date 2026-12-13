# Remote Master for Flipper Zero

Remote Master is a native Flipper Zero infrared remote-control app. This build has a custom directional-pad dashboard and an IR library browser.

## Working in this build

- Custom dashboard with a four-tile directional-pad layout
- Browse compatible `.ir` files under `/ext/infrared`, including subfolders
- Navigate saved commands with the D-pad
- Transmit supported decoded protocols and raw timing signals
- 10×10 FAP app icon

## Controls

### Dashboard
- **Up / Down:** move between dashboard rows
- **Left / Right:** move between dashboard columns
- **OK:** open the selected section
- **Back:** exit Remote Master

### IR library
- **Up / Down:** move through saved commands
- **OK:** transmit the selected command
- **Left / Back:** return to the dashboard

The Devices, Macros and Settings tiles are clearly marked as coming soon. They are placeholders, not working features.

## Learning and importing remotes

**Remote Master does not yet include its own Learn Remote feature.** In-app infrared learning and saving is planned, but is not available in this build.

As a temporary workaround only, you can use the Flipper's separate built-in **Infrared → Learn New Remote** app, save the resulting `.ir` file under `/ext/infrared`, and then open it in Remote Master.

## Build

GitHub Actions builds a FAP using the Unleashed SDK index. Pushes to `main` and pull requests trigger a build; you can also start one manually from the Actions tab. The resulting `.fap` is uploaded as a workflow artifact.

## Planned work

- In-app IR learning and saving
- User-created device profiles and custom remote layouts
- Rename, reorder and delete saved commands
- Macro Studio with ordered commands and configurable delays
- Profile and macro management stored on the SD card
- Further interface polish and app icon refinement

## Compatibility and testing

Remote Master uses firmware-exported infrared transmission APIs. Decoded signals are transmitted only when their protocol is supported by the installed firmware. Raw signals are replayed from their stored timing data. Unsupported or malformed entries may be rejected.

A successful compile does not prove that transmission works on hardware. Test on a physical Flipper Zero running Unleashed 0.97, using devices you own or are authorised to control.
