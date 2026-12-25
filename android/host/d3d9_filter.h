/* Spatial filters shared by the scene presenter and native UI texture draws. */
#ifndef HOMM5_D3D9_FILTER_H
#define HOMM5_D3D9_FILTER_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fsr1.h"

static const char d3d_cubic_glsl[] =
"#ifndef VP_FILTER_OPAQUE\n"
"#define VP_FILTER_OPAQUE 0\n"
"#endif\n"
"#ifndef VP_FILTER_PREMULT\n"
"#define VP_FILTER_PREMULT false\n"
"#endif\n"
"#ifndef VP_CUBIC_EXPLICIT_GRAD\n"
"#define VP_CUBIC_EXPLICIT_GRAD 0\n"
"#endif\n"
"// UIFILTER1_WEIGHTS: same polynomial/tap order, 8 evaluations instead of 32.\n"
"#ifndef H5R_UI_CUBIC_WEIGHTS\n"
"#define H5R_UI_CUBIC_WEIGHTS 1\n"
"#endif\n"
"// UIFILTER2_ZERO: explicit-gradient UI reads can skip exact zero coefficients.\n"
"#ifndef H5R_UI_CUBIC_ZERO\n"
"#define H5R_UI_CUBIC_ZERO 1\n"
"#endif\n"
"float vpCubic(float x){x=abs(x);return x<1.0?1.5*x*x*x-2.5*x*x+1.0:x<2.0?-.5*x*x*x+2.5*x*x-4.0*x+2.0:0.0;}\n"
"#if VP_CUBIC_EXPLICIT_GRAD\n"
"vec4 vpCubicSampleGrad(highp sampler2D image,highp vec2 uv,highp vec2 gradX,highp vec2 gradY){\n"
"#else\n"
"vec4 vpCubicSample(highp sampler2D image,highp vec2 uv){\n"
"#endif\n"
" vec2 size=vec2(textureSize(image,0)),p=uv*size-.5,f=floor(p);vec4 sum=vec4(0.0);\n"
"#if H5R_UI_CUBIC_WEIGHTS\n"
" vec4 wx,wy;for(int i=-1;i<=2;++i){wx[i+1]=vpCubic(p.x-f.x-float(i));wy[i+1]=vpCubic(p.y-f.y-float(i));}\n"
"#endif\n"
" for(int y=-1;y<=2;++y)for(int x=-1;x<=2;++x){vec2 o=vec2(x,y);\n"
"#if H5R_UI_CUBIC_WEIGHTS\n"
"  float cx=wx[x+1],cy=wy[y+1];\n"
"#else\n"
"  float cx=vpCubic(p.x-f.x-o.x),cy=vpCubic(p.y-f.y-o.y);\n"
"#endif\n"
"#if H5R_UI_CUBIC_ZERO\n"
"  if((VP_CUBIC_EXPLICIT_GRAD!=0||VP_FILTER_PREMULT)&&(cx==0.0||cy==0.0))continue;\n"
"#endif\n"
"#if VP_CUBIC_EXPLICIT_GRAD\n"
"  vec4 c=VP_FILTER_PREMULT?texelFetch(image,clamp(ivec2(f)+ivec2(x,y),ivec2(0),textureSize(image,0)-1),0):textureGrad(image,(f+o+.5)/size,gradX,gradY);\n"
"#else\n"
"  vec4 c=VP_FILTER_PREMULT?texelFetch(image,clamp(ivec2(f)+ivec2(x,y),ivec2(0),textureSize(image,0)-1),0):texture(image,(f+o+.5)/size);\n"
"#endif\n"
"#if VP_FILTER_OPAQUE\n"
"  c.a=1.0;\n"
"#endif\n"
"  c.rgb=VP_FILTER_PREMULT?c.rgb:c.rgb*c.a;sum+=c*cx*cy;\n"
" }\n"
" sum=clamp(sum,0.0,1.0);if(!VP_FILTER_PREMULT)sum.rgb=sum.a>0.00001?clamp(sum.rgb/sum.a,0.0,1.0):vec3(0.0);return sum;}\n";


/* SGSR 1 UI variant; see reference/sgsr/LICENSE (already packaged as sgsr.txt). */
static const char d3d_ui_sgsr_glsl[] =
"// Copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved.\n"
"// SPDX-License-Identifier: BSD-3-Clause\n"
"// UIFILTER1_SGSR: reference/sgsr/sgsr1.frag, with clamped RGBA texel loads.\n"
"// Coverage edges use premultiplied bilinear; sharpen only constant-coverage footprints.\n"
"// This also retains ONE/INVSRCALPHA sprites' emission at zero alpha.\n"
"float vpSgsrLanczos(float x){float a=x-4.0,b=x*a-a;a*=a;return b*a;}\n"
"vec2 vpSgsrWeight(float dx,float dy,float c,float invDeviation){\n"
" float x=(dx*dx+dy*dy)*0.55+clamp(abs(c)*invDeviation,0.0,1.0);\n"
" float w=vpSgsrLanczos(x);return vec2(w,w*c);}\n"
"vec4 vpSgsrFinish(vec4 c){\n"
" if(!VP_FILTER_PREMULT)c.rgb=c.a>0.00001?clamp(c.rgb/c.a,0.0,1.0):vec3(0.0);\n"
" return c;}\n"
"vec4 vpSgsr(highp sampler2D image,highp vec2 uv){\n"
" highp vec2 src=uv*vec2(textureSize(image,0))-0.5;\n"
" highp ivec2 q=ivec2(floor(src));vec2 p=fract(src);\n"
" vec4 f=vpPremulTexel(image,q),g=vpPremulTexel(image,q+ivec2(1,0));\n"
" vec4 j=vpPremulTexel(image,q+ivec2(0,1)),k=vpPremulTexel(image,q+ivec2(1,1));\n"
" vec4 color=mix(mix(f,g,p.x),mix(j,k,p.x),p.y);\n"
" float edgeVote=abs(f.g-j.g)+abs(color.g-j.g)+abs(color.g-f.g);\n"
" if(edgeVote<=8.0/255.0)return vpSgsrFinish(color);\n"
" vec4 b=vpPremulTexel(image,q+ivec2(0,-1)),c=vpPremulTexel(image,q+ivec2(1,-1));\n"
" vec4 e=vpPremulTexel(image,q+ivec2(-1,0)),h=vpPremulTexel(image,q+ivec2(2,0));\n"
" vec4 i=vpPremulTexel(image,q+ivec2(-1,1)),l=vpPremulTexel(image,q+ivec2(2,1));\n"
" vec4 n=vpPremulTexel(image,q+ivec2(0,2)),o=vpPremulTexel(image,q+ivec2(1,2));\n"
" float amin=min(min(min(f.a,g.a),min(j.a,k.a)),min(min(b.a,c.a),min(e.a,h.a)));\n"
" amin=min(amin,min(min(i.a,l.a),min(n.a,o.a)));\n"
" float amax=max(max(max(f.a,g.a),max(j.a,k.a)),max(max(b.a,c.a),max(e.a,h.a)));\n"
" amax=max(amax,max(max(i.a,l.a),max(n.a,o.a)));\n"
" if(amin!=amax)return vpSgsrFinish(color);\n"
" float mean=(j.g+f.g+k.g+g.g)*0.25;\n"
" vec4 left=vec4(i.g,j.g,f.g,e.g)-mean,right=vec4(k.g,l.g,h.g,g.g)-mean;\n"
" vec4 upDown=vec4(b.g,c.g,o.g,n.g)-mean;\n"
" float center=color.g-mean;\n"
" float sum=dot(abs(left)+abs(right)+abs(upDown),vec4(1.0));\n"
" if(sum<=0.0)return vpSgsrFinish(color);\n"
" float invDeviation=2.181818/sum;\n"
" vec2 aWY=vpSgsrWeight(p.x,p.y+1.0,upDown.x,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-1.0,p.y+1.0,upDown.y,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-1.0,p.y-2.0,upDown.z,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x,p.y-2.0,upDown.w,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x+1.0,p.y-1.0,left.x,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x,p.y-1.0,left.y,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x,p.y,left.z,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x+1.0,p.y,left.w,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-1.0,p.y-1.0,right.x,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-2.0,p.y-1.0,right.y,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-2.0,p.y,right.z,invDeviation);\n"
" aWY+=vpSgsrWeight(p.x-1.0,p.y,right.w,invDeviation);\n"
" if(abs(aWY.x)<0.00001)return vpSgsrFinish(color);\n"
" float minY=min(min(left.y,left.z),min(right.x,right.w));\n"
" float maxY=max(max(left.y,left.z),max(right.x,right.w));\n"
" float finalY=clamp(2.0*aWY.y/aWY.x,minY,maxY);\n"
" float deltaY=clamp(finalY-center,-23.0/255.0,23.0/255.0);\n"
" color.rgb=clamp(color.rgb+deltaY,0.0,VP_FILTER_PREMULT?1.0:color.a);\n"
" return vpSgsrFinish(color);}\n";

/* Rewrites only ordinary texture lookups; explicit LOD/gradient/depth reads keep their D3D meaning. */
static inline char *d3d_ui_filter_source(const char *source)
{
    const char *main = strstr(source, "void main(");
    if (!main) {
        char *copy = (char *)malloc(strlen(source) + 1);
        if (copy) strcpy(copy, source);
        return copy;
    }
    const char *macros =
        "\nuniform int vpUiFilter;\nuniform highp vec4 vpUiBlur,vpUiBlurRect;\n"
        "#define FSR_ALPHA 1\n"
        "#define FSR_EASU_BASE(fp) ivec2 vpBase=ivec2(fp);\n"
        "#define T(x,y) vpPremulTexel(image,vpBase+ivec2(x,y))\n"
        "vec4 vpPremulTexel(highp sampler2D image,ivec2 p){vec4 c=texelFetch(image,clamp(p,ivec2(0),textureSize(image,0)-1),0);c.rgb*=c.a;return c;}\n";
    const char *signature = "vec4 FsrEasuH(highp vec2 src)";
    const char *at = strstr(fsr1_easu_glsl, signature);
    if (!at) return NULL;
    const char *replacement = "vec4 vpEasu(highp sampler2D image,highp vec2 src)";
    const char *samples =
        "\n#undef T\n#undef FSR_EASU_BASE\n"
        /* 4: a battle-transition layer (d3d9_gl.c, xt_layers). d is the step to the neighbouring
         * layer; the layer covers the box from half a step back to half a step on: n taps evenly
         * along it (two, up to six for steps over 128 texels), each on the mip level whose texels
         * span 1/n of the step, never sharper than the screen footprint. Copies a step apart then
         * merge without gaps, and long steps streak instead of turning into blobs. The layer fades
         * out over one step inside its own edges (vpUiBlurRect, uv; +-1e4 where an edge is the
         * viewport's), so the edges of the shrinking layers leave no straight seams. */
        "vec4 vpZoomBlur(highp sampler2D image,highp vec2 uv){\n"
        " highp vec2 size=vec2(textureSize(image,0)),d=vpUiBlur.xy*uv+vpUiBlur.zw,dx=dFdx(uv)*size,dy=dFdy(uv)*size;\n"
        " highp float base=0.5*log2(max(max(dot(dx,dx),dot(dy,dy)),1e-8)),len=length(d*size);\n"
        " highp vec2 e=min(uv-vpUiBlurRect.xy,vpUiBlurRect.zw-uv)/max(abs(d),1.0/size);float f=clamp(min(e.x,e.y),0.0,1.0);\n"
        " vec4 sum=vec4(0.0);\n"
        " if(len<2.0)sum=textureLod(image,uv,base);\n"
        " else{int n=int(clamp(ceil(len/64.0),2.0,6.0));highp float lod=max(base,log2(len/float(n)));\n"
        "  for(int i=0;i<6;++i){if(i>=n)break;sum+=textureLod(image,uv+d*((float(i)+0.5)/float(n)-0.5),lod);}\n"
        "  sum/=float(n);}\n"
        " sum.a*=f;return sum;}\n"
        "vec4 vpTexture(highp sampler2D image,highp vec2 uv){\n"
        " if(vpUiFilter<0||vpUiFilter==1)return texture(image,uv);\n"
        " if(vpUiFilter==4)return vpZoomBlur(image,uv);\n"
        " vec2 size=vec2(textureSize(image,0));\n"
        " if(vpUiFilter==0)return texture(image,(floor(uv*size)+.5)/size);\n"
        " if(vpUiFilter==2)return vpCubicSample(image,uv);\n"
        " vec4 c=vpEasu(image,uv*size);c.rgb=c.a>0.00001?clamp(c.rgb/c.a,0.0,1.0):vec3(0.0);return c;}\n"
        "vec4 vpTexture(highp sampler2D image,highp vec2 uv,float bias){return vpUiFilter<0?texture(image,uv,bias):vpTexture(image,uv);}\n"
        "vec4 vpTexture(highp samplerCube image,highp vec3 uv){return texture(image,uv);}\n"
        "vec4 vpTexture(highp samplerCube image,highp vec3 uv,float bias){return texture(image,uv,bias);}\n"
        "vec4 vpTexture(highp sampler3D image,highp vec3 uv){return texture(image,uv);}\n"
        "vec4 vpTexture(highp sampler3D image,highp vec3 uv,float bias){return texture(image,uv,bias);}\n";
    size_t capacity = strlen(source) * 2 + strlen(macros) + strlen(d3d_cubic_glsl) +
                      strlen(fsr1_easu_glsl) + strlen(replacement) + strlen(samples) + 1;
    char *out = (char *)malloc(capacity), *w = out;
    if (!out) return NULL;
    size_t head = (size_t)(main - source), easu_head = (size_t)(at - fsr1_easu_glsl);
    memcpy(w, source, head); w += head;
    w += sprintf(w, "%s%s%.*s%s%s%s", macros, d3d_cubic_glsl, (int)easu_head, fsr1_easu_glsl,
                 replacement, at + strlen(signature), samples);
    for (const char *p = main; *p;) {
        /* MojoShader's GLES 3 profile keeps texture2D( in main and #defines it to texture. */
        if (!strncmp(p, "texture2D(", 10)) { memcpy(w, "vpTexture(", 10); w += 10; p += 10; }
        else if (!strncmp(p, "texture(", 8)) { memcpy(w, "vpTexture(", 10); w += 10; p += 8; }
        else *w++ = *p++;
    }
    *w = 0;
    return out;
}
#endif
