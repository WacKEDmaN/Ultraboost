# Built-in ROMs

Put 16 KB CPC upper ROM images here, named `NN_name.rom`:

- `NN` = the upper ROM number the image answers to (decimal, 0-255).
- `name` = any label (letters, digits, `_` or `-`).

Example: `10_ultraboost.rom`, `12_maxam.rom`.

At start-up the firmware copies each image from flash into a 16 KB SRAM slot (16 slots).
After that the CPC can change them, or add new pseudo ROMs, through ports &FF50-&FF57
(see `src/rom.h`).

ROM 0 and ROM 7 are the CPC's own BASIC and AMSDOS. A file with one of those numbers replaces
the internal ROM while it is selected.

Re-run CMake (or just build) after adding a file.
