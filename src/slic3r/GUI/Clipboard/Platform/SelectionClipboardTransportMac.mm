#include "SelectionClipboardTransportInternal.hpp"

#include "slic3r/GUI/Clipboard/Core/ClipboardTransfer.hpp"

#import <AppKit/AppKit.h>

#include <string>
#include <utility>

@interface OrcaSelectionDataProvider : NSObject <NSPasteboardItemDataProvider>
{
@public
    Slic3r::CachedClipboardPayload payload;
}
@end

@implementation OrcaSelectionDataProvider

- (void)pasteboard:(NSPasteboard*)pasteboard
             item:(NSPasteboardItem*)item
provideDataForType:(NSPasteboardType)type
{
    (void)pasteboard;
    if (payload) {
        const auto bytes = payload();
        if (bytes)
            [item setData:[NSData dataWithBytes:bytes->data() length:bytes->size()] forType:type];
    }
}

- (void)pasteboardFinishedWithDataProvider:(NSPasteboard*)pasteboard
{
    (void)pasteboard;
    payload = {};
}

@end

namespace Slic3r::GUI {

// On macOS, wxClipboard::SetData() calls GetDataSize() and GetDataHere() before returning.
// GetDataSize() would serialize the payload during Copy, so register an AppKit provider
// to generate it on demand. Reads can still use wxClipboard::GetData().
bool publish_mac_clipboard_transfer(const std::string& metadata, CachedClipboardPayload payload)
{
    @autoreleasepool {
        NSPasteboard* board = [NSPasteboard generalPasteboard];
        NSPasteboardItem* item = [[[NSPasteboardItem alloc] init] autorelease];
        OrcaSelectionDataProvider* provider = [[[OrcaSelectionDataProvider alloc] init] autorelease];
        provider->payload = std::move(payload);
        NSString* metadata_type = [NSString stringWithUTF8String:clipboard_formats.metadata];
        NSString* payload_type = [NSString stringWithUTF8String:clipboard_formats.payload];
        if (![item setData:[NSData dataWithBytes:metadata.data() length:metadata.size()] forType:metadata_type] ||
            ![item setDataProvider:provider forTypes:@[payload_type]])
            return false;

        [board clearContents];
        return [board writeObjects:@[item]];
    }
}

} // namespace Slic3r::GUI
