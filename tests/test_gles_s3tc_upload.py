"""The S3TC path of the GLES renderer against a real driver that has the extension (ANGLE of the installed Edge, no window).

Phones of the test park expose no GL_EXT_texture_compression_s3tc, so the formats and calls of h5r_gles.c are run here: the
same internal formats, one storage call, one upload per level with the port's sizes, a block-aligned part, and the texels are
compared with the port's own DXT decoder (what every other driver gets)."""
import ctypes as C
import os
import random
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_static_tls import ROOT, compile_probe

FORMATS = ('BC1', 'BC2', 'BC3')


def angle():
    base = os.environ.get('ProgramFiles(x86)')
    found = sorted(Path(base, 'Microsoft').glob('Edge*/**/libGLESv2.dll')) if base else []
    return next((p.parent for p in reversed(found) if (p.parent / 'libEGL.dll').is_file()), None)


def internal_formats():
    text = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
    return {n: int(re.search(r'case H5R_GPU_%s: \*internal = (0x[0-9A-F]+)' % n, text)[1], 16) for n in FORMATS}


DECODER = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { CONV_DXT1 = 1, CONV_DXT3, CONV_DXT5, CONV_ATI1, CONV_ATI2 };
#include "h5r_dxt_decode.h"
int main(int argc, char **argv)
{
    if (argc < 6) return 0;
    int conv = atoi(argv[3]); uint32_t w = (uint32_t)atoi(argv[4]), h = (uint32_t)atoi(argv[5]);
    uint32_t pitch = (w + 3) / 4 * (conv == CONV_DXT1 ? 8 : 16), size = pitch * ((h + 3) / 4);
    uint8_t *in = malloc(size), *out = calloc(w * h, 4);
    FILE *f = fopen(argv[1], "rb"); if (!f || fread(in, 1, size, f) != size) return 1;
    fclose(f);
    dxt_decode_blocks(conv, in, w, h, pitch, out, 4);
    f = fopen(argv[2], "wb"); if (!f || fwrite(out, 4, w * h, f) != w * h) return 2;
    return fclose(f);
}
'''

VS = b'#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0,1);}'
FS = (b'#version 300 es\nprecision highp float;uniform sampler2D t;uniform int l;out vec4 o;'
      b'void main(){o=texelFetch(t,ivec2(gl_FragCoord.xy),l);}')


class Driver:
    def __init__(self, folder):
        self.cookie = os.add_dll_directory(str(folder))
        self.gl = C.CDLL(str(folder / 'libGLESv2.dll'))
        egl = self.egl = C.CDLL(str(folder / 'libEGL.dll'))
        for n in ('eglGetDisplay', 'eglCreateContext', 'eglCreatePbufferSurface'):
            getattr(egl, n).restype = C.c_void_p
        d = self.d = C.c_void_p(egl.eglGetDisplay(None))
        if not egl.eglInitialize(d, None, None):
            raise unittest.SkipTest('ANGLE does not start here')
        ints = lambda *v: (C.c_int * len(v))(*v)
        cfg, n = C.c_void_p(), C.c_int()
        egl.eglChooseConfig(d, ints(0x3033, 1, 0x3040, 0x40, 0x3038), C.byref(cfg), 1, C.byref(n))
        ctx = C.c_void_p(egl.eglCreateContext(d, cfg, None, ints(0x3098, 3, 0x3038)))
        surface = C.c_void_p(egl.eglCreatePbufferSurface(d, cfg, ints(0x3057, 16, 0x3056, 16, 0x3038)))
        if not n.value or not egl.eglMakeCurrent(d, surface, surface, ctx):
            raise unittest.SkipTest('no GLES 3 context')
        self.gl.glGetString.restype = C.c_char_p
        self.program = self.gl.glCreateProgram()
        for kind, text in ((0x8B31, VS), (0x8B30, FS)):
            s = self.gl.glCreateShader(kind)
            self.gl.glShaderSource(s, 1, C.byref(C.c_char_p(text)), None)
            self.gl.glCompileShader(s)
            self.gl.glAttachShader(self.program, s)
        self.gl.glLinkProgram(self.program)
        self.gl.glUseProgram(self.program)

    def texture(self, internal, w, h, levels):
        name = C.c_uint()
        self.gl.glGenTextures(1, C.byref(name))
        self.gl.glBindTexture(0x0DE1, name)
        self.gl.glTexStorage2D(0x0DE1, levels, internal, w, h)
        self.gl.glTexParameteri(0x0DE1, 0x2801, 0x2700)
        self.gl.glTexParameteri(0x0DE1, 0x2800, 0x2600)
        return name

    def upload(self, internal, level, x, y, w, h, data):
        self.gl.glPixelStorei(0x0CF5, 1)
        self.gl.glCompressedTexSubImage2D(0x0DE1, level, x, y, w, h, internal, len(data), data)

    def read(self, texture, level, w, h):
        g, target, fbo = self.gl, C.c_uint(), C.c_uint()
        g.glGenTextures(1, C.byref(target))
        g.glBindTexture(0x0DE1, target)
        g.glTexStorage2D(0x0DE1, 1, 0x8058, w, h)
        g.glGenFramebuffers(1, C.byref(fbo))
        g.glBindFramebuffer(0x8D40, fbo)
        g.glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, target, 0)
        g.glBindTexture(0x0DE1, texture)
        g.glUniform1i(g.glGetUniformLocation(self.program, b'l'), level)
        g.glViewport(0, 0, w, h)
        g.glDrawArrays(4, 0, 3)
        out = C.create_string_buffer(w * h * 4)
        g.glReadPixels(0, 0, w, h, 0x1908, 0x1401, out)
        g.glDeleteFramebuffers(1, C.byref(fbo))
        g.glDeleteTextures(1, C.byref(target))
        g.glBindTexture(0x0DE1, texture)
        return out.raw


class S3tcUploadTests(unittest.TestCase):
    def test_blocks_reach_the_driver_as_the_decoder_reads_them(self):
        folder = angle()
        if not folder:
            self.skipTest('no ANGLE library on this computer')
        driver = Driver(folder)
        extensions = driver.gl.glGetString(0x1F03).decode().split()
        # ANGLE names the same three formats one by one
        if not {'GL_EXT_texture_compression_dxt1', 'GL_ANGLE_texture_compression_dxt3', 'GL_ANGLE_texture_compression_dxt5'} <= set(extensions):
            self.skipTest('the driver has no S3TC')
        rnd, formats = random.Random(5), internal_formats()
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            compile_probe('s3tc-reference', DECODER, {}, ('/I' + str(ROOT / 'android/render'),))

            exe = ROOT / 'build/tests/s3tc-reference/probe.exe'

            def decode(conv, data, w, h):
                (tmp / 'in').write_bytes(data)
                subprocess.run([exe, tmp / 'in', tmp / 'out', str(conv), str(w), str(h)], check=True, creationflags=0x08000000)
                return (tmp / 'out').read_bytes()

            for conv, name in enumerate(FORMATS, 1):
                block, internal = (8 if conv == 1 else 16), formats[name]
                size = lambda w, h: (w + 3) // 4 * ((h + 3) // 4) * block
                texture = driver.texture(internal, 64, 32, 7)
                levels = [(max(64 >> l, 1), max(32 >> l, 1)) for l in range(7)]
                data = [rnd.randbytes(size(*s)) for s in levels]
                for l, s in enumerate(levels):
                    driver.upload(internal, l, 0, 0, *s, data[l])
                part = rnd.randbytes(size(16, 8))
                driver.upload(internal, 0, 8, 12, 16, 8, part)
                self.assertEqual(driver.gl.glGetError(), 0, name)
                whole = bytearray(data[0])
                for row in range(2):
                    at = ((3 + row) * 16 + 2) * block
                    whole[at:at + 4 * block] = part[row * 4 * block:(row + 1) * 4 * block]
                data[0] = bytes(whole)
                for l, (w, h) in enumerate(levels):
                    got, want = driver.read(texture, l, w, h), decode(conv, data[l], w, h)
                    colour = max(abs(a - b) for i, (a, b) in enumerate(zip(got, want)) if i % 4 != 3)
                    alpha = max(abs(a - b) for a, b in zip(got[3::4], want[3::4]))
                    print(f'{name} level {l} {w}x{h}: colour within {colour}, alpha within {alpha} of 255')
                    self.assertLessEqual(colour, 8, (name, l))       # hardware may mix the end colours with an error of 3 % of their distance
                    self.assertLessEqual(alpha, 0 if conv < 3 else 8, (name, l))
                    if conv == 1 and l == 0:
                        self.assertIn(0, want[3::4])                  # the transparent texel of DXT1 is exercised
                self.assertEqual(driver.gl.glGetError(), 0, name)
        print(driver.gl.glGetString(0x1F01).decode())


if __name__ == '__main__':
    unittest.main()
