# Remote Master for Flipper Zero

Remote Master is a native Flipper Zero infrared remote-control app. The first working milestone focuses on browsing existing IR libraries and transmitting their saved commands.

## Current features

- Dashboard with quick access to the IR library and capture instructions
- Browse `.ir` files under `/ext/infrared`, including subfolders
- List the commands stored in a selected remote/database
- Transmit supported decoded protocols and raw timing signals
- Return to the dashboard and choose another remote
- Heap-allocated signal buffers to keep large raw captures off the app stack

## First-use guide

1. Use the Flipper's built-in **Infrared → Learn New Remote** feature to capture a device's commands.
2. Save the remote as a `.ir` file under `/ext/infrared` on the SD card.
3. Open **Remote Master → Browse IR library**.
4. Select the saved `.ir` file, then select a command. Selecting a command transmits it.

You can also place compatible `.ir` databases in subfolders under `/ext/infrared`.

## Controls

- **OK** on a command: transmit it.
- **Back** from the command list: return to the dashboard.
- **Back** from the dashboard: exit Remote Master.

## Build

GitHub Actions builds a FAP using the Unleashed SDK index. Pushes to `main` and pull requests trigger a build; you can also start one manually from the Actions tab.

The resulting `.fap` is uploaded as a workflow artifact.

## Roadmap

- In-app IR learning and saving
- User-created device profiles and custom remote layouts
- Rename, reorder, and delete saved commands
- Macro Studio with ordered commands and configurable delays
- Profile and macro management stored on the SD card
- App icon and further interface polish

## Compatibility and safety

Remote Master uses the Flipper firmware's exported infrared transmission APIs. Decoded signals are sent only when their protocol is supported by the installed firmware. Raw signals are replayed from their stored timing data. Some unusual or malformed files may be rejected rather than transmitted.

This is an early development build. A successful compile is not the same as hardware verification; test against devices you own or are authorised to control.
