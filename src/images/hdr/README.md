# Matched Golden Bay display demo asset

Same real CC0 scene, identical crop in both files, not generated photography.
Golden Bay is by Greg Zaal (Poly Haven, https://polyhaven.com/a/golden_bay).
Its author page lists a warm dusk panorama with 18 EV and 3600 K white balance.
See LICENSE-GOLDEN-BAY.txt.

## Runtime files

- `golden-bay-sdr.png`: ordinary 8-bit RGB PNG with an explicit sRGB chunk.
- `golden-bay-sdr-xrgb8888.raw`: opaque full-range sRGB for native SHM tests.
- `golden-bay-hdr-xr30.raw`: genuine full-range BT.2020/D65/PQ ST 2084
  RGB output encoded as XRGB2101010.

All 768 × 320; raw files are exactly 983,040 bytes, top down, little-endian
32-bit words, stride 3072. SDR bits R16:23 G8:15 B0:7 X=255; HDR bits R20:29
G10:19 B0:9 X=3. There is no header, compression, or runtime decoder. Validate
exact size and format before allocating/copying, do not reinterpret arbitrary
data. On a big-endian host, reject this little-endian SHM payload or explicitly
convert as the Wayland buffer format requires. Install the SDR PNG, HDR raw,
and license/metadata in the Settings asset directory; the SDR raw is optional
if PNG is decoded deterministically for ordinary SDR. Do not ship the source
5.7 MB panorama or generation code as runtime dependencies.

Tag HDR SHM content with named BT.2020 + ST 2084/PQ. Do not use a PNG to
simulate genuine HDR. PQ nominal reference white is 203 cd/m².
The authored maximum displayed RGB channel is under 600 cd/m²; this is a
content constraint, not a request for the display's SDR white. A compositor
may map the surface to different luminance depending on the output and SDR
white slider. Where supported, target luminances may declare max 600; do NOT
substitute 600 for the primary-volume PQ maximum of 10,000 in a protocol
that requires absolute PQ. Color-management-v1 implementations supporting
only named primaries/transfer should use their standard PQ luminances rather
than invent unsupported metadata requests. Hardware HDR picture brightness
cannot be validated by this file alone.

## Source color provenance and assumptions

Source: 2K Radiance RGBE export from the official API
https://api.polyhaven.com/files/golden_bay , source URL
https://dl.polyhaven.org/file/ph-assets/HDRIs/hdr/2k/golden_bay_2k.hdr .
File exactly 5,694,366 bytes, MD5 `f7322c149988fbe8913824e4992b2042`
matches Poly Haven, SHA-256 `b5f67490433718194770d2c69dddc58d566eb360e79c6595fcb6f0b6ac64d051`.

The Radiance header identifies RGBE and does not explicitly specify primaries,
white, photometric calibration, or exposure. Radiance format's historical
default chromaticities differ from modern Rec.709; they should not silently
be asserted as camera colorimetry. Inspection of the same asset's official
2K EXR header (first 65,536 bytes fetched with Range) found float RGB channels,
no chromaticities, no whiteLuminance, and OpenImageIO provenance. OpenEXR's
documented convention in that case is Rec.709 primaries / D65 white. Poly
Haven's standards call for a fully linear scene workflow, and Greg Zaal
describes the sRGB-family source workflow in his HDRI articles. This grading
chooses **nominal linear Rec.709/D65** for this specific RGBE companion.
It is a declared working assumption supported by the companion metadata,
not proof of exact colorimetry of the camera. The exact RGBE is pinned rather
than reading arbitrary HDR files under these assumptions.

References:
- https://docs.polyhaven.com/en/technical-standards/hdris
- https://blog.polyhaven.com/how-to-shoot-the-sun/
- https://openexr.com/en/rb-3.1/TechnicalIntroduction.html
- https://radsite.lbl.gov/radiance/refer/filefmts.pdf
- https://www.itu.int/dms_pubrec/itu-r/rec/bt/R-REC-BT.2100-3-202502-I%21%21PDF-E.pdf
- https://www.itu.int/pub/R-REP-BT.2408

## Engineering

`generate.py` uses Python, NumPy, Pillow; verified Python 3.12.16, NumPy
2.3.5, Pillow 13.0.0. It reads the pinned source locally, decodes RGBE in
linear light, projects the same perspective with bilinear sampling and 2×2
linear supersampling, and derives a fixed scene-relative exposure (85th
percentile luminance maps to authored 60 cd/m²). Both images use the same
exposure below their shared 90 cd/m² shoulder. The SDR shoulder compresses
toward nominal 203; HDR toward 590 with smooth luminance-preserving
saturation reduction when RGB would exceed the destination peak. Conversion
to BT.2020 uses D65-to-D65 linear RGB primary matrix *before* inverse PQ
encoding. Quantize only after these operations. The grading assigns display
luminance artistically; Poly Haven source radiance is not measured nits.

Offline reproduce (not required on a deployed device):

    python3 generate.py golden_bay_2k.hdr reproduced
    PYTHONDONTWRITEBYTECODE=1 python3 test_assets.py golden_bay_2k.hdr reproduced

Metadata contains source provenance, exact packed payload hashes, and
statistics decoded from quantized bytes. Tests confirm exact layout and
PNG/raw equivalence, transfer-function anchors, gamut matrix/luminance,
matching low exposure, and limited high-luminance coverage.

## Visual diagnostics (not production)

`golden-bay-hdr-tonemapped-preview.png` shows the decoded HDR RGB mapped to
SDR by normalizing the 600-nit content cap to ordinary SDR white, converting
to linear Rec.709 and clamping; it sacrifices absolute brightness and can
make the midtones appear darker. `matched-sdr-review.png` pairs this image
with the actual SDR panel data. These are ordinary SDR PNG diagnostics,
not evidence of monitor EOTF, HDR brightness, or a perceptual HDR/SDR
comparison. The actual preview must use the tagged PQ raw asset.


## Cutefish source layout

The three runtime files (SDR PNG, SDR XRGB8888 and HDR XR30), license and
metadata are installed from this directory. Reproduction and validation
scripts live under `scripts/golden-bay/`. The SDR-only diagnostic image
is deliberately excluded from installation and is generated during
offline reproduction rather than presented as HDR.

From the repository root (with the pinned source file already available):

    PYTHONDONTWRITEBYTECODE=1 python3 scripts/golden-bay/test_assets.py /path/to/golden_bay_2k.hdr src/images/hdr
