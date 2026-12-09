# Core font

`unifont-17.0.04.bdf.font_c` is GNU Unifont compiled into the engine's verified binary asset
container (`core/bin_assets.h`): glyph rects, advances and an RGBA8 atlas baked from the 8x16
bitmap source, with no BDF parsing at runtime. `core/font.h` loads it — `CoreFontLoadDefault`
finds it beside the binary, through the data root, or inside an installed SDK — copies the glyph
arrays out, and uploads the atlas as one point-filtered texture drawn at its native 16-pixel
height.

Glyph lookup is a binary search over ascending codepoints. Text draws and measures as UTF-8 with
`\n` line breaks and fontSize/baseSize scaling; characters absent from the font display as `?`.
This Unifont covers the Basic Multilingual Plane, not supplementary emoji. A solid white texel
inside the same atlas (`whiteRec`) is what `CoreFontDrawRect` and `CoreFontDrawNineSlice` stretch,
so text and solid rectangles batch into a single rlgl draw call.

The font remains an external disk asset. `Makefile.core` copies it into the SDK's runtime data;
a packaged project ships it beside the binary or loads a compiled font of its own by path with
`CoreFontLoad`. Projects can compile their own `.font_c` through the same container contract.

GNU Unifont is distributed under the SIL Open Font License 1.1 or GPLv2+ with
the GNU Font Embedding Exception. The license texts are beside this file.