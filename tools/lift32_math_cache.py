"""HoMM5 cache adapter: exact generator substitutions and literal helper bodies.

Cache payload/depth is private; CW/SW/TW/TOP bias remain machine globals.
Every scoped x87 lowering exports payload/depth, runs the shared canonical
helper, then imports the result. Integer lowerings never depend on the cache.
"""
OLD_HELPERS = '/* H5_FPU_CACHE_HELPERS: only the sampled call-free particle math block. */\ntypedef struct {\n    double st[8];\n    int64_t i64[8];\n    int top;\n} h5_fpu_cache;\nstatic inline void h5_fpu_cache_push(h5_fpu_cache *f, double value) {\n    f->st[7] = f->st[6]; f->i64[7] = f->i64[6];\n    f->st[6] = f->st[5]; f->i64[6] = f->i64[5];\n    f->st[5] = f->st[4]; f->i64[5] = f->i64[4];\n    f->st[4] = f->st[3]; f->i64[4] = f->i64[3];\n    f->st[3] = f->st[2]; f->i64[3] = f->i64[2];\n    f->st[2] = f->st[1]; f->i64[2] = f->i64[1];\n    f->st[1] = f->st[0]; f->i64[1] = f->i64[0];\n    f->st[0] = value; f->i64[0] = 0; ++f->top;\n}\nstatic inline double h5_fpu_cache_pop(h5_fpu_cache *f) {\n    double value = f->st[0];\n    f->st[0] = f->st[1]; f->i64[0] = f->i64[1];\n    f->st[1] = f->st[2]; f->i64[1] = f->i64[2];\n    f->st[2] = f->st[3]; f->i64[2] = f->i64[3];\n    f->st[3] = f->st[4]; f->i64[3] = f->i64[4];\n    f->st[4] = f->st[5]; f->i64[4] = f->i64[5];\n    f->st[5] = f->st[6]; f->i64[5] = f->i64[6];\n    f->st[6] = f->st[7]; f->i64[6] = f->i64[7];\n    f->st[7] = 0.0; f->i64[7] = 0; --f->top;\n    return value;\n}\nstatic inline void h5_fpu_cache_xch(h5_fpu_cache *f, int i) {\n    double value = f->st[0]; f->st[0] = f->st[i]; f->st[i] = value;\n    int64_t shadow = f->i64[0]; f->i64[0] = f->i64[i]; f->i64[i] = shadow;\n}\n\n'
NEW_HELPERS = '/* H5_FPU_CACHE_HELPERS: only the sampled call-free particle math block. */\ntypedef struct {\n    double st[8];\n    int64_t i64[8];\n    int top;\n} h5_fpu_cache;\nstatic inline void h5_fpu_cache_push(h5_fpu_cache *f, double value) {\n    f->st[7] = f->st[6]; f->i64[7] = f->i64[6];\n    f->st[6] = f->st[5]; f->i64[6] = f->i64[5];\n    f->st[5] = f->st[4]; f->i64[5] = f->i64[4];\n    f->st[4] = f->st[3]; f->i64[4] = f->i64[3];\n    f->st[3] = f->st[2]; f->i64[3] = f->i64[2];\n    f->st[2] = f->st[1]; f->i64[2] = f->i64[1];\n    f->st[1] = f->st[0]; f->i64[1] = f->i64[0];\n    f->st[0] = value; f->i64[0] = 0; ++f->top;\n    lift32_stack_push_tag(&f->top);\n}\nstatic inline double h5_fpu_cache_pop(h5_fpu_cache *f) {\n    double value = f->st[0];\n    int64_t shadow=f->i64[0];\n    unsigned empty=lift32_stack_pop_tag(&f->top);\n    f->st[0] = f->st[1]; f->i64[0] = f->i64[1];\n    f->st[1] = f->st[2]; f->i64[1] = f->i64[2];\n    f->st[2] = f->st[3]; f->i64[2] = f->i64[3];\n    f->st[3] = f->st[4]; f->i64[3] = f->i64[4];\n    f->st[4] = f->st[5]; f->i64[4] = f->i64[5];\n    f->st[5] = f->st[6]; f->i64[5] = f->i64[6];\n    f->st[6] = f->st[7]; f->i64[6] = f->i64[7];\n    f->st[7] = value; f->i64[7] = shadow; --f->top;\n    if(empty) ++f->top;\n    return value;\n}\nstatic inline void h5_fpu_cache_xch(h5_fpu_cache *f, int i) {\n    double value = f->st[0]; f->st[0] = f->st[i]; f->st[i] = value;\n    int64_t shadow = f->i64[0]; f->i64[0] = f->i64[i]; f->i64[i] = shadow;\n    /* Match fp_xch: logical slots swap, physical tags stay put, C1 clears. */\n    lift32_clear_c1();\n}\n\n'
SPILL = 'memcpy(g_st, _h5_fp.st, sizeof _h5_fp.st); memcpy(g_st_i64, _h5_fp.i64, sizeof _h5_fp.i64); g_fp_top = _h5_fp.top;'
RELOAD = 'memcpy(_h5_fp.st, g_st, sizeof _h5_fp.st); memcpy(_h5_fp.i64, g_st_i64, sizeof _h5_fp.i64); _h5_fp.top = g_fp_top;'

def cached(code):
    return (code.replace('_st[', '_h5_fp.st[').replace('g_st_i64[', '_h5_fp.i64[')
            .replace('fp_push(', 'h5_fpu_cache_push(&_h5_fp, ')
            .replace('fp_pop()', 'h5_fpu_cache_pop(&_h5_fp)')
            .replace('fp_xch(', 'h5_fpu_cache_xch(&_h5_fp, '))

def wrapped(code):
    # fpu_cache._encode_cache_operations brackets the spilled op with a barrier.
    # Without it, clang -O2 keeps a different NaN payload than static g_st.
    bar = '__asm__ __volatile__("" ::: "memory");'
    return '{ /* H5_LF_CANONICAL */ '+SPILL+' '+bar+' '+code+' '+bar+' '+RELOAD+' }'

def cache_ranges(clean, tokens):
    stack=[False];ranges=[];begin=None;ts=tokens(clean)
    for i,t in enumerate(ts):
        value=t[0]
        if value=='{':stack.append(stack[-1])
        elif value=='}':
            if len(stack)==1:raise ValueError('unbalanced cache scope')
            stack.pop()
        elif value=='h5_fpu_cache' and [x[0] for x in ts[i:i+3]]==['h5_fpu_cache','_h5_fp',';']:
            stack[-1]=True
        active=stack[-1]
        if active and begin is None:begin=t.end()
        if not active and begin is not None:ranges.append((begin,t.start()));begin=None
    if begin is not None:raise ValueError('unterminated cache scope')
    return ranges

def repair_helpers(text):
    old=OLD_HELPERS.replace('\n','\r\n') if '\r\n' in text else OLD_HELPERS
    new=NEW_HELPERS.replace('\n','\r\n') if '\r\n' in text else NEW_HELPERS
    n=text.count(old)
    if 'static inline void h5_fpu_cache_push(' in text and not n and new not in text:
        # The installed helpers are fpu_cache.HELPERS: fxch clears C1 and leaves
        # physical tags in place, which is what fp_xch does. That text is current.
        from fpu_cache import HELPERS
        installed=HELPERS.replace('\n','\r\n') if '\r\n' in text else HELPERS
        if installed in text:
            return text,0
        raise ValueError('unknown h5_fpu_cache helper definition')
    return text.replace(old,new),n
