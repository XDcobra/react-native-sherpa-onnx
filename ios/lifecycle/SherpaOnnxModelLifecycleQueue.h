/**
 * SherpaOnnxModelLifecycleQueue.h
 *
 * Runs model init and unload work off the React Native module queue. A model load can
 * take many seconds on a weak device; run inline it blocks every other call into the
 * module (and the recorder's stop and progress events) until the load ends.
 *
 * One serial queue per feature: an unload that follows an init waits for that init to
 * finish and then acts on the finished instance, so it can neither tear down a half-built
 * engine nor leak one. Features load independently of each other.
 */

#import <Foundation/Foundation.h>

static inline dispatch_queue_t SherpaOnnxModelLifecycleQueue(NSString *feature) {
  static NSMutableDictionary<NSString *, dispatch_queue_t> *queues;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    queues = [NSMutableDictionary dictionary];
  });
  @synchronized(queues) {
    dispatch_queue_t queue = queues[feature];
    if (queue == nil) {
      NSString *label = [@"com.sherpaonnx.model-lifecycle." stringByAppendingString:feature];
      queue = dispatch_queue_create(label.UTF8String, DISPATCH_QUEUE_SERIAL);
      queues[feature] = queue;
    }
    return queue;
  }
}

static inline void SherpaOnnxRunModelLifecycle(NSString *feature, dispatch_block_t block) {
  dispatch_async(SherpaOnnxModelLifecycleQueue(feature), block);
}
