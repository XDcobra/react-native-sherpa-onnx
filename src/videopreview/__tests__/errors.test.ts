jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn(),
  NativeModules: {},
  TurboModuleRegistry: { getEnforcing: () => ({}) },
}));

import { VideoBufferErrorCode } from '../../videobuffer/types';
import { mapNative } from '../events';
import { VideoPreviewError, VideoPreviewErrorCode } from '../types';
import { nativeErrorToPreview, toPreviewErrorCode } from '../validate';

function nativeError(code: string, message = 'native failure') {
  return Object.assign(new Error(message), { code });
}

describe('nativeErrorToPreview', () => {
  it('keeps preview codes', () => {
    const err = nativeErrorToPreview(
      nativeError(VideoPreviewErrorCode.VIDEO_PREVIEW_DECODER_BUSY)
    );
    expect(err).toBeInstanceOf(VideoPreviewError);
    expect(err.code).toBe(VideoPreviewErrorCode.VIDEO_PREVIEW_DECODER_BUSY);
  });

  it.each([
    VideoBufferErrorCode.BUFFER_NOT_FOUND,
    VideoBufferErrorCode.BUFFER_INVALID_STATE,
    VideoBufferErrorCode.CODEC_UNSUPPORTED,
    VideoBufferErrorCode.SW_DECODER_DISABLED,
    VideoBufferErrorCode.FRAME_EVICTED,
    VideoBufferErrorCode.MEMORY_BUDGET_EXCEEDED,
  ])('passes the video buffer code %s through', (code) => {
    const native = nativeError(code);
    const err = nativeErrorToPreview(native);
    expect(err.code).toBe(code);
    expect(err.cause).toBe(native);
  });

  it('never reads a code out of the message text', () => {
    const err = nativeErrorToPreview(
      new Error('VIDEO_BUFFER_NOT_FOUND: no such buffer')
    );
    expect(err.code).toBe(VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE);
  });

  it('maps description checks to VIDEO_PREVIEW_INVALID_ARGUMENT', () => {
    expect(
      nativeErrorToPreview(nativeError(VideoBufferErrorCode.INVALID_ARGUMENT))
        .code
    ).toBe(VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT);
  });

  it('maps an unknown code to VIDEO_PREVIEW_INVALID_STATE and keeps the original in cause', () => {
    const native = nativeError('SOMETHING_ELSE', 'odd');
    const err = nativeErrorToPreview(native);
    expect(err.code).toBe(VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE);
    expect(err.message).toBe('VIDEO_PREVIEW_INVALID_STATE: odd');
    expect((err.cause as { code: string }).code).toBe('SOMETHING_ELSE');
  });

  it('maps an error without a code to VIDEO_PREVIEW_INVALID_STATE', () => {
    expect(nativeErrorToPreview(new Error('boom')).code).toBe(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE
    );
  });

  it('returns a VideoPreviewError as it is', () => {
    const own = new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED,
      'gone'
    );
    expect(nativeErrorToPreview(own)).toBe(own);
  });
});

describe('error event codes', () => {
  const errorEvent = (code: unknown) =>
    mapNative({
      playerId: 'vprev_1',
      type: 'error',
      payload: { code, message: 'm' },
    });

  it('passes preview and video buffer codes through', () => {
    expect(errorEvent('VIDEO_PREVIEW_RENDER_FAILED')).toMatchObject({
      type: 'error',
      code: 'VIDEO_PREVIEW_RENDER_FAILED',
    });
    expect(errorEvent('VIDEO_FRAME_EVICTED')).toMatchObject({
      code: 'VIDEO_FRAME_EVICTED',
    });
  });

  it('maps unknown or missing codes to VIDEO_PREVIEW_INVALID_STATE', () => {
    expect(errorEvent('NOT_A_CODE')).toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
    });
    expect(errorEvent(undefined)).toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
    });
  });
});

describe('toPreviewErrorCode', () => {
  it('knows every VideoBufferErrorCode value', () => {
    for (const code of Object.values(VideoBufferErrorCode)) {
      expect(toPreviewErrorCode(code)).toBe(code);
    }
  });
});
