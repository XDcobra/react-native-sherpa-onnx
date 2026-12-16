// Foundation-only stand-in for the React Native event sink.
#import <Foundation/Foundation.h>

typedef void (^RCTPromiseResolveBlock)(id);
typedef void (^RCTPromiseRejectBlock)(NSString *, NSString *, NSError *);

@interface SherpaOnnx : NSObject
- (void)sendEventWithName:(NSString *)name body:(NSDictionary *)body;
@end
