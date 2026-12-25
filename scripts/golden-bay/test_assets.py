#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
import hashlib, json, pathlib, subprocess, sys, tempfile, unittest
import numpy as np
from PIL import Image
import generate as g

source, assets = map(pathlib.Path, sys.argv[1:])
sys.argv[:] = sys.argv[:1]

class AssetTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.meta=json.loads((assets/'metadata.json').read_text())
        cls.sdr=np.fromfile(assets/cls.meta['sdr']['raw_file'],dtype='<u4').reshape(g.HEIGHT,g.WIDTH)
        cls.hdr=np.fromfile(assets/cls.meta['hdr']['raw_file'],dtype='<u4').reshape(g.HEIGHT,g.WIDTH)
        cls.sdr_nits=g.inverse_srgb(g.unpack_sdr(cls.sdr)/255.0)*g.REFERENCE_NITS
        cls.hdr_nits=g.inverse_pq(g.unpack_hdr(cls.hdr)/1023.0)

    def test_source_and_derived_sha(self):
        self.assertEqual(hashlib.sha256(source.read_bytes()).hexdigest(),g.SOURCE_SHA256)
        for name,checksum in self.meta['derived_sha256'].items():
            # The diagnostic SDR tonemap is reproducible, but intentionally
            # not shipped as a production asset. Check it when present.
            path=assets/name
            if name=='golden-bay-hdr-tonemapped-preview.png' and not path.exists():
                continue
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(),checksum)
        for fmt in ['sdr','hdr']:
            self.assertEqual((assets/self.meta[fmt]['raw_file']).stat().st_size,983040)

    def test_opaque_packed_layout_and_png_identity(self):
        self.assertTrue(np.all(self.sdr>>24==255))
        self.assertTrue(np.all(self.hdr>>30==3))
        probe=np.array([[[1,2,3]]],dtype='uint32')
        self.assertEqual(g.pack_sdr(probe).tobytes(),bytes((3,2,1,255)))
        word=int(0xc0000000 | 1<<20 | 2<<10 | 3)
        self.assertEqual(g.pack_hdr(probe).tobytes(),word.to_bytes(4,'little'))
        image=Image.open(assets/'golden-bay-sdr.png')
        self.assertEqual(image.size,(768,320))
        self.assertEqual(image.info.get('srgb'),0)
        np.testing.assert_array_equal(np.asarray(image),g.unpack_sdr(self.sdr))

    def test_pq_reference_anchors(self):
        nits=np.array([0,100,203,600,1000,10000.])
        code=np.array([0,0.50807842,0.58068888,0.69629409,0.75182710,1.])
        np.testing.assert_allclose(g.pq(nits),code,atol=8e-7)
        np.testing.assert_allclose(g.inverse_pq(g.pq(nits)),nits,atol=1e-6)
        self.assertAlmostEqual(float(g.srgb(np.array(0.18))),0.461356,places=5)
        self.assertAlmostEqual(float(g.inverse_srgb(np.array(0.5))),0.21404114,places=6)

    def test_primaries(self):
        M=g.M_709_TO_2020
        np.testing.assert_allclose(M @ np.ones(3), np.ones(3),atol=1e-8)
        np.testing.assert_allclose(g.Y_2020 @ M,g.Y_SRGB,atol=1e-8)
        self.assertTrue(np.all(M >= 0))
        self.assertAlmostEqual(float(M[0,0]),0.627404,places=6)

    def test_matched_exposure_and_bounded_highlights(self):
        ys=self.sdr_nits@g.Y_SRGB
        yh=self.hdr_nits@g.Y_2020
        self.assertLessEqual(float(self.hdr_nits.max()),600.0)
        self.assertGreater(float(yh.max()),450)
        self.assertLess(float(yh.mean()),50)
        self.assertLess(float(np.mean(yh>400)),.015)
        self.assertGreater(float(np.mean(yh>203)),.02)
        self.assertLess(float(np.mean(yh>203)),.08)
        # Below the shared shoulder and gamut compression, corresponding pixel
        # luminances must agree (to 8-/10-bit quantization).
        mask=(self.sdr_nits.max(-1)<80)&(ys<60)
        self.assertGreater(float(mask.mean()),.60)
        self.assertLess(float(np.percentile(np.abs(ys-yh)[mask],95)),.25)
        self.assertLessEqual(float(ys.max()),203.000001)
        self.assertGreater(float(np.corrcoef(ys.ravel(),yh.ravel())[0,1]),.90)

    def test_offline_reproduction(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([sys.executable,str(pathlib.Path(g.__file__)),str(source),tmp],check=True,capture_output=True)
            reproducible=json.loads((pathlib.Path(tmp)/'metadata.json').read_text())
            self.assertEqual(reproducible['derived_sha256'],self.meta['derived_sha256'])

if __name__=='__main__':
    unittest.main(verbosity=2)
