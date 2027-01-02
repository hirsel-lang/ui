@import UIKit;
@import Metal;
@import QuartzCore;
#import "bridge.h"

static const CGFloat top = 154, pitch = 52;
static const NSUInteger rowCount = 200;

static NSArray<NSString *> *readFrame(NSString *dir, NSData *input) {
    uint8_t bytes[NOTES_FRAME_CAPACITY];
    size_t size = 0;
    int rc = notes_turn(dir.fileSystemRepresentation, input.bytes, input.length, bytes, &size);
    if (rc) { NSLog(@"notes_turn %d", rc); return nil; }
    NSMutableArray *titles = [NSMutableArray array];
    size_t i = 0;
    while (i + 4 <= size) {
        uint32_t len;
        memcpy(&len, bytes + i, 4);
        i += 4;
        if (len > size - i) return nil;
        NSString *s = [[NSString alloc] initWithBytes:bytes + i length:len encoding:NSUTF8StringEncoding];
        if (!s) return nil;
        [titles addObject:s];
        i += len;
    }
    return titles.count == rowCount && i == size ? [titles copy] : nil;
}

@interface Paper : UIView
@property id<MTLCommandQueue> queue;
@end

@implementation Paper
+ (Class)layerClass { return CAMetalLayer.class; }
- (instancetype)init {
    if ((self = [super init])) {
        CAMetalLayer *metal = (CAMetalLayer *)self.layer;
        metal.device = MTLCreateSystemDefaultDevice();
        metal.pixelFormat = MTLPixelFormatBGRA8Unorm;
        metal.framebufferOnly = NO;
        metal.presentsWithTransaction = YES;
        self.queue = [metal.device newCommandQueue];
        self.isAccessibilityElement = NO;
    }
    return self;
}
- (void)paint:(NSArray<NSString *> *)titles {
    NSUInteger w = ceil(self.bounds.size.width), h = ceil(self.bounds.size.height);
    if (!w || !h || !titles.count) return;
    CAMetalLayer *metal = (CAMetalLayer *)self.layer;
    metal.drawableSize = CGSizeMake(w, h);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    NSUInteger stride = ((w*4+255)/256)*256;
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, stride, space,
                                           (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!ctx) return;
    CGContextTranslateCTM(ctx, 0, h);
    CGContextScaleCTM(ctx, 1, -1);
    UIGraphicsPushContext(ctx);
    [[UIColor colorWithRed:.98 green:.976 blue:.955 alpha:1] setFill];
    UIRectFill(self.bounds);
    UIColor *ink = [UIColor colorWithRed:.10 green:.19 blue:.17 alpha:1];
    UIColor *teal = [UIColor colorWithRed:.05 green:.37 blue:.33 alpha:1];
    CGFloat origin = self.frame.origin.y;
    CGContextTranslateCTM(ctx, 0, -origin);
    [@"Field notes" drawAtPoint:CGPointMake(24, 10)
                 withAttributes:@{NSFontAttributeName:[UIFont boldSystemFontOfSize:34], NSForegroundColorAttributeName:ink}];
    [@"NOTEBOOK    /    200 ENTRIES" drawAtPoint:CGPointMake(26, 117)
                  withAttributes:@{NSFontAttributeName:[UIFont boldSystemFontOfSize:12], NSForegroundColorAttributeName:teal}];
    NSMutableArray *labels = [NSMutableArray array];
    for (NSUInteger i = 0; i < titles.count; ++i) {
        CGFloat y = top + pitch*i;
        if (y + pitch < origin || y > origin + h) continue;
        [[UIColor colorWithWhite:.86 alpha:1] setFill];
        UIRectFill(CGRectMake(24, y, w-48, 1));
        [[NSString stringWithFormat:@"%03lu", (unsigned long)i+1] drawAtPoint:CGPointMake(26, y+18)
              withAttributes:@{NSFontAttributeName:[UIFont monospacedDigitSystemFontOfSize:13 weight:UIFontWeightMedium], NSForegroundColorAttributeName:teal}];
        [titles[i] drawInRect:CGRectMake(76, y+14, w-100, 25)
              withAttributes:@{NSFontAttributeName:[UIFont systemFontOfSize:18 weight:UIFontWeightMedium], NSForegroundColorAttributeName:ink}];
        UIAccessibilityElement *label = [[UIAccessibilityElement alloc] initWithAccessibilityContainer:self];
        label.accessibilityTraits = UIAccessibilityTraitStaticText;
        label.accessibilityLabel = titles[i];
        label.accessibilityIdentifier = [NSString stringWithFormat:@"row-%lu", (unsigned long)i+1];
        label.accessibilityFrameInContainerSpace = CGRectMake(20,y-origin,w-40,pitch);
        [labels addObject:label];
    }
    UIGraphicsPopContext();
    self.accessibilityElements = labels;
    id<MTLBuffer> data = [metal.device newBufferWithBytes:CGBitmapContextGetData(ctx)
                                                  length:stride*h options:MTLResourceStorageModeShared];
    CGContextRelease(ctx);
    id<CAMetalDrawable> drawable = [metal nextDrawable];
    if (!drawable || !data) { NSLog(@"Notes drawable unavailable"); return; }
    id<MTLCommandBuffer> frame = [self.queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [frame blitCommandEncoder];
    [blit copyFromBuffer:data sourceOffset:0 sourceBytesPerRow:stride sourceBytesPerImage:stride*h
               sourceSize:MTLSizeMake(w,h,1) toTexture:drawable.texture destinationSlice:0
         destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    [blit endEncoding];
    [frame commit];
    [frame waitUntilScheduled];
    [drawable present];
}
@end

@interface NotesView : UIViewController <UIScrollViewDelegate, UITextFieldDelegate>
@property UIScrollView *scroll;
@property Paper *paper;
@property UITextField *editor;
@property UIVisualEffectView *bar;
@property UIButton *details;
@property NSArray<NSString *> *titles;
@property NSData *pending;
@property NSString *directory;
@property BOOL running, active, dirty;
@property NSUInteger revision, callbacks;
@property uint64_t cpu, peak, interval;
@property NSUInteger intervals;
@property CADisplayLink *meter;
@end

@implementation NotesView
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:.98 green:.976 blue:.955 alpha:1];
    self.directory = [NSTemporaryDirectory() stringByAppendingPathComponent:@"notes"];
    [[NSFileManager defaultManager] createDirectoryAtPath:self.directory withIntermediateDirectories:YES attributes:nil error:nil];
    self.scroll = [UIScrollView new];
    self.scroll.delegate = self;
    self.scroll.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
    self.scroll.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    [self.view addSubview:self.scroll];
    self.paper = [Paper new];
    [self.scroll addSubview:self.paper];
    self.editor = [UITextField new];
    self.editor.borderStyle = UITextBorderStyleRoundedRect;
    self.editor.placeholder = @"Name your first note";
    self.editor.accessibilityIdentifier = @"draft";
    self.editor.accessibilityLabel = @"First note title";
    self.editor.text = [NSUserDefaults.standardUserDefaults stringForKey:@"draft"] ?: @"";
    self.editor.delegate = self;
    [self.editor addTarget:self action:@selector(edited) forControlEvents:UIControlEventEditingChanged];
    [self.scroll addSubview:self.editor];
    self.bar = [[UIVisualEffectView alloc] initWithEffect:[UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular]];
    self.bar.layer.cornerRadius = 28;
    self.bar.clipsToBounds = YES;
    self.details = [UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *style = UIButtonConfiguration.plainButtonConfiguration;
    style.title = @"Notebook details";
    style.image = [UIImage systemImageNamed:@"info.circle"];
    style.imagePadding = 9;
    style.baseForegroundColor = [UIColor colorWithRed:.02 green:.29 blue:.26 alpha:1];
    self.details.configuration = style;
    self.details.accessibilityIdentifier = @"details";
    [self.details addTarget:self action:@selector(showDetails) forControlEvents:UIControlEventTouchUpInside];
    [self.bar.contentView addSubview:self.details];
    [self.view addSubview:self.bar];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(focused:)
        name:UIAccessibilityElementFocusedNotification object:nil];
    [self edited];
}
- (void)focused:(NSNotification *)notification {
    id element = notification.userInfo[UIAccessibilityFocusedElementKey];
    if (UIAccessibilityIsVoiceOverRunning() && [element respondsToSelector:@selector(accessibilityIdentifier)]) {
        NSLog(@"Notes VoiceOver focus %@", [element accessibilityIdentifier]);
    }
}
- (void)showDetails {
    NSLog(@"Notes details action VoiceOver=%d", UIAccessibilityIsVoiceOverRunning());
    UIViewController *sheet = [UIViewController new];
    sheet.view.backgroundColor = UIColor.systemBackgroundColor;
    UILabel *label = [[UILabel alloc] initWithFrame:CGRectMake(28,48,310,140)];
    label.numberOfLines = 0;
    label.text = [NSString stringWithFormat:@"%@ entries\nFirst entry\n%@", @(self.titles.count), self.titles.firstObject ?: @""];
    label.accessibilityIdentifier = @"summary";
    label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle2];
    [sheet.view addSubview:label];
    sheet.sheetPresentationController.detents = @[UISheetPresentationControllerDetent.mediumDetent];
    sheet.sheetPresentationController.prefersGrabberVisible = YES;
    [self presentViewController:sheet animated:YES completion:nil];
}
- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGRect safe = self.view.safeAreaLayoutGuide.layoutFrame;
    self.scroll.frame = safe;
    CGFloat w = safe.size.width, h = top + pitch*rowCount + 94;
    self.dirty = YES;
    self.paper.frame = CGRectMake(0,0,w,3*safe.size.height);
    self.editor.frame = CGRectMake(24,62,w-48,43);
    self.scroll.contentSize = CGSizeMake(w,h);
    self.bar.frame = CGRectMake(CGRectGetMidX(safe)-111,CGRectGetMaxY(safe)-68,222,56);
    self.details.frame = self.bar.bounds;
    [self refresh];
}
- (void)refresh {
    CGFloat height = self.scroll.bounds.size.height;
    if (height <= 0) return;
    CGFloat y = self.scroll.contentOffset.y;
    CGFloat origin = self.paper.frame.origin.y;
    if (y < origin || y + height > origin + self.paper.bounds.size.height || self.dirty) {
        CGFloat start = MAX(0, floor(y - height));
        if (start != origin) {
            self.paper.frame = CGRectMake(0,start,self.scroll.bounds.size.width,3*height);
            self.dirty = YES;
        }
    }
    if (self.active && self.dirty && self.titles && self.paper.bounds.size.width > 0) {
        self.dirty = NO;
        [self.paper paint:self.titles];
    }
}
- (void)edited {
    if (self.editor.markedTextRange) {
        NSLog(@"Notes marked input %@", self.editor.textInputMode.primaryLanguage);
        return;
    }
    NSString *draft = self.editor.text ?: @"";
    NSData *input = [draft dataUsingEncoding:NSUTF8StringEncoding];
    if (input.length > 4096) return;
    [NSUserDefaults.standardUserDefaults setObject:draft forKey:@"draft"];
    self.revision++;
    self.pending = input;
    [self submit];
}
- (BOOL)textFieldShouldReturn:(UITextField *)textField { [textField resignFirstResponder]; return YES; }
- (void)submit {
    if (self.running || !self.pending || !self.active) return;
    self.running = YES;
    NSData *input = self.pending;
    self.pending = nil;
    NSUInteger version = self.revision;
    NSString *dir = self.directory;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSArray *frame = readFrame(dir,input);
        dispatch_async(dispatch_get_main_queue(), ^{
            self.running = NO;
            if (version == self.revision && frame) {
                self.titles = frame;
                self.dirty = YES;
                [self refresh];
            }
            [self submit];
        });
    });
}
// Group our scroll work by display interval. UIKit and GPU work are outside the timer.
- (void)sampleInterval:(CADisplayLink *)link {
    if (!self.interval) return;
    self.intervals++;
    self.peak = MAX(self.peak, self.interval);
    self.interval = 0;
}
- (void)finishMeasurement {
    if (!self.meter) return;
    [self sampleInterval:self.meter];
    [self.meter invalidate];
    self.meter = nil;
    NSLog(@"Notes scroll callbacks=%lu intervals=%lu ownCPU=%llu ns peak=%llu ns",
          (unsigned long)self.callbacks, (unsigned long)self.intervals, self.cpu, self.peak);
}
- (void)scrollViewWillBeginDecelerating:(UIScrollView *)scrollView {
    [self finishMeasurement];
    self.callbacks = self.cpu = self.peak = self.intervals = self.interval = 0;
    self.meter = [CADisplayLink displayLinkWithTarget:self selector:@selector(sampleInterval:)];
    [self.meter addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}
- (void)scrollViewWillBeginDragging:(UIScrollView *)scrollView {
    [self finishMeasurement];
}
- (void)scrollViewDidScroll:(UIScrollView *)scrollView {
    uint64_t start = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    [self refresh];
    self.details.accessibilityValue = [NSString stringWithFormat:@"Entry %ld", (long)MAX(1, 1+floor((scrollView.contentOffset.y-top)/pitch))];
    uint64_t elapsed = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID)-start;
    self.cpu += elapsed;
    self.interval += elapsed;
    self.callbacks++;
}
- (void)scrollViewDidEndDecelerating:(UIScrollView *)scrollView {
    [self finishMeasurement];
}
@end

@interface NotesScene : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@property NotesView *notes;
@end
@implementation NotesScene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.notes = [NotesView new];
    self.window.rootViewController = self.notes;
    [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene *)scene {
    self.notes.active = YES;
    self.notes.dirty = YES;
    [self.notes submit];
    [self.notes refresh];
}
- (void)sceneWillResignActive:(UIScene *)scene {
    self.notes.active = NO;
    [self.notes finishMeasurement];
}
- (void)sceneDidEnterBackground:(UIScene *)scene { self.notes.active = NO; }
@end

@interface App : UIResponder <UIApplicationDelegate>
@end
@implementation App
@end
int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, NSStringFromClass(App.class)); }
}
