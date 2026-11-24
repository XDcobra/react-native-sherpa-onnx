#pragma once

#import "SherpaOnnx.h"

#ifdef __cplusplus
void BindVideoModule(SherpaOnnx *mod);

@class FileIOReadHandle;
/**
 * E24: a composition (`{ sources, pieces, layers }` from JS) as one JSON string;
 * image FileSources resolved to paths (handles to `handles`). `@""` = none,
 * nil = failed (`*code`, `*message`).
 */
NSString *SherpaVideoCompositionJson(id composition, NSMutableArray<FileIOReadHandle *> *handles,
                                     NSString **code, NSString **message);
#endif
