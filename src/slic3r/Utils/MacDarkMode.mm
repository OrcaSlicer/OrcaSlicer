#import "MacDarkMode.hpp"
#include "../GUI/Widgets/Label.hpp"

#include "wx/graphics.h"
#include "wx/osx/core/cfstring.h"
#include "wx/osx/private.h"

#import <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <string>

#import <Cocoa/Cocoa.h>
#import <Foundation/Foundation.h>
#import <AppKit/NSScreen.h>
#import <WebKit/WebKit.h>

#include <objc/runtime.h>

@interface MacDarkMode : NSObject {}
@end

@implementation MacDarkMode

namespace Slic3r {
namespace GUI {

NSTextField* mainframe_text_field = nil;
bool is_in_full_screen_mode = false;

bool mac_dark_mode()
{
    NSString *style = [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleInterfaceStyle"];
    return style && [style isEqualToString:@"Dark"];

}

double mac_max_scaling_factor()
{
    double scaling = 1.;
    if ([NSScreen screens] == nil) {
        scaling = [[NSScreen mainScreen] backingScaleFactor];
    } else {
	    for (int i = 0; i < [[NSScreen screens] count]; ++ i)
	    	scaling = std::max<double>(scaling, [[[NSScreen screens] objectAtIndex:0] backingScaleFactor]);
	}
    return scaling;
}
    
void set_miniaturizable(void * window)
{
    CGFloat rFloat = 34/255.0;
    CGFloat gFloat = 34/255.0;
    CGFloat bFloat = 36/255.0;
    [(NSView*) window window].titlebarAppearsTransparent = true;
    [(NSView*) window window].backgroundColor = [NSColor colorWithCalibratedRed:rFloat green:gFloat blue:bFloat alpha:1.0];
    [(NSView*) window window].styleMask |= NSMiniaturizableWindowMask;

    NSEnumerator *viewEnum = [[[[[[[(NSView*) window window] contentView] superview] titlebarViewController] view] subviews] objectEnumerator];
    NSView *viewObject;

    while(viewObject = (NSView *)[viewEnum nextObject]) {
        if([viewObject class] == [NSTextField self]) {
            //[(NSTextField*)viewObject setTextColor :  NSColor.whiteColor];
            mainframe_text_field = (NSTextField*)viewObject;
        }
    }
}

void set_tag_when_enter_full_screen(bool isfullscreen)
{
  is_in_full_screen_mode = isfullscreen;
}

void set_title_colour_after_set_title(void * window)
{
  NSEnumerator *viewEnum = [[[[[[[(NSView*) window window] contentView] superview] titlebarViewController] view] subviews] objectEnumerator];
  NSView *viewObject;
  while(viewObject = (NSView *)[viewEnum nextObject]) {
    if([viewObject class] == [NSTextField self]) {
      [(NSTextField*)viewObject setTextColor : NSColor.whiteColor];
      mainframe_text_field = (NSTextField*)viewObject;
    }
  }

  if (mainframe_text_field) {
    [(NSTextField*)mainframe_text_field setTextColor : NSColor.whiteColor];
  }
}

void keep_window_above(void * window, void * parent, bool keep)
{
    NSWindow* child = [(NSView*) window window];
    NSWindow* owner = [(NSView*) parent window];
    if (child == nil || owner == nil)
        return;
    if (keep)
        [owner addChildWindow:child ordered:NSWindowAbove];
    else if ([child parentWindow] == owner)
        [owner removeChildWindow:child];
}

// AppKit animates a window as it opens and closes, on a dispatch worker paced by the screen's
// display link. A sleeping screen never fires that link, and the link stays silent after the
// screen wakes, so each window shown or hidden while the screens sleep blocks a worker for good.
// The app driven unattended (over MCP, say) with the display off opens and closes dialogs by the
// hundred; once about 80 workers are blocked, libdispatch starts no more at that priority, and the
// OpenGL driver's texture uploads, which wait on that pool, hang the UI thread. The animations are
// therefore off while the screens sleep, and on otherwise, so the windows look as they always do.
void pause_window_animations_while_screens_sleep()
{
    // The registration domain lives in memory: nothing is written to the user's defaults.
    auto set_animations = [](bool on) {
        [[NSUserDefaults standardUserDefaults] registerDefaults:@{@"NSAutomaticWindowAnimationsEnabled": @(on)}];
    };
    // The app may start with the display already off.
    set_animations(!CGDisplayIsAsleep(CGMainDisplayID()));
    NSNotificationCenter* center = [[NSWorkspace sharedWorkspace] notificationCenter];
    NSOperationQueue*     main   = [NSOperationQueue mainQueue];
    [center addObserverForName:NSWorkspaceScreensDidSleepNotification object:nil queue:main
                    usingBlock:^(NSNotification*) { set_animations(false); }];
    [center addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil queue:main
                    usingBlock:^(NSNotification*) { set_animations(true); }];
}

namespace {
struct SystemSleepObservers
{
    id will_sleep { nil };
    id did_wake   { nil };
    std::shared_ptr<std::atomic<bool>> alive { std::make_shared<std::atomic<bool>>(true) };
};
} // namespace

void* register_system_sleep_observers(std::function<void()> on_will_sleep, std::function<void()> on_did_wake)
{
    NSNotificationCenter* center = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (center == nil)
        return nullptr;

    auto sleep_cb = std::make_shared<std::function<void()>>(std::move(on_will_sleep));
    auto wake_cb  = std::make_shared<std::function<void()>>(std::move(on_did_wake));
    auto* observers = new SystemSleepObservers();
    auto alive = observers->alive;

    // Use queue:nil so NSWorkspaceWillSleepNotification runs synchronously on the posting main
    // thread before macOS suspends and drops active LAN sockets.
    observers->will_sleep = [[center addObserverForName:NSWorkspaceWillSleepNotification
                                                 object:nil
                                                  queue:nil
                                             usingBlock:^(NSNotification*) {
        if (!alive->load() || !sleep_cb || !(*sleep_cb))
            return;
        if ([NSThread isMainThread]) {
            (*sleep_cb)();
        } else {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (alive->load() && sleep_cb && *sleep_cb)
                    (*sleep_cb)();
            });
        }
    }] retain];

    observers->did_wake = [[center addObserverForName:NSWorkspaceDidWakeNotification
                                               object:nil
                                                queue:[NSOperationQueue mainQueue]
                                           usingBlock:^(NSNotification*) {
        if (alive->load() && wake_cb && *wake_cb)
            (*wake_cb)();
    }] retain];

    return observers;
}

void unregister_system_sleep_observers(void* token)
{
    auto* observers = static_cast<SystemSleepObservers*>(token);
    if (!observers)
        return;

    observers->alive->store(false);
    NSNotificationCenter* center = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (observers->will_sleep != nil) {
        if (center != nil)
            [center removeObserver:observers->will_sleep];
        [observers->will_sleep release];
        observers->will_sleep = nil;
    }
    if (observers->did_wake != nil) {
        if (center != nil)
            [center removeObserver:observers->did_wake];
        [observers->did_wake release];
        observers->did_wake = nil;
    }
    delete observers;
}

void WKWebView_evaluateJavaScript(void * web, wxString const & script, void (*callback)(wxString const &))
{
    [(WKWebView*)web evaluateJavaScript:wxCFStringRef(script).AsNSString() completionHandler: ^(id result, NSError *error) {
        if (callback && error != nil) {
            wxString err = wxCFStringRef(error.localizedFailureReason).AsString();
            callback(err);
        }
    }];
}
    
void WKWebView_evaluateJavaScriptForResult(void * web, wxString const & script, std::function<void(bool, const std::string&)> done)
{
    // Held by the block alone: WebKit calls a completion handler even after the view is gone.
    auto callback = std::make_shared<std::function<void(bool, const std::string&)>>(std::move(done));
    [(WKWebView*)web evaluateJavaScript:wxCFStringRef(script).AsNSString() completionHandler: ^(id result, NSError *error) {
        if (error != nil) {
            NSString* why = error.localizedDescription;
            (*callback)(false, why != nil ? std::string([why UTF8String]) : std::string("The script failed"));
        } else if ([result isKindOfClass:[NSString class]])
            (*callback)(true, std::string([(NSString*)result UTF8String]));
        else
            (*callback)(false, "The script's value is not text");
    }];
}

void WKWebView_setTransparentBackground(void * web)
{
    WKWebView * webView = (WKWebView*)web;
    [webView layer].backgroundColor = [NSColor clearColor].CGColor;
    [webView registerForDraggedTypes: @[NSFilenamesPboardType]];
}

// Force a WKWebView to re-lay-out and repaint. Needed for chrome-less popups: the window is
// transparent, so a WKWebView whose layer has no pending frame leaves the whole window invisible
// until the user generates input (scroll/arrow). setNeedsDisplay alone does not always reach the
// web-content layer, so flag layout and both the view and its layer.
void WKWebView_force_display(void * web)
{
    WKWebView * webView = (WKWebView*)web;
    if (!webView)
        return;
    [webView setNeedsLayout:YES];
    [webView setNeedsDisplay:YES];
    [[webView layer] setNeedsDisplay];
}

// The zoom Safari's View > Zoom sets. wxWebView's zoom factor is WKWebView's magnification, which
// scales the page like a pinch instead of laying it out again at the new size.
// pageZoom needs macOS 11; on older systems the getter reports 0 (no zoom) and the setter does nothing.
double WKWebView_pageZoom(void * web)
{
    if (@available(macOS 11, *))
        return ((WKWebView*)web).pageZoom;
    return 0.;
}

void WKWebView_setPageZoom(void * web, double zoom)
{
    if (@available(macOS 11, *))
        ((WKWebView*)web).pageZoom = zoom;
}

void openFolderForFile(wxString const & file)
{
    NSArray *fileURLs = [NSArray arrayWithObjects:wxCFStringRef(file).AsNSString(), /* ... */ nil];
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:fileURLs];
}
    
}
}

@end

/* WKWebView */
@implementation WKWebView (DragDrop)

+ (void) load
{
    Method draggingEntered = class_getInstanceMethod([WKWebView class], @selector(draggingEntered:));
    Method draggingEntered2 = class_getInstanceMethod([WKWebView class], @selector(draggingEntered2:));
    method_exchangeImplementations(draggingEntered, draggingEntered2);

    Method draggingUpdated = class_getInstanceMethod([WKWebView class], @selector(draggingUpdated:));
    Method draggingUpdated2 = class_getInstanceMethod([WKWebView class], @selector(draggingUpdated2:));
    method_exchangeImplementations(draggingUpdated, draggingUpdated2);

    Method prepareForDragOperation = class_getInstanceMethod([WKWebView class], @selector(prepareForDragOperation:));
    Method prepareForDragOperation2 = class_getInstanceMethod([WKWebView class], @selector(prepareForDragOperation2:));
    method_exchangeImplementations(prepareForDragOperation, prepareForDragOperation2);

    Method performDragOperation = class_getInstanceMethod([WKWebView class], @selector(performDragOperation:));
    Method performDragOperation2 = class_getInstanceMethod([WKWebView class], @selector(performDragOperation2:));
    method_exchangeImplementations(performDragOperation, performDragOperation2);
}

- (NSDragOperation)draggingEntered2:(id<NSDraggingInfo>)sender
{
    return NSDragOperationCopy;
}

- (NSDragOperation)draggingUpdated2:(id<NSDraggingInfo>)sender
{
    return NSDragOperationCopy;
}

- (BOOL)prepareForDragOperation2:(id<NSDraggingInfo>)info
{
    return TRUE;
}

- (BOOL)performDragOperation2:(id<NSDraggingInfo>)info
{
    NSURL* url = [NSURL URLFromPasteboard:[info draggingPasteboard]];
    if (!url) {
        return FALSE;
    }
    NSString * path = [url path];
    url = [NSURL fileURLWithPath: path];
    [self loadFileURL:url allowingReadAccessToURL:url];
    return TRUE;
}

@end

/* textColor for NSTextField */
@implementation NSTextField (textColor)

- (void)setTextColor2:(NSColor *)textColor
{
    if (Slic3r::GUI::mainframe_text_field != self){
        [self setTextColor2: textColor];
    }else{
        if(Slic3r::GUI::is_in_full_screen_mode){
            [self setTextColor2 : NSColor.darkGrayColor];
        }else{
            [self setTextColor2 : NSColor.whiteColor];
        }
    }
}


+ (void) load
{
    Method setTextColor = class_getInstanceMethod([NSTextField class], @selector(setTextColor:));
    Method setTextColor2 = class_getInstanceMethod([NSTextField class], @selector(setTextColor2:));
    method_exchangeImplementations(setTextColor, setTextColor2);
}

@end

/* drawsBackground for NSTextField */
@implementation NSTextField (drawsBackground)

- (instancetype)initWithFrame2:(NSRect)frameRect
{
    [self initWithFrame2:frameRect];
    self.drawsBackground = false;
    return self;
}


+ (void) load
{
    Method initWithFrame = class_getInstanceMethod([NSTextField class], @selector(initWithFrame:));
    Method initWithFrame2 = class_getInstanceMethod([NSTextField class], @selector(initWithFrame2:));
    method_exchangeImplementations(initWithFrame, initWithFrame2);
}

@end

/* textColor for NSButton */

@implementation NSButton (NSButton_Extended)

- (NSColor *)textColor
{
    NSAttributedString *attrTitle = [self attributedTitle];
    int len = [attrTitle length];
    NSRange range = NSMakeRange(0, MIN(len, 1)); // get the font attributes from the first character
    NSDictionary *attrs = [attrTitle fontAttributesInRange:range];
    NSColor *textColor = [NSColor controlTextColor];
    if (attrs)
    {
        textColor = [attrs objectForKey:NSForegroundColorAttributeName];
    }
    
    return textColor;
}

- (void)setTextColor:(NSColor *)textColor
{
    NSMutableAttributedString *attrTitle =
        [[NSMutableAttributedString alloc] initWithAttributedString:[self attributedTitle]];
    int len = [attrTitle length];
    NSRange range = NSMakeRange(0, len);
    [attrTitle addAttribute:NSForegroundColorAttributeName value:textColor range:range];
    [attrTitle fixAttributesInRange:range];
    [self setAttributedTitle:attrTitle];
    [attrTitle release];
}

- (void)setBezelStyle2:(NSBezelStyle)bezelStyle
{
    if (bezelStyle != NSBezelStyleShadowlessSquare)
        [self setBordered: YES];
    [self setBezelStyle2: bezelStyle];
}

+ (void) load
{
    Method setBezelStyle = class_getInstanceMethod([NSButton class], @selector(setBezelStyle:));
    Method setBezelStyle2 = class_getInstanceMethod([NSButton class], @selector(setBezelStyle2:));
    method_exchangeImplementations(setBezelStyle, setBezelStyle2);
}

- (NSFocusRingType) focusRingType
{
    return NSFocusRingTypeNone;
}

@end

/* edit column for wxCocoaOutlineView */

#include <wx/dataview.h>
#include <wx/osx/cocoa/dataview.h>
#include <wx/osx/dataview.h>

@implementation wxCocoaOutlineView (Edit)

bool addObserver = false;

- (BOOL)outlineView: (NSOutlineView*) view shouldEditTableColumn:(nullable NSTableColumn *)tableColumn item:(nonnull id)item
{
    NSClipView * clipView = [[self enclosingScrollView] contentView];
    if (!addObserver) {
        addObserver = true;
        clipView.postsBoundsChangedNotifications = YES;
        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(synchronizedViewContentBoundsDidChange:)
                                                     name:NSViewBoundsDidChangeNotification
                                                   object:clipView];
    }

    wxDataViewColumn* const col((wxDataViewColumn *)[tableColumn getColumnPointer]);
    wxDataViewItem item2([static_cast<wxPointerObject *>(item) pointer]);

    wxDataViewCtrl* const dvc = implementation->GetDataViewCtrl();
    // Before doing anything we send an event asking if editing of this item is really wanted.
    wxDataViewEvent event(wxEVT_DATAVIEW_ITEM_EDITING_STARTED, dvc, col, item2);
    dvc->GetEventHandler()->ProcessEvent( event );
    if( !event.IsAllowed() )
        return NO;

    return YES;
}

- (void)synchronizedViewContentBoundsDidChange:(NSNotification *)notification
{
    wxDataViewCtrl* const dvc = implementation->GetDataViewCtrl();
    wxDataViewCustomRenderer * r = dvc->GetCustomRendererPtr();
    if (r)
        r->FinishEditing();
}

@end

/* Font for wxTextCtrl */

@implementation NSTableHeaderCell (Font)

- (NSFont*) font
{
    return Label::sysFont(13).OSXGetNSFont();
}

@end

/* remove focused border for wxTextCtrl */

@implementation NSTextField (FocusRing)

- (NSFocusRingType) focusRingType
{
    return NSFocusRingTypeNone;
}

@end

/* gesture handle for Canvas3D */

@interface wxNSCustomOpenGLView : NSOpenGLView
{
}
@end

// Orca: A Shift-trackpad pan belongs to one GL view; sharing its lifecycle across views
// could make a gesture reuse another canvas's world-space anchor.
static char scroll_pan_active_key;
static char gesture_handler_key;

static wxEvtHandler* get_gesture_handler(NSView* view)
{
    return static_cast<wxEvtHandler*>([objc_getAssociatedObject(view, &gesture_handler_key) pointerValue]);
}

static bool is_scroll_pan_active(NSView* view)
{
    return [objc_getAssociatedObject(view, &scroll_pan_active_key) boolValue];
}

static void set_scroll_pan_active(NSView* view, bool active)
{
    objc_setAssociatedObject(view, &scroll_pan_active_key, active ? @YES : nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

@implementation wxNSCustomOpenGLView (Gesture)

- (void) onGestureMove: (NSPanGestureRecognizer*) gesture
{
    wxPanGestureEvent evt;
    NSPoint tr = [gesture translationInView: self];
    evt.SetDelta({(int) tr.x, (int) tr.y});
    [self postEvent:evt withGesture:gesture];
}

- (void) onGestureScale: (NSMagnificationGestureRecognizer*) gesture
{
    wxZoomGestureEvent evt;
    evt.SetZoomFactor(gesture.magnification + 1.0);
    [self postEvent:evt withGesture:gesture];
}

- (void) onGestureRotate: (NSRotationGestureRecognizer*) gesture
{
    wxRotateGestureEvent evt;
    evt.SetRotationAngle(-gesture.rotation);
    [self postEvent:evt withGesture:gesture];
}

- (void) postEvent: (wxGestureEvent &) evt withGesture: (NSGestureRecognizer* ) gesture
{
    NSPoint pos = [gesture locationInView: self];
    evt.SetPosition(wxFromNSPoint(self, pos));
    if (gesture.state == NSGestureRecognizerStateBegan)
        evt.SetGestureStart();
    else if (gesture.state == NSGestureRecognizerStateEnded)
        evt.SetGestureEnd();
    if (wxEvtHandler* handler = get_gesture_handler(self))
        handler->ProcessEvent(evt);
}

- (void) scrollWheel2:(NSEvent *)event
{
    bool shiftDown = [event modifierFlags] & NSShiftKeyMask;
    wxEvtHandler* handler = get_gesture_handler(self);
    if (handler && shiftDown && event.hasPreciseScrollingDeltas) {
        wxPanGestureEvent evt;
        // NSOpenGLView uses bottom-left coordinates; wx gestures use top-left coordinates.
        const wxPoint pos = wxFromNSPoint(self, [self convertPoint:[event locationInWindow] fromView:nil]);
        const wxPoint delta(-(int)[event scrollingDeltaX], -(int)[event scrollingDeltaY]);
        // Orca: GLCanvas3D derives the anchor position as position - delta, so synthesize
        // the post-delta position from the native cursor coordinate.
        evt.SetPosition(pos + delta);
        evt.SetDelta(delta);
        // Orca: Preserve the anchor throughout a trackpad scroll, including its momentum events.
        // Keep it after phase Ended: momentum may follow. The next Began replaces it.
        const NSEventPhase phase = event.phase;
        const NSEventPhase momentum_phase = event.momentumPhase;
        const bool unphased = phase == NSEventPhaseNone && momentum_phase == NSEventPhaseNone;
        if (!is_scroll_pan_active(self) || unphased || (phase & (NSEventPhaseMayBegin | NSEventPhaseBegan)))
            evt.SetGestureStart();
        if (unphased || (phase & NSEventPhaseCancelled) ||
            (momentum_phase & (NSEventPhaseEnded | NSEventPhaseCancelled)))
            evt.SetGestureEnd();
        set_scroll_pan_active(self, !evt.IsGestureEnd());
        handler->ProcessEvent(evt);
    } else {
        // Orca: Switching away from Shift-pan must not reuse its depth when Shift is pressed again.
        set_scroll_pan_active(self, false);
        [self scrollWheel2: event];
    }
}

+ (void) load
{
    Method scrollWheel = class_getInstanceMethod([wxNSCustomOpenGLView class], @selector(scrollWheel:));
    Method scrollWheel2 = class_getInstanceMethod([wxNSCustomOpenGLView class], @selector(scrollWheel2:));
    method_exchangeImplementations(scrollWheel, scrollWheel2);
}

- (void) initGesturesWithHandler: (wxEvtHandler*) handler
{
//    NSPanGestureRecognizer * pan = [[NSPanGestureRecognizer alloc] initWithTarget: self action: @selector(onGestureMove:)];
//    pan.numberOfTouchesRequired = 2;
//    pan.allowedTouchTypes = 0;
//    NSMagnificationGestureRecognizer * magnification = [[NSMagnificationGestureRecognizer alloc] initWithTarget: self action: @selector(onGestureScale:)];
//    NSRotationGestureRecognizer * rotation = [[NSRotationGestureRecognizer alloc] initWithTarget: self action: @selector(onGestureRotate:)];
//    [self addGestureRecognizer:pan];
//    [self addGestureRecognizer:magnification];
//    [self addGestureRecognizer:rotation];
    objc_setAssociatedObject(self, &gesture_handler_key, handler ? [NSValue valueWithPointer:handler] : nil,
        OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    set_scroll_pan_active(self, false);
}

@end

namespace Slic3r {
namespace GUI {

void initGestures(void * view,  wxEvtHandler * handler)
{
    wxNSCustomOpenGLView * glView = (wxNSCustomOpenGLView *) view;
    [glView initGesturesWithHandler: handler];
}

}
}

void StaticGroup_layoutBadge(void * group, void * badge)
{
    NSView * vg = (NSView *)group;
    NSView * vb = (NSView *)badge;
    vb.translatesAutoresizingMaskIntoConstraints = NO;
    [vg addConstraint: [NSLayoutConstraint constraintWithItem:vb attribute:NSLayoutAttributeTop relatedBy:NSLayoutRelationEqual toItem:vg attribute:NSLayoutAttributeTop multiplier:1.0 constant:15]];
    [vg addConstraint: [NSLayoutConstraint constraintWithItem:vb attribute:NSLayoutAttributeRight relatedBy:NSLayoutRelationEqual toItem:vg attribute:NSLayoutAttributeRight multiplier:1.0 constant:-1]];
}
