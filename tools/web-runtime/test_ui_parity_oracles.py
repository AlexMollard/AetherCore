import unittest

from ui_parity_oracles import scene_features, shader_features


class UiParityOracleTests(unittest.TestCase):
    def test_blank_agreement_fails(self):
        blank = bytes([50, 100, 150, 255]) * (512 * 512)
        result = scene_features(blank, blank, 512, 512)
        self.assertFalse(result['passed'])
        self.assertFalse(result['checks']['buttonBodyVisible'])
        self.assertFalse(result['checks']['descendantDrawnOverParents'])
        self.assertFalse(result['checks']['sdfGradientDiscVisible'])
        self.assertFalse(result['checks']['sdfGlowOutsideRect'])
        self.assertFalse(result['checks']['rotatedElementTurned'])

    def test_unclipped_round_mask_fails(self):
        # A square-clipped child fills the round mask's corner: the corner check must catch it.
        control = bytearray(bytes([50, 100, 150, 255]) * (512 * 512))
        image = bytearray(control)
        for y in range(360, 456):
            for x in range(296, 392):
                image[(y * 512 + x) * 4:(y * 512 + x) * 4 + 3] = bytes([25, 215, 40])
        result = scene_features(bytes(image), bytes(control), 512, 512)
        self.assertTrue(result['checks']['roundMaskChildGreen'])
        self.assertFalse(result['checks']['roundMaskCornerClipped'])
    def test_missing_shaders_fail_pair(self):
        blank = bytes([50, 100, 150, 255]) * (512 * 512)
        result = shader_features(blank, blank, 512, 512)
        self.assertFalse(result['passed'])
        self.assertFalse(result['checks']['backgroundEffectVisible'])
        self.assertFalse(result['checks']['overlayEffectVisible'])
        self.assertFalse(result['checks']['elementMaterialVisible'])


    def test_rejects_wrong_extent(self):
        with self.assertRaises(ValueError):
            scene_features(bytes(64 * 64 * 4), bytes(64 * 64 * 4), 64, 64)


if __name__ == '__main__':
    unittest.main()
