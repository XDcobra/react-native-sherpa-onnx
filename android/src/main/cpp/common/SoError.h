#pragma once

/**
 * The one coded-error type of the shared C++ (both platforms).
 *
 * - `SoError` is a returned result: `code` is a static literal from a constexpr table (never
 *   built at run time), `message` stays empty on success, so a success costs no allocation.
 * - `SoCodedError` is the thrown form: code and message travel separately, the code is never
 *   baked into `what()`.
 *
 * The bridges hand both across in one place each: Android `so_throw_coded` (jni/jni_coded.h),
 * iOS `SoRejectIfFailed` / `SoRejectCoded` (ios/common/SoReject.h).
 */

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

/** Why a buffer check failed. */
enum class BufFail : uint8_t {
  None,
  NotFound,
  /** A live audio id that was moved into an offline buffer: always `AUDIO_BUFFER_INVALIDATED`. */
  Moved,
  /** The id names a buffer of another kind (another registry or the other family). */
  KindMismatch,
  /**
   * The buffer is not in the state the role needs: finalized where it must record (live), still
   * recording where it must be finished, populated where it must be empty (offline text) or
   * empty where it must be populated (the offline run checks have `Empty` and `OutputNotEmpty`
   * for the audio buffers they read and fill). The message says which.
   */
  NotRecording,
  /** An offline audio buffer an offline run reads holds no samples (or has no sample rate). */
  Empty,
  /** An offline audio buffer an offline run fills is not empty or not in memory. */
  OutputNotEmpty,
  SampleRateMismatch,
  ChannelCountMismatch,
  /** A malformed request (bad spec); never a state of the buffer. */
  Internal,
};

/** Code of a moved live audio buffer, whatever module asked. */
inline constexpr const char *kSoBufferInvalidatedCode = "AUDIO_BUFFER_INVALIDATED";

struct SoError {
  BufFail fail = BufFail::None;
  /** Static literal (or interned); nullptr means success. */
  const char *code = nullptr;
  /** Empty on success, so a success allocates nothing. */
  std::string message;
  /** Index of the failing spec in a multi-buffer check (buf_acquire_start), else -1. */
  int specIndex = -1;
  /**
   * The buffer a start check failed on (buf_acquire_start), else empty / nullptr. The bridges
   * hand them to JS as `userInfo.bufferId`, `userInfo.bufferRole` (`input`, `output`,
   * `auxiliary`) and `userInfo.bufferKind` (`liveAudio`, `offlineAudio`, `liveText`,
   * `offlineText`, `liveSegment`, `offlineSegment`): one code per condition and module, the
   * role says which buffer. `bufferKind` is the kind the buffer is when the id names a buffer of
   * another kind than the role asked for (`KindMismatch`); else the kind the role asked for.
   */
  std::string bufferId;
  const char *bufferRole = nullptr;
  const char *bufferKind = nullptr;

  explicit operator bool() const { return code != nullptr; }
};

/**
 * A thrown coded failure: code and message are kept apart (what() is the message only). Made
 * from a failed buffer check (`SoCodedError(const SoError &)`) it also names the buffer (id,
 * role, kind), which the bridges hand to JS as `userInfo` like a start rejection.
 */
class SoCodedError : public std::runtime_error {
 public:
  SoCodedError(std::string code, const std::string &message)
      : std::runtime_error(message), code_(std::move(code)) {}

  explicit SoCodedError(const SoError &error)
      : std::runtime_error(error.message),
        code_(error.code != nullptr ? error.code : ""),
        bufferId_(error.bufferId),
        bufferRole_(error.bufferRole),
        bufferKind_(error.bufferKind) {}

  const std::string &code() const noexcept { return code_; }
  const char *message() const noexcept { return what(); }
  /** The buffer the failure names (empty / nullptr when none; role and kind are literals). */
  const std::string &bufferId() const noexcept { return bufferId_; }
  const char *bufferRole() const noexcept { return bufferRole_; }
  const char *bufferKind() const noexcept { return bufferKind_; }

 private:
  std::string code_;
  std::string bufferId_;
  const char *bufferRole_ = nullptr;
  const char *bufferKind_ = nullptr;
};

/**
 * The one message of a moved live buffer: "<label> <id> was moved into an offline buffer and
 * is no longer valid". `label` is e.g. "Live audio buffer" or "Input live audio buffer".
 */
inline std::string so_moved_message(const char *label, const std::string &id) {
  std::string m(label);
  m += ' ';
  m += id;
  m += " was moved into an offline buffer and is no longer valid";
  return m;
}
