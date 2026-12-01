import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / 'scripts/shaders'
sys.path.insert(0, str(TOOLS))
import fp2native  # noqa: E402
import fpcheck  # noqa: E402

# A made-up program in the engine translation's shape: partial writes, a
# condition register, a conditional write, a kill, a normalise, a dot, a
# projective shadow fetch, inputs over w and three targets.
PROGRAM = """struct PSInput { float4 position : SV_POSITION; };
cbuffer PSConstants : register(b1) {
    float4 fp_constants[6];
    float4 fp_alpha;
};
float _rsx_shadow_cmp3(float reference, float depth) { return (float)(reference > depth); }
float4 _rsx_shadow3(float3 coordinate) {
    return (float4)0;
}
PSOutput main(PSInput input) {
    float4 r[48]; float4 h[48];
    float4 cc0 = (float4)0; float4 cc1 = (float4)0;
    { float4 _v = (float4)(rsx_tex[0].Sample(rsx_samp[0], ((input.tc0).xyzw).xy)); r[0].xyzw = _v.xyzw; }
    { float4 _v = (float4)(((r[0]).wwww) * ((fp_constants[0]).xxxx)); r[1].x = _v.x; }
    { float4 _v = (float4)((float4)(((r[1]).xyzw) <  ((fp_constants[1]).xxxx)));
      cc0.x = _v.x;
    }
    if (any(cc0.xxxx != (float4)0)) discard;
    { float4 _v = (float4)((abs(((input.tc2 * _rsx_inv_w(input.position))).xyzw) > 0.0 ? (((input.tc2 * _rsx_inv_w(input.position))).xyzw) / sqrt(abs(dot((((input.tc2 * _rsx_inv_w(input.position))).xyzw).xyz, (((input.tc2 * _rsx_inv_w(input.position))).xyzw).xyz))) : (float4)0.0)); r[2].xyz = _v.xyz; }
    { float4 _v = (float4)(dot(((r[2]).xyzw).xyz, ((fp_constants[2]).xyzw).xyz)); _v = saturate(_v); r[1].y = _v.y; }
    { float4 _v = (float4)(_rsx_shadow3(((input.tc9).xyzw).xyz / ((input.tc9).xyzw).w)); r[1].z = _v.z; }
    { float4 _v = (float4)(((r[0]).xyzw) * ((r[1]).yyyy) + (-((fp_constants[3]).xyzw))); r[3].xyz = _v.xyz; }
    { float4 _v = (float4)((-((r[3]).xyzw)) + ((fp_constants[4]).xyzw)); r[3].w = _v.w; }
    { float4 _v = (float4)(floor(-((r[3]).wwww))); r[4].x = _v.x; }
    { float4 _v = (float4)(-((r[4]).xxxx)); r[4].x = _v.x; }
    { float4 _v = (float4)((r[3]).wwww);
      cc0.w = _v.w;
    }
    { float4 _v = (float4)(floor((r[3]).wwww));
      float4 _p = (float4)((cc0).wwww >= (float4)0.0);
      r[4].x = (_p.x != 0.0) ? _v.x : r[4].x;
    }
    { float4 _v = (float4)(((r[1]).zzzz) * ((fp_constants[5]).xyzw)) * 2.0; r[5].xyzw = _v.xyzw; }
    PSOutput _out;
    float4 _o0 = r[3];
    _out.t0 = (_o0 == _o0) ? _o0 : (float4)0;
    float4 _o1 = r[4];
    _out.t1 = (_o1 == _o1) ? _o1 : (float4)0;
    float4 _o2 = r[5];
    _out.t2 = (_o2 == _o2) ? _o2 : (float4)0;
    return _out;
}
"""

# The vertex translation's shape: a condition register, a write under it, a
# block that writes two registers.
VERTEX = """VSOutput main(VSInput input) {
    { float4 _v = (float4)((float4)(((vp_c[7]).xxxx)==((v[3]).xxxx)));
        cc[0].x = _v.x;
    }
    { float4 _v = (float4)(vp_mul(((v[0]).xyzw),((vp_c[1]).xyzw)));
        o[0].xyzw = _v.xyzw;
        r[0].xy = _v.xy;
    }
    { float4 _v = (float4)((1.0/((vp_c[2]).yyyy).x));
        if (cc[0].x == 0.0) r[0].x = _v.x;
    }
    { float4 _v = (float4)((r[0]).xyxy); _v = saturate(_v);
        o[8].xy = _v.xy;
    }
"""


class Fp2NativeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = Path(self.tmp.name) / 'pipe1.ps.hlsl'
        self.path.write_text(PROGRAM)

    def tearDown(self):
        self.tmp.cleanup()

    def body(self):
        lines, n_out, n_const = fp2native.transcribe(str(self.path))
        return fp2native.polish(lines), n_out, n_const

    def test_transcription_computes_what_the_translation_computes(self):
        lines, n_out, n_const = self.body()
        self.assertEqual((n_out, n_const), (3, 6))
        self.assertEqual(fpcheck.check(str(self.path), '\n'.join(lines), 200, report=None), 0)

    def test_template_vocabulary(self):
        text = '\n'.join(self.body()[0])
        self.assertIn('T0(input.tc0)', text)
        self.assertIn('TP3(input.tc9)', text)
        self.assertIn('IP(tc2)', text)
        self.assertIn('trunc(', text)
        self.assertIn('discard', text)
        self.assertNotIn('r[', text)
        self.assertNotIn('fp_constants', text)

    def test_separate_textures_of_a_pipeline_with_a_cube_unit(self):
        lines = self.body()[0]
        self.path.write_text(PROGRAM.replace('rsx_tex[0].', 'rsx_tex0.'))
        self.assertEqual(self.body()[0], lines)
        self.assertEqual(fpcheck.check(str(self.path), '\n'.join(lines), 100, report=None), 0)

    def xyz_fetch(self, kind):
        self.path.write_text('%s rsx_tex0 : register(t0);\n' % kind
                             + PROGRAM.replace('rsx_tex[0].Sample(rsx_samp[0], ((input.tc0).xyzw).xy)',
                                               'rsx_tex0.Sample(rsx_samp[0], ((input.tc0).xyzw).xyz)'))
        return '\n'.join(self.body()[0])

    def test_a_fetch_from_a_cube(self):
        text = self.xyz_fetch('TextureCube')
        self.assertIn('CU0(input.tc0.xyz)', text)
        self.assertEqual(fpcheck.check(str(self.path), text, 200, report=None), 0)
        self.assertGreater(fpcheck.check(str(self.path), text.replace('input.tc0.xyz', 'input.tc0.xyx'), 50, report=None), 0)

    def test_a_fetch_from_a_volume_is_refused(self):
        with self.assertRaises(SyntaxError):
            self.xyz_fetch('Texture3D  ')

    def vertex(self, text=VERTEX):
        self.path.write_text('    float4 a0:ATTR0; float4 a3:ATTR3;\n' + text)
        return '\n'.join(self.body()[0])

    def test_vertex_conditions_and_blocks_with_two_writes(self):
        text = self.vertex()
        self.assertIn('== 0.0 ?', text)
        self.assertEqual(fpcheck.check(str(self.path), text, 200, report=None), 0)
        self.assertIn('0.0 ? 1.0 / vp_c[2].y :', text)
        self.assertGreater(fpcheck.check(str(self.path), text.replace('== 0.0 ?', '!= 0.0 ?'), 100, report=None), 0)

    def test_the_checker_reaches_the_equal_side_of_a_condition(self):
        text = self.vertex(VERTEX.replace('(v[3]).xxxx', '(vp_c[6]).xxxx'))
        self.assertEqual(fpcheck.check(str(self.path), text, 100, report=None), 0)
        import re
        always = re.sub(r'\(float\)\([^()]*\) == 0\.0 \?', '1.0 == 1.0 ?', text)
        self.assertNotEqual(always, text)
        self.assertGreater(fpcheck.check(str(self.path), always, 100, report=None), 0)

    def test_an_unknown_write_is_refused(self):
        with self.assertRaises(SyntaxError):
            self.vertex(VERTEX.replace('r[0].xy = _v.xy;', 'a0.x = (int)_v.x;'))

    def test_the_checker_catches_a_change(self):
        lines = self.body()[0]
        text = '\n'.join(lines).replace('C[3]', 'C[4]', 1)
        self.assertGreater(fpcheck.check(str(self.path), text, 50, report=None), 0)


if __name__ == '__main__':
    unittest.main()
