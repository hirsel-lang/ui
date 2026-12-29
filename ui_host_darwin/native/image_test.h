// An in-memory JPEG tagged as rotated right. A horizontal pair of colors
// must become a vertical pair in the atlas and in Metal's readback.
#import <ImageIO/ImageIO.h>
#undef HIRSEL_ABI_TEXT
#include "hdari_abi.h"

#import <CoreImage/CoreImage.h>

// Read the emitted module matrix back with the platform's independent
// scanner. The test image has the four-square margin the UI must add.
static void qrTests(void) {
    NSData *message = [@"https://example.test/temporary/demo" dataUsingEncoding:NSUTF8StringEncoding];
    uint8_t modules[177 * 177];
    assert(hdari_qr(NULL, 1, modules, sizeof(modules)) == 0);
    assert(hdari_qr(message.bytes, 2049, modules, sizeof(modules)) == 0);
    assert(hdari_qr(message.bytes, message.length, modules, 441) == 0);
    uint32_t side = hdari_qr(message.bytes, message.length, modules, sizeof(modules));
    assert(side >= 21 && side <= 177 && side % 4 == 1);
    assert(modules[0] && modules[side - 1] && modules[(side - 1) * side]);
    size_t width = (side + 8) * 8;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = CGBitmapContextCreate(NULL, width, width, 8, 0, space, (CGBitmapInfo)kCGImageAlphaNone);
    CGColorSpaceRelease(space);
    assert(ctx);
    uint8_t *pixels = CGBitmapContextGetData(ctx);
    size_t stride = CGBitmapContextGetBytesPerRow(ctx);
    memset(pixels, 255, stride * width);
    for (size_t y = 0; y < side * 8; ++y) {
        for (size_t x = 0; x < side * 8; ++x) {
            pixels[(y + 32) * stride + x + 32] = modules[(y / 8) * side + x / 8] ? 0 : 255;
        }
    }
    CGImageRef qr = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    assert(qr);
    CIDetector *scanner = [CIDetector detectorOfType:CIDetectorTypeQRCode context:nil
                                            options:@{ CIDetectorAccuracy: CIDetectorAccuracyHigh }];
    NSArray *found = [scanner featuresInImage:[CIImage imageWithCGImage:qr]];
    CGImageRelease(qr);
    assert(found.count == 1);
    CIQRCodeFeature *code = found.firstObject;
    assert([code.messageString isEqualToString:@"https://example.test/temporary/demo"]);
}

static void imageTests(void) {
    qrTests();
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(NULL, 40, 24, 8, 160, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    assert(ctx);
    CGContextSetRGBFillColor(ctx, 1, 0, 0, 1);
    CGContextFillRect(ctx, CGRectMake(0, 0, 20, 24));
    CGContextSetRGBFillColor(ctx, 0, 0, 1, 1);
    CGContextFillRect(ctx, CGRectMake(20, 0, 20, 24));
    CGImageRef image = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef encoder = CGImageDestinationCreateWithData(
        (__bridge CFMutableDataRef)data, CFSTR("public.jpeg"), 1, NULL);
    assert(encoder && image);
    NSDictionary *meta = @{(__bridge NSString *)kCGImagePropertyOrientation: @6};
    CGImageDestinationAddImage(encoder, image, (__bridge CFDictionaryRef)meta);
    assert(CGImageDestinationFinalize(encoder));
    CFRelease(encoder);
    CGImageRelease(image);

    uint32_t dims[2], pixels[241] = {UINT32_MAX};
    assert(!hdari_decode(data.bytes, data.length, 4097, dims, 2));
    void *result = hdari_decode(data.bytes, data.length, 20, dims, 2);
    assert(result && dims[0] == 12 && dims[1] == 20);
    assert(!hdari_copy_pixels(result, 1, pixels, 240));
    assert(hdari_copy_pixels(result, 1, pixels, 241));
    assert(pixels[0] == UINT32_MAX);
    hdari_release_pixels(result);
    uint32_t top = pixels[1 + 12 * 3 + 6], bottom = pixels[1 + 12 * 16 + 6];
    assert((top & 255) > 240 && ((top >> 16) & 255) < 15);
    assert((bottom & 255) < 15 && ((bottom >> 16) & 255) > 240);

    // Check an update that cannot fit. It should leave the last frame
    // intact, including the image's non-zero atlas offset.
    void *renderer = hdarg_create(0, 12, 20, NULL, 0);
    assert(renderer && !hdarg_upload_images(renderer, pixels, 241, 0));
    assert(hdarg_upload_images(renderer, NULL, 1, 0) < 0);
    assert(hdarg_upload_images(renderer, pixels, UINT64_MAX, 0) < 0);
    assert(hdarg_upload_outlines(renderer, pixels, UINT64_MAX) < 0);
    union { uint32_t words[32]; float f[32]; } instance = {0};
    instance.f[2] = instance.f[26] = 12;
    instance.f[3] = instance.f[27] = 20;
    instance.f[8] = instance.f[9] = instance.f[10] = instance.f[11] = 1;
    instance.words[17] = 7; // KIND_IMAGE
    instance.f[22] = instance.f[23] = 1;
    instance.words[28] = 1;
    instance.words[29] = (20 << 16) | 12;
    uint8_t rgba[12 * 20 * 4];
    assert(hdarg_read_back(renderer, rgba, sizeof(rgba)) < 0);
    assert(!hdarg_submit_offscreen(renderer, instance.words, 32, 12, 20, 1, 0xff));
    assert(hdarg_read_back(renderer, rgba, sizeof(rgba) - 1) < 0);
    assert(!hdarg_read_back(renderer, rgba, sizeof(rgba)));
    assert(rgba[(12 * 3 + 6) * 4] > 240 && rgba[(12 * 16 + 6) * 4 + 2] > 240);
    assert(!hdarg_upload_images(renderer, NULL, 0, 0));

    // The same opaque underline covers different fractions of a pixel
    // on a normal and a Retina display. Check both edges over black.
    memset(&instance, 0, sizeof(instance));
    instance.f[0] = 1;
    instance.f[1] = 2.25f;
    instance.f[2] = 10;
    instance.f[3] = 1.25f;
    instance.f[8] = instance.f[11] = 1;
    instance.f[26] = 12;
    instance.f[27] = 20;
    instance.words[30] = 1; // FLAG_OPAQUE
    assert(!hdarg_submit_offscreen(renderer, instance.words, 32, 12, 20, 1, 0xff));
    assert(!hdarg_read_back(renderer, rgba, sizeof(rgba)));
    assert(rgba[(12 * 1 + 6) * 4] == 0 && rgba[(12 * 4 + 6) * 4] == 0);
    assert(abs((int)rgba[(12 * 2 + 6) * 4] - 191) <= 1);
    assert(abs((int)rgba[(12 * 3 + 6) * 4] - 128) <= 1);
    assert(!hdarg_submit_offscreen(renderer, instance.words, 32, 12, 20, 2, 0xff));
    assert(hdarg_submit_offscreen(renderer, instance.words, 32, 0, 20, 2, 0xff) < 0);
    assert(!hdarg_read_back(renderer, rgba, sizeof(rgba)));
    assert(abs((int)rgba[(12 * 4 + 6) * 4] - 128) <= 1);
    assert(rgba[(12 * 5 + 6) * 4] == 255 && rgba[(12 * 6 + 6) * 4] == 255);
    assert(rgba[(12 * 7 + 6) * 4] == 0);
    hdarg_destroy(renderer);
}
