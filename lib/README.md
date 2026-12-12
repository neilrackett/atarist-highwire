# Vendored libraries

The image decoders HighWire links against, prebuilt for m68k-atari-mint.
Neither the toolkit container nor the FreeMiNT packages CI installs carry
them, so they live here and every build links the same files. zlib is not
here: the toolchain already has it.

| Library | Version | Origin | Licence |
|---|---|---|---|
| `libpng/` | 1.6.34 | `libpng-1.6.34-mint-dev.tar.xz` | libpng, in `LICENSE` |
| `jpeg/` | 8d | `jpeg-8d-mint-dev.tar.xz`, 68000 IDCT rebuilt (below) | IJG, under LEGAL ISSUES in `README` |

The tarballs are Thorsten Otto's MiNT builds, from
<https://mikro.atari.org/tho-otto.de/mint/>. Only the headers HighWire
includes and the three multilibs the Makefile picks are kept:

- the top level, for the 68000 and any build with `FPU=0`
- `m68020-60/`, for the 020 and up with an FPU
- `m5475/`, for ColdFire

The tarballs carry no licence texts, so each comes from that project's own
release of the same version. libpng's archive ships as `libpng16.a` behind a
`libpng.a` symlink; it is stored here as `libpng.a` so a checkout needs no
links.

The IJG licence asks that a binary-only release say, in its documentation,
that it "is based in part on the work of the Independent JPEG Group";
docs/HIGHWIRE.DOC and the help pages do. `make dist` ships each licence in the
release's doc folder, as libpng.txt and libjpeg.txt.

## libjpeg's inverse DCT on the 68000

The top-level `jpeg/libjpeg.a` is Thorsten's with two members replaced:
`jidctfst.o` and `jidctint.o`, the inverse DCTs HighWire decodes through at
full size and at 1/2, 1/4 and 1/8. His build multiplies there with libgcc's
32-bit `__mulsi3`, a subroutine on a 68000. `jpeg/m68000-idct.patch` has every
multiply in them use the 68000's own 16x16 one, through IJG's
`MULTIPLY16C16`/`MULTIPLY16V16` with `SHORTxSHORT_32`: IJG's comments give
8-bit samples as fitting 16 bits there. The IDCTs then take about half the
time at 1/2 and 1/4 and three quarters at full size, which takes 15-20% off a
JPEG on a Mega STE. The 68030 build without an FPU links this archive too, and
on a TT takes up to a third off. The other multilibs multiply 32 bits in
hardware and are left as they were.

Over 353 JPEGs, including quality 100 and all-ones quantisation tables, the
patched library decodes the same bytes as the unpatched one at every scale.

The two members were rebuilt with the toolkit's gcc 4.6.4, from IJG's
`jpegsrc.v8d.tar.gz` as ijg.org serves it today, against Thorsten's headers so
the structures match his. The sources are compiled outside IJG's tree, or its
own headers would be found first. With `$HW` the HighWire checkout:

```sh
tar xzf jpegsrc.v8d.tar.gz
mkdir idct && cp jpeg-8d/jidctfst.c jpeg-8d/jidctint.c idct/ && cd idct
patch -p1 < $HW/lib/jpeg/m68000-idct.patch
for f in jidctfst jidctint; do
  m68k-atari-mint-gcc -m68000 -O2 -fomit-frame-pointer -DSHORTxSHORT_32 \
    -I$HW/lib/jpeg/include -I../jpeg-8d -c $f.c
done
m68k-atari-mint-ar rsD $HW/lib/jpeg/libjpeg.a jidctfst.o jidctint.o
```

Run on the `usr/lib/libjpeg.a` from Thorsten's tarball, that gives this one
byte for byte. The sha256 sums:

- `jpegsrc.v8d.tar.gz`: `fdc4d4c11338ad028a7d23fb53f5bb9354671392a67fb1b52e0c32a7121891f8`
- Thorsten's `libjpeg.a`: `be4d9b50eeae945cca07834300f20c0be92ae5b7a84f1f5a62281e6627abe794`
- this `libjpeg.a`: `b881cd26b495edc03f2cec9cbf946d239c7535fce12273c7013f733e71d17899`
