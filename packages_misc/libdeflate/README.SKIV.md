# libdeflate

Used by SKIV to load and save HDR10 PNGs (`src/utility/png_codec.cpp`): its DEFLATE is a lot faster than that of Windows (WIC).

- Version: libdeflate 1.27 (released 2026-12-01), `libdeflate-1.27.tar.gz` from https://github.com/ebiggers/libdeflate/releases
  (SHA-256 `fd87458fadf2cbac51d66762c81f41ed7c7a2bb42047f3c4e6cb74675bae9c72`)
- Only the library's files that are needed are included: no gzip, zlib compression (SKIV writes the zlib header itself), Arm,
  RISC-V, programs or scripts.
- **One change**, in `lib/deflate_compress.c` and `libdeflate.h` (marked "SKIV"): `libdeflate_deflate_compress_nonfinal`, whose
  output does not end the DEFLATE stream. libdeflate itself can only compress a stream whole; with it, parts of an image are
  compressed on several threads, and joined.
- Compiled as part of `SKIV.vcxproj` (filter "Source Files\Packages_Misc\libdeflate"). It picks what the CPU supports as it runs.
- License: MIT (see `COPYING`).

To update: replace the files with those of a newer release, and make the change again.
