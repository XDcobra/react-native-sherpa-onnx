#ifdef RCT_NEW_ARCH_ENABLED

#import "SherpaImageBufferFrameComponentView.h"
#import "OfflineImageBufferFrameView.h"

#import <react/renderer/components/SherpaOnnxSpec/ComponentDescriptors.h>
#import <react/renderer/components/SherpaOnnxSpec/Props.h>
#import <react/renderer/components/SherpaOnnxSpec/RCTComponentViewHelpers.h>

using namespace facebook::react;

@interface SherpaImageBufferFrameComponentView () <RCTSherpaImageBufferFrameViewViewProtocol>
@end

@implementation SherpaImageBufferFrameComponentView {
  OfflineImageBufferFrameView *_frameView;
}

+ (ComponentDescriptorProvider)componentDescriptorProvider
{
  return concreteComponentDescriptorProvider<SherpaImageBufferFrameViewComponentDescriptor>();
}

- (instancetype)initWithFrame:(CGRect)frame
{
  if (self = [super initWithFrame:frame]) {
    static const auto defaultProps = std::make_shared<const SherpaImageBufferFrameViewProps>();
    _props = defaultProps;
    _frameView = [[OfflineImageBufferFrameView alloc] initWithFrame:self.bounds];
    self.contentView = _frameView;
  }
  return self;
}

- (void)updateProps:(const Props::Shared &)props oldProps:(const Props::Shared &)oldProps
{
  const auto &oldViewProps = *std::static_pointer_cast<const SherpaImageBufferFrameViewProps>(_props);
  const auto &newViewProps = *std::static_pointer_cast<const SherpaImageBufferFrameViewProps>(props);
  if (oldViewProps.resizeMode != newViewProps.resizeMode) {
    _frameView.resizeMode = [NSString stringWithUTF8String:newViewProps.resizeMode.c_str()];
  }
  if (oldViewProps.maxSide != newViewProps.maxSide) {
    _frameView.maxSide = newViewProps.maxSide;
  }
  if (oldViewProps.frameIndex != newViewProps.frameIndex) {
    _frameView.frameIndex = newViewProps.frameIndex;
  }
  if (oldViewProps.bufferId != newViewProps.bufferId) {
    _frameView.bufferId = [NSString stringWithUTF8String:newViewProps.bufferId.c_str()];
  }
  [super updateProps:props oldProps:oldProps];
}

- (void)prepareForRecycle
{
  [super prepareForRecycle];
  _frameView.bufferId = nil;
  _frameView.frameIndex = 0;
  _frameView.maxSide = 0;
  _frameView.resizeMode = nil;
  // updateProps diffs against _props: back to the defaults, so the next mount
  // applies every prop again instead of seeing no change.
  static const auto defaultProps = std::make_shared<const SherpaImageBufferFrameViewProps>();
  _props = defaultProps;
}

@end

Class<RCTComponentViewProtocol> SherpaImageBufferFrameViewCls(void)
{
  return SherpaImageBufferFrameComponentView.class;
}

#endif
