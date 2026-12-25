third_party/libftx -- the FT8 / FT4 / WSPR decoders and encoders for the FTX mode
=================================================================================

win64/libftx.dll  The decoders and encoders of WSJT-X (K1JT and the WSJT-X team,
                  GPL-3; WSPR: wsprd, K1JT and K9AN) in one DLL with a plain C
                  interface (ftx_api.h). Built by MicronSDR's FT_src (N7DDC) with
                  MSYS2 MinGW gfortran; the gfortran runtime and FFTW are linked
                  statically inside, so it needs no other DLL. Loaded at run time
                  by src/ftx/FtUnit.cpp (QLibrary) from the program's directory.
win64/cty.dat     The country file (AD1C), read by src/ftx/FtPanel.cpp.

The source of the DLL and how to build it: MicronSDR, folder FT_src (build.sh,
README.txt). License: GPL-3 (COPYING); the authors of WSJT-X: AUTHORS.

linux64/libftx.so  The same decoders / encoders for Linux x86_64 (MicronSDR FT_src
                   build_linux.sh, version 1.21; glibc 2.35+, the gfortran runtime
                   linked in, FFTW replaced by pocketfft, BSD-3). The AppImage puts it
                   next to the executable (usr/bin), with cty.dat. Notes from its
                   builder: linux64/LINUX_MODULES.txt.

Version 1.30 (build 1133): the decoders of WSJT-X 3.0.2 and its multithreaded FT8
decoder (MTD, lib/ft8var, OpenMP): ftx_decode_mtd, ftx_mtd_threads,
ftx_set_data_dir (ftx_api.h). The program uses them when the library has them
(FTX window: "MTD FT8", threads auto or 1..12) and keeps the standard decoder
with an older library (1.21: linux64 / macos-arm64 until they are rebuilt). win64/libftx.dll is 1.30
(build 1134: 8 050 688 bytes, OpenMP linked in statically -- it imports only
KERNEL32 and msvcrt).
ALLCALL7.TXT  The callsign data base of the MTD (WSJT-X, from JTDX), copied next
              to the executable (macOS: Contents/Resources, with cty.dat).
The stack: libftx 1.30 keeps the local arrays of all its decoders on the stack
(-fopenmp): the decoder thread (FtUnit) has 64 MB, and the program sets
OMP_STACKSIZE=16M (unless set) before it loads the library. A Linux libftx.so
1.30 needs the system libgomp.so.1.
