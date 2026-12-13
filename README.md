# X-Ray Engine v1.0007rc1
The original version was used in S.T.A.L.K.E.R.: Shadow of Chernobyl. 

## How to build
- install Visual Studio 2022 Community;
- open X-Ray.sln;
- select the desired configuration (Release is recommended);
- select "Build - Build Solution" from the menu.

## How to launch
- copy the "Output\Binaries" folder and the contents of the "Game" folder to the game folder;
- run Launch.cmd.

## How to build on Linux (cross-compile)
`Tools/Linux` builds X-Ray.sln for Windows (Win32) from Linux with clang and MinGW-w64,
reading the existing .sln/.vcxproj files, so nothing changes for Visual Studio. Nothing
from Microsoft is needed.
- install clang, llvm, lld, ninja, python3 and MinGW-w64 (Arch: `pacman -S clang llvm lld ninja python mingw-w64-gcc mingw-w64-binutils mingw-w64-headers mingw-w64-crt mingw-w64-winpthreads`; without root, `setup.sh` fetches lld itself);
- run `Tools/Linux/setup.sh` once to check the toolchain;
- run `Tools/Linux/build.sh [Release|Mixed|Debug] [project...]` (extra arguments go to ninja, e.g. `-k 0`);
- binaries go to Output/Binaries, as with Visual Studio; build files to Output/Linux/<config>.

How it works:
- `xrninja.py` evaluates the projects for one configuration and writes a build.ninja;
- clang runs in its Visual C++ compatibility mode (MS inline assembly, MSVC lookup rules),
  through a VFS overlay that makes the source tree case-insensitive and serves UTF-16 and
  Windows-1251 files as UTF-8, so the sources stay as they are on disk;
- `mingw/xr_mingw.h`, force-included everywhere, and the other headers in `mingw/` bridge
  what MinGW-w64 lacks or does differently (SEH, min/max, _tcs* functions, D3DX...);
- `fixdef.py` maps C++ names in .def files the way Visual C++'s linker does, `rcpp.py`
  lets windres find resource files by their Windows names.
