# Third-party notices

ahrt's own source code contains no third-party code. The notices below apply
to **binary distributions** of `ahrt.exe`, because the build (`-static`)
links the following libraries from the MinGW-w64 toolchain into the executable.

| Library | Linked as | License | Notice file |
|---|---|---|---|
| MinGW-w64 runtime (CRT: `libmingw32`, `libmingwex`, `libmsvcrt`, startup code) | static | ZPL-style "Overall" license, plus BSD / MIT / ISC-style parts (getopt, gdtoa, math, string functions) | [`COPYING.MinGW-w64-runtime.txt`](COPYING.MinGW-w64-runtime.txt) |
| winpthreads (`libpthread`) | static | MIT, with parts under BSD-3-Clause (Lockless Inc.) | [`COPYING.winpthreads.txt`](COPYING.winpthreads.txt) |
| GCC runtime (`libgcc`, `libgcc_eh`, `libstdc++`) | static | GPL-3.0 with the GCC Runtime Library Exception 3.1 | none required (see below) |

- **GCC runtime:** ahrt is compiled with GCC, an "Eligible Compilation
  Process" under the GCC Runtime Library Exception, so the result can be
  distributed under ahrt's own license. The exception asks for no notice.
- **Windows components:** Direct2D, DirectWrite, Direct3D 11, DXGI,
  `d3dcompiler_47.dll`, IMM32, Common Controls, User32, GDI32 and Kernel32
  are part of Windows. ahrt links against them through import libraries and
  does not redistribute them.
- **Fonts:** ahrt uses fonts installed on Windows (Consolas, MS Gothic,
  Segoe UI Symbol). No font is bundled.
- **Shell:** Cygwin bash, PowerShell and the other shells are started as
  separate programs and are not part of ahrt.

The notice files were taken from the toolchain used for the build
(Cygwin packages `mingw64-x86_64-runtime` 14.0.0, `mingw64-x86_64-winpthreads`
14.0.0, `mingw64-x86_64-gcc` 14.4.0). The MinGW-w64 runtime notice comes from
the mingw-w64 repository (`COPYING.MinGW-w64-runtime/COPYING.MinGW-w64-runtime.txt`).
If you rebuild with a different toolchain, update these files to match it.

`make dist` puts `ahrt.exe` together with `LICENSE`, `NOTICE` and these
notice files in `bin/dist/`.
