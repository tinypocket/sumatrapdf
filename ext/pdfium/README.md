# PDFium

The PDF library of Chrome, used only to read pages for smart margins, so that
Windows and the Android reader trim every page alike. MuPDF draws the pages.

- version: chromium/7920 (151.0.7920.0), without V8 and XFA
- built by https://github.com/bblanchon/pdfium-binaries, release `chromium/7920`
- `pdfium-win-x64.tgz` SHA-256 bf25149815b34b00042f48a886653d469c817529dd9cccabb4b509b6465a9526
- `pdfium-win-arm64.tgz` SHA-256 7d580ba612765063f9bb76b5c6571db5144714a4dc9cd6d448763d788de8f9fb
- license: BSD-3-Clause / Apache-2.0, see `licenses/` (also for what it is built from)

`pdfium.lib` is their `lib/pdfium.dll.lib`. `x64/pdfium.lzsa` and `arm64/pdfium.lzsa` are the unchanged `bin/pdfium.dll` of
those, packed with `bin/MakeLZSA.exe pdfium.lzsa pdfium.dll:pdfium.dll`. They are
resources of the exe (`IDR_PDFIUM_PAK`), unpacked and loaded by
`src/MarginScan.cpp`. To update: replace the headers, libraries, archives and
this file, and use the same version in the Android reader.
