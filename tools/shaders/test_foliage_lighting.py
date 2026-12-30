import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class FoliageLightingTests(unittest.TestCase):
    def test_actual_sunlight_equation(self):
        compiler = shutil.which('clang++')
        self.assertIsNotNone(compiler, 'clang++ required for shared shader equation test')
        with tempfile.TemporaryDirectory() as directory:
            scratch = Path(directory)
            source = scratch / 'sun.cpp'
            source.write_text('''#include "src/shaders/include/SunlightMath.slangh"
#include <cassert>
#include <cmath>
int main() {
    for (int i = -100; i <= 100; ++i) {
        float dot = i / 100.0f;
        assert(std::abs(SunlightNdotL(dot, true) - (dot * .5f + .5f)) < 1e-7f);
        assert(SunlightNdotL(dot, false) == (dot > 0 ? dot : 0));
    }
    assert(SunlightNdotL(-1, true) == 0);
    assert(SunlightNdotL(0, true) == .5f);
    assert(SunlightNdotL(1, true) == 1);
    assert(SunlightNdotL(-2, true) == 0);
    assert(SunlightNdotL(2, true) == 1);
    assert(SunlightNdotL(-2, false) == 0);
    assert(SunlightNdotL(2, false) == 1);
}
''', encoding='utf-8')
            exe = scratch / 'sun.exe'
            subprocess.run([compiler, str(source), '-I', str(ROOT), '-o', str(exe)], check=True, capture_output=True)
            subprocess.run([str(exe)], check=True, capture_output=True)

    def test_only_mesh_sun_uses_foliage_wrap(self):
        mesh = (ROOT / 'resources/web/mesh.slang').read_text()
        self.assertTrue('float nl = SunlightNdotL(dot(N, L), foliage)' in mesh)
        self.assertTrue('#include "../../src/shaders/include/SunlightMath.slangh"' in mesh)
        sun_calls = [line for line in mesh.splitlines() if 'Brdf(N, V, L,' in line]
        self.assertEqual(len(sun_calls), 4)
        self.assertTrue(all('roughness, 1, foliage)' in line or 'roughness, 0, foliage)' in line for line in sun_calls))
        self.assertIn('Brdf(Nlocal, V, direction, surface.rgb, metallic, roughness, 0.28)', mesh)
        graph = (ROOT / 'resources/web/material-graph-lighting.slangh').read_text()
        self.assertIn('const float nl = saturate(dot(N, L));', graph)
        self.assertIn('roughness, .28f)', graph)

    def test_real_mesh_compiles_to_wgsl(self):
        slang = shutil.which('slangc')
        self.assertIsNotNone(slang, 'Slang required for browser shader validation')
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'mesh.wgsl'
            result = subprocess.run([slang, str(ROOT / 'resources/web/mesh.slang'), '-target', 'wgsl',
                                     '-entry', 'vertexMain', '-entry', 'fragmentMain', '-entry', 'shadowMain',
                                     '-entry', 'auxiliaryMain', '-entry', 'grassVertexMain',
                                     '-entry', 'outlineVertexMain', '-entry', 'outlineMain', '-o', str(output)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            wgsl = output.read_text()
            for entry in ('vertexMain', 'fragmentMain', 'shadowMain', 'auxiliaryMain', 'outlineVertexMain', 'outlineMain'):
                self.assertIn('fn ' + entry, wgsl)


if __name__ == '__main__':
    unittest.main()
