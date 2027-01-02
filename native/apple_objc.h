// Subset of the Apple arm64 Objective-C runtime and Foundation ABI shared
// by the SDK-independent foreign archives. Each entry owns its own pool.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef void *id;
typedef void *Class;
typedef void *SEL;
typedef void (*IMP)(void);
typedef signed char BOOL;
typedef double CGFloat;

typedef struct { CGFloat x; CGFloat y; } CGPoint;
typedef struct { CGFloat width; CGFloat height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;

// objc
extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern Class objc_allocateClassPair(Class superclass, const char *name, size_t extraBytes);
extern void objc_registerClassPair(Class cls);
extern BOOL class_addMethod(Class cls, SEL name, IMP imp, const char *types);
extern BOOL class_addProtocol(Class cls, void *protocol);
extern void *objc_getProtocol(const char *name);
extern id objc_msgSend(id self, SEL op, ...);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

// Helper typed msgSend casts (arm64 ABI requires exact signature casts for objc_msgSend!)
#define MSG0(ret, obj, sel) ((ret (*)(id, SEL))(void *)objc_msgSend)((obj), (sel))
#define MSG1(ret, obj, sel, t1, a1) ((ret (*)(id, SEL, t1))(void *)objc_msgSend)((obj), (sel), (a1))
#define MSG2(ret, obj, sel, t1, a1, t2, a2) ((ret (*)(id, SEL, t1, t2))(void *)objc_msgSend)((obj), (sel), (a1), (a2))
#define MSG3(ret, obj, sel, t1, a1, t2, a2, t3, a3) ((ret (*)(id, SEL, t1, t2, t3))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3))
#define MSG4(ret, obj, sel, t1, a1, t2, a2, t3, a3, t4, a4) ((ret (*)(id, SEL, t1, t2, t3, t4))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3), (a4))
#define MSG5(ret, obj, sel, t1, a1, t2, a2, t3, a3, t4, a4, t5, a5) ((ret (*)(id, SEL, t1, t2, t3, t4, t5))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3), (a4), (a5))

static inline id make_nsstring(const uint8_t *ptr, uint64_t len) {
    Class ns_str = objc_getClass("NSString");
    id alloc = MSG0(id, ns_str, sel_registerName("alloc"));
    return MSG3(id, alloc, sel_registerName("initWithBytes:length:encoding:"),
                const void *, ptr, size_t, (size_t)len, uint64_t, 4ull /* NSUTF8StringEncoding */);
}

// For compile-time selector names.
#define SEND0(r, o, s) MSG0(r, (o), sel_registerName(s))
#define SEND1(r, o, s, t, a) MSG1(r, (o), sel_registerName(s), t, (a))
#define SEND2(r, o, s, t, a, u, b) MSG2(r, (o), sel_registerName(s), t, (a), u, (b))
#define SEND3(r, o, s, t, a, u, b, v, c) MSG3(r, (o), sel_registerName(s), t, (a), u, (b), v, (c))

static inline id ns(const char *s) {
    return MSG1(id, (id)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), const char *, s);
}
