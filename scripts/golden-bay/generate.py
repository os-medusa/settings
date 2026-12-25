#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Generate matched pixels for Cutefish display HDR preview from pinned CC0 source."""
import argparse
import hashlib
import json
from pathlib import Path
import numpy as np
from PIL import Image, PngImagePlugin

SOURCE_SHA256 = "b5f67490433718194770d2c69dddc58d566eb360e79c6595fcb6f0b6ac64d051"
WIDTH, HEIGHT = 768, 320
Y_SRGB = np.array([0.2126390059, 0.7151686788, 0.0721923153])
Y_2020 = np.array([0.2627002120, 0.6779980715, 0.0593017165])
M_709_TO_2020 = np.array([
    [0.6274038959, 0.3292830384, 0.0433130657],
    [0.0690972894, 0.9195403951, 0.0113623156],
    [0.0163914389, 0.0880133079, 0.8955952532],
])
# PQ reference white of 203 cd/m², display headroom bounded at 600 cd/m².
# SDR values are relative to its *current* reference white in compositor.
REFERENCE_NITS = 203.0
MAX_NITS = 600.0
M1, M2 = 2610 / 16384, 2523 / 32
C1, C2, C3 = 3424 / 4096, 2413 / 128, 2392 / 128
YAW_TURNS, PITCH_DEG, HFOV_DEG = 0.702, 4.0, 110
SUPERSAMPLE = 2
SOURCE_PERCENTILE = 85.0
SOURCE_NITS_AT_PERCENTILE = 60.0
SHARED_KNEE_NITS = 90.0
SDR_CEILING_NITS, HDR_CEILING_NITS = 203.0, 590.0

def read_rgbe(path):
    """Read only the expected Radiance RGBE RLE asset; no unbounded allocation."""
    b = path.read_bytes()
    if hashlib.sha256(b).hexdigest() != SOURCE_SHA256:
        raise ValueError("Incorrect input bytes (expected pinned Golden Bay 2K HDR)")
    header = b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1024 +X 2048\n"
    if not b.startswith(header):
        raise ValueError("Unexpected HDR header")
    pos = len(header)
    rows = np.empty((1024, 2048, 4), dtype=np.uint8)
    for y in range(1024):
        if b[pos:pos+4] != bytes((2, 2, 8, 0)):
            raise ValueError("Incorrect RLE row header")
        pos += 4
        for ch in range(4):
            x = 0
            while x < 2048:
                if pos >= len(b):
                    raise ValueError("Truncated HDR")
                n = b[pos]
                pos += 1
                if n > 128:
                    count = n - 128
                    if x + count > 2048 or pos >= len(b):
                        raise ValueError("Invalid RLE repeat")
                    rows[y, x:x+count, ch] = b[pos]
                    pos += 1
                else:
                    count = n
                    if count == 0 or x + count > 2048 or pos+count > len(b):
                        raise ValueError("Invalid RLE literal")
                    rows[y, x:x+count, ch] = np.frombuffer(b[pos:pos+count], np.uint8)
                    pos += count
                x += count
    if pos != len(b):
        raise ValueError("Unexpected trailing bytes")
    e = rows[:, :, 3].astype(np.int32)
    scale = np.where(e != 0, np.ldexp(np.ones(e.shape), e - 136), 0.0)
    # Reconstruct mantissa at lower code boundary; conventional RGBE reader
    # estimate. This is scene-relative light, not cd/m².
    return rows[:, :, :3] * scale[:, :, None]

def perspective(pano):
    """Rectilinear projection from equirectangular source. 2x2 linear filtering."""
    h, w = pano.shape[:2]
    ww, hh = WIDTH*SUPERSAMPLE, HEIGHT*SUPERSAMPLE
    a = np.tan(np.deg2rad(HFOV_DEG)*0.5)
    x, y = np.meshgrid(((np.arange(ww)+0.5)/ww*2-1)*a,
                       (1-(np.arange(hh)+0.5)/hh*2)*a*HEIGHT/WIDTH)
    pitch = np.deg2rad(PITCH_DEG)
    Y, Z = np.sin(pitch)+y*np.cos(pitch), np.cos(pitch)-y*np.sin(pitch)
    lon = np.arctan2(x,Z)/(2*np.pi) + YAW_TURNS
    lat = np.arctan2(Y,np.hypot(x,Z))
    u = (lon % 1)*w-0.5
    v = np.clip((0.5-lat/np.pi)*h-0.5,0,h-1)
    i, j = np.floor(u).astype(int), np.floor(v).astype(int)
    a, c = (u-i)[...,None], (v-j)[...,None]
    i1, j1 = (i+1)%w, np.minimum(j+1,h-1)
    i %= w
    rgb = ((1-c)*((1-a)*pano[j,i]+a*pano[j,i1])+
           c*((1-a)*pano[j1,i]+a*pano[j1,i1]))
    return rgb.reshape(HEIGHT,SUPERSAMPLE,WIDTH,SUPERSAMPLE,3).mean((1,3))

def pq(nits):
    q = np.power(np.clip(nits/10000.0, 0, 1), M1)
    return np.power((C1+C2*q)/(1+C3*q), M2)

def inverse_pq(code):
    q = np.power(np.clip(code,0,1),1/M2)
    return 10000.0*np.power(np.maximum(q-C1,0)/(C2-C3*q),1/M1)

def srgb(linear):
    linear=np.clip(linear,0,1)
    return np.where(linear <= .0031308, 12.92*linear, 1.055*linear**(1/2.4)-.055)

def inverse_srgb(code):
    return np.where(code <= .04045, code/12.92, ((code+.055)/1.055)**2.4)

def shoulder(lum, knee, peak):
    # The SDR and HDR pictures share exact exposure through the knee.
    span = peak-knee
    return np.where(lum <= knee, lum, knee - span*np.expm1(-np.maximum(lum-knee,0)/span))

def grade(rgb, coeff, peak):
    """Luminance shoulder, preserve chromaticity, compress to RGB peak at edges."""
    Y = rgb @ coeff
    target = shoulder(Y, SHARED_KNEE_NITS, peak)
    light = rgb * np.divide(target,Y,out=np.zeros_like(Y),where=Y>0)[...,None]
    hi = light.max(axis=-1)
    t = np.divide(peak-target,hi-target,out=np.ones_like(target),where=(hi-target)>1e-10)
    t = np.clip(t,0,1)
    return np.clip(target[...,None] + t[...,None]*(light-target[...,None]),0,peak)

def codes(linear, encode, maxcode):
    return np.rint(encode(linear)*maxcode).astype(np.uint32)

def pack_sdr(c):
    return (0xff000000 | c[...,0]<<16 | c[...,1]<<8 | c[...,2]).astype('<u4')

def pack_hdr(c):
    return (0xc0000000 | c[...,0]<<20 | c[...,1]<<10 | c[...,2]).astype('<u4')

def unpack_hdr(words):
    return np.stack([(words>>20)&1023,(words>>10)&1023,words&1023],-1)

def unpack_sdr(words):
    return np.stack([(words>>16)&255,(words>>8)&255,words&255],-1)

def sdr_png(path,c):
    info=PngImagePlugin.PngInfo()
    info.add(b'sRGB', b'\x00')
    Image.fromarray(c.astype(np.uint8), "RGB").save(path,pnginfo=info,optimize=True)

def metrics(nits, coeff):
    Y = nits @ coeff
    return {"relative_reference_white_203_fraction":float(np.mean(Y>203+1e-6)),
            "luminance_nits_mean":float(Y.mean()),
            "luminance_nits_p50":float(np.percentile(Y,50)),
            "luminance_nits_p90":float(np.percentile(Y,90)),
            "luminance_nits_p99":float(np.percentile(Y,99)),
            "luminance_nits_p99_9":float(np.percentile(Y,99.9)),
            "luminance_nits_min":float(Y.min()),
            "luminance_nits_max":float(Y.max()),
            "max_channel_nits":float(nits.max()),
            "channel_above_203_fraction":float(np.mean(nits.max(-1)>203)),
            "luminance_above_400_fraction":float(np.mean(Y>400))}

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('source', type=Path)
    ap.add_argument('destination',type=Path)
    args=ap.parse_args()
    out=args.destination
    out.mkdir(parents=True,exist_ok=True)
    src=perspective(read_rgbe(args.source))
    exposure = SOURCE_NITS_AT_PERCENTILE / np.percentile(src @ Y_SRGB,SOURCE_PERCENTILE)
    exposed=src*exposure
    sdr=grade(exposed, Y_SRGB, SDR_CEILING_NITS)
    # Same scene, same exposure; conversion precedes the HDR grade.
    hdr=grade(exposed@M_709_TO_2020.T, Y_2020, HDR_CEILING_NITS)
    c8=codes(sdr/REFERENCE_NITS,srgb,255)
    c10=codes(hdr,pq,1023)
    sdr_png(out/'golden-bay-sdr.png', c8)
    pack_sdr(c8).tofile(out/'golden-bay-sdr-xrgb8888.raw')
    pack_hdr(c10).tofile(out/'golden-bay-hdr-xr30.raw')
    sdr_actual=inverse_srgb(c8/255.0)*REFERENCE_NITS
    hdr_actual=inverse_pq(c10/1023.0)
    # SDR diagnostic ONLY: display the HDR image's larger highlight range with
    # a single linear normalization of the decoded HDR signal. The diagnostic
    # cannot represent actual brightness, is not used by runtime.
    rgb_preview=hdr_actual@np.linalg.inv(M_709_TO_2020).T
    preview=codes(np.maximum(rgb_preview,0)/MAX_NITS,srgb,255)
    sdr_png(out/'golden-bay-hdr-tonemapped-preview.png',preview)
    meta={
        "asset":"Golden Bay, Greg Zaal / Poly Haven (CC0 1.0)",
        "source":{"url":"https://polyhaven.com/a/golden_bay","license":"https://polyhaven.com/license",
                  "sha256":SOURCE_SHA256,"size_bytes":5694366,
                  "color_encoding":"Assumed nominal linear Rec.709/D65, HDRI relative radiance, not calibrated",
                  "file_url":"https://dl.polyhaven.org/file/ph-assets/HDRIs/hdr/2k/golden_bay_2k.hdr",
                  "api_md5":"f7322c149988fbe8913824e4992b2042",
                  "source_header_primaries":"not declared",
                  "companion_exr_header":"no chromaticities or whiteLuminance; conventional Rec.709/D65 default",
                  "companion_exr_url":"https://dl.polyhaven.org/file/ph-assets/HDRIs/exr/2k/golden_bay_2k.exr",
                  "assumption_reference":"https://openexr.com/en/rb-3.1/TechnicalIntroduction.html"},
        "crop":{"width":WIDTH,"height":HEIGHT,"projection":"rectilinear","yaw_turns":YAW_TURNS,
                "pitch_degrees":PITCH_DEG,"horizontal_fov_degrees":HFOV_DEG,"supersample":SUPERSAMPLE},
        "sdr":{"raw_file":"golden-bay-sdr-xrgb8888.raw","format":"XRGB8888","reference_white_nits_for_analysis":REFERENCE_NITS,
               "color":"sRGB","absolute":False,"decoded_statistics":metrics(sdr_actual,Y_SRGB)},
        "hdr":{"raw_file":"golden-bay-hdr-xr30.raw","format":"XRGB2101010","primaries":"BT.2020 D65","transfer":"ST 2084 PQ",
               "absolute":True,"signal_range":"full","reference_white_nits":REFERENCE_NITS,
               "content_max_channel_cap_nits":MAX_NITS,
               "pq_nominal_max_nits":10000.0,
               "decoded_statistics":metrics(hdr_actual,Y_2020)},
        "storage":{"row_order":"top-down","stride_bytes":WIDTH*4,"bytes_per_image":WIDTH*HEIGHT*4,"endianness":"little","alpha":"opaque X bits set"},
        "grade":{"source_percentile":SOURCE_PERCENTILE,"target_percentile_nits":SOURCE_NITS_AT_PERCENTILE,
                 "exposure_scale":float(exposure),"shared_knee_nits":SHARED_KNEE_NITS,
                 "sdr_peak_nits":SDR_CEILING_NITS,"hdr_peak_nits":HDR_CEILING_NITS},
        "derived_sha256": {p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (out/'golden-bay-sdr.png',out/'golden-bay-hdr-xr30.raw',out/'golden-bay-sdr-xrgb8888.raw',out/'golden-bay-hdr-tonemapped-preview.png')}
    }
    (out/'metadata.json').write_text(json.dumps(meta,indent=2)+'\n')
    print(json.dumps(meta["sdr"]["decoded_statistics"],indent=2))
    print(json.dumps(meta["hdr"]["decoded_statistics"],indent=2))
if __name__=='__main__':
    main()
