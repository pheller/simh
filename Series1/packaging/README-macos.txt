IBM Series/1 simulator for macOS 11 or later, Apple silicon and Intel

SDL2, which draws the programmer console, is part of the program.  Nothing has to be
installed.

The program is not signed with an Apple developer certificate, so macOS refuses to open
it after a download.  If you trust where you got it, allow it once.  In Terminal, in this
folder:

    xattr -d com.apple.quarantine series1
    ./series1

It starts with the "sim>" prompt.  "set cpu panel" opens the programmer console and
"quit" leaves.  README.md describes the devices and how to install EDX; where it says
BIN/series1, use ./series1.

No IBM software is included.
