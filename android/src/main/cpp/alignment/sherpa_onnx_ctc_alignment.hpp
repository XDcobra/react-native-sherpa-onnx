/**
 * Shared wav2vec2 CTC forced-alignment pipeline (preprocess, ONNX Runtime C API,
 * log-softmax, CTC backtrack, word/char intervals). Used from Android (JNI) and iOS (Objective-C++).
 *
 * Vocab-driven: blank/unk/word-delimiter and case folding are resolved from the
 * vocabulary (sidecar vocab.json, explicit JSON, or baked EN wav2vec2 defaults).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpa_onnx {
namespace ctc_alignment {

struct AlignmentInterval {
  std::string text;
  double start_s = 0.0;
  double end_s = 0.0;
};

struct CtcAlignmentResult {
  std::vector<AlignmentInterval> words;
  std::vector<AlignmentInterval> chars;
};

enum class CaseMode {
  kUpper,
  kLower,
  kNone,
};

struct AlignmentVocabProfile {
  std::unordered_map<std::string, int32_t> vocab;
  int32_t blankId = 0;
  int32_t unkId = 0;
  /** -1 when the vocab has no word-delimiter token (e.g. MMS FA). */
  int32_t wordDelimiterId = -1;
  CaseMode caseMode = CaseMode::kUpper;
  double frameSeconds = 0.02;
};

struct BuiltTokens {
  std::vector<int32_t> ids;
  /** Word index per id; -1 for emitted word-delimiter tokens. */
  std::vector<int32_t> wordIndex;
  std::vector<std::string> display;
};

/**
 * Resolve blank/unk/delimiter/case from vocab JSON content, sidecar vocab.json
 * next to model_path, or baked English wav2vec2-base-960h defaults.
 * @throws SoCodedError `ALIGNMENT_INIT_FAILED` when `vocab_json_utf8` (an explicit
 *   vocabulary) is not a usable vocabulary; only a sidecar that is unusable falls back to the
 *   defaults.
 */
AlignmentVocabProfile ResolveVocabProfile(
    const std::string& model_path,
    const std::string& vocab_json_utf8);

/**
 * Tokenize transcript against a vocab profile. Splits on Unicode whitespace;
 * emits delimiter ids only when profile.wordDelimiterId >= 0.
 */
BuiltTokens BuildTokens(const std::string& text_utf8, const AlignmentVocabProfile& profile);

/**
 * What creating a session reports about its provider, also when the creation fails (then the
 * exception carries only the message): the provider that runs and the attempt report.
 */
struct ProviderInfo {
  /** The provider that runs (the attempt that created the session); cpu until one exists. */
  std::string execution_provider = "cpu";
  /**
   * The attempt report (ProviderLadderResult::ReportJson) of the session's init, success or
   * failure; "" when the creation failed before it reached the attempt list.
   */
  std::string report;
};

/**
 * One alignment model: an ONNX Runtime session with its vocabulary profile, owned by one
 * engine (created with it, freed with it). The ONNX Runtime environment is shared by the
 * process; nothing else is. Runs of one session are serialised by its own mutex, sessions of
 * different engines run in parallel.
 */
class CtcAlignmentSession {
 public:
  /**
   * Builds the session: the vocabulary profile (explicit JSON, a sidecar vocab.json next to
   * model_path, or the baked English defaults) and the model under the provider attempt list
   * `provider` ("" is one cpu attempt). `info` (optional) is reset and filled with the
   * attempts, also when this throws.
   * @throws SoCodedError `ALIGNMENT_OPTIONS_INVALID` or `ALIGNMENT_INIT_FAILED` (also: an
   *   explicit vocabulary that is not usable); a provider failure off cpu as
   *   `ALIGNMENT_PROVIDER_FAILED` (the shared RunEngine text, split by the bridges); a typed
   *   bad_alloc when out of memory.
   */
  static std::shared_ptr<CtcAlignmentSession> Create(
      const std::string& model_path,
      const std::string& vocab_json_utf8,
      const std::string& provider = "",
      int32_t num_threads = 0,
      ProviderInfo* info = nullptr);

  ~CtcAlignmentSession();
  CtcAlignmentSession(const CtcAlignmentSession&) = delete;
  CtcAlignmentSession& operator=(const CtcAlignmentSession&) = delete;

  /**
   * Mono float PCM at source_sample_rate Hz -> 16 kHz -> normalize -> ORT -> CTC -> timings.
   * @throws SoCodedError (or another std::exception) on failure; off cpu a failed run is
   *   `ALIGNMENT_PROVIDER_FAILED` (the shared RunEngine text, split by the bridges).
   */
  CtcAlignmentResult Align(
      const std::string& text_utf8,
      const float* samples,
      size_t sample_count,
      int32_t source_sample_rate);

  /** The provider that runs (the attempt that created the session). */
  const std::string& ExecutionProvider() const;
  /** The attempt report of the session's init (ProviderLadderResult::ReportJson). */
  const std::string& ProviderReport() const;

 private:
  struct Impl;
  explicit CtcAlignmentSession(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

/**
 * The alignment engines of the process by instance id. An engine without a model is an entry
 * with a null session (proportional / estimated / vad need none). Holding a returned
 * shared_ptr keeps the session alive across a concurrent Remove, which only drops the
 * registry's reference.
 */
class CtcAlignmentSessionRegistry {
 public:
  static CtcAlignmentSessionRegistry& Instance();
  /** Registers (or replaces) `id`; `session` may be null. */
  void Add(const std::string& id, std::shared_ptr<CtcAlignmentSession> session);
  /** True when `id` is registered; `session` (optional) receives its session, possibly null. */
  bool Lookup(const std::string& id, std::shared_ptr<CtcAlignmentSession>* session) const;
  void Remove(const std::string& id);
  /**
   * Drops every engine of the process (a full teardown; a module instance frees only the ids it
   * registered, with Remove). Like Remove, a run that holds a session
   * keeps it alive until it returns; the sessions nothing holds are freed here.
   */
  void Clear();

 private:
  CtcAlignmentSessionRegistry() = default;
  mutable std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<CtcAlignmentSession>> sessions_;
};

}  // namespace ctc_alignment
}  // namespace sherpa_onnx
