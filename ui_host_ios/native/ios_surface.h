#pragma once

#import <UIKit/UIKit.h>
#include <stdbool.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

typedef void (^HuiIOSTransactionBlock)(void);
typedef void (^HuiIOSFailureBlock)(void);
typedef void (^HuiIOSFrameShownBlock)(uint64_t seq);

// UIKit/Metal window adapter for Hirsel UI's shared Metal renderer.
// Note: live video-frame mapping (hui_metal_map_frame / hui_metal_unmap_frame) is not
// supported through HuiIOSSurfaceView yet; the adapter owns the HuiMetal lifecycle.
@interface HuiIOSSurfaceView : UIView

@property (nonatomic, readonly) CAMetalLayer *metalLayer;
@property (nonatomic, readonly) uint32_t drawableWidthPx;
@property (nonatomic, readonly) uint32_t drawableHeightPx;
@property (nonatomic, readonly) CGFloat displayScale;
@property (nonatomic, readonly) BOOL isAttached;
@property (nonatomic, readonly) BOOL isBackgrounded;

// Called once on the main thread when a persistent GPU failure cannot be recovered
// by creating one replacement renderer. Cleared once when the scene next returns
// from the background.
@property (nonatomic, copy, nullable) HuiIOSFailureBlock onFailure;

// Optional notification on the main thread after a frame is shown.
@property (nonatomic, copy, nullable) HuiIOSFrameShownBlock onFrameShown;

// Initialize with optional precompiled metallib bytes (copied if non-empty; NULL uses embedded source).
- (instancetype)initWithFrame:(CGRect)frame
                     metallib:(nullable const uint8_t *)metallib
                  metallibLen:(uint64_t)metallibLen NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithFrame:(CGRect)frame;
- (nullable instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;

// Scene lifecycle hooks (call from UIWindowSceneDelegate on the main thread).
- (void)sceneWillResignActive;
- (void)sceneDidEnterBackground;
- (void)sceneWillEnterForeground;
- (void)sceneDidBecomeActive;

// Enable presentsWithTransaction only while a native UIKit view must move in step with our drawing.
- (void)setTransactionSyncEnabled:(BOOL)enabled;

// Producer hand-over (thread-safe, never blocks waiting for drawing; latest frame wins).
// Pass outlines/images only when they change or grow (NULL / 0 keeps existing stores).
- (uint64_t)postInstances:(const uint32_t *)instances
             instanceWords:(uint64_t)instanceWords
                  outlines:(nullable const uint32_t *)outlines
              outlineWords:(uint64_t)outlineWords
                    images:(nullable const uint32_t *)images
                imageWords:(uint64_t)imageWords
             imagesReplaced:(BOOL)imagesReplaced
                  viewportW:(float)viewportW
                  viewportH:(float)viewportH
                      scale:(float)scale
                     bgRGBA:(uint32_t)bgRGBA;

// Producer hand-over paired with a UIKit mutation block.
// Rule: a frame's block runs on the main thread exactly once, when that frame is first shown
// (inside the CATransaction alongside [drawable present] when transaction sync is enabled,
// or on the main thread when submitted with transaction sync off), unless a newer posted
// frame replaces it before it is shown. Because a replaced frame's block is dropped,
// transactionCommit blocks must set absolute UIKit positions/state rather than deltas.
- (uint64_t)postInstances:(const uint32_t *)instances
             instanceWords:(uint64_t)instanceWords
                  outlines:(nullable const uint32_t *)outlines
              outlineWords:(uint64_t)outlineWords
                    images:(nullable const uint32_t *)images
                imageWords:(uint64_t)imageWords
             imagesReplaced:(BOOL)imagesReplaced
                  viewportW:(float)viewportW
                  viewportH:(float)viewportH
                      scale:(float)scale
                     bgRGBA:(uint32_t)bgRGBA
         transactionCommit:(nullable HuiIOSTransactionBlock)transactionCommit;

// For callers already inside a UIKit-owned CATransaction (such as UIScrollViewDelegate.scrollViewDidScroll:),
// renders on the render thread and presents this frame's scheduled drawable synchronously in the
// current transaction. Returns YES only if this frame's own drawable was presented.
- (BOOL)presentSynchronouslyInCurrentTransactionWithInstances:(const uint32_t *)instances
                                                instanceWords:(uint64_t)instanceWords
                                                    viewportW:(float)viewportW
                                                    viewportH:(float)viewportH
                                                        scale:(float)scale
                                                       bgRGBA:(uint32_t)bgRGBA;

// Explicit teardown (also called in dealloc). Stops display link, joins render thread, releases drawables.
- (void)invalidate;

@end

NS_ASSUME_NONNULL_END
