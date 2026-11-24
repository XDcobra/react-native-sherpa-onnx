#pragma once

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Idempotent. Safe to call at module start: it needs no video buffer. */
void SherpaVideoInstallMemoryPressureObserver(void);

#ifdef __OBJC__
/**
 * Called after every memory-pressure signal has been applied to the video
 * buffers, with the `sherpaMemoryPressure` event payload (platform, source,
 * platformLevel, timestampMs and, when the video core ran, `native`).
 */
void SherpaMemoryPressureSetHandler(void (^handler)(NSDictionary *payload));
#endif

#ifdef __cplusplus
}
#endif
