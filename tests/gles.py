#!/usr/bin/env python3
"""GPU test without a screen: EGL surfaceless + OpenGL ES 3, drawing into a texture. Needs libegl1, libgles2 and Mesa only.

gles.py check          exact patterns, every pixel compared with values computed here
gles.py speed [s]      Full HD scenes, frames per second
gles.py load <s>       the exact pattern again and again; prints how many frames were wrong
LIBGL_ALWAYS_SOFTWARE=1 runs the same on the CPU (llvmpipe) for comparison.
"""
import ctypes as C, hashlib, sys, time
E, G = C.CDLL('libEGL.so.1'), C.CDLL('libGLESv2.so.2')
P, I, U, F = C.c_void_p, C.c_int, C.c_uint, C.c_float
E.eglGetProcAddress.restype = P; E.eglGetProcAddress.argtypes = [C.c_char_p]
E.eglCreateContext.restype = P; E.eglCreateContext.argtypes = [P, P, P, P]
E.eglInitialize.argtypes = [P, P, P]; E.eglChooseConfig.argtypes = [P, P, P, I, P]; E.eglMakeCurrent.argtypes = [P, P, P, P]
G.glGetString.restype = C.c_char_p; G.glUniform1f.argtypes = [I, F]; G.glUniform2f.argtypes = [I, F, F]
G.glUniform4f.argtypes = [I, F, F, F, F]; G.glClearColor.argtypes = [F] * 4
G.glReadPixels.argtypes = [I, I, I, I, U, U, P]; G.glTexImage2D.argtypes = [U, I, I, I, I, I, U, U, P]

d = C.CFUNCTYPE(P, U, P, P)(E.eglGetProcAddress(b'eglGetPlatformDisplayEXT'))(0x31DD, None, None)
assert E.eglInitialize(d, None, None), 'no EGL display'
E.eglBindAPI(0x30A0)
cfg, n = P(), I(); assert E.eglChooseConfig(d, (I * 5)(0x3033, 1, 0x3040, 0x40, 0x3038), C.byref(cfg), 1, C.byref(n)) and n.value
ctx = E.eglCreateContext(d, cfg, None, (I * 3)(0x3098, 3, 0x3038)); assert ctx, 'no OpenGL ES 3 context'
assert E.eglMakeCurrent(d, None, None, ctx)
print(G.glGetString(0x1F01).decode(), '|', G.glGetString(0x1F02).decode())

VS = '#version 300 es\nvoid main(){ vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2); gl_Position=vec4(p*2.0-1.0,0,1); }'
QUAD = '''#version 300 es
uniform vec4 r; out vec2 uv; void main(){ uv=vec2(gl_VertexID&1,gl_VertexID>>1); gl_Position=vec4(mix(r.xy,r.zw,uv),0,1); }'''
HEAD = '#version 300 es\nprecision highp float; precision highp int; out vec4 o;\n'

def program(vs, fs):
    p = G.glCreateProgram()
    for typ, src in ((0x8B31, vs), (0x8B30, fs)):
        s = G.glCreateShader(typ); G.glShaderSource(s, 1, (C.c_char_p * 1)(src.encode()), None); G.glCompileShader(s)
        ok = I(); G.glGetShaderiv(s, 0x8B81, C.byref(ok))
        if not ok.value: b = C.create_string_buffer(4000); G.glGetShaderInfoLog(s, 4000, None, b); sys.exit(b.value.decode())
        G.glAttachShader(p, s)
    G.glLinkProgram(p); ok = I(); G.glGetProgramiv(p, 0x8B82, C.byref(ok)); assert ok.value, 'link'
    return p
def u(p, name): return G.glGetUniformLocation(p, name.encode())
def target(w, h, internal=0x8058, fmt=0x1908):
    t, f = U(), U(); G.glGenTextures(1, C.byref(t)); G.glBindTexture(0xDE1, t); G.glTexImage2D(0xDE1, 0, internal, w, h, 0, fmt, 0x1401, None)
    for k, v in ((0x2801, 0x2601), (0x2800, 0x2601), (0x2802, 0x812F), (0x2803, 0x812F)): G.glTexParameteri(0xDE1, k, v)
    G.glGenFramebuffers(1, C.byref(f)); G.glBindFramebuffer(0x8D40, f); G.glFramebufferTexture2D(0x8D40, 0x8CE0, 0xDE1, t, 0)
    assert G.glCheckFramebufferStatus(0x8D40) == 0x8CD5, 'framebuffer'
    return t, f
def use(f, w, h): G.glBindFramebuffer(0x8D40, f); G.glViewport(0, 0, w, h)

W, H = 1920, 1080
tex, fbo = target(W, H); buf = C.create_string_buffer(W * H * 4)
def read(w=W, h=H): G.glReadPixels(0, 0, w, h, 0x1908, 0x1401, buf); return buf.raw[:w * h * 4]
vao = U(); G.glGenVertexArrays(1, C.byref(vao)); G.glBindVertexArray(vao)

# integer pattern: every pixel has one right value, no rounding involved
pat = program(VS, HEAD + '''uniform float s; void main(){ ivec2 p=ivec2(gl_FragCoord.xy); int k=int(s);
 o=vec4(ivec4(p.x*7+p.y*3+k, p.x^p.y, (p.x*p.y+k)>>3, p.x+p.y*5)&255)/255.0; }''')
def pattern(k): use(fbo, W, H); G.glUseProgram(pat); G.glUniform1f(u(pat, 's'), float(k)); G.glDrawArrays(4, 0, 3)
def expected(k): return b''.join(bytes(v & 255 for x in range(W) for v in (x * 7 + y * 3 + k, x ^ y, (x * y + k) >> 3, x + y * 5)) for y in range(H))

# a film-like frame: gradient, 40 translucent rounded panels with a shadow, a blurred picture
bg = program(VS, HEAD + 'uniform float t; void main(){ vec2 p=gl_FragCoord.xy/vec2(1920,1080); o=vec4(mix(vec3(.05,.08,.18),vec3(.1,.35,.6),p.y+.2*sin(p.x*6.0+t)),1); }')
panel = program(QUAD, HEAD + '''in vec2 uv; uniform vec4 c; void main(){ vec2 q=abs(uv-.5)*2.0; float e=length(max(q-.8,0.0))/.2;
 float a=1.0-smoothstep(.85,1.0,e); o=vec4(c.rgb*a*c.a,a*c.a); }''')
blur = program(VS, HEAD + '''uniform sampler2D s; uniform vec2 d; void main(){ vec2 p=gl_FragCoord.xy/vec2(1920,1080); vec3 c=vec3(0);
 float w[5]=float[](.227,.195,.122,.054,.016); c+=texture(s,p).rgb*w[0]; for(int i=1;i<5;i++){ c+=texture(s,p+d*float(i)).rgb*w[i]; c+=texture(s,p-d*float(i)).rgb*w[i]; } o=vec4(c,1); }''')
nv12 = program(VS, HEAD + '''uniform sampler2D s; ivec2 z=ivec2(1920,1080);
 float Y(ivec2 p){ return dot(texelFetch(s,p,0).rgb,vec3(.1826,.6142,.0620))+.0627; }
 void main(){ ivec2 p=ivec2(gl_FragCoord.xy); if(p.y<1080){ p.x*=4; o=vec4(Y(p),Y(p+ivec2(1,0)),Y(p+ivec2(2,0)),Y(p+ivec2(3,0))); }
 else { p=ivec2(p.x*4,(p.y-1080)*2); vec3 a=texelFetch(s,p,0).rgb,b=texelFetch(s,p+ivec2(2,0),0).rgb; vec3 U=vec3(-.1006,-.3386,.4392),V=vec3(.4392,-.3989,-.0403);
 o=vec4(dot(a,U),dot(a,V),dot(b,U),dot(b,V))+.502; } }''')
tex2, fbo2 = target(W, H); texy, fboy = target(W // 4, H * 3 // 2)
def film(k, with_blur):
    use(fbo, W, H); G.glDisable(0xBE2); G.glUseProgram(bg); G.glUniform1f(u(bg, 't'), k * .05); G.glDrawArrays(4, 0, 3)
    G.glEnable(0xBE2); G.glBlendFunc(1, 0x303); G.glUseProgram(panel); r, c = u(panel, 'r'), u(panel, 'c')
    for i in range(40):
        x, y = -1 + (i % 8) * .25 + .02 * ((k + i) % 10), -1 + (i // 8) * .4
        G.glUniform4f(r, x, y, x + .3, y + .45); G.glUniform4f(c, (i % 5) / 5, (i % 3) / 3, .8, .7); G.glDrawArrays(5, 0, 4)
    G.glDisable(0xBE2)
    if with_blur:
        G.glUseProgram(blur)
        for f, t, dx, dy in ((fbo2, tex, 1.5 / W, 0), (fbo, tex2, 0, 1.5 / H)): use(f, W, H); G.glBindTexture(0xDE1, t); G.glUniform2f(u(blur, 'd'), dx, dy); G.glDrawArrays(4, 0, 3)
def do_nv12(): use(fboy, W // 4, H * 3 // 2); G.glUseProgram(nv12); G.glBindTexture(0xDE1, tex); G.glDrawArrays(4, 0, 3)

what = sys.argv[1] if len(sys.argv) > 1 else 'check'
if what == 'check':
    bad = 0
    for k in (0, 77, 1234):
        pattern(k); a, b = read(), expected(k); r = 0 if a == b else sum(x != y for x, y in zip(a, b)); bad += r; print(f'pattern {k}: {r} wrong bytes of {len(b)}')
    film(3, True); print('film frame md5', hashlib.md5(read()).hexdigest()); open('/dev/shm/film.rgba', 'wb').write(buf.raw[:W * H * 4])
    print('GL error', G.glGetError()); sys.exit(bool(bad or G.glGetError()))
if what == 'speed':
    S = float(sys.argv[2]) if len(sys.argv) > 2 else 4
    def measure(name, f):
        f(0); G.glFinish(); t = time.time(); k = 0
        while time.time() - t < S: k += 1; f(k); G.glFinish()
        print(f'{name:42s} {k / (time.time() - t):7.1f} fps', flush=True)
    measure('gradient + 40 panels', lambda k: film(k, False)); measure('+ blur in 2 passes', lambda k: film(k, True))
    measure('+ conversion to NV12 on the GPU', lambda k: (film(k, True), do_nv12()))
    measure('+ reading NV12 back to the CPU', lambda k: (film(k, True), do_nv12(), read(W // 4, H * 3 // 2)))
    measure('no blur, NV12, read back', lambda k: (film(k, False), do_nv12(), read(W // 4, H * 3 // 2)))
    print('GL error', G.glGetError())
if what == 'load':
    S = float(sys.argv[2]); ref = {}; t = time.time(); k = bad = 0
    while time.time() - t < S:
        i = k % 4; film(k, True); pattern(i); h = hashlib.md5(read()).digest(); ref.setdefault(i, hashlib.md5(expected(i)).digest()) if i not in ref else None; bad += h != ref[i]; k += 1
    print(f'GPU: {k} frames, WRONG {bad}, GL error {G.glGetError()}')
