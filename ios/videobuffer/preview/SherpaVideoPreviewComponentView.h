#pragma once

#import <UIKit/UIKit.h>

#ifdef RCT_NEW_ARCH_ENABLED
#import <React/RCTViewComponentView.h>

NS_ASSUME_NONNULL_BEGIN

/** Fabric host of the video preview: wraps a `VideoPreviewView` as its content view. */
@interface SherpaVideoPreviewComponentView : RCTViewComponentView
@end

NS_ASSUME_NONNULL_END

#endif
