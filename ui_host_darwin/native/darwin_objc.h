#pragma once
#include "../../native/apple_objc.h"

static inline BOOL instance_of(id obj, const char *name) {
    return SEND1(BOOL, obj, "isKindOfClass:", Class, objc_getClass(name));
}

// Import a class from a framework or bundle library, which the archive's
// manifest row must name. The message also realizes the class for use as a superclass.
#define FRAMEWORK_CLASS(name) __extension__({ \
    extern char framework_class_##name[] __asm__("_OBJC_CLASS_$_" #name); \
    SEND0(Class, framework_class_##name, "class"); \
})

// Use Foundation's class resolver for Foundation-only archives. Linking
// this symbol also loads Foundation when no AppKit archive is present.
extern Class NSClassFromString(id name);
static inline Class foundation_class(const char *name) {
    id text = SEND1(id, objc_getClass("NSString"), "stringWithUTF8String:", const char *, name);
    return NSClassFromString(text);
}

static inline id app_bundle(void) {
    id bundle = SEND0(id, foundation_class("NSBundle"), "mainBundle");
    id path = SEND0(id, bundle, "bundlePath");
    id ext = SEND0(id, path, "pathExtension");
    const char *s = SEND0(const char *, ext, "UTF8String");
    return s && s[0] == 'a' && s[1] == 'p' && s[2] == 'p' && !s[3] ? bundle : NULL;
}

static inline id auto_nsstring(const uint8_t *ptr, uint64_t len) {
    id str = make_nsstring(ptr, len);
    if (!str) str = make_nsstring((const uint8_t *)"", 0u);
    return str ? MSG0(id, str, sel_registerName("autorelease")) : NULL;
}

static inline id array_of(id value) {
    return MSG1(id, (id)objc_getClass("NSArray"), sel_registerName("arrayWithObject:"), id, value);
}

static inline id array_at(id a, uint64_t i) {
    return MSG1(id, a, sel_registerName("objectAtIndex:"), uint64_t, i);
}

static inline id data_of(const void *src, uint64_t n) {
    return MSG2(id, (id)objc_getClass("NSData"), sel_registerName("dataWithBytes:length:"), const void *, src, uint64_t, n);
}

// A shared check for outward web links, WebKit and AVFoundation. Keep
// credentials and file URLs out of APIs that expect web addresses.
static inline BOOL web_url(id url, BOOL allow_http) {
    id scheme = SEND0(id, SEND0(id, url, "scheme"), "lowercaseString");
    if (!SEND1(BOOL, scheme, "isEqualToString:", id, ns("https")) &&
        !(allow_http && SEND1(BOOL, scheme, "isEqualToString:", id, ns("http")))) return 0;
    return SEND0(uint64_t, SEND0(id, url, "host"), "length") &&
           !SEND0(id, url, "user") && !SEND0(id, url, "password");
}
