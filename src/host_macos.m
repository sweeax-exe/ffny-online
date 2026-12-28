/* The fullscreen content shape for widescreen auto, called on SDL's main thread.
 * A notched Mac's desktop mode includes pixels above its fullscreen content.
 * NSScreen's safe area removes those pixels without subtracting the Dock.
 */
#import <AppKit/AppKit.h>
#if DEFJAM_ONLINE_POSIX
#import <AVFoundation/AVFoundation.h>
#include <stdatomic.h>
#include <stdio.h>
#endif

int host_macos_display_size(int *w, int *h)
{
    @autoreleasepool {
        /* The first screen owns the menu bar, matching SDL's primary display;
         * mainScreen instead follows the window with keyboard focus. */
        NSScreen *screen = NSScreen.screens.firstObject;
        if (!screen)
            return 0;
        NSRect frame = screen.frame;
        NSEdgeInsets safe = NSEdgeInsetsMake(0, 0, 0, 0);
        if (@available(macOS 12.0, *))
            safe = screen.safeAreaInsets;
        CGFloat width = frame.size.width - safe.left - safe.right;
        CGFloat height = frame.size.height - safe.top - safe.bottom;
        if (width <= 0 || height <= 0)
            return 0;
        *w = (int)(width + 0.5);
        *h = (int)(height + 0.5);
        return *w > 0 && *h > 0;
    }
}

#if DEFJAM_ONLINE_POSIX
/* Whether voice chat may use the microphone: 1 yes, -1 no (the player's answer, or a rule on this Mac), 0 not decided. The
 * first call puts macOS's question on the screen, with the sentence from the Info.plist inside the program
 * (cmake/macos-game-Info.plist.in; without that key macOS would end the game here). Any thread. */
int host_macos_microphone(void)
{
    @autoreleasepool {
        if (@available(macOS 10.14, *)) {
            static atomic_int asked;
            switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
            case AVAuthorizationStatusAuthorized:
                return 1;
            case AVAuthorizationStatusNotDetermined:
                if (![NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"])
                    return -1;
                if (!atomic_exchange(&asked, 1))
                    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
                        fprintf(stderr, "[VOICE] microphone: the player said %s\n", granted ? "yes" : "no");
                    }];
                return 0;
            default:
                return -1;
            }
        }
        return 1;
    }
}
#endif
