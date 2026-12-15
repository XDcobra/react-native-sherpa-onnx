#pragma once

#import "SherpaOnnx.h"

#ifdef __cplusplus
void BindVideoModule(SherpaOnnx *mod);
void UnbindVideoModule(SherpaOnnx *mod);

/** Keeps resolved handles and nofd cache pins alive for native path readers. */
@interface SherpaVideoFileScope : NSObject
- (NSString *)resolvePath:(NSDictionary *)source error:(NSString **)code message:(NSString **)message;
@end

/**
 * E24: a composition (`{ sources, pieces, layers }` from JS) as one JSON string;
 * image and LUT FileSources resolve to paths. `@""` = none, nil = failed
 * (`*code`, `*message`). Preview can keep its LUT files alive for later attachment.
 */
NSString *SherpaVideoCompositionJson(id composition, SherpaVideoFileScope *images,
                                     SherpaVideoFileScope *luts, NSString **code, NSString **message);
#endif
