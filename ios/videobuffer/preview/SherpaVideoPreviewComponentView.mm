#ifdef RCT_NEW_ARCH_ENABLED

#import "SherpaVideoPreviewComponentView.h"
#import "VideoPreviewView.h"

#import <react/renderer/components/SherpaOnnxSpec/ComponentDescriptors.h>
#import <react/renderer/components/SherpaOnnxSpec/Props.h>
#import <react/renderer/components/SherpaOnnxSpec/RCTComponentViewHelpers.h>

using namespace facebook::react;

@interface SherpaVideoPreviewComponentView () <RCTSherpaVideoPreviewViewViewProtocol>
@end

@implementation SherpaVideoPreviewComponentView {
  VideoPreviewView *_preview;
}

+ (ComponentDescriptorProvider)componentDescriptorProvider
{
  return concreteComponentDescriptorProvider<SherpaVideoPreviewViewComponentDescriptor>();
}

- (instancetype)initWithFrame:(CGRect)frame
{
  if (self = [super initWithFrame:frame]) {
    static const auto defaultProps = std::make_shared<const SherpaVideoPreviewViewProps>();
    _props = defaultProps;
    _preview = [[VideoPreviewView alloc] initWithFrame:self.bounds];
    self.contentView = _preview;
  }
  return self;
}

- (void)updateProps:(const Props::Shared &)props oldProps:(const Props::Shared &)oldProps
{
  const auto &oldViewProps = *std::static_pointer_cast<const SherpaVideoPreviewViewProps>(_props);
  const auto &newViewProps = *std::static_pointer_cast<const SherpaVideoPreviewViewProps>(props);
  if (oldViewProps.resizeMode != newViewProps.resizeMode) {
    _preview.resizeMode = [NSString stringWithUTF8String:newViewProps.resizeMode.c_str()];
  }
  if (oldViewProps.playerId != newViewProps.playerId) {
    _preview.playerId = [NSString stringWithUTF8String:newViewProps.playerId.c_str()];
  }
  [super updateProps:props oldProps:oldProps];
}

- (void)prepareForRecycle
{
  [super prepareForRecycle];
  // Drops the player's renderer from this view's layer before the view is reused.
  _preview.playerId = nil;
  _preview.resizeMode = nil;
  // updateProps diffs against _props: back to the defaults, so the next mount
  // applies every prop (resizeMode, playerId) again instead of seeing no change.
  static const auto defaultProps = std::make_shared<const SherpaVideoPreviewViewProps>();
  _props = defaultProps;
}

@end

Class<RCTComponentViewProtocol> SherpaVideoPreviewViewCls(void)
{
  return SherpaVideoPreviewComponentView.class;
}

#endif
