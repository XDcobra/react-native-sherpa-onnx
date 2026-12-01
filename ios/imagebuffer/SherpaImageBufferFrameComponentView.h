#pragma once

#import <UIKit/UIKit.h>

#ifdef RCT_NEW_ARCH_ENABLED
#import <React/RCTViewComponentView.h>

NS_ASSUME_NONNULL_BEGIN

/** Fabric host of the image buffer frame view: wraps an `OfflineImageBufferFrameView`. */
@interface SherpaImageBufferFrameComponentView : RCTViewComponentView
@end

NS_ASSUME_NONNULL_END

#endif
