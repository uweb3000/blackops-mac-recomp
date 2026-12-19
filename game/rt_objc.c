// Objective-C bridge: messages the guest sends to Foundation objects are forwarded to the real Foundation classes.
//
// The framework's objc.c fakes Cocoa objects one selector at a time. Black Ops' Aspyr layer uses
// several hundred Foundation selectors (paths, NSFileManager, NSString, NSArray, NSDictionary...), so instead this file
// calls the host's real implementation: the guest's object handles are the framework's CF handles (Foundation
// objects are toll-free bridged to CF, and CFRetain/CFRelease work on any NSObject), the arguments are converted
// according to the method's type encoding and the call goes through libffi.
//
// 32-bit guest vs. 64-bit host ABI:
//   - NSInteger/NSUInteger are 32-bit in the guest: q/Q arguments take one guest word, q/Q results are returned in
//     edx:eax (so -longLongValue works too) and NSNotFound is mapped to the 32-bit NSNotFound.
//   - NSRange arguments take two guest words and NSRange results come back in edx:eax (i386 small-struct return).
//   - float/double results go on the x87 stack (objc_msgSend_fpret).
// Not handled (the caller then stops with "[objc] unimplemented"): blocks, other structs, variadic selectors.
//
// Path redirection: the game keeps its configuration and saves in ~/Library/Application Support/Call of Duty Black Ops.
// So that the port never touches the original game's files, any path string returned from Foundation that lies inside
// that folder is rewritten to ~/Library/Application Support/<rt32_game.support_dir>.
#include "rt.h"
#include "tables.h"
#include "game32.h"
#include <objc/runtime.h>
#include <objc/message.h>
#include <ffi/ffi.h>
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t cf_export_handle(const void *o);
const void *cf_export_obj(uint32_t h);
int cf_is_handle(uint32_t h);
const char *host_resources_dir(void);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

#define OBJ_MAGIC 0x4F424A46u // the framework's fake objects ('OBJF')
#define ORIG_SUPPORT_NAME "Call of Duty Black Ops"

enum { K_BAD, K_VOID, K_OBJ, K_CLASS, K_SEL, K_CSTR, K_PTR, K_OUTOBJ, K_I8, K_U8, K_I16, K_U16, K_I32, K_U32,
       K_I64, K_U64, K_F, K_D, K_RANGE };

typedef struct { uint64_t location, length; } HRange;

static ffi_type *range_elems[3] = { &ffi_type_uint64, &ffi_type_uint64, NULL };
static ffi_type ffi_type_range = { 0, 0, FFI_TYPE_STRUCT, range_elems };

static const char *skip_qual(const char *t) {
    while (*t && strchr("rnNoORVA", *t))
        t++;
    return t;
}

static const char *skip_type(const char *t) {
    t = skip_qual(t);
    switch (*t) {
    case '{': case '(': case '[': {
        char open = *t, close = open == '{' ? '}' : open == '(' ? ')' : ']';
        int depth = 0;
        do {
            if (*t == open) depth++;
            else if (*t == close) depth--;
            t++;
        } while (depth && *t);
        return t;
    }
    case '^':
        return skip_type(t + 1);
    case '@':
        t++;
        if (*t == '?') return t + 1;
        if (*t == '"') {
            t++;
            while (*t && *t != '"') t++;
            if (*t) t++;
        }
        return t;
    case 'b':
        t++;
        while (isdigit((unsigned char)*t)) t++;
        return t;
    default:
        return *t ? t + 1 : t;
    }
}

static const char *skip_offset(const char *t) {
    while (*t == '-' || isdigit((unsigned char)*t))
        t++;
    return t;
}

static int classify(const char *t) {
    t = skip_qual(t);
    switch (*t) {
    case 'v': return K_VOID;
    case '@': return t[1] == '?' ? K_BAD : K_OBJ;
    case '#': return K_CLASS;
    case ':': return K_SEL;
    case '*': return K_CSTR;
    case '^': return t[1] == '@' ? K_OUTOBJ : K_PTR;
    case 'c': return K_I8;
    case 'C': case 'B': return K_U8;
    case 's': return K_I16;
    case 'S': return K_U16;
    case 'i': return K_I32;
    case 'I': return K_U32;
    case 'l': case 'q': return K_I64;
    case 'L': case 'Q': return K_U64;
    case 'f': return K_F;
    case 'd': return K_D;
    case '{': return !strncmp(t, "{_NSRange=", 10) ? K_RANGE : K_BAD;
    default: return K_BAD;
    }
}

static ffi_type *ffi_for(int k) {
    switch (k) {
    case K_VOID: return &ffi_type_void;
    case K_I8: return &ffi_type_sint8;
    case K_U8: return &ffi_type_uint8;
    case K_I16: return &ffi_type_sint16;
    case K_U16: return &ffi_type_uint16;
    case K_I32: return &ffi_type_sint32;
    case K_U32: return &ffi_type_uint32;
    case K_I64: return &ffi_type_sint64;
    case K_U64: return &ffi_type_uint64;
    case K_F: return &ffi_type_float;
    case K_D: return &ffi_type_double;
    case K_RANGE: return &ffi_type_range;
    default: return &ffi_type_pointer;
    }
}

static int looks_like_class_name(uint32_t r) {
    if (r < 0x1000 || r >= 0xF0000000u) return 0;
    const char *s = (const char *)G2H(r);
    size_t n = 0;
    if (!isupper((unsigned char)s[0])) return 0;
    while (s[n] && n < 64) {
        if (!isalnum((unsigned char)s[n]) && s[n] != '_') return 0;
        n++;
    }
    return n > 1 && n < 64 && s[n] == 0;
}

// guest object value -> host object; 0 when it cannot be expressed (a fake object, an unknown pointer)
static int guest_to_obj(uint32_t v, id *out) {
    *out = nil;
    if (!v) return 1;
    if (cf_is_handle(v)) {
        *out = (id)cf_export_obj(v);
        return *out != nil;
    }
    if (rd32(v) == OBJ_MAGIC) return 0;
    if (looks_like_class_name(v)) {
        Class k = objc_getClass((const char *)G2H(v));
        if (k) {
            *out = (id)k;
            return 1;
        }
        return 0;
    }
    *out = (id)cf_export_obj(v); // compile-time CFSTR constants
    return *out != nil;
}

static const char *support_dir(void) {
    static char d[1024];
    if (!d[0]) {
        const char *h = getenv("HOME");
        snprintf(d, sizeof d, "%s/Library/Application Support", h ? h : "");
    }
    return d;
}

// path strings into the original game's support folder are pointed at the port's own folder
static id redirect_path(id s) {
    if (!s || CFGetTypeID((CFTypeRef)s) != CFStringGetTypeID()) return s;
    char p[2048], orig[1200];
    if (!CFStringGetCString((CFStringRef)s, p, sizeof p, kCFStringEncodingUTF8)) return s;
    snprintf(orig, sizeof orig, "%s/%s", support_dir(), ORIG_SUPPORT_NAME);
    size_t n = strlen(orig);
    if (strncmp(p, orig, n) || (p[n] && p[n] != '/')) return s;
    char q[2048];
    snprintf(q, sizeof q, "%s/%s%s", support_dir(), rt32_game.support_dir ? rt32_game.support_dir : "recomp32", p + n);
    static int logged;
    if (!logged++) fprintf(stderr, "[objc] path redirected: %s -> %s\n", p, q);
    return (id)CFAutorelease(CFStringCreateWithCString(NULL, q, kCFStringEncodingUTF8));
}

static uint32_t obj_to_guest(id r) {
    if (!r) return 0;
    if (object_isClass(r)) return gstrdup(class_getName((Class)r));
    r = redirect_path(r);
    return cf_export_handle(CFRetain((CFTypeRef)r));
}

// ---- autorelease pools ----
// Objects returned by non-owning methods (+stringWithUTF8String:, -uppercaseString...) are autoreleased in Cocoa:
// the guest never releases them. Each bridged result is a handle holding one reference, so value objects returned
// that way (and handles the guest sends -autorelease) are released when the guest drains its NSAutoreleasePool.
// Singletons (NSFileManager, NSBundle...) are not tracked: guest code may keep them without retaining.
void cf_export_release(uint32_t h);
static _Thread_local uint32_t *pool_items;
static _Thread_local int pool_n, pool_cap, pool_depth;
static _Thread_local int pool_marks[256];
void rt_objc_pool_push(void) {
    if (pool_depth < 256) pool_marks[pool_depth] = pool_n;
    pool_depth++;
}
// A handle must outlive the pool while something else (an NSDictionary the guest stored it in, say) still holds
// the object: the guest may go on using the handle, as Cocoa code may use the object. Such handles are parked and
// released at a later drain once the handle is the object's only owner. Tagged-pointer objects are immortal and
// their handles are shared (one per value), so they are simply kept.
static _Thread_local uint32_t *parked;
static _Thread_local int parked_n, parked_cap;
static void drop_or_park(uint32_t h) {
    CFTypeRef o = cf_export_obj(h);
    if (!o || ((uintptr_t)o >> 63)) return;
    if (CFGetRetainCount(o) > 1) {
        if (parked_n == parked_cap) {
            parked_cap = parked_cap ? parked_cap * 2 : 256;
            parked = realloc(parked, (size_t)parked_cap * sizeof *parked);
        }
        parked[parked_n++] = h;
        return;
    }
    cf_export_release(h);
}
void rt_objc_pool_pop(void) {
    if (!pool_depth) return;
    pool_depth--;
    int m = pool_depth < 256 ? pool_marks[pool_depth] : pool_n;
    int k = 0;
    for (int i = 0; i < parked_n; i++) { // parked handles whose object has no other owner any more
        CFTypeRef o = cf_export_obj(parked[i]);
        if (o && CFGetRetainCount(o) == 1) cf_export_release(parked[i]);
        else if (o) parked[k++] = parked[i];
    }
    parked_n = k;
    while (pool_n > m) drop_or_park(pool_items[--pool_n]);
}
void rt_objc_autorelease(uint32_t h) {
    if (!pool_depth || !h) return; // no pool: leaks, as Cocoa would
    if (pool_n == pool_cap) {
        pool_cap = pool_cap ? pool_cap * 2 : 256;
        pool_items = realloc(pool_items, (size_t)pool_cap * sizeof *pool_items);
    }
    pool_items[pool_n++] = h;
}
static int owning_selector(const char *sel) { // Cocoa naming rules: the caller owns the result
    return !strncmp(sel, "alloc", 5) || !strncmp(sel, "new", 3) || !strncmp(sel, "copy", 4) ||
           !strncmp(sel, "mutableCopy", 11) || !strncmp(sel, "init", 4) || !strcmp(sel, "retain");
}
static int value_object(id o) {
    CFTypeID t = CFGetTypeID((CFTypeRef)o);
    return t == CFStringGetTypeID() || t == CFDataGetTypeID() || t == CFArrayGetTypeID() ||
           t == CFDictionaryGetTypeID() || t == CFNumberGetTypeID() || t == CFDateGetTypeID() ||
           t == CFSetGetTypeID() || t == CFURLGetTypeID() || t == CFBooleanGetTypeID();
}

// special cases that must not reach the host as-is
static int special(CPU *c, id recv, int is_class, const char *cls, const char *sel) {
    (void)recv;
    if (is_class && !strcmp(cls, "NSBundle") && !strcmp(sel, "mainBundle")) { // the game's bundle, not the host's
        static uint32_t h;
        if (!h) {
            char p[2048];
            snprintf(p, sizeof p, "%s", host_resources_dir());
            char *q = strstr(p, "/Contents/Resources");
            if (q) *q = 0;
            CFStringRef s = CFStringCreateWithCString(NULL, p, kCFStringEncodingUTF8);
            id b = ((id(*)(id, SEL, id))objc_msgSend)((id)objc_getClass("NSBundle"), sel_registerName("bundleWithPath:"), (id)s);
            CFRelease(s);
            h = obj_to_guest(b);
        }
        c->eax = h;
        return 1;
    }
    return 0;
}

int rt_objc_bridge(CPU *c, uint32_t self, int is_class, const char *cls, const char *sel) {
    id recv;
    if (is_class) {
        recv = (id)objc_getClass(cls);
        if (!recv) return 0;
    } else if (!guest_to_obj(self, &recv) || !recv) {
        return 0;
    }
    const char *cname = is_class ? cls : object_getClassName(recv);
    if (special(c, recv, is_class, cname, sel)) return 1;

    SEL s = sel_registerName(sel);
    Method meth = is_class ? class_getClassMethod((Class)recv, s) : class_getInstanceMethod(object_getClass(recv), s);
    if (!meth) {
        fprintf(stderr, "[objc] host class %s does not respond to %s\n", cname, sel);
        return 0;
    }
    const char *enc = method_getTypeEncoding(meth);
    if (!enc) return 0;

    // parse: return type, then self and _cmd, then the arguments
    enum { MAXA = 12 };
    int kinds[MAXA];
    const char *t = enc;
    int rk = classify(t);
    t = skip_offset(skip_type(t));
    t = skip_offset(skip_type(t)); // self
    t = skip_offset(skip_type(t)); // _cmd
    int na = 0;
    while (*t) {
        if (na >= MAXA) return 0;
        kinds[na++] = classify(t);
        t = skip_offset(skip_type(t));
    }
    if (rk == K_BAD || rk == K_PTR) {
        fprintf(stderr, "[objc] bridge: unsupported return type '%s' for %s\n", enc, sel);
        return 0;
    }

    ffi_type *types[MAXA + 2];
    void *values[MAXA + 2];
    union { uint64_t q; double d; float f; void *p; HRange r; uint8_t b[16]; } argv[MAXA], ret;
    id outobj[MAXA];
    uint32_t outp[MAXA];
    SEL selarg[MAXA];
    types[0] = &ffi_type_pointer;
    values[0] = &recv;
    types[1] = &ffi_type_pointer;
    values[1] = &s;
    int w = 2; // guest argument word (0 = self, 1 = _cmd)
    for (int i = 0; i < na; i++) {
        int k = kinds[i];
        uint32_t v = (uint32_t)ARG(w++);
        memset(&argv[i], 0, sizeof argv[i]);
        switch (k) {
        case K_OBJ: case K_CLASS: {
            id o;
            if (!guest_to_obj(v, &o)) {
                fprintf(stderr, "[objc] bridge: argument %d of %s is not a host object (0x%x)\n", i, sel, v);
                return 0;
            }
            argv[i].p = (void *)o;
            break;
        }
        case K_SEL:
            selarg[i] = v ? sel_registerName((const char *)G2H(v)) : NULL;
            argv[i].p = (void *)selarg[i];
            break;
        case K_CSTR: case K_PTR:
            argv[i].p = v ? G2H(v) : NULL;
            break;
        case K_OUTOBJ:
            outobj[i] = nil;
            outp[i] = v;
            argv[i].p = v ? (void *)&outobj[i] : NULL;
            break;
        case K_I8: { int8_t x = (int8_t)v; memcpy(&argv[i], &x, 1); break; }
        case K_U8: { uint8_t x = (uint8_t)v; memcpy(&argv[i], &x, 1); break; }
        case K_I16: { int16_t x = (int16_t)v; memcpy(&argv[i], &x, 2); break; }
        case K_U16: { uint16_t x = (uint16_t)v; memcpy(&argv[i], &x, 2); break; }
        case K_I32: case K_U32: memcpy(&argv[i], &v, 4); break;
        case K_I64: argv[i].q = (uint64_t)(int64_t)(int32_t)v; break; // NSInteger
        case K_U64: argv[i].q = v; break;                            // NSUInteger
        case K_F: memcpy(&argv[i].f, &v, 4); break;
        case K_D: {
            uint64_t q = v | ((uint64_t)(uint32_t)ARG(w++) << 32);
            memcpy(&argv[i].d, &q, 8);
            break;
        }
        case K_RANGE:
            argv[i].r.location = v == 0x7fffffffu ? (uint64_t)INT64_MAX : v;
            argv[i].r.length = (uint32_t)ARG(w++);
            break;
        default:
            fprintf(stderr, "[objc] bridge: unsupported argument type in '%s' for %s\n", enc, sel);
            return 0;
        }
        types[i + 2] = ffi_for(k);
        values[i + 2] = &argv[i];
    }

    ffi_cif cif;
    if (ffi_prep_cif(&cif, FFI_DEFAULT_ABI, (unsigned)na + 2, ffi_for(rk), types) != FFI_OK) return 0;
    void *pool = objc_autoreleasePoolPush();
    memset(&ret, 0, sizeof ret);
    ffi_call(&cif, FFI_FN(objc_msgSend), &ret, values);

    for (int i = 0; i < na; i++) {
        if (kinds[i] == K_OUTOBJ) {
            if (outp[i]) wr32(outp[i], obj_to_guest(outobj[i]));
        }
    }
    switch (rk) {
    case K_VOID: break;
    case K_OBJ: case K_CLASS:
        c->eax = obj_to_guest((id)ret.p);
        if (c->eax && !object_isClass((id)ret.p) && !owning_selector(sel) && value_object((id)ret.p))
            rt_objc_autorelease(c->eax);
        break;
    case K_SEL: c->eax = ret.p ? gstrdup(sel_getName((SEL)ret.p)) : 0; break;
    case K_CSTR: c->eax = ret.p ? gstrdup((const char *)ret.p) : 0; break;
    case K_I8: c->eax = (uint32_t)(int32_t)(int8_t)ret.b[0]; break;
    case K_U8: c->eax = ret.b[0]; break;
    case K_I16: { int16_t x; memcpy(&x, &ret, 2); c->eax = (uint32_t)(int32_t)x; break; }
    case K_U16: { uint16_t x; memcpy(&x, &ret, 2); c->eax = x; break; }
    case K_I32: case K_U32: { uint32_t x; memcpy(&x, &ret, 4); c->eax = x; break; }
    case K_I64: case K_U64:
        if (ret.q == (uint64_t)INT64_MAX) { // NSNotFound
            c->eax = 0x7fffffffu;
            c->edx = 0;
        } else {
            c->eax = (uint32_t)ret.q;
            c->edx = (uint32_t)(ret.q >> 32);
        }
        break;
    case K_F: cpu_fpush(c, (double)ret.f); break;
    case K_D: cpu_fpush(c, ret.d); break;
    case K_RANGE:
        c->eax = ret.r.location == (uint64_t)INT64_MAX ? 0x7fffffffu : (uint32_t)ret.r.location;
        c->edx = (uint32_t)ret.r.length;
        break;
    }
    objc_autoreleasePoolPop(pool);
    return 1;
}
