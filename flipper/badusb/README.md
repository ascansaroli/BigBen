# Flipper Zero BadUSB: Rickroll

Two scripts that open Rick Astley in the default browser and go fullscreen. (The Windows one also maxes the volume; the Mac one leaves volume alone.)

| File | Target |
|---|---|
| `rickroll_windows.txt` | Windows 10/11 |
| `rickroll_mac.txt` | macOS |

## Install
1. Connect the Flipper to qFlipper (or pull out the SD card).
2. Copy the `.txt` files to `SD Card/badusb/`.
3. On the Flipper: **Bad USB** → pick the script → plug into the computer → **Run**.

## Notes
- Only use this on your own computer or a friend's who's in on it. Running it on someone else's machine without permission counts as unauthorized access.
- The computer has to be unlocked.
- Scripts assume a US keyboard layout. For other layouts, change the layout in the Bad USB app's config menu.
- Browsers sometimes block autoplay with sound. If the video loads paused, add `STRING k` (YouTube's play/pause key) at the end of the script. Don't add it if the video already autoplays, because then it pauses it.
- Slow computer? Raise the `DELAY` values (they're in milliseconds).
