# Remote Master for Flipper Zero

Remote Master is a native Flipper Zero infrared remote-control app with D-pad navigation, a remote-style button grid, and in-app infrared learning.

## Current features

- Custom dashboard and directional-pad navigation
- Browse compatible `.ir` files under `/ext/infrared`
- Browse saved commands in a two-column scrollable remote layout with a fixed five-way D-pad (Up, Down, Left, Right, OK) drawn into the remote artwork
- Transmit supported decoded protocols and raw timing signals
- Name a remote before learning it
- Name each learned button and append multiple commands to the same `.ir` remote file
- Manage an existing remote: rename a button, add another learned command, rename the remote, or remove a button from that remote
- Rewrite edited `.ir` files through a temporary file and backup so other saved commands are preserved
- Brief green LED feedback after a successful transmit
- 10×10 FAP app icon

## Learning a complete remote

1. Select **Learn IR**.
2. Enter a name for the remote, such as Living Room TV.
3. Point the original remote at the Flipper's infrared window and press one button.
4. Enter a name for that button, such as Power, Volume Up, or Input.
5. Remote Master returns to learning mode. Repeat for each button on the original remote.
6. Press **Back** when you have finished learning buttons.
7. Open **IR Library**, choose the named `.ir` file, and use the D-pad to select and transmit buttons.

The device name becomes the `.ir` filename under `/ext/infrared`. If you create another remote using the same name, the first captured button starts a new file and replaces the existing file of that name. Choose a different name if you want to keep the earlier remote.

## Controls

### Dashboard
- **Up / Down:** move between rows
- **Left / Right:** move between columns
- **OK:** open the selected section

### IR library
- **Up / Down:** move through button rows
- **Left / Right:** select between the two command columns
- **Right** from the right-hand command column enters D-pad mode; **Back** exits it
- In D-pad mode, Up, Down, Left, Right, and OK transmit the command assigned to that position
- **OK:** transmit the selected command
- **Hold OK:** open Manage Remote for the selected remote
- **Back:** return to the dashboard

### Manage Remote
- **Up / Down:** choose Rename Button, Add Button, Rename Remote, Remove Button, Assign D-pad, or Move Button
- **OK:** open the selected action
- **Add Button:** learn and append another command to the currently selected remote
- **Remove Button:** confirm to remove the selected command from the current remote's `.ir` file; other remotes are not changed
- **Assign D-pad:** choose Up, Left, OK/Select, Right, or Down, then select a learned command to bind to that position. Assignments are saved alongside the remote.
- **Move Button:** choose a new position for the selected button. It swaps positions with the target button, preserving the learned signals and updating D-pad assignments.
- **Back:** return to the remote's button grid

### Learn IR
- **Back:** stop learning and return to the dashboard
- After a capture, **OK** proceeds to naming the button; saving it automatically starts the next capture.

## Planned work

- Custom button ordering and freely placeable positions across the full remote face
- Editable remote layouts and button placement
- Reorder and delete saved buttons
- Macro Studio with ordered commands and configurable delays
- Device management and settings screens

## Build and testing

GitHub Actions builds a FAP using the Unleashed SDK index. A successful compile does not prove learning or transmission works on hardware. Test on a physical Flipper Zero running Unleashed 0.97, using devices you own or are authorised to control.
