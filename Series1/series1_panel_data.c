/* series1_panel_data.c: Embedded panel background BMP image (zlib-compressed)

   Copyright (c) 2026, Phillip Heller

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.

   Uses file-scope __asm__() with .incbin to embed the compressed BMP data
   directly into the simulator executable.
   Provides panel_bmp_zdata (start) and panel_bmp_zend (end) symbols.
   Decompressed at runtime by series1_panel.c, without zlib.

   Note: .incbin paths are relative to the build working directory.
   MSVC does not support __asm__ with .incbin; a separate build step
   (e.g. bin2obj or rc resource embedding) would be needed for MSVC. */

#if !defined(_MSC_VER)

#ifdef __APPLE__
__asm__(
    ".section __DATA,__const\n"
    ".globl _panel_bmp_zdata\n"
    ".globl _panel_bmp_zend\n"
    ".p2align 2\n"
    "_panel_bmp_zdata:\n"
    ".incbin \"Series1/series1_panel.bmp.z\"\n"
    "_panel_bmp_zend:\n"
);
#else
__asm__(
    ".section .rodata\n"
    ".globl panel_bmp_zdata\n"
    ".globl panel_bmp_zend\n"
    ".p2align 2\n"
    "panel_bmp_zdata:\n"
    ".incbin \"Series1/series1_panel.bmp.z\"\n"
    "panel_bmp_zend:\n"
);
#endif

#endif /* !_MSC_VER */
