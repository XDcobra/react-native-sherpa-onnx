/**
 * SherpaOnnxInferenceQueue.h
 *
 * Runs a long native inference (transcribe, enhance, separate, punctuate, recognize, ...)
 * off the React Native module queue, so a run of seconds or minutes does not hold up every
 * other call into the module.
 *
 * One serial queue per feature and instance: calls on the same instance run one after the
 * other in call order (a config change never overlaps a run), calls on different instances
 * and different features run in parallel. A block must take a strong reference to the engine
 * (not hold the feature's global mutex) so a destroy of the same instance during the run
 * cannot free the engine under it.
 *
 * Queues are held weakly: an idle queue is released, so one-off instance ids do not pile up.
 */

#import <Foundation/Foundation.h>

static inline dispatch_queue_t SherpaOnnxInstanceQueue(NSString *feature, NSString *instanceId) {
  static NSMapTable<NSString *, dispatch_queue_t> *queues;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    queues = [NSMapTable strongToWeakObjectsMapTable];
  });
  NSString *key = [NSString stringWithFormat:@"%@:%@", feature, instanceId ?: @""];
  @synchronized(queues) {
    dispatch_queue_t queue = [queues objectForKey:key];
    if (queue == nil) {
      dispatch_queue_attr_t attr =
          dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
      NSString *label = [@"com.sherpaonnx.inference." stringByAppendingString:key];
      queue = dispatch_queue_create(label.UTF8String, attr);
      [queues setObject:queue forKey:key];
    }
    return queue;
  }
}

static inline void SherpaOnnxRunInference(NSString *feature, NSString *instanceId, dispatch_block_t block) {
  dispatch_async(SherpaOnnxInstanceQueue(feature, instanceId), block);
}

/**
 * Model detection reads (and for some models opens) model files, seconds on a weak device.
 * It runs on a global queue, in parallel with everything else, not on the module queue.
 */
static inline void SherpaOnnxRunDetect(dispatch_block_t block) {
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), block);
}
