# Khat application icons

A dark olive swallow and three postmark lines sit on a warm beige stamp. The rounded tile uses transparent corners.

## Artwork

- `icon.png` is the 2000 × 2000 rounded PNG.
- `icon-square.png` is the 2000 × 2000 full-bleed PNG for the project README and surfaces that apply their own mask.

Both 2000 px exports are enlarged from the same 1254 × 1254 artwork. The smaller PNGs are rendered directly from that artwork with antialiased corners at each size.

## Platform icons

- The ten `khat-<size>.png` files cover 16, 22, 24, 32, 48, 64, 128, 256, 512 and 1024 px. Khat uses the first nine in its Qt resources and Linux hicolor installation.
- `khat.ico` contains 16, 24, 32, 48, 64, 128 and 256 px Windows icons with alpha transparency.
- `khat.icns` contains macOS icons at standard and Retina resolutions through 1024 px.

## Use in Khat

Copy this set into `assets/icons/` in the Khat checkout, preserving the filenames. Rebuild the GUI to pick up the embedded icons. Reinstall the application to update the installed desktop icons.
