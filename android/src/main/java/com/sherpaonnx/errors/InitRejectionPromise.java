package com.sherpaonnx.errors;

import com.facebook.react.bridge.Arguments;
import com.facebook.react.bridge.Promise;
import com.facebook.react.bridge.WritableMap;

/**
 * The promise of an engine init. Every rejection of an init carries {@code userInfo.attempts}: a
 * {@code <MODULE>_INIT_FAILED} or {@code <MODULE>_OUT_OF_MEMORY} rejected without
 * {@code userInfo} (a failure before the first attempt: detection, a missing path, an invalid
 * configuration) gets an empty list, so {@code error.userInfo.attempts} is always an array.
 * Rejections that carry {@code userInfo} (the ones built from the attempt report,
 * {@link ProviderErrors#rejectInit}, {@link ProviderErrors#rejectOutOfMemory}) pass through
 * unchanged.
 *
 * <p>This is Java on purpose: the React Native {@code Promise} interface is Kotlin and its
 * {@code reject(code, ...)} parameters are {@code String} up to 0.83 and {@code String?} from
 * 0.84 on. A Kotlin override compiles against only one of the two, a Java override (platform
 * types) against both.
 */
public final class InitRejectionPromise implements Promise {

  /** Builds the {@code { attempts: [] }} map; replaced in unit tests, where the React Native maps need a native library. */
  public interface EmptyInfoFactory {
    WritableMap create();
  }

  private final Promise delegate;
  private final EmptyInfoFactory emptyInfo;

  public InitRejectionPromise(Promise delegate) {
    this(delegate, InitRejectionPromise::emptyAttemptsInfo);
  }

  public InitRejectionPromise(Promise delegate, EmptyInfoFactory emptyInfo) {
    this.delegate = delegate;
    this.emptyInfo = emptyInfo;
  }

  /** The codes of an init rejection that lists attempts. */
  public static boolean needsAttempts(String code) {
    return code != null && (code.endsWith("_INIT_FAILED") || code.endsWith("_OUT_OF_MEMORY"));
  }

  private static WritableMap emptyAttemptsInfo() {
    WritableMap info = Arguments.createMap();
    info.putArray("attempts", Arguments.createArray());
    return info;
  }

  private void rejectWith(String code, String message, Throwable throwable) {
    if (needsAttempts(code)) {
      delegate.reject(code, message, throwable, emptyInfo.create());
    } else {
      delegate.reject(code, message, throwable);
    }
  }

  @Override
  public void resolve(Object value) {
    delegate.resolve(value);
  }

  @Override
  public void reject(String code, String message) {
    rejectWith(code, message, null);
  }

  @Override
  public void reject(String code, Throwable throwable) {
    rejectWith(code, throwable != null ? throwable.getMessage() : null, throwable);
  }

  @Override
  public void reject(String code, String message, Throwable throwable) {
    rejectWith(code, message, throwable);
  }

  @Override
  public void reject(Throwable throwable) {
    delegate.reject(throwable);
  }

  @Override
  public void reject(Throwable throwable, WritableMap userInfo) {
    delegate.reject(throwable, userInfo);
  }

  @Override
  public void reject(String code, WritableMap userInfo) {
    delegate.reject(code, userInfo);
  }

  @Override
  public void reject(String code, Throwable throwable, WritableMap userInfo) {
    delegate.reject(code, throwable, userInfo);
  }

  @Override
  public void reject(String code, String message, WritableMap userInfo) {
    delegate.reject(code, message, userInfo);
  }

  @Override
  public void reject(String code, String message, Throwable throwable, WritableMap userInfo) {
    delegate.reject(code, message, throwable, userInfo);
  }

  @Override
  @Deprecated
  public void reject(String message) {
    delegate.reject(message);
  }
}
