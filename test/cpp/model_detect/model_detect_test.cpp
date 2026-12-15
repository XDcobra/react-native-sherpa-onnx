/**
 * model_detect_test.cpp
 *
 * Host-side GTest suite for STT and TTS model detection. Tests run without real model files:
 * they use path-only fixtures that describe the directory layout of ASR/TTS model assets
 * (e.g. from k2-fsa/sherpa-onnx asr-models and tts-models releases).
 *
 * Fixtures (ASR):
 *   - asr-models-structure.txt, asr-models-expected.csv (see collect-model-structures workflow).
 * Fixtures (TTS):
 *   - tts-models-structure.txt, tts-models-expected.csv (see collect-tts-model-structures workflow).
 * Fixtures (speech enhancement):
 *   - speech-enhancement-models-structure.txt, speech-enhancement-models-expected.csv
 *     (see collect-speech-enhancement-model-structures workflow).
 * Fixtures (source separation):
 *   - source-separation-models-structure.txt, source-separation-models-expected.csv
 *     (see collect-separation-model-structures workflow).
 * Fixtures (speaker embedding):
 *   - speaker-recongition-models-structure.txt, speaker-recongition-models-expected.csv
 *     (see collect-model-structures workflow, stream=speaker-embedding).
 * Fixtures (VAD):
 *   - asr-models-structure.txt + vad-models-expected.csv (VAD assets live in asr-models release).
 *
 * The tests build a FileEntry list from each structure file, call DetectSttModelFromFileList
 * or DetectTtsModelFromFileList (test-only APIs, no filesystem), and assert outcomes per CSV
 * (including full detect+validate for TTS: see DetectTtsFromFileListMatchesExpected). Run from
 * repo root so "test/fixtures" resolves, or set TEST_FIXTURES_DIR.
 */

#include "model_detect_test_utils.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-validate-stt.h"
#include "sherpa-onnx-validate-online-stt.h"
#include "sherpa-onnx-validate-tts.h"
#include "sherpa-onnx-validate-enhancement.h"
#include "sherpa-onnx-enhancement-catalog-metadata.h"
#include "sherpa-onnx-vad-catalog-metadata.h"
#include "sherpa-onnx-audio-tagging-catalog-metadata.h"
#include "sherpa-onnx-validate-separation.h"
#include "sherpa-onnx-validate-speaker-embedding.h"
#include "sherpa-onnx-validate-slid.h"
#include "sherpa-onnx-validate-kws.h"
#include "sherpa-onnx-validate-diarization.h"
#include "sherpa-onnx-validate-audio-tagging.h"
#include "sherpa-onnx-validate-vad.h"
#include "sherpa-onnx-validate-custom.h"
#include "sherpa-onnx-model-path-fill.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {

/** Returns the directory containing asr-models-structure.txt and asr-models-expected.csv.
 *  Uses env TEST_FIXTURES_DIR if set, otherwise "test/fixtures" (valid when CWD is repo root). */
std::string GetFixturesDir() {
    const char* env = std::getenv("TEST_FIXTURES_DIR");
    if (env && env[0] != '\0') return std::string(env);
    return "test/fixtures";
}

/**
 * FixturesExist
 *
 * Checks that ASR and TTS fixture files exist and are readable. Fails with a clear
 * error message if any of the structure or CSV files are missing (e.g. wrong working
 * directory or TEST_FIXTURES_DIR). Should run first so later tests do not abort with
 * cryptic parse errors.
 */
TEST(ModelDetectTest, FixturesExist) {
    std::string dir = GetFixturesDir();
    std::ifstream asrStruct(dir + "/asr-models-structure.txt");
    std::ifstream asrCsv(dir + "/asr-models-expected.csv");
    std::ifstream ttsStruct(dir + "/tts-models-structure.txt");
    std::ifstream ttsCsv(dir + "/tts-models-expected.csv");
    std::ifstream enhStruct(dir + "/speech-enhancement-models-structure.txt");
    std::ifstream enhCsv(dir + "/speech-enhancement-models-expected.csv");
    std::ifstream vadCsv(dir + "/vad-models-expected.csv");
    std::ifstream sepStruct(dir + "/source-separation-models-structure.txt");
    std::ifstream sepCsv(dir + "/source-separation-models-expected.csv");
    std::ifstream speakerStruct(dir + "/speaker-recongition-models-structure.txt");
    std::ifstream speakerCsv(dir + "/speaker-recongition-models-expected.csv");
    std::ifstream diarizationStruct(dir + "/speaker-segmentation-models-structure.txt");
    std::ifstream diarizationCsv(dir + "/speaker-segmentation-models-expected.csv");
    std::ifstream kwsStruct(dir + "/kws-models-structure.txt");
    std::ifstream kwsCsv(dir + "/kws-models-expected.csv");
    std::ifstream atStruct(dir + "/audio-tagging-models-structure.txt");
    std::ifstream atCsv(dir + "/audio-tagging-models-expected.csv");
    ASSERT_TRUE(asrStruct.is_open()) << "Missing: " << dir << "/asr-models-structure.txt";
    ASSERT_TRUE(asrCsv.is_open()) << "Missing: " << dir << "/asr-models-expected.csv";
    ASSERT_TRUE(ttsStruct.is_open()) << "Missing: " << dir << "/tts-models-structure.txt";
    ASSERT_TRUE(ttsCsv.is_open()) << "Missing: " << dir << "/tts-models-expected.csv";
    ASSERT_TRUE(enhStruct.is_open()) << "Missing: " << dir << "/speech-enhancement-models-structure.txt";
    ASSERT_TRUE(enhCsv.is_open()) << "Missing: " << dir << "/speech-enhancement-models-expected.csv";
    ASSERT_TRUE(vadCsv.is_open()) << "Missing: " << dir << "/vad-models-expected.csv";
    ASSERT_TRUE(sepStruct.is_open())
        << "Missing: " << dir << "/source-separation-models-structure.txt";
    ASSERT_TRUE(sepCsv.is_open()) << "Missing: " << dir << "/source-separation-models-expected.csv";
    ASSERT_TRUE(speakerStruct.is_open())
        << "Missing: " << dir << "/speaker-recongition-models-structure.txt";
    ASSERT_TRUE(speakerCsv.is_open())
        << "Missing: " << dir << "/speaker-recongition-models-expected.csv";
    ASSERT_TRUE(diarizationStruct.is_open())
        << "Missing: " << dir << "/speaker-segmentation-models-structure.txt";
    ASSERT_TRUE(diarizationCsv.is_open())
        << "Missing: " << dir << "/speaker-segmentation-models-expected.csv";
    ASSERT_TRUE(kwsStruct.is_open()) << "Missing: " << dir << "/kws-models-structure.txt";
    ASSERT_TRUE(kwsCsv.is_open()) << "Missing: " << dir << "/kws-models-expected.csv";
    ASSERT_TRUE(atStruct.is_open()) << "Missing: " << dir << "/audio-tagging-models-structure.txt";
    ASSERT_TRUE(atCsv.is_open()) << "Missing: " << dir << "/audio-tagging-models-expected.csv";
}

TEST(ModelDetectTest, DetectKwsFromFileListMatchesExpected) {
    const std::string dir = GetFixturesDir();
    const std::string structurePath = dir + "/kws-models-structure.txt";
    const std::string csvPath = dir + "/kws-models-expected.csv";
    std::string err;
    const auto blocks =
        model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;
    const auto expected = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        const auto it = expected.find(block.assetName);
        if (it == expected.end()) continue;
        ASSERT_EQ(it->second, "transducer") << "Unexpected KWS fixture kind";
        const auto files = model_detect_test::BuildFileEntriesFromPathLines(
            block.modelDir, block.pathLines);
        const auto result = sherpaonnx::DetectKwsModelFromFileList(
            files, block.modelDir, "auto", "");
        EXPECT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(result.selectedKind, sherpaonnx::KwsModelKind::kTransducer);
        EXPECT_TRUE(result.isStreaming);
        EXPECT_FALSE(result.paths.encoder.empty());
        EXPECT_FALSE(result.paths.decoder.empty());
        EXPECT_FALSE(result.paths.joiner.empty());
        EXPECT_FALSE(result.paths.tokens.empty());
        EXPECT_FALSE(result.paths.keywords.empty());
    }
}

TEST(ModelDetectValidation, KwsMissingKeywordsRejected) {
    const std::string root = "/tmp/kws-model";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt"});
    const auto result =
        sherpaonnx::DetectKwsModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.isStreaming);
    EXPECT_NE(result.error.find("keywords"), std::string::npos);
}

TEST(ModelDetectValidation, ValidateKwsPathsDirectOk) {
    sherpaonnx::KwsModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.joiner = "/m/joiner.onnx";
    paths.tokens = "/m/tokens.txt";
    paths.keywords = "/m/keywords.txt";
    auto v = sherpaonnx::ValidateKwsPaths(
        sherpaonnx::KwsModelKind::kTransducer, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateKwsPathsDirectMissingKeywords) {
    sherpaonnx::KwsModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.joiner = "/m/joiner.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateKwsPaths(
        sherpaonnx::KwsModelKind::kTransducer, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
    EXPECT_NE(v.error.find("keywords"), std::string::npos);
}

TEST(ModelDetectValidation, ValidateKwsPathsUnknownKindPassesThrough) {
    sherpaonnx::KwsModelPaths paths;
    auto v = sherpaonnx::ValidateKwsPaths(
        sherpaonnx::KwsModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, KwsNestedKeywordsAcceptedWithKwsName) {
    const std::string root = "/tmp/kws-model";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root,
        {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt",
         "test_wavs/keywords.txt"});
    const auto result =
        sherpaonnx::DetectKwsModelFromFileList(files, root, "auto", "");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(result.paths.keywords, "test_wavs/keywords.txt");
}

TEST(ModelDetectValidation, KwsNestedKeywordsRejectedWithoutKwsName) {
    // ASR-style transducer pack must not be claimed as KWS via incidental nested keywords.
    const std::string root = "/tmp/streaming-zipformer-en-20M";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root,
        {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt",
         "test_wavs/keywords.txt"});
    const auto result =
        sherpaonnx::DetectKwsModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.isStreaming);
    EXPECT_NE(result.error.find("nested keywords.txt"), std::string::npos);
}

TEST(ModelDetectTest, DetectAudioTaggingFromFileListMatchesExpected) {
    const std::string dir = GetFixturesDir();
    const std::string structurePath = dir + "/audio-tagging-models-structure.txt";
    const std::string csvPath = dir + "/audio-tagging-models-expected.csv";
    std::string err;
    const auto blocks =
        model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;
    const auto expected = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        const auto it = expected.find(block.assetName);
        if (it == expected.end()) continue;
        const auto expectedKind =
            model_detect_test::AudioTaggingKindFromString(it->second);
        if (expectedKind == sherpaonnx::AudioTaggingModelKind::kUnknown) continue;

        const auto files = model_detect_test::BuildFileEntriesFromPathLines(
            block.modelDir, block.pathLines);
        const auto result = sherpaonnx::DetectAudioTaggingModelFromFileList(
            files, block.modelDir, "auto", "");
        EXPECT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_FALSE(result.isStreaming) << "Asset " << block.assetName;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << it->second
            << " but got " << model_detect_test::AudioTaggingKindToString(result.selectedKind);
        EXPECT_FALSE(result.paths.model.empty()) << "Asset " << block.assetName;
        EXPECT_FALSE(result.paths.labels.empty()) << "Asset " << block.assetName;
        EXPECT_NE(result.paths.labels.find("class_labels_indices.csv"), std::string::npos)
            << "Asset " << block.assetName;
    }
}

TEST(ModelDetectValidation, AudioTaggingRejectsTransducerLayout) {
    const std::string root = "/tmp/asr-transducer";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root,
        {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt",
         "class_labels_indices.csv"});
    const auto result =
        sherpaonnx::DetectAudioTaggingModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("transducer"), std::string::npos);
}

TEST(ModelDetectValidation, AudioTaggingRejectsOnnxWithoutLabels) {
    const std::string root = "/tmp/speech-enhancement-gtcrn";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {"model.onnx"});
    const auto result =
        sherpaonnx::DetectAudioTaggingModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("class_labels_indices.csv"), std::string::npos);
}

TEST(ModelDetectValidation, AudioTaggingRejectsKwsLikeFileList) {
    const std::string root = "/tmp/sherpa-onnx-kws-zipformer";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root,
        {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt",
         "keywords.txt"});
    const auto result =
        sherpaonnx::DetectAudioTaggingModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
}

TEST(ModelDetectValidation, AudioTaggingRejectsGenericModelLabelsWithoutKindCue) {
    const std::string root = "/tmp/mystery-pack";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {"model.onnx", "class_labels_indices.csv"});
    const auto result =
        sherpaonnx::DetectAudioTaggingModelFromFileList(files, root, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("cannot infer kind"), std::string::npos);
}

/**
 * DetectSttFromFileListMatchesExpected
 *
 * Core test of STT model detection using path fixtures:
 *
 * 1. Loads asr-models-structure.txt and parses the blocks (one block per “# Asset: ...”
 *    with assetName, modelDir, and all path lines). Loads asr-models-expected.csv and
 *    creates a map asset_name -> model_type.
 *
 * 2. For each block for which there is an entry in the CSV:
 *    - If model_type == “unsupported”: Ensures detection does not crash; requires
 *      result.ok == false so initialization is never attempted. When the detector
 *      identifies the model as hardware-specific (RK35xx, Ascend, etc.), also
 *      asserts result.isHardwareSpecificUnsupported == true and non-empty error.
 *    - For known model_type: A FileEntry list is generated from the pathLines
 *      (only file paths, no directory lines). DetectSttModelFromFileList(files, modelDir,
 *      nullopt, “auto”) is called. The test requires result.ok and that result.selectedKind
*      corresponds to the child expected from the CSV (e.g., “paraformer” -> kParaformer,
*      “zipformer” -> kTransducer).
 *
 * Blocks without a CSV entry are skipped. Unknown model_type strings (SttKindFromString
 * returns kUnknown) are also skipped. This allows new assets to appear in the structure file
 * as soon as they have been added to the CSV with a valid or “unsupported” model_type.
 */
TEST(ModelDetectTest, DetectSttFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/asr-models-structure.txt";
    std::string csvPath = dir + "/asr-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectSttModelFromFileList(
                files, block.modelDir, "auto", std::nullopt);
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName
                << ": unsupported must not report ok=true so initialization is not attempted.";
            EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(sherpaonnx::SttModelKind::kUnknown))
                << "Asset " << block.assetName
                << ": unsupported must be detected as unknown kind (got " << model_detect_test::SttKindToString(result.selectedKind) << ").";
            if (result.isHardwareSpecificUnsupported) {
                EXPECT_FALSE(result.error.empty())
                    << "Asset " << block.assetName << ": hardware-specific unsupported must return an error message.";
            }
            continue;
        }

        sherpaonnx::SttModelKind expectedKind = model_detect_test::SttKindFromString(expectedType);
        if (expectedKind == sherpaonnx::SttModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectSttModelFromFileList(
            files, block.modelDir, "auto", std::nullopt);

        EXPECT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        if (!result.ok) continue;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got " << model_detect_test::SttKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

/**
 * DetectTtsFromFileListMatchesExpected
 *
 * TTS counterpart of DetectSttFromFileListMatchesExpected. Loads tts-models-structure.txt
 * and tts-models-expected.csv, builds FileEntry lists per asset block, calls
 * DetectTtsModelFromFileList(files, modelDir, "auto"), and asserts the outcome matches the CSV:
 *
 * - Known types (vits, matcha, kokoro, kitten, pocket, zipvoice): result.ok == true and
 *   selectedKind matches. This is the full pipeline (detect + ValidateTtsPaths): ok means the
 *   layout is sufficient for native init, not merely “looks like” a type.
 * - model_type == "unsupported": not init-ready / unknown kind; result.ok == false and
 *   selectedKind == kUnknown (e.g. hardware-specific or non-model assets).
 * - model_type == "zipvoice_rejected": classified as Zipvoice but ValidateTtsPaths fails
 *   (e.g. distill-only layout without vocoder). Expects ok == false, non-empty error,
 *   selectedKind still kZipvoice. Lexicon is optional.
 *
 * Note: espeak-ng-data is ignored. A Piper folder with only espeak-ng-data (no
 * lexicon) still detects as valid; lexicon is optional at detect time.
 */
TEST(ModelDetectTest, DetectTtsFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/tts-models-structure.txt";
    std::string csvPath = dir + "/tts-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectTtsModelFromFileList(files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(sherpaonnx::TtsModelKind::kUnknown))
                << "Asset " << block.assetName
                << ": unsupported must be detected as unknown kind (got " << model_detect_test::TtsKindToString(result.selectedKind) << ").";
            continue;
        }

        if (expectedType == "zipvoice_rejected") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectTtsModelFromFileList(files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName
                << ": Zipvoice layout from release must be rejected when required files are missing: "
                << result.error;
            EXPECT_FALSE(result.error.empty())
                << "Asset " << block.assetName << ": rejection must include an error message.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::TtsModelKind::kZipvoice))
                << "Asset " << block.assetName
                << ": expected kZipvoice before validation failure (got "
                << model_detect_test::TtsKindToString(result.selectedKind) << ").";
            std::string errLower = result.error;
            std::transform(errLower.begin(), errLower.end(), errLower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            EXPECT_NE(errLower.find("zipvoice"), std::string::npos)
                << "Asset " << block.assetName << ": expected Zipvoice context in error, got: " << result.error;
            continue;
        }

        sherpaonnx::TtsModelKind expectedKind = model_detect_test::TtsKindFromString(expectedType);
        if (expectedKind == sherpaonnx::TtsModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectTtsModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got " << model_detect_test::TtsKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

/**
 * DetectEnhancementFromFileListMatchesExpected
 *
 * Loads speech-enhancement-models-structure.txt and speech-enhancement-models-expected.csv
 * (k2-fsa/sherpa-onnx speech-enhancement-models release). Each asset is typically a single .onnx;
 * fixtures use model dir "." and path ./<basename>.onnx.
 */
TEST(ModelDetectTest, DetectSeparationFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/source-separation-models-structure.txt";
    std::string csvPath = dir + "/source-separation-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(
                block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectSeparationModelFromFileList(
                files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::SeparationModelKind::kUnknown))
                << "Asset " << block.assetName;
            continue;
        }

        sherpaonnx::SeparationModelKind expectedKind =
            model_detect_test::SeparationKindFromString(expectedType);
        if (expectedKind == sherpaonnx::SeparationModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(
            block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectSeparationModelFromFileList(
            files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got " << model_detect_test::SeparationKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

TEST(ModelDetectTest, DetectEnhancementFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/speech-enhancement-models-structure.txt";
    std::string csvPath = dir + "/speech-enhancement-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::EnhancementModelKind::kUnknown))
                << "Asset " << block.assetName;
            continue;
        }

        sherpaonnx::EnhancementModelKind expectedKind = model_detect_test::EnhancementKindFromString(expectedType);
        if (expectedKind == sherpaonnx::EnhancementModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got " << model_detect_test::EnhancementKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

TEST(ModelDetectTest, DetectSpeakerEmbeddingFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/speaker-recongition-models-structure.txt";
    std::string csvPath = dir + "/speaker-recongition-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files =
                model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectSpeakerEmbeddingModelFromFileList(
                files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::SpeakerEmbeddingModelKind::kUnknown))
                << "Asset " << block.assetName;
            continue;
        }

        sherpaonnx::SpeakerEmbeddingModelKind expectedKind =
            model_detect_test::SpeakerEmbeddingKindFromString(expectedType);
        if (expectedKind == sherpaonnx::SpeakerEmbeddingModelKind::kUnknown)
            continue;

        auto files =
            model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result =
            sherpaonnx::DetectSpeakerEmbeddingModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_FALSE(result.isStreaming) << "Asset " << block.assetName;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got "
            << model_detect_test::SpeakerEmbeddingKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

TEST(ModelDetectTest, DetectDiarizationFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/speaker-segmentation-models-structure.txt";
    std::string csvPath = dir + "/speaker-segmentation-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files =
                model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectDiarizationModelFromFileList(
                files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::DiarizationModelKind::kUnknown))
                << "Asset " << block.assetName;
            continue;
        }

        sherpaonnx::DiarizationModelKind expectedKind =
            model_detect_test::DiarizationKindFromString(expectedType);
        if (expectedKind == sherpaonnx::DiarizationModelKind::kUnknown)
            continue;

        auto files =
            model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result =
            sherpaonnx::DetectDiarizationModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_FALSE(result.isStreaming) << "Asset " << block.assetName;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got "
            << model_detect_test::DiarizationKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
        EXPECT_FALSE(result.paths.model.empty()) << "Asset " << block.assetName;
        EXPECT_NE(result.paths.model.find("model.onnx"), std::string::npos)
            << "Asset " << block.assetName
            << ": prefer model.onnx over int8, got " << result.paths.model;
    }
}

TEST(ModelDetectTest, DetectDiarizationSortformerWithMetadata) {
    const std::string modelDir = "m/diar_streaming_sortformer_4spk-v2.1";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        modelDir, {
            modelDir + "/model.onnx",
            modelDir + "/metadata.json",
            modelDir + "/LICENSE",
        });

    auto result = sherpaonnx::DetectDiarizationModelFromFileList(files, modelDir, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(result.selectedKind, sherpaonnx::DiarizationModelKind::kSortformer);
    EXPECT_EQ(result.paths.model, modelDir + "/model.onnx");
    EXPECT_EQ(result.paths.metadata, modelDir + "/metadata.json");
}

TEST(ModelDetectTest, DetectDiarizationSortformerWithoutMetadata) {
    const std::string modelDir = "m/diar_streaming_sortformer_4spk-v2.1";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        modelDir, {
            modelDir + "/model.onnx",
            modelDir + "/LICENSE",
        });

    auto result = sherpaonnx::DetectDiarizationModelFromFileList(files, modelDir, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(result.selectedKind, sherpaonnx::DiarizationModelKind::kSortformer);
    EXPECT_EQ(result.paths.model, modelDir + "/model.onnx");
    EXPECT_TRUE(result.paths.metadata.empty());
}

TEST(ModelDetectTest, DetectDiarizationNemotronMapsToSortformer) {
    const std::string modelDir = "m/diar_streaming_nemotron3_sortformer_8spk-int8";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        modelDir, {
            modelDir + "/model.onnx",
            modelDir + "/model.onnx_data",
            modelDir + "/metadata.json",
            modelDir + "/LICENSE",
        });

    auto result = sherpaonnx::DetectDiarizationModelFromFileList(files, modelDir, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(result.selectedKind, sherpaonnx::DiarizationModelKind::kSortformer);
    EXPECT_EQ(result.paths.model, modelDir + "/model.onnx");
    EXPECT_EQ(result.paths.metadata, modelDir + "/metadata.json");
}

TEST(ModelDetectTest, DetectPunctuationFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/punctuation-models-structure.txt";
    std::string csvPath = dir + "/punctuation-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        sherpaonnx::PunctuationModelKind expectedKind = model_detect_test::PunctuationKindFromString(
            expectedType
        );
        if (expectedKind == sherpaonnx::PunctuationModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectPunctuationModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType
            << " but got " << model_detect_test::PunctuationKindToString(result.selectedKind);
        if (expectedType == "cnn_bilstm") {
            EXPECT_TRUE(result.isStreaming)
                << "Asset " << block.assetName << " should report streaming (online) compatibility";
        } else if (expectedType == "ct_transformer") {
            EXPECT_FALSE(result.isStreaming) << "Asset " << block.assetName << " is offline CT";
        }
    }
}

TEST(ModelDetectTest, DetectOcrFromFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/ocr-models-structure.txt";
    std::string csvPath = dir + "/ocr-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        sherpaonnx::OcrModelKind expectedKind =
            model_detect_test::OcrKindFromString(expectedType);
        if (expectedKind == sherpaonnx::OcrModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(
            block.modelDir, block.pathLines);
        auto result =
            sherpaonnx::DetectOcrModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType
            << " but got " << model_detect_test::OcrKindToString(result.selectedKind);
        if (expectedKind == sherpaonnx::OcrModelKind::kPpocr) {
            EXPECT_FALSE(result.paths.det.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.rec.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.rec_dict.empty()) << block.assetName;
        } else if (expectedKind == sherpaonnx::OcrModelKind::kDoctr) {
            EXPECT_FALSE(result.paths.det.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.rec.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.manifest.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.rec_dict.empty()) << block.assetName;
        } else if (expectedKind == sherpaonnx::OcrModelKind::kDocVlm) {
            EXPECT_FALSE(result.paths.vision_encoder.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.vision_encoder_data.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.embed_tokens.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.embed_tokens_data.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.decoder.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.decoder_data.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.tokenizer.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.manifest.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.det.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.rec.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.cls.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.rec_dict.empty()) << block.assetName;
        } else if (expectedKind == sherpaonnx::OcrModelKind::kPaddleocrVl) {
            EXPECT_FALSE(result.paths.vision_encoder.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.embedding.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.decoder.empty()) << block.assetName;
            EXPECT_FALSE(result.paths.tokenizer.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.embed_tokens.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.det.empty()) << block.assetName;
            EXPECT_TRUE(result.paths.rec.empty()) << block.assetName;
        }
    }
}

TEST(ModelDetectTest, DetectOcrDoctrFromFileList) {
    const std::string root = "doctr-test-pack";
    std::vector<std::string> lines = {
        root + "/",
        root + "/det.onnx",
        root + "/rec.onnx",
        root + "/ocr_manifest.json",
    };
    auto files = model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
    EXPECT_FALSE(result.paths.det.empty());
    EXPECT_FALSE(result.paths.rec.empty());
    EXPECT_FALSE(result.paths.manifest.empty());
    EXPECT_TRUE(result.paths.rec_dict.empty());
}

TEST(ModelDetectTest, DetectOcrExplicitDoctrType) {
    const std::string root = "onnxtr-pack";
    std::vector<std::string> lines = {
        root + "/",
        root + "/det.onnx",
        root + "/rec.onnx",
        root + "/ocr_manifest.json",
    };
    auto files = model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "doctr");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
}

TEST(ModelDetectTest, DetectOcrDoctrFailsWithoutManifest) {
    const std::string root = "doctr-no-manifest";
    std::vector<std::string> lines = {
        root + "/",
        root + "/det.onnx",
        root + "/rec.onnx",
    };
    auto files = model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "doctr");
    EXPECT_FALSE(result.ok);
}

TEST(ModelDetectTest, DetectOcrDoctrNameOnly) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "doctr-mobile", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
    EXPECT_GE(result.detectionSources.size(), 2u);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kDirName),
              result.detectionSources.end());
}

TEST(ModelDetectTest, DetectOcrAcceptsAlternateFilenames) {
    const std::string root = "alt-ppocr-pack";
    std::vector<std::string> lines = {
        root + "/",
        root + "/detection.onnx",
        root + "/recognition.onnx",
        root + "/orientation.onnx",
        root + "/inference.yml",
    };
    auto files = model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPpocr);
    EXPECT_NE(result.paths.det.find("detection.onnx"), std::string::npos);
    EXPECT_NE(result.paths.rec.find("recognition.onnx"), std::string::npos);
    EXPECT_NE(result.paths.rec_dict.find("inference.yml"), std::string::npos);
    EXPECT_NE(result.paths.cls.find("orientation.onnx"), std::string::npos);
}

TEST(ModelDetectTest, DetectOcrFailsWithoutRecDict) {
    const std::string root = "incomplete-ppocr";
    std::vector<std::string> lines = {
        root + "/",
        root + "/det.onnx",
        root + "/rec.onnx",
    };
    auto files = model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kUnknown);
}

TEST(ModelDetectTest, OcrKindStringsMapDocVlmAliases) {
    using sherpaonnx::OcrModelKind;
    EXPECT_EQ(model_detect_test::OcrKindFromString("doc_vlm"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindFromString("docvlm"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindFromString("doc-vlm"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindFromString("granite-docling"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindFromString("docling"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindFromString("DocVlm"), OcrModelKind::kDocVlm);
    EXPECT_EQ(model_detect_test::OcrKindToString(OcrModelKind::kDocVlm), "doc_vlm");
    EXPECT_EQ(model_detect_test::OcrKindFromString("doctr"), OcrModelKind::kDoctr);
    EXPECT_EQ(model_detect_test::OcrKindFromString("doc-tr"), OcrModelKind::kDoctr);
    EXPECT_NE(model_detect_test::OcrKindFromString("docvlm"), OcrModelKind::kDoctr);
    EXPECT_EQ(model_detect_test::OcrKindFromString("nemotron_parse"),
              OcrModelKind::kNemotronParse);
    EXPECT_EQ(model_detect_test::OcrKindFromString("nemotron-parse"),
              OcrModelKind::kNemotronParse);
    EXPECT_EQ(model_detect_test::OcrKindToString(OcrModelKind::kNemotronParse),
              "nemotron_parse");
    EXPECT_EQ(model_detect_test::OcrKindFromString("nemotron"),
              OcrModelKind::kUnknown);
    EXPECT_EQ(model_detect_test::OcrKindFromString("paddleocr_vl"),
              OcrModelKind::kPaddleocrVl);
    EXPECT_EQ(model_detect_test::OcrKindFromString("paddleocr-vl"),
              OcrModelKind::kPaddleocrVl);
    EXPECT_EQ(model_detect_test::OcrKindToString(OcrModelKind::kPaddleocrVl),
              "paddleocr_vl");
    EXPECT_EQ(model_detect_test::OcrKindFromString("paddleocr"),
              OcrModelKind::kPpocr);
}

std::vector<std::string> DocVlmFileLines(const std::string& root,
                                        bool includeDecoderData,
                                        bool useTokenizerJson) {
    std::vector<std::string> lines = {
        root + "/",
        root + "/vision_encoder.onnx",
        root + "/vision_encoder.onnx_data",
        root + "/embed_tokens.onnx",
        root + "/embed_tokens.onnx_data",
        root + "/decoder_model_merged.onnx",
    };
    if (includeDecoderData) {
        lines.push_back(root + "/decoder_model_merged.onnx_data");
    }
    lines.push_back(root + (useTokenizerJson ? "/tokenizer.json"
                                             : "/tokenizer_config.json"));
    lines.push_back(root + "/ocr_manifest.json");
    return lines;
}

std::vector<std::string> DocVlmSuffixedFileLines(const std::string& root,
                                                 const std::string& suffix) {
    return {
        root + "/",
        root + "/vision_encoder" + suffix + ".onnx",
        root + "/vision_encoder" + suffix + ".onnx_data",
        root + "/embed_tokens" + suffix + ".onnx",
        root + "/embed_tokens" + suffix + ".onnx_data",
        root + "/decoder_model_merged" + suffix + ".onnx",
        root + "/decoder_model_merged" + suffix + ".onnx_data",
        root + "/tokenizer.json",
        root + "/ocr_manifest.json",
    };
}

void ExpectDocVlmPathsFilled(const sherpaonnx::OcrDetectResult& result) {
    EXPECT_FALSE(result.paths.vision_encoder.empty());
    EXPECT_FALSE(result.paths.vision_encoder_data.empty());
    EXPECT_FALSE(result.paths.embed_tokens.empty());
    EXPECT_FALSE(result.paths.embed_tokens_data.empty());
    EXPECT_FALSE(result.paths.decoder.empty());
    EXPECT_FALSE(result.paths.decoder_data.empty());
    EXPECT_FALSE(result.paths.tokenizer.empty());
    EXPECT_FALSE(result.paths.manifest.empty());
    EXPECT_TRUE(result.paths.det.empty());
    EXPECT_TRUE(result.paths.rec.empty());
    EXPECT_TRUE(result.paths.rec_dict.empty());
}

TEST(ModelDetectTest, DetectOcrDocVlmFromFileList) {
    const std::string root = "docvlm-granite-258m";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmFileLines(root, true, true));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
    ExpectDocVlmPathsFilled(result);
}

TEST(ModelDetectTest, DetectOcrExplicitDocVlmAlias) {
    const std::string root = "docvlm-granite-258m";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmFileLines(root, true, true));
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "granite-docling");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);

    auto cased = sherpaonnx::DetectOcrModelFromFileList(files, root, "DocVlm");
    ASSERT_TRUE(cased.ok) << cased.error;
    EXPECT_EQ(cased.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
}

TEST(ModelDetectTest, DetectOcrDocVlmFailsWithoutDecoderData) {
    const std::string root = "docvlm-missing-decoder-data";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmFileLines(root, false, true));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "doc_vlm");
    EXPECT_FALSE(result.ok);
}

TEST(ModelDetectTest, DetectOcrDocVlmTokenizerConfigIsNotTokenizer) {
    const std::string root = "docvlm-tokenizer-config";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmFileLines(root, true, false));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kUnknown);
}

TEST(ModelDetectTest, DetectOcrDocVlmNameOnly) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "docvlm-granite-258m-fp32", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
    EXPECT_NE(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kDirName),
              result.detectionSources.end());
}

TEST(ModelDetectTest, DetectOcrDoclingNameOnlyIsDocVlm) {
    auto result = sherpaonnx::DetectOcrModelFromFileList({}, "docling", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
}

TEST(ModelDetectTest, DetectOcrDoctrNameOnlyUnchanged) {
    auto result = sherpaonnx::DetectOcrModelFromFileList({}, "doctr-mobile", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
}

struct ScopedOcrDir {
    std::string path;
    explicit ScopedOcrDir(const std::string& leaf) {
        path = std::string(::testing::TempDir()) + "ocr-doc-vlm-" + leaf;
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedOcrDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    ScopedOcrDir(const ScopedOcrDir&) = delete;
    ScopedOcrDir& operator=(const ScopedOcrDir&) = delete;
    void Touch(const std::string& name) const {
        std::ofstream out(path + "/" + name, std::ios::binary);
    }
    void Write(const std::string& name, const std::string& body) const {
        std::ofstream out(path + "/" + name, std::ios::binary);
        out << body;
    }
};

void TouchDocVlmOctet(const ScopedOcrDir& dir) {
    dir.Touch("vision_encoder.onnx");
    dir.Touch("vision_encoder.onnx_data");
    dir.Touch("embed_tokens.onnx");
    dir.Touch("embed_tokens.onnx_data");
    dir.Touch("decoder_model_merged.onnx");
    dir.Touch("decoder_model_merged.onnx_data");
    dir.Touch("tokenizer.json");
    dir.Touch("ocr_manifest.json");
}

TEST(ModelDetectTest, DetectOcrManifestFamilyDocVlmWinsOverDetRec) {
    ScopedOcrDir dir("family-doc-vlm");
    TouchDocVlmOctet(dir);
    dir.Touch("det.onnx");
    dir.Touch("rec.onnx");
    dir.Write("ocr_manifest.json", "{\"family\":\"doc_vlm\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
    EXPECT_TRUE(result.paths.det.empty());
    EXPECT_TRUE(result.paths.rec.empty());
    EXPECT_FALSE(result.paths.vision_encoder.empty());
}

TEST(ModelDetectTest, DetectOcrManifestFamilyDoctrKeepsDoctrLayout) {
    ScopedOcrDir dir("family-doctr");
    TouchDocVlmOctet(dir);
    dir.Touch("det.onnx");
    dir.Touch("rec.onnx");
    dir.Write("ocr_manifest.json", "{\"family\":\"doctr\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDoctr);
    EXPECT_TRUE(result.paths.vision_encoder.empty());
    EXPECT_FALSE(result.paths.det.empty());
    EXPECT_FALSE(result.paths.rec.empty());
}

TEST(ModelDetectTest, DetectOcrManifestFamilyDoctrDoesNotFallThrough) {
    ScopedOcrDir dir("family-doctr-no-det");
    TouchDocVlmOctet(dir);
    dir.Write("ocr_manifest.json", "{\"family\":\"doctr\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
}

TEST(ModelDetectTest, DetectOcrNoFamilyKeyUsesDocVlmLayout) {
    ScopedOcrDir dir("no-family");
    TouchDocVlmOctet(dir);
    dir.Write("ocr_manifest.json", "{\"arch\":\"granite-docling\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
}

TEST(ModelDetectTest, MatchesQuantizationFp16ExcludesQ4f16) {
    using sherpaonnx::model_detect::MatchesQuantization;
    EXPECT_TRUE(MatchesQuantization("vision_encoder_fp16.onnx", "fp16"));
    EXPECT_FALSE(MatchesQuantization("vision_encoder_q4f16.onnx", "fp16"));
    EXPECT_TRUE(MatchesQuantization("vision_encoder_q4f16.onnx", "q4f16"));
    EXPECT_TRUE(MatchesQuantization("vision_encoder_quantized.onnx", "q8"));
    EXPECT_FALSE(MatchesQuantization("vision_encoder_quantized.onnx", "int8"));
    EXPECT_TRUE(MatchesQuantization("det.int8.onnx", "int8"));
    EXPECT_FALSE(MatchesQuantization("vision_encoder.onnx", "fp16"));
}

TEST(ModelDetectTest, DetectOcrDocVlmFlattenFolderFp16) {
    const std::string root = "docvlm-granite-258m-fp16";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmFileLines(root, true, true));
    auto ok = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto", "fp16");
    ASSERT_TRUE(ok.ok) << ok.error;
    EXPECT_EQ(ok.selectedKind, sherpaonnx::OcrModelKind::kDocVlm);
    EXPECT_NE(ok.paths.vision_encoder.find("vision_encoder.onnx"), std::string::npos);

    // A variant the pack does not have falls back to the file it has.
    auto fallback =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "auto", "q4f16");
    ASSERT_TRUE(fallback.ok) << fallback.error;
    EXPECT_NE(fallback.paths.vision_encoder.find("vision_encoder.onnx"), std::string::npos);
}

TEST(ModelDetectTest, DetectOcrDocVlmHubTwinsPickQ4f16) {
    const std::string root = "hub-mixed";
    auto unsuffixed = DocVlmFileLines(root, true, true);
    auto q4 = DocVlmSuffixedFileLines(root, "_q4f16");
    unsuffixed.insert(unsuffixed.end(), q4.begin(), q4.end());
    auto files =
        model_detect_test::BuildFileEntriesFromPathLines(root, unsuffixed);

    auto q4hit =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "doc_vlm", "q4f16");
    ASSERT_TRUE(q4hit.ok) << q4hit.error;
    EXPECT_NE(q4hit.paths.vision_encoder.find("vision_encoder_q4f16.onnx"),
              std::string::npos);
    EXPECT_NE(q4hit.paths.decoder_data.find("decoder_model_merged_q4f16.onnx_data"),
              std::string::npos);

    auto fp16hit =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "doc_vlm", "fp16");
    EXPECT_TRUE(fp16hit.ok) << fp16hit.error;
}

TEST(ModelDetectTest, DetectOcrDocVlmQuantizedTripleIsQ8) {
    const std::string root = "hub-q8";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, DocVlmSuffixedFileLines(root, "_quantized"));
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "auto", "q8");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_NE(result.paths.embed_tokens.find("embed_tokens_quantized.onnx"),
              std::string::npos);
}

TEST(ModelDetectTest, DetectOcrPpocrPicksInt8Det) {
    const std::string root = "ppocr-int8-mix";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {root + "/det.onnx", root + "/det.int8.onnx", root + "/rec.onnx",
               root + "/rec.int8.onnx", root + "/rec_inference.yml"});
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "ppocr", "int8");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_NE(result.paths.det.find("det.int8.onnx"), std::string::npos);
    EXPECT_NE(result.paths.rec.find("rec.int8.onnx"), std::string::npos);
}

std::vector<std::string> NemotronParseFileLines(const std::string& root) {
    auto lines = DocVlmFileLines(root, true, true);
    lines.push_back(root + "/patch_embed.onnx");
    lines.push_back(root + "/patch_embed.onnx_data");
    lines.push_back(root + "/pos_embed.npy");
    return lines;
}

void TouchNemotronParsePack(const ScopedOcrDir& dir) {
    TouchDocVlmOctet(dir);
    dir.Touch("patch_embed.onnx");
    dir.Touch("patch_embed.onnx_data");
    dir.Touch("pos_embed.npy");
}

TEST(ModelDetectTest, DetectOcrNemotronParseFromFileList) {
    const std::string root = "nemotron-3.5-parse-int8";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, NemotronParseFileLines(root));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kNemotronParse);
    ExpectDocVlmPathsFilled(result);
    EXPECT_FALSE(result.paths.patch_embed.empty());
    EXPECT_FALSE(result.paths.pos_embed.empty());
}

TEST(ModelDetectTest, DetectOcrExplicitNemotronParseAlias) {
    const std::string root = "nemotron-3.5-parse-int8";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, NemotronParseFileLines(root));
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "nemotron-parse");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kNemotronParse);
}

TEST(ModelDetectTest, DetectOcrBareNemotronIsNotOcr) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "nemotron-ctc-en", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kUnknown);
}

TEST(ModelDetectTest, DetectOcrNemotronParseNameOnly) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "nemotron-3.5-parse-int8", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kNemotronParse);
}

TEST(ModelDetectTest, DetectOcrManifestFamilyNemotronParseWinsOverGraniteOctet) {
    ScopedOcrDir dir("family-nemotron");
    TouchNemotronParsePack(dir);
    dir.Write("ocr_manifest.json", "{\"family\":\"nemotron_parse\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kNemotronParse);
    EXPECT_FALSE(result.paths.patch_embed.empty());
    EXPECT_FALSE(result.paths.pos_embed.empty());
}

std::vector<std::string> PaddleocrVlFileLines(const std::string& root,
                                              bool includeData,
                                              const std::string& suffix = "") {
    std::vector<std::string> lines = {
        root + "/",
        root + "/vision_encoder" + suffix + ".onnx",
        root + "/embedding" + suffix + ".onnx",
        root + "/decoder" + suffix + ".onnx",
        root + "/tokenizer.json",
        root + "/ocr_manifest.json",
    };
    if (includeData) {
        lines.push_back(root + "/vision_encoder" + suffix + ".onnx_data");
        lines.push_back(root + "/embedding" + suffix + ".onnx_data");
        lines.push_back(root + "/decoder" + suffix + ".onnx_data");
    }
    return lines;
}

void TouchPaddleocrVlGroup(const ScopedOcrDir& dir, bool includeData) {
    dir.Touch("vision_encoder.onnx");
    dir.Touch("embedding.onnx");
    dir.Touch("decoder.onnx");
    dir.Touch("tokenizer.json");
    if (includeData) {
        dir.Touch("vision_encoder.onnx_data");
        dir.Touch("embedding.onnx_data");
        dir.Touch("decoder.onnx_data");
    }
}

TEST(ModelDetectTest, DetectOcrPaddleocrVlFromFileList) {
    const std::string root = "community-paddleocr-vl-pack";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, PaddleocrVlFileLines(root, true));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
    EXPECT_FALSE(result.paths.vision_encoder.empty());
    EXPECT_FALSE(result.paths.embedding.empty());
    EXPECT_FALSE(result.paths.decoder.empty());
    EXPECT_FALSE(result.paths.tokenizer.empty());
    EXPECT_TRUE(result.paths.embed_tokens.empty());
}

TEST(ModelDetectTest, DetectOcrPaddleocrVlWithoutExternalData) {
    const std::string root = "paddleocr-vl-self-contained";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, PaddleocrVlFileLines(root, false));
    auto result = sherpaonnx::DetectOcrModelFromFileList(files, root, "auto");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
    EXPECT_TRUE(result.paths.embedding_data.empty());
}

TEST(ModelDetectTest, DetectOcrPaddleocrVlSuffixedQuantGroup) {
    const std::string root = "paddleocr-vl-fp16-mix";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, PaddleocrVlFileLines(root, true, "_fp16"));
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "auto", "fp16");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
    EXPECT_NE(result.paths.decoder.find("decoder_fp16.onnx"), std::string::npos);
    EXPECT_NE(result.paths.embedding.find("embedding_fp16.onnx"),
              std::string::npos);
}

TEST(ModelDetectTest, DetectOcrPaddleocrVlNameIsNotPpocr) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "paddleocr-vl-1.6-fp16", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
    EXPECT_NE(result.selectedKind, sherpaonnx::OcrModelKind::kPpocr);
}

TEST(ModelDetectTest, DetectOcrExplicitPaddleocrVlAlias) {
    const std::string root = "community-paddleocr-vl-pack";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, PaddleocrVlFileLines(root, true));
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "paddleocr-vl");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
}

TEST(ModelDetectTest, DetectOcrBarePaddleocrIsPpocrNotVl) {
    auto result = sherpaonnx::DetectOcrModelFromFileList(
        {}, "paddleocrv4-server", "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPpocr);
    EXPECT_NE(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
}

TEST(ModelDetectTest, DetectOcrManifestFamilyPaddleocrVlWins) {
    ScopedOcrDir dir("family-paddleocr-vl");
    TouchPaddleocrVlGroup(dir, true);
    dir.Write("ocr_manifest.json", "{\"family\":\"paddleocr_vl\"}");
    auto result = sherpaonnx::DetectOcrModel(
        std::optional<std::string>(dir.path), std::nullopt, "auto", "");
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::OcrModelKind::kPaddleocrVl);
    EXPECT_FALSE(result.paths.embedding.empty());
}

TEST(UnifiedModelDetectTest, PaddleocrVlDirectoryIsOcrNotEnhancement) {
    ScopedOcrDir dir("unified-paddleocr-vl");
    TouchPaddleocrVlGroup(dir, true);
    dir.Write("ocr_manifest.json", "{\"family\":\"paddleocr_vl\"}");
    auto result = sherpaonnx::DetectModel(
        std::optional<std::string>(dir.path), std::nullopt);
    EXPECT_TRUE(result.matched) << result.error << " category=" << result.category
                                << " type=" << result.modelType;
    EXPECT_EQ(result.category, "ocr");
    EXPECT_EQ(result.modelType, "paddleocr_vl");
}

TEST(ModelDetectTest, DetectOcrNemotronParseFailsWithoutPosEmbed) {
    const std::string root = "nemotron-missing-pos";
    auto lines = DocVlmFileLines(root, true, true);
    lines.push_back(root + "/patch_embed.onnx");
    auto files =
        model_detect_test::BuildFileEntriesFromPathLines(root, lines);
    auto result =
        sherpaonnx::DetectOcrModelFromFileList(files, root, "nemotron_parse");
    EXPECT_FALSE(result.ok);
}

TEST(UnifiedModelDetectTest, NemotronParseDirectoryIsOcrNotEnhancementOrStt) {
    ScopedOcrDir dir("unified-nemotron");
    TouchNemotronParsePack(dir);
    dir.Write("ocr_manifest.json", "{\"family\":\"nemotron_parse\"}");
    dir.Touch("vocab.json");
    dir.Touch("merges.txt");
    auto result = sherpaonnx::DetectModel(
        std::optional<std::string>(dir.path), std::nullopt);
    EXPECT_TRUE(result.matched) << result.error << " category=" << result.category
                                << " type=" << result.modelType;
    EXPECT_EQ(result.category, "ocr");
    EXPECT_EQ(result.modelType, "nemotron_parse");
}

TEST(UnifiedModelDetectTest, DocVlmDirectoryIsOcrNotStt) {
    ScopedOcrDir dir("unified");
    TouchDocVlmOctet(dir);
    dir.Touch("vocab.json");
    dir.Touch("merges.txt");
    auto result = sherpaonnx::DetectModel(
        std::optional<std::string>(dir.path), std::nullopt);
    EXPECT_TRUE(result.matched) << result.error << " category=" << result.category
                                << " type=" << result.modelType;
    EXPECT_EQ(result.category, "ocr");
    EXPECT_EQ(result.modelType, "doc_vlm");
}

TEST(ModelDetectTest, DetectVadFromAsrFileListMatchesExpected) {
    std::string dir = GetFixturesDir();
    std::string structurePath = dir + "/asr-models-structure.txt";
    std::string csvPath = dir + "/vad-models-expected.csv";

    std::string err;
    auto blocks = model_detect_test::ParseAsrStructureFile(structurePath, &err);
    ASSERT_TRUE(err.empty()) << err;
    ASSERT_FALSE(blocks.empty()) << "No asset blocks in " << structurePath;

    auto expectedMap = model_detect_test::ParseAsrExpectedCsv(csvPath, &err);
    ASSERT_TRUE(err.empty()) << err;

    for (const auto& block : blocks) {
        auto it = expectedMap.find(block.assetName);
        if (it == expectedMap.end())
            continue;

        const std::string& expectedType = it->second;
        if (expectedType == "unsupported") {
            auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
            auto result = sherpaonnx::DetectVadModelFromFileList(files, block.modelDir, "auto");
            EXPECT_FALSE(result.ok)
                << "Asset " << block.assetName << ": unsupported must not report ok=true.";
            EXPECT_EQ(static_cast<int>(result.selectedKind),
                      static_cast<int>(sherpaonnx::VadModelKind::kUnknown))
                << "Asset " << block.assetName;
            continue;
        }

        sherpaonnx::VadModelKind expectedKind = model_detect_test::VadKindFromString(expectedType);
        if (expectedKind == sherpaonnx::VadModelKind::kUnknown)
            continue;

        auto files = model_detect_test::BuildFileEntriesFromPathLines(block.modelDir, block.pathLines);
        auto result = sherpaonnx::DetectVadModelFromFileList(files, block.modelDir, "auto");

        ASSERT_TRUE(result.ok) << "Asset " << block.assetName << ": " << result.error;
        EXPECT_EQ(static_cast<int>(result.selectedKind), static_cast<int>(expectedKind))
            << "Asset " << block.assetName
            << " expected " << expectedType << " (" << static_cast<int>(expectedKind)
            << ") but got " << model_detect_test::VadKindToString(result.selectedKind)
            << " (" << static_cast<int>(result.selectedKind) << ")";
    }
}

// ============================================================
// Helper: build a synthetic FileEntry from a path string.
// ============================================================

using FE = sherpaonnx::model_detect::FileEntry;

static FE MakeEntry(const std::string& dir, const std::string& name) {
    FE e;
    e.path = dir + "/" + name;
    e.name = name;
    e.nameLower = name;
    std::transform(e.nameLower.begin(), e.nameLower.end(), e.nameLower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    e.size = 1024;
    return e;
}

// ============================================================
// STT validation: missing required files
// ============================================================

TEST(ModelDetectValidation, SttTransducerMissingEncoderRejected) {
    const std::string dir = "test-models/zipformer";
    std::vector<FE> files = {
        MakeEntry(dir, "decoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "joiner-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::nullopt);
    EXPECT_FALSE(result.ok) << "Should fail when encoder is missing (capability check)";
}

TEST(ModelDetectValidation, SttWhisperMissingTokensValidation) {
    const std::string dir = "test-models/whisper-tiny";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder.onnx"),
        MakeEntry(dir, "decoder.onnx"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "whisper", std::nullopt);
    EXPECT_FALSE(result.ok) << "Should fail when tokens is missing";
    EXPECT_NE(result.error.find("tokens"), std::string::npos)
        << "Validation error should mention 'tokens': " << result.error;
}

TEST(ModelDetectValidation, SttParaformerMissingTokensValidation) {
    const std::string dir = "test-models/paraformer";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "paraformer", std::nullopt);
    EXPECT_FALSE(result.ok) << "Should fail when tokens is missing for paraformer";
    EXPECT_NE(result.error.find("tokens"), std::string::npos)
        << "Validation error should mention 'tokens': " << result.error;
}

TEST(ModelDetectValidation, SttFireRedMissingTokensValidation) {
    const std::string dir = "test-models/fire-red-asr";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder.onnx"),
        MakeEntry(dir, "decoder.onnx"),
        MakeEntry(dir, "joiner.onnx"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "fire_red_asr", std::nullopt);
    EXPECT_FALSE(result.ok) << "Should fail when tokens is missing for Fire Red ASR";
    EXPECT_NE(result.error.find("tokens"), std::string::npos)
        << "Validation error should mention 'tokens': " << result.error;
}

TEST(ModelDetectValidation, SttTransducerMissingTokens) {
    const std::string dir = "test-models/zipformer";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "decoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "joiner-epoch-99-avg-1.onnx"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::nullopt);
    EXPECT_FALSE(result.ok) << "Should fail when tokens.txt is missing";
    EXPECT_NE(result.error.find("tokens"), std::string::npos)
        << "Error should mention 'tokens': " << result.error;
}

// ============================================================
// STT validation: optional fields do NOT cause failure
// ============================================================

TEST(ModelDetectValidation, SttTransducerOptionalBpeVocab) {
    const std::string dir = "test-models/zipformer";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "decoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "joiner-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::nullopt);
    EXPECT_TRUE(result.ok) << "Should succeed without optional bpeVocab: " << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kTransducer);
}

TEST(ModelDetectValidation, SttNameOnlyEmptyFilesAutoUsesDirName) {
    std::vector<FE> files;
    const std::string dir = "test-models/sherpa-onnx-whisper-tiny-en";
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "auto", std::nullopt);
    EXPECT_FALSE(result.ok) << "Name-only mode must not validate without a file listing";
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kWhisper);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kDirName),
              result.detectionSources.end());
}

TEST(ModelDetectValidation, SttNameOnlyEmptyFilesExplicit) {
    std::vector<FE> files;
    const std::string dir = "test-models/some-asr-model";
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "paraformer", std::nullopt);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kParaformer);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kExplicitModelType),
              result.detectionSources.end());
}

TEST(ModelDetectValidation, SttFullScanDetectionSourcesExplicit) {
    const std::string dir = "test-models/zipformer";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "decoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "joiner-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::nullopt);
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kFileListing),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kExplicitModelType),
              result.detectionSources.end());
}

// ═══ STT isStreaming (online-guard) ═════════════════════════════════════

TEST(SttIsStreaming, NameOnlyStreamingTransducer) {
    const std::string syntheticDir = "m/sherpa-onnx-streaming-zipformer-bilingual-zh-en-2023-02-20";
    auto result = sherpaonnx::DetectSttModelFromFileList({}, syntheticDir, "auto", std::nullopt);

    EXPECT_FALSE(result.ok) << "Name-only detection should not be fully successful";
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kTransducer);
    EXPECT_TRUE(result.isStreaming)
        << "Name-only transducer should be heuristically marked streaming";
}

TEST(SttIsStreaming, NameOnlyStreamingParaformer) {
    const std::string syntheticDir = "m/sherpa-onnx-streaming-paraformer-bilingual-zh-en";
    auto result = sherpaonnx::DetectSttModelFromFileList({}, syntheticDir, "auto", std::nullopt);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kParaformer);
    EXPECT_TRUE(result.isStreaming)
        << "Name-only paraformer should be heuristically marked streaming";
}

TEST(SttIsStreaming, UnifiedNameOnlyCatalogIdsOfStreamingZipformers) {
    for (const char* id : {
             "sherpa-onnx-streaming-zipformer-en-kroko-2025-08-06",
             "sherpa-onnx-streaming-zipformer-en-2023-06-26",
             "sherpa-onnx-streaming-zipformer-bilingual-zh-en-2023-02-20"}) {
        auto r = sherpaonnx::DetectModel(std::nullopt, std::string(id), "");
        EXPECT_TRUE(r.matched) << id;
        EXPECT_EQ(r.category, "stt") << id;
        EXPECT_TRUE(r.isStreaming) << id;
    }
}

TEST(SttIsStreaming, NameOnlyNonStreamingWhisper) {
    const std::string syntheticDir = "m/sherpa-onnx-whisper-tiny";
    auto result = sherpaonnx::DetectSttModelFromFileList({}, syntheticDir, "auto", std::nullopt);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kWhisper);
    EXPECT_FALSE(result.isStreaming)
        << "Whisper is offline-only; should not be streaming";
}

TEST(SttIsStreaming, NameOnlyNonStreamingSenseVoice) {
    const std::string syntheticDir = "m/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17";
    auto result = sherpaonnx::DetectSttModelFromFileList({}, syntheticDir, "auto", std::nullopt);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kSenseVoice);
    EXPECT_FALSE(result.isStreaming)
        << "SenseVoice is offline-only; should not be streaming";
}

TEST(SttIsStreaming, NameOnlyExplicitWenetCtcIsStreaming) {
    const std::string syntheticDir = "m/sherpa-onnx-streaming-wenet-ctc-aishell";
    auto result = sherpaonnx::DetectSttModelFromFileList({}, syntheticDir, "wenet_ctc", std::nullopt);

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kWenetCtc);
    EXPECT_TRUE(result.isStreaming)
        << "WeNet CTC (explicit type) should be heuristically marked streaming";
}

TEST(SttIsStreaming, FileListTransducerIsStreamingWithoutOrt) {
    // In test builds ORT is not available, so the guard optimistically returns passed=true.
    const std::string dir = "test-models/streaming-transducer";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "decoder-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "joiner-epoch-99-avg-1.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::nullopt);
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kTransducer);
    // Without ORT the guard optimistically returns true
    EXPECT_TRUE(result.isStreaming);
}

TEST(SttIsStreaming, FileListWhisperIsNotStreaming) {
    const std::string dir = "test-models/whisper-tiny";
    std::vector<FE> files = {
        MakeEntry(dir, "tiny-encoder.onnx"),
        MakeEntry(dir, "tiny-decoder.onnx"),
        MakeEntry(dir, "tiny-tokens.txt"),
    };
    auto result = sherpaonnx::DetectSttModelFromFileList(files, dir, "whisper", std::nullopt);
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::SttModelKind::kWhisper);
    EXPECT_FALSE(result.isStreaming)
        << "Whisper file-list detection should not be streaming";
}


TEST(ModelDetectValidation, TtsKokoroOkWithoutEspeakData) {
    const std::string dir = "test-models/kokoro-v1.0";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
        MakeEntry(dir, "tokens.txt"),
        MakeEntry(dir, "voices.bin"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "kokoro");
    EXPECT_TRUE(result.ok) << "Should succeed without espeak-ng-data: " << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kKokoro);
}

TEST(ModelDetectValidation, TtsKokoroMissingVoices) {
    const std::string dir = "test-models/kokoro-v1.0";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
        MakeEntry(dir, "tokens.txt"),
        MakeEntry(dir + "/espeak-ng-data", "phontab"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "kokoro");
    EXPECT_FALSE(result.ok) << "Should fail when voices.bin is missing";
    EXPECT_NE(result.error.find("voices"), std::string::npos)
        << "Error should mention 'voices': " << result.error;
}

TEST(ModelDetectValidation, TtsVitsMissingModel) {
    const std::string dir = "test-models/vits-piper";
    std::vector<FE> files = {
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "vits");
    EXPECT_FALSE(result.ok) << "Should fail when ttsModel is missing";
    EXPECT_NE(result.error.find("ttsModel"), std::string::npos)
        << "Error should mention 'ttsModel': " << result.error;
}

TEST(ModelDetectValidation, TtsPocketMissingTextConditioner) {
    const std::string dir = "test-models/pocket-tts";
    std::vector<FE> files = {
        MakeEntry(dir, "lm_flow.onnx"),
        MakeEntry(dir, "lm_main.onnx"),
        MakeEntry(dir, "encoder.onnx"),
        MakeEntry(dir, "decoder.onnx"),
        MakeEntry(dir, "vocab.json"),
        MakeEntry(dir, "token_scores.json"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "pocket");
    EXPECT_FALSE(result.ok) << "Should fail when textConditioner is missing";
    EXPECT_NE(result.error.find("textConditioner"), std::string::npos)
        << "Error should mention 'textConditioner': " << result.error;
}

// ============================================================
// TTS validation: optional fields do NOT cause failure
// ============================================================

TEST(ModelDetectValidation, TtsVitsOkWithOnlyEspeakDataDir) {
    const std::string dir = "test-models/vits-piper";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
        MakeEntry(dir, "tokens.txt"),
        MakeEntry(dir + "/espeak-ng-data", "phontab"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "vits");
    EXPECT_TRUE(result.ok) << "Should succeed with leftover espeak-ng-data and no lexicon: "
                          << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kVits);
    EXPECT_TRUE(result.lexiconLanguages.empty());
}

TEST(ModelDetectValidation, TtsMatchaOptionalLexicon) {
    const std::string dir = "test-models/matcha-tts";
    std::vector<FE> files = {
        MakeEntry(dir, "acoustic-model.onnx"),
        MakeEntry(dir, "vocoder.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "matcha");
    EXPECT_TRUE(result.ok) << "Should succeed without optional lexicon: " << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kMatcha);
}

TEST(ModelDetectValidation, TtsNameOnlyEmptyFilesAutoUsesDirName) {
    std::vector<FE> files;
    const std::string dir = "test-models/vits-piper";
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok) << "Name-only mode must not validate without a file listing";
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kVits);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kDirName),
              result.detectionSources.end());
}

TEST(ModelDetectValidation, TtsNameOnlyEmptyFilesExplicit) {
    std::vector<FE> files;
    const std::string dir = "test-models/vits-piper";
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "matcha");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kMatcha);
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kNameOnly),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kExplicitModelType),
              result.detectionSources.end());
}

TEST(ModelDetectValidation, TtsNameOnlyEmptyFilesNoHintInName) {
    std::vector<FE> files;
    const std::string dir = "test-models/unknown-folder";
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kUnknown);
    EXPECT_FALSE(result.error.empty());
}

TEST(ModelDetectValidation, TtsFullScanDetectionSourcesExplicit) {
    const std::string dir = "test-models/vits-piper";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "vits");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kFileListing),
              result.detectionSources.end());
    EXPECT_NE(std::find(result.detectionSources.begin(), result.detectionSources.end(),
                        sherpaonnx::DetectionSource::kExplicitModelType),
              result.detectionSources.end());
}

// ============================================================
// Direct validation function unit tests
// ============================================================

TEST(ModelDetectValidation, ValidateSttPathsDirectOk) {
    sherpaonnx::SttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.joiner = "/m/joiner.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateSttPaths(sherpaonnx::SttModelKind::kTransducer, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateSttPathsParaformerOfflineOk) {
    sherpaonnx::SttModelPaths paths;
    paths.paraformerModel = "/m/model.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateSttPaths(sherpaonnx::SttModelKind::kParaformer, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateSttPathsParaformerStreamingOk) {
    sherpaonnx::SttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateSttPaths(
        sherpaonnx::SttModelKind::kParaformer, paths, "/m",
        /*acceptStreamingParaformerLayout=*/true);
    EXPECT_TRUE(v.ok) << v.error;
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateSttPathsParaformerStreamingRejectedWithoutFlag) {
    sherpaonnx::SttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateSttPaths(sherpaonnx::SttModelKind::kParaformer, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "paraformerModel"),
              v.missingRequired.end());
}

TEST(ModelDetectValidation, ValidateSttPathsParaformerMissingBothLayouts) {
    sherpaonnx::SttModelPaths paths;
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateSttPaths(
        sherpaonnx::SttModelKind::kParaformer, paths, "/m",
        /*acceptStreamingParaformerLayout=*/true);
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "paraformerModel"),
              v.missingRequired.end());
}

TEST(ModelDetectValidation, ValidateSttPathsDirectMissing) {
    sherpaonnx::SttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    auto v = sherpaonnx::ValidateSttPaths(sherpaonnx::SttModelKind::kTransducer, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_EQ(v.missingRequired.size(), 2u);
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "joiner"),
              v.missingRequired.end());
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "tokens"),
              v.missingRequired.end());
}

TEST(ModelDetectValidation, ValidateTtsPathsDirectOk) {
    sherpaonnx::TtsModelPaths paths;
    paths.ttsModel = "/m/model.onnx";
    paths.tokens = "/m/tokens.txt";
    paths.voices = "/m/voices.bin";
    auto v = sherpaonnx::ValidateTtsPaths(sherpaonnx::TtsModelKind::kKokoro, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateTtsPathsDirectMissing) {
    sherpaonnx::TtsModelPaths paths;
    paths.ttsModel = "/m/model.onnx";
    auto v = sherpaonnx::ValidateTtsPaths(sherpaonnx::TtsModelKind::kKokoro, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_EQ(v.missingRequired.size(), 2u);
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "tokens"),
              v.missingRequired.end());
    EXPECT_NE(std::find(v.missingRequired.begin(), v.missingRequired.end(), "voices"),
              v.missingRequired.end());
}

TEST(ModelDetectValidation, ValidateTtsPathsUnknownKindPassesThrough) {
    sherpaonnx::TtsModelPaths paths;
    auto v = sherpaonnx::ValidateTtsPaths(sherpaonnx::TtsModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, ValidateSttPathsUnknownKindPassesThrough) {
    sherpaonnx::SttModelPaths paths;
    auto v = sherpaonnx::ValidateSttPaths(sherpaonnx::SttModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, ValidateOnlineSttPathsDirectOk) {
    sherpaonnx::OnlineSttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.joiner = "/m/joiner.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateOnlineSttPaths(
        sherpaonnx::OnlineSttModelKind::kTransducer, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateOnlineSttPathsDirectMissing) {
    sherpaonnx::OnlineSttModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    auto v = sherpaonnx::ValidateOnlineSttPaths(
        sherpaonnx::OnlineSttModelKind::kTransducer, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateOnlineSttPathsUnknownKindPassesThrough) {
    sherpaonnx::OnlineSttModelPaths paths;
    auto v = sherpaonnx::ValidateOnlineSttPaths(
        sherpaonnx::OnlineSttModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, ValidateEnhancementPathsDirectOk) {
    sherpaonnx::EnhancementModelPaths paths;
    paths.model = "/m/gtcrn_simple.onnx";
    auto v = sherpaonnx::ValidateEnhancementPaths(
        sherpaonnx::EnhancementModelKind::kGtcrn, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateEnhancementPathsDirectMissingModel) {
    sherpaonnx::EnhancementModelPaths paths;
    auto v = sherpaonnx::ValidateEnhancementPaths(
        sherpaonnx::EnhancementModelKind::kDpdfNet, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateEnhancementPathsUnknownKindPassesThrough) {
    sherpaonnx::EnhancementModelPaths paths;
    auto v = sherpaonnx::ValidateEnhancementPaths(
        sherpaonnx::EnhancementModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, ValidateSpeakerEmbeddingPathsDirectOk) {
    sherpaonnx::SpeakerEmbeddingModelPaths paths;
    paths.model = "/m/wespeaker_en_voxceleb_resnet34.onnx";
    auto v = sherpaonnx::ValidateSpeakerEmbeddingPaths(
        sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateSpeakerEmbeddingPathsDirectMissingModel) {
    sherpaonnx::SpeakerEmbeddingModelPaths paths;
    auto v = sherpaonnx::ValidateSpeakerEmbeddingPaths(
        sherpaonnx::SpeakerEmbeddingModelKind::kNemo, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateSpeakerEmbeddingPathsUnknownKindPassesThrough) {
    sherpaonnx::SpeakerEmbeddingModelPaths paths;
    auto v = sherpaonnx::ValidateSpeakerEmbeddingPaths(
        sherpaonnx::SpeakerEmbeddingModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, SpeakerEmbeddingMissingOnnxRejected) {
    const std::string dir = "test-models/speaker-embedding-empty";
    std::vector<FE> files = {
        MakeEntry(dir, "readme.txt"),
    };
    auto result = sherpaonnx::DetectSpeakerEmbeddingModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok) << "Should fail when no speaker-embedding onnx is present";
    EXPECT_FALSE(result.isStreaming);
}

TEST(ModelDetectValidation, SpeakerEmbeddingNameOnlyWespeakerIsHeuristic) {
    const std::string syntheticDir = "m/wespeaker_en_voxceleb_resnet34.onnx";
    auto result =
        sherpaonnx::DetectSpeakerEmbeddingModelFromFileList({}, syntheticDir, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker));
    EXPECT_NE(result.error.find("heuristic"), std::string::npos)
        << "Expected heuristic note in error: " << result.error;
}

TEST(ModelDetectValidation, SpeakerEmbeddingFileListWespeakerOk) {
    const std::string dir = "test-models/speaker-embedding-wespeaker";
    std::vector<FE> files = {
        MakeEntry(dir, "wespeaker_en_voxceleb_resnet34.onnx"),
    };
    auto result = sherpaonnx::DetectSpeakerEmbeddingModelFromFileList(files, dir, "auto");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker));
}

TEST(ModelDetectValidation, ValidateLanguageIdPathsDirectOk) {
    sherpaonnx::LanguageIdModelPaths paths;
    paths.encoder = "/m/tiny-encoder.onnx";
    paths.decoder = "/m/tiny-decoder.onnx";
    auto v = sherpaonnx::ValidateLanguageIdPaths(
        sherpaonnx::LanguageIdModelKind::kWhisper, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateLanguageIdPathsDirectMissingDecoder) {
    sherpaonnx::LanguageIdModelPaths paths;
    paths.encoder = "/m/tiny-encoder.onnx";
    auto v = sherpaonnx::ValidateLanguageIdPaths(
        sherpaonnx::LanguageIdModelKind::kWhisper, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateLanguageIdPathsUnknownKindPassesThrough) {
    sherpaonnx::LanguageIdModelPaths paths;
    auto v = sherpaonnx::ValidateLanguageIdPaths(
        sherpaonnx::LanguageIdModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, LanguageIdMissingOnnxRejected) {
    const std::string dir = "test-models/language-id-empty";
    std::vector<FE> files = {
        MakeEntry(dir, "readme.txt"),
    };
    auto result = sherpaonnx::DetectLanguageIdModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok) << "Should fail when no encoder/decoder onnx is present";
    EXPECT_FALSE(result.isStreaming);
}

TEST(ModelDetectValidation, LanguageIdNameOnlyWhisperIsHeuristic) {
    const std::string syntheticDir = "m/sherpa-onnx-whisper-tiny";
    auto result =
        sherpaonnx::DetectLanguageIdModelFromFileList({}, syntheticDir, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::LanguageIdModelKind::kWhisper));
    EXPECT_NE(result.error.find("heuristic"), std::string::npos)
        << "Expected heuristic note in error: " << result.error;
}

TEST(ModelDetectValidation, LanguageIdFileListWhisperOk) {
    const std::string dir = "test-models/sherpa-onnx-whisper-tiny";
    std::vector<FE> files = {
        MakeEntry(dir, "tiny-encoder.onnx"),
        MakeEntry(dir, "tiny-decoder.onnx"),
    };
    auto result = sherpaonnx::DetectLanguageIdModelFromFileList(files, dir, "auto");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::LanguageIdModelKind::kWhisper));
    EXPECT_EQ(result.paths.encoder, "test-models/sherpa-onnx-whisper-tiny/tiny-encoder.onnx");
    EXPECT_EQ(result.paths.decoder, "test-models/sherpa-onnx-whisper-tiny/tiny-decoder.onnx");
    EXPECT_FALSE(result.derivedLanguages.empty());
}

TEST(ModelDetectValidation, LanguageIdQuantizationSelection) {
    const std::string dir = "test-models/sherpa-onnx-whisper-tiny";
    std::vector<FE> files = {
        MakeEntry(dir, "tiny-encoder.onnx"),
        MakeEntry(dir, "tiny-decoder.onnx"),
        MakeEntry(dir, "tiny-encoder.int8.onnx"),
        MakeEntry(dir, "tiny-decoder.int8.onnx"),
    };
    auto resInt8 = sherpaonnx::DetectLanguageIdModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(resInt8.ok) << resInt8.error;
    EXPECT_EQ(resInt8.paths.encoder, "test-models/sherpa-onnx-whisper-tiny/tiny-encoder.int8.onnx");
    EXPECT_EQ(resInt8.paths.decoder, "test-models/sherpa-onnx-whisper-tiny/tiny-decoder.int8.onnx");
    EXPECT_EQ(resInt8.quantization, "int8");
}

TEST(ModelDetectValidation, ValidateVadPathsDirectOk) {
    sherpaonnx::VadModelPaths paths;
    paths.model = "/m/silero_vad.onnx";
    auto v = sherpaonnx::ValidateVadPaths(
        sherpaonnx::VadModelKind::kSileroVad, paths, "/m");
    EXPECT_TRUE(v.ok);
    EXPECT_TRUE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateVadPathsDirectMissingModel) {
    sherpaonnx::VadModelPaths paths;
    auto v = sherpaonnx::ValidateVadPaths(
        sherpaonnx::VadModelKind::kTenVad, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_FALSE(v.missingRequired.empty());
}

TEST(ModelDetectValidation, ValidateVadPathsUnknownKindPassesThrough) {
    sherpaonnx::VadModelPaths paths;
    auto v = sherpaonnx::ValidateVadPaths(
        sherpaonnx::VadModelKind::kUnknown, paths, "/m");
    EXPECT_TRUE(v.ok) << "Unknown kind should not fail validation";
}

TEST(ModelDetectValidation, SeparationSpleeterLayoutOk) {
    const std::string dir = "sherpa-onnx-spleeter-2stems-fp16";
    std::vector<FE> files = {
        MakeEntry(dir, "vocals.fp16.onnx"),
        MakeEntry(dir, "accompaniment.fp16.onnx"),
    };
    auto result = sherpaonnx::DetectSeparationModelFromFileList(files, dir, "auto");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::SeparationModelKind::kSpleeter));
    EXPECT_FALSE(result.paths.vocals.empty());
    EXPECT_FALSE(result.paths.accompaniment.empty());
}

TEST(ModelDetectValidation, SeparationUvrSingleOnnxOk) {
    const std::string dir = ".";
    std::vector<FE> files = {
        MakeEntry(dir, "UVR_MDXNET_9482.onnx"),
    };
    auto result = sherpaonnx::DetectSeparationModelFromFileList(files, dir, "auto");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::SeparationModelKind::kUvr));
    EXPECT_FALSE(result.paths.model.empty());
}

TEST(ModelDetectValidation, SeparationNameOnlySpleeterIsHeuristic) {
    const std::string syntheticDir = "m/sherpa-onnx-spleeter-2stems-fp16.tar.bz2";
    auto result = sherpaonnx::DetectSeparationModelFromFileList({}, syntheticDir, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::SeparationModelKind::kSpleeter));
    EXPECT_NE(result.error.find("heuristic"), std::string::npos)
        << "Expected heuristic note in error: " << result.error;
}

TEST(ModelDetectValidation, SeparationNameOnlyLanguagesStayEmpty) {
    // Spleeter / UVR are language-agnostic; never invent ISO chips from the pack id.
    auto spleeter = sherpaonnx::DetectSeparationModel(
        std::nullopt,
        std::optional<std::string>("sherpa-onnx-spleeter-2stems-fp16"),
        "auto");
    EXPECT_TRUE(spleeter.derivedLanguages.empty());

    auto uvr = sherpaonnx::DetectSeparationModel(
        std::nullopt, std::optional<std::string>("sherpa-onnx-uvr-mdx-net"), "auto");
    EXPECT_TRUE(uvr.derivedLanguages.empty());
}

TEST(ModelDetectValidation, EnhancementMissingOnnxRejected) {
    const std::string dir = "test-models/enhancement-empty";
    std::vector<FE> files = {
        MakeEntry(dir, "readme.txt"),
    };
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok) << "Should fail when no gtcrn/dpdfnet onnx is present";
    EXPECT_FALSE(result.isStreaming);
}

TEST(ModelDetectValidation, EnhancementNameOnlyGtcrnIsHeuristicStreaming) {
    const std::string syntheticDir = "m/sherpa-onnx-speech-enhancement-gtcrn";
    auto result = sherpaonnx::DetectEnhancementModelFromFileList({}, syntheticDir, "auto");

    EXPECT_FALSE(result.ok) << "Name-only detection must remain heuristic and not fully successful";
    EXPECT_TRUE(result.isStreaming) << "Name-only gtcrn should be marked streaming as best effort";
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kGtcrn));
    EXPECT_NE(result.error.find("heuristic"), std::string::npos)
        << "Expected heuristic note in error: " << result.error;
}

TEST(ModelDetectValidation, EnhancementNameOnlyUnknownIsNotStreaming) {
    const std::string syntheticDir = "m/some-random-enhancement-model";
    auto result = sherpaonnx::DetectEnhancementModelFromFileList({}, syntheticDir, "auto");

    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kUnknown));
}

TEST(ModelDetectValidation, EnhancementFileListGtcrnMarksStreaming) {
    const std::string dir = "test-models/enhancement-gtcrn";
    std::vector<FE> files = {
        MakeEntry(dir, "speech-enhancement-gtcrn.onnx"),
    };
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "auto");

    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
}

TEST(ModelDetectValidation, EnhancementFileListVoxLockPairOk) {
    const std::string dir = "test-models/enhancement-voxlock";
    std::vector<FE> files = {
        MakeEntry(dir, "voxlock_enroll.onnx"),
        MakeEntry(dir, "voxlock_chunk.onnx"),
    };
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "auto");

    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kVoxLock));
    EXPECT_FALSE(result.paths.enrollModel.empty());
    EXPECT_FALSE(result.paths.chunkModel.empty());
    EXPECT_TRUE(result.paths.model.empty());
}

TEST(ModelDetectValidation, EnhancementFileListVoxLockMissingChunkRejected) {
    const std::string dir = "test-models/enhancement-voxlock-partial";
    std::vector<FE> files = {
        MakeEntry(dir, "voxlock_enroll.onnx"),
    };
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "voxlock");

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kVoxLock));
}

TEST(ModelDetectValidation, EnhancementFileListVoxLockMissingEnrollRejected) {
    const std::string dir = "test-models/enhancement-voxlock-partial";
    std::vector<FE> files = {
        MakeEntry(dir, "voxlock_chunk.onnx"),
    };
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "voxlock");

    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kVoxLock));
}

TEST(ModelDetectValidation, EnhancementNameOnlyVoxLockIsHeuristicStreaming) {
    const std::string syntheticDir = "m/sherpa-onnx-speech-enhancement-voxlock";
    auto result = sherpaonnx::DetectEnhancementModelFromFileList({}, syntheticDir, "auto");

    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.isStreaming);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kVoxLock));
    EXPECT_NE(result.error.find("heuristic"), std::string::npos)
        << "Expected heuristic note in error: " << result.error;
}

TEST(ModelDetectValidation, EnhancementGenericModelOnnxIsNotVoxLock) {
    const std::string dir = "test-models/enhancement-generic";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
    };
    // A bare model.onnx without a name or metadata signal is not claimed (it was GTCRN before).
    auto result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "auto");
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kUnknown));
    EXPECT_TRUE(result.paths.enrollModel.empty());
    EXPECT_TRUE(result.paths.chunkModel.empty());

    // The explicit type still takes the single file, and it is not a VoxLock pair.
    result = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "gtcrn");
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(static_cast<int>(result.selectedKind),
              static_cast<int>(sherpaonnx::EnhancementModelKind::kGtcrn));
    EXPECT_FALSE(result.paths.model.empty());
    EXPECT_TRUE(result.paths.enrollModel.empty());
    EXPECT_TRUE(result.paths.chunkModel.empty());
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttTransducerOk) {
    std::map<std::string, std::string> paths = {
        {"encoder", "/e.onnx"},
        {"decoder", "/d.onnx"},
        {"joiner", "/j.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "transducer", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttTransducerMissingJoiner) {
    std::map<std::string, std::string> paths = {
        {"encoder", "/e.onnx"},
        {"decoder", "/d.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "transducer", paths, "custom");
    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(result.missingRequired.empty());
    EXPECT_EQ(result.missingRequired[0], "joiner");
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttParaformerOfflineOk) {
    std::map<std::string, std::string> paths = {
        {"paraformerModel", "/p.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "paraformer", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttParaformerStreamingOk) {
    std::map<std::string, std::string> paths = {
        {"encoder", "/e.onnx"},
        {"decoder", "/d.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths(
        "stt_streaming", "paraformer", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttParaformerOfflineRejectsStreamingLayout) {
    std::map<std::string, std::string> paths = {
        {"encoder", "/e.onnx"},
        {"decoder", "/d.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "paraformer", paths, "custom");
    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(result.missingRequired.empty());
    EXPECT_EQ(result.missingRequired[0], "paraformerModel");
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttParaformerMissingLayout) {
    std::map<std::string, std::string> paths = {
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "paraformer", paths, "custom");
    EXPECT_FALSE(result.ok);
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttMoonshineV2Ok) {
    std::map<std::string, std::string> paths = {
        {"moonshineEncoder", "/e.onnx"},
        {"moonshineMergedDecoder", "/d.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "moonshine_v2", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsSttMoonshineV1Distinct) {
    std::map<std::string, std::string> paths = {
        {"moonshineEncoder", "/e.onnx"},
        {"moonshineMergedDecoder", "/d.onnx"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("stt", "moonshine", paths, "custom");
    EXPECT_FALSE(result.ok);
}

TEST(ModelDetectValidation, ValidateCustomModelPathsTtsSmoke) {
    std::map<std::string, std::string> paths = {
        {"ttsModel", "/m.onnx"},
        {"tokens", "/tokens.txt"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("tts", "vits", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsVadSmoke) {
    std::map<std::string, std::string> paths = {{"model", "/vad.onnx"}};
    auto result = sherpaonnx::ValidateCustomModelPaths("vad", "silero_vad", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsEnhancementSmoke) {
    std::map<std::string, std::string> paths = {{"model", "/gtcrn.onnx"}};
    auto result = sherpaonnx::ValidateCustomModelPaths("enhancement", "gtcrn", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsEnhancementVoxLockSmoke) {
    std::map<std::string, std::string> paths = {
        {"enrollModel", "/voxlock_enroll.onnx"},
        {"chunkModel", "/voxlock_chunk.onnx"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("enhancement", "voxlock", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsEnhancementVoxLockMissingChunk) {
    std::map<std::string, std::string> paths = {
        {"enrollModel", "/voxlock_enroll.onnx"},
    };
    auto result = sherpaonnx::ValidateCustomModelPaths("enhancement", "voxlock", paths, "custom");
    EXPECT_FALSE(result.ok);
    ASSERT_FALSE(result.missingRequired.empty());
    EXPECT_EQ(result.missingRequired[0], "chunkModel");
}

TEST(ModelDetectValidation, ValidateCustomModelPathsPunctuationSmoke) {
    std::map<std::string, std::string> paths = {{"ct_transformer", "/p.onnx"}};
    auto result = sherpaonnx::ValidateCustomModelPaths(
        "punctuation", "ct_transformer", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, ValidateCustomModelPathsAlignmentSmoke) {
    std::map<std::string, std::string> paths = {{"model", "/a.onnx"}};
    auto result = sherpaonnx::ValidateCustomModelPaths("alignment", "wav2vec2", paths, "custom");
    EXPECT_TRUE(result.ok) << result.error;
}

TEST(ModelDetectValidation, GetCustomModelPathRequirementsSttParaformerOffline) {
    auto reqs = sherpaonnx::GetCustomModelPathRequirements("stt", "paraformer");
    auto findField = [&reqs](const char* key) {
        return std::find_if(
            reqs.fields.begin(),
            reqs.fields.end(),
            [key](const sherpaonnx::CustomPathFieldSpec& field) {
                return field.key == key;
            });
    };
    auto paraformerModel = findField("paraformerModel");
    ASSERT_NE(paraformerModel, reqs.fields.end());
    EXPECT_TRUE(paraformerModel->required);
    auto tokens = findField("tokens");
    ASSERT_NE(tokens, reqs.fields.end());
    EXPECT_TRUE(tokens->required);
    EXPECT_EQ(findField("encoder"), reqs.fields.end());
    EXPECT_EQ(findField("decoder"), reqs.fields.end());
}

TEST(ModelDetectValidation, GetCustomModelPathRequirementsSttStreamingParaformer) {
    auto reqs = sherpaonnx::GetCustomModelPathRequirements("stt_streaming", "paraformer");
    auto findField = [&reqs](const char* key) {
        return std::find_if(
            reqs.fields.begin(),
            reqs.fields.end(),
            [key](const sherpaonnx::CustomPathFieldSpec& field) {
                return field.key == key;
            });
    };
    for (const char* key : {"encoder", "decoder", "tokens"}) {
        auto field = findField(key);
        ASSERT_NE(field, reqs.fields.end()) << key;
        EXPECT_TRUE(field->required) << key;
    }
    EXPECT_EQ(findField("paraformerModel"), reqs.fields.end());
}

TEST(ModelDetectValidation, GetCustomModelPathRequirementsSttTransducer) {
    auto reqs = sherpaonnx::GetCustomModelPathRequirements("stt", "transducer");
    auto hasKey = [&reqs](const char* key) {
        return std::any_of(
            reqs.fields.begin(),
            reqs.fields.end(),
            [key](const sherpaonnx::CustomPathFieldSpec& field) {
                return field.key == key;
            });
    };
    EXPECT_TRUE(hasKey("encoder"));
    EXPECT_TRUE(hasKey("joiner"));
    auto bpe = std::find_if(
        reqs.fields.begin(),
        reqs.fields.end(),
        [](const sherpaonnx::CustomPathFieldSpec& field) {
            return field.key == "bpeVocab";
        });
    ASSERT_NE(bpe, reqs.fields.end());
    EXPECT_FALSE(bpe->required);
    for (const auto& field : reqs.fields) {
        EXPECT_FALSE(field.isDirectory) << field.key;
    }
}

TEST(ModelDetectValidation, GetCustomModelPathRequirementsTtsVitsLexiconIsOptionalFile) {
    auto reqs = sherpaonnx::GetCustomModelPathRequirements("tts", "vits");
    ASSERT_FALSE(reqs.fields.empty());
    auto dataDir = std::find_if(
        reqs.fields.begin(),
        reqs.fields.end(),
        [](const sherpaonnx::CustomPathFieldSpec& field) {
            return field.key == "dataDir";
        });
    EXPECT_EQ(dataDir, reqs.fields.end());
    auto lexicon = std::find_if(
        reqs.fields.begin(),
        reqs.fields.end(),
        [](const sherpaonnx::CustomPathFieldSpec& field) {
            return field.key == "lexicon";
        });
    ASSERT_NE(lexicon, reqs.fields.end());
    EXPECT_FALSE(lexicon->required);
    EXPECT_FALSE(lexicon->isDirectory);
    auto ttsModel = std::find_if(
        reqs.fields.begin(),
        reqs.fields.end(),
        [](const sherpaonnx::CustomPathFieldSpec& field) {
            return field.key == "ttsModel";
        });
    ASSERT_NE(ttsModel, reqs.fields.end());
    EXPECT_TRUE(ttsModel->required);
    EXPECT_FALSE(ttsModel->isDirectory);
}

TEST(ModelDetectValidation, TtsModelPathsToStringMapOmitsEmptyValues) {
    sherpaonnx::TtsModelPaths paths;
    paths.ttsModel = "/tmp/model.onnx";
    paths.tokens = "/tmp/tokens.txt";
    auto map = sherpaonnx::TtsModelPathsToStringMap(paths);
    EXPECT_EQ(map.at("ttsModel"), "/tmp/model.onnx");
    EXPECT_EQ(map.at("tokens"), "/tmp/tokens.txt");
    EXPECT_EQ(map.find("dataDir"), map.end());
    EXPECT_EQ(map.find("lexicon"), map.end());
}

}  // namespace

TEST(ModelDetectValidation, TtsDetectListsLexiconTxtAndLexiconEnUs) {
    const std::string dir = "test-models/vits-piper";
    std::vector<FE> files = {
        MakeEntry(dir, "model.onnx"),
        MakeEntry(dir, "tokens.txt"),
        MakeEntry(dir, "lexicon.txt"),
        MakeEntry(dir, "lexicon-en-us.txt"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "vits");
    EXPECT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.lexiconLanguages.size(), 2u);
    EXPECT_EQ(result.lexiconLanguages[0].languageId, "default");
    EXPECT_NE(result.lexiconLanguages[0].path.find("lexicon.txt"), std::string::npos);
    EXPECT_EQ(result.lexiconLanguages[1].languageId, "en-us");
    EXPECT_NE(result.lexiconLanguages[1].path.find("lexicon-en-us.txt"), std::string::npos);
    EXPECT_EQ(result.paths.lexicon, result.lexiconLanguages[0].path);
}

TEST(ModelDetectValidation, TtsZipvoiceOkWithoutLexicon) {
    const std::string dir = "test-models/zipvoice";
    std::vector<FE> files = {
        MakeEntry(dir, "encoder.onnx"),
        MakeEntry(dir, "decoder.onnx"),
        MakeEntry(dir, "vocoder.onnx"),
        MakeEntry(dir, "tokens.txt"),
    };
    auto result = sherpaonnx::DetectTtsModelFromFileList(files, dir, "zipvoice");
    EXPECT_TRUE(result.ok) << "Zipvoice lexicon is optional: " << result.error;
    EXPECT_EQ(result.selectedKind, sherpaonnx::TtsModelKind::kZipvoice);
    EXPECT_TRUE(result.paths.lexicon.empty());
}

TEST(ModelDetectTest, ResolveLexiconPathSelectsByLanguageId) {
    std::vector<sherpaonnx::model_detect::LexiconCandidate> candidates = {
        {"/models/lexicon.txt", "default"},
        {"/models/lexicon-zh.txt", "zh"},
        {"/models/lexicon-us-en.txt", "us-en"},
    };
    EXPECT_EQ(sherpaonnx::model_detect::ResolveLexiconPath(candidates, ""), "/models/lexicon.txt");
    EXPECT_EQ(sherpaonnx::model_detect::ResolveLexiconPath(candidates, "zh"), "/models/lexicon-zh.txt");
    EXPECT_EQ(sherpaonnx::model_detect::ResolveLexiconPath(candidates, "missing"), "");
    EXPECT_TRUE(sherpaonnx::model_detect::ResolveLexiconPath({}, "zh").empty());
}

TEST(UnifiedModelDetectTest, EmptyInputReturnsNoMatch) {
    auto result = sherpaonnx::DetectModel(std::nullopt, std::nullopt);
    EXPECT_FALSE(result.matched);
    EXPECT_FALSE(result.success);
}

TEST(UnifiedModelDetectTest, NameOnlyTtsAssetMatchesTtsCategory) {
    auto result = sherpaonnx::DetectModel(
        std::nullopt,
        std::optional<std::string>("vits-piper-en_US-lessac-medium"));
    EXPECT_TRUE(result.matched);
    EXPECT_EQ(result.category, "tts");
    EXPECT_EQ(result.modelType, "vits");
    EXPECT_TRUE(result.isStreaming);
}

TEST(UnifiedModelDetectTest, NameOnlySupertonicRepoMatchesTtsCategory) {
    auto result = sherpaonnx::DetectModel(
        std::nullopt, std::optional<std::string>("supertonic-3"));
    EXPECT_TRUE(result.matched);
    EXPECT_EQ(result.category, "tts");
    EXPECT_EQ(result.modelType, "supertonic");
}

TEST(UnifiedModelDetectTest, NameOnlySpleeterAssetMatchesSeparationCategory) {
    auto result = sherpaonnx::DetectModel(
        std::nullopt,
        std::optional<std::string>("sherpa-onnx-spleeter-2stems.tar.bz2"));
    EXPECT_TRUE(result.matched);
    EXPECT_EQ(result.category, "separation");
    EXPECT_EQ(result.modelType, "spleeter");
    EXPECT_FALSE(result.isStreaming);
}

TEST(UnifiedModelDetectTest, NameOnlyUvrAssetMatchesSeparationCategory) {
    auto result = sherpaonnx::DetectModel(
        std::nullopt, std::optional<std::string>("UVR-MDX-NET-Inst_1.onnx"));
    EXPECT_TRUE(result.matched);
    EXPECT_EQ(result.category, "separation");
    EXPECT_EQ(result.modelType, "uvr");
    EXPECT_FALSE(result.isStreaming);
}

TEST(UnifiedModelDetectTest, BatchPreservesOrderAndLength) {
    std::vector<sherpaonnx::UnifiedModelDetectInput> inputs = {
        {std::nullopt, std::optional<std::string>("vits-piper-en"), ""},
        {std::nullopt, std::optional<std::string>("not-a-real-model-name-xyz"), ""},
    };
    auto results = sherpaonnx::DetectModelsBatch(inputs);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_TRUE(results[0].matched);
    EXPECT_EQ(results[0].category, "tts");
    EXPECT_FALSE(results[1].matched);
}

TEST(UnifiedModelDetectTest, QuantizationSelectionInFileList) {
    std::vector<sherpaonnx::model_detect::FileEntry> files = {
        {"/models/whisper/tiny-encoder.onnx", "tiny-encoder.onnx", "tiny-encoder.onnx", 1000},
        {"/models/whisper/tiny-encoder.int8.onnx", "tiny-encoder.int8.onnx", "tiny-encoder.int8.onnx", 500},
        {"/models/whisper/tiny-decoder.onnx", "tiny-decoder.onnx", "tiny-decoder.onnx", 2000},
        {"/models/whisper/tiny-decoder.int8.onnx", "tiny-decoder.int8.onnx", "tiny-decoder.int8.onnx", 1000},
        {"/models/whisper/tiny-tokens.txt", "tiny-tokens.txt", "tiny-tokens.txt", 100},
    };

    auto resInt8 = sherpaonnx::DetectSttModelFromFileList(
        files, "/models/whisper", "whisper", std::string("int8"));
    EXPECT_TRUE(resInt8.ok);
    EXPECT_EQ(resInt8.quantization, "int8");
    EXPECT_EQ(resInt8.paths.whisperEncoder, "/models/whisper/tiny-encoder.int8.onnx");
    EXPECT_EQ(resInt8.paths.whisperDecoder, "/models/whisper/tiny-decoder.int8.onnx");

    auto resFp32 = sherpaonnx::DetectSttModelFromFileList(
        files, "/models/whisper", "whisper", std::string("fp32"));
    EXPECT_TRUE(resFp32.ok);
    EXPECT_EQ(resFp32.paths.whisperEncoder, "/models/whisper/tiny-encoder.onnx");
    EXPECT_EQ(resFp32.paths.whisperDecoder, "/models/whisper/tiny-decoder.onnx");

    // A variant that no file of a role has falls back to the largest file of that role.
    auto resFp16 = sherpaonnx::DetectSttModelFromFileList(
        files, "/models/whisper", "whisper", std::string("fp16"));
    EXPECT_TRUE(resFp16.ok) << resFp16.error;
    EXPECT_EQ(resFp16.paths.whisperEncoder, "/models/whisper/tiny-encoder.onnx");
    EXPECT_EQ(resFp16.paths.whisperDecoder, "/models/whisper/tiny-decoder.onnx");
}

// Mixed pack (streaming-zipformer-en-20M): encoder fp32 + int8, decoder fp32 only, joiner int8 only.
// The preference applies per role and falls back to the other variant, so both preferences still
// form a complete transducer set.
TEST(UnifiedModelDetectTest, QuantizationFallsBackPerFileInAMixedPack) {
    const std::string dir = "/models/zip20m";
    std::vector<sherpaonnx::model_detect::FileEntry> files = {
        {dir + "/encoder-epoch-99-avg-1.onnx", "encoder-epoch-99-avg-1.onnx", "encoder-epoch-99-avg-1.onnx", 2000},
        {dir + "/encoder-epoch-99-avg-1.int8.onnx", "encoder-epoch-99-avg-1.int8.onnx", "encoder-epoch-99-avg-1.int8.onnx", 500},
        {dir + "/decoder-epoch-99-avg-1.onnx", "decoder-epoch-99-avg-1.onnx", "decoder-epoch-99-avg-1.onnx", 800},
        {dir + "/joiner-epoch-99-avg-1.int8.onnx", "joiner-epoch-99-avg-1.int8.onnx", "joiner-epoch-99-avg-1.int8.onnx", 300},
        {dir + "/tokens.txt", "tokens.txt", "tokens.txt", 100},
    };

    auto resInt8 = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::string("int8"));
    EXPECT_TRUE(resInt8.ok) << resInt8.error;
    EXPECT_EQ(resInt8.paths.encoder, dir + "/encoder-epoch-99-avg-1.int8.onnx");
    EXPECT_EQ(resInt8.paths.decoder, dir + "/decoder-epoch-99-avg-1.onnx");
    EXPECT_EQ(resInt8.paths.joiner, dir + "/joiner-epoch-99-avg-1.int8.onnx");

    auto resFp32 = sherpaonnx::DetectSttModelFromFileList(files, dir, "transducer", std::string("fp32"));
    EXPECT_TRUE(resFp32.ok) << resFp32.error;
    EXPECT_EQ(resFp32.paths.encoder, dir + "/encoder-epoch-99-avg-1.onnx");
    EXPECT_EQ(resFp32.paths.decoder, dir + "/decoder-epoch-99-avg-1.onnx");
    EXPECT_EQ(resFp32.paths.joiner, dir + "/joiner-epoch-99-avg-1.int8.onnx");

    auto resAuto = sherpaonnx::DetectSttModelFromFileList(files, dir, "auto", std::string("int8"));
    EXPECT_TRUE(resAuto.ok) << resAuto.error;
}

// One test per detector: a pack with a single variant loads that file when the other variant is
// requested (the per-file fallback of ChooseBestModelFile / PreferQuantizedIndices).
TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInVad) {
    const std::string dir = "m/silero-vad";
    std::vector<FE> files = {MakeEntry(dir, "silero_vad.onnx")};
    for (const char* q : {"int8", "fp16"}) {
        auto r = sherpaonnx::DetectVadModelFromFileList(files, dir, "auto", q);
        EXPECT_TRUE(r.ok) << q << ": " << r.error;
        EXPECT_EQ(r.paths.model, dir + "/silero_vad.onnx");
    }
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInDiarization) {
    const std::string dir = "m/diar_streaming_sortformer_4spk-v2.1";
    std::vector<FE> files = {MakeEntry(dir, "model.onnx")};
    auto r = sherpaonnx::DetectDiarizationModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.model, dir + "/model.onnx");

    const std::string pdir = "m/sherpa-onnx-pyannote-segmentation-3-0";
    std::vector<FE> pfiles = {MakeEntry(pdir, "model.int8.onnx")};
    auto p = sherpaonnx::DetectDiarizationModelFromFileList(pfiles, pdir, "auto", "fp32");
    EXPECT_TRUE(p.ok) << p.error;
    EXPECT_EQ(p.paths.model, pdir + "/model.int8.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInPunctuation) {
    const std::string dir = "m/sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12";
    std::vector<FE> files = {MakeEntry(dir, "model.onnx"), MakeEntry(dir, "tokens.json")};
    auto r = sherpaonnx::DetectPunctuationModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.ct_transformer, dir + "/model.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInEnhancement) {
    const std::string dir = "m/sherpa-onnx-gtcrn-simple";
    std::vector<FE> files = {MakeEntry(dir, "gtcrn_simple.onnx")};
    auto r = sherpaonnx::DetectEnhancementModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.model, dir + "/gtcrn_simple.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInSpeakerEmbedding) {
    const std::string dir = "m/wespeaker_en_voxceleb_resnet34";
    std::vector<FE> files = {MakeEntry(dir, "wespeaker_en_voxceleb_resnet34.onnx")};
    auto r = sherpaonnx::DetectSpeakerEmbeddingModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.model, dir + "/wespeaker_en_voxceleb_resnet34.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInSeparation) {
    const std::string dir = "sherpa-onnx-spleeter-2stems-fp16";
    std::vector<FE> files = {MakeEntry(dir, "vocals.fp16.onnx"),
                             MakeEntry(dir, "accompaniment.fp16.onnx")};
    auto r = sherpaonnx::DetectSeparationModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInLanguageId) {
    const std::string dir = "test-models/sherpa-onnx-whisper-tiny";
    std::vector<FE> files = {MakeEntry(dir, "tiny-encoder.onnx"), MakeEntry(dir, "tiny-decoder.onnx")};
    auto r = sherpaonnx::DetectLanguageIdModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.encoder, dir + "/tiny-encoder.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInKws) {
    const std::string root = "/tmp/kws-model";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {"encoder.onnx", "decoder.onnx", "joiner.onnx", "tokens.txt", "keywords.txt"});
    auto r = sherpaonnx::DetectKwsModelFromFileList(files, root, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.encoder, "encoder.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInAudioTagging) {
    const std::string root = "/tmp/sherpa-onnx-ced-tiny-audio-tagging";
    const auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {"model.onnx", "class_labels_indices.csv"});
    auto r = sherpaonnx::DetectAudioTaggingModelFromFileList(files, root, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.model, "model.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInAlignment) {
    const std::string dir = "m/wav2vec2-base-960h";
    std::vector<FE> files = {MakeEntry(dir, "model.onnx"), MakeEntry(dir, "vocab.json")};
    auto r = sherpaonnx::DetectAlignmentModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.paths.model, dir + "/model.onnx");
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInTts) {
    const std::string dir = "m/vits-piper-en_US-amy-low";
    std::vector<FE> files = {MakeEntry(dir, "en_US-amy-low.onnx"), MakeEntry(dir, "tokens.txt"),
                             MakeEntry(dir, "espeak-ng-data/phontab")};
    auto r = sherpaonnx::DetectTtsModelFromFileList(files, dir, "auto", "int8");
    EXPECT_TRUE(r.ok) << r.error;
}

TEST(UnifiedModelDetectTest, MissingQuantizationFallsBackInOcr) {
    const std::string root = "ppocr-fp32-only";
    auto files = model_detect_test::BuildFileEntriesFromPathLines(
        root, {root + "/det.onnx", root + "/rec.onnx", root + "/rec_inference.yml"});
    auto p = sherpaonnx::DetectOcrModelFromFileList(files, root, "ppocr", "int8");
    ASSERT_TRUE(p.ok) << p.error;
    EXPECT_NE(p.paths.det.find("det.onnx"), std::string::npos);

    // Twin pack with only unsuffixed and q4f16 groups: fp16 falls back.
    const std::string vroot = "hub-twins";
    auto lines = DocVlmFileLines(vroot, true, true);
    auto q4 = DocVlmSuffixedFileLines(vroot, "_q4f16");
    lines.insert(lines.end(), q4.begin(), q4.end());
    auto vfiles = model_detect_test::BuildFileEntriesFromPathLines(vroot, lines);
    auto v = sherpaonnx::DetectOcrModelFromFileList(vfiles, vroot, "doc_vlm", "fp16");
    EXPECT_TRUE(v.ok) << v.error;
}

// Models that work on the sound get no language codes from their names:
// "_hr" (high resolution) is not Croatian, "_en" in a VAD pack is not a
// language restriction. Quantization still comes from the name.
TEST(ModelDetectCatalogMetadata, SoundBasedModelsGetNoLanguagesFromTheirName) {
    sherpaonnx::EnhancementDetectResult enh;
    sherpaonnx::FillEnhancementDerivedCatalogMetadata(enh, "dpdfnet2_48khz_hr");
    EXPECT_TRUE(enh.derivedLanguages.empty());

    sherpaonnx::EnhancementDetectResult enhQ;
    sherpaonnx::FillEnhancementDerivedCatalogMetadata(enhQ, "gtcrn-simple-int8-hr");
    EXPECT_TRUE(enhQ.derivedLanguages.empty());
    EXPECT_EQ(enhQ.quantization, "int8");

    sherpaonnx::VadDetectResult vad;
    sherpaonnx::FillVadDerivedCatalogMetadata(vad, "silero-vad-en-hr");
    EXPECT_TRUE(vad.derivedLanguages.empty());

    sherpaonnx::AudioTaggingDetectResult tag;
    sherpaonnx::FillAudioTaggingDerivedCatalogMetadata(tag, "ced-mini-audio-tagging-hr");
    EXPECT_TRUE(tag.derivedLanguages.empty());
}

// A catalog asset name of an alignment pack is detected by its name, with the curated
// languages (the English 960h pack has no language code in its name).
TEST(UnifiedModelDetectTest, AlignmentPackNameGivesCatalogLanguages) {
    auto direct = sherpaonnx::DetectAlignmentModelFromName("wav2vec2-base-960h-int8");
    EXPECT_EQ(direct.selectedKind, sherpaonnx::AlignmentModelKind::kWav2Vec2);
    ASSERT_FALSE(direct.derivedLanguages.empty());
    EXPECT_EQ(direct.derivedLanguages[0].iso6391Hint, "en");

    auto unified = sherpaonnx::DetectModel(
        std::nullopt, std::optional<std::string>("wav2vec2-base-960h-int8"));
    EXPECT_TRUE(unified.matched);
    EXPECT_EQ(unified.category, "alignment");
    ASSERT_FALSE(unified.languages.empty());
    EXPECT_EQ(unified.languages[0].iso6391Hint, "en");

    // A directory that does not exist stays an error, not a name hit.
    auto missingDir = sherpaonnx::DetectAlignmentModel("/no/such/wav2vec2-base-960h");
    EXPECT_FALSE(missingDir.ok);
    EXPECT_EQ(missingDir.selectedKind, sherpaonnx::AlignmentModelKind::kUnknown);
}

// The four validators that used to hand-build their "missing required" message name the missing
// keys through the one shared shape (FormatMissingRequiredKeys, common/init/SoRequiredPaths.h).
TEST(ModelDetectValidation, MissingRequiredMessageShapeDiarization) {
    sherpaonnx::DiarizationModelPaths paths;
    auto v = sherpaonnx::ValidateDiarizationPaths(sherpaonnx::DiarizationModelKind::kSortformer, paths, "/m");
    EXPECT_FALSE(v.ok);
    ASSERT_FALSE(v.missingRequired.empty());
    EXPECT_NE(v.error.find(": missing required paths in /m: " + v.missingRequired.front()), std::string::npos)
        << v.error;
}

TEST(ModelDetectValidation, MissingRequiredMessageShapeKws) {
    sherpaonnx::KwsModelPaths paths;
    paths.encoder = "/m/encoder.onnx";
    paths.decoder = "/m/decoder.onnx";
    paths.joiner = "/m/joiner.onnx";
    paths.tokens = "/m/tokens.txt";
    auto v = sherpaonnx::ValidateKwsPaths(sherpaonnx::KwsModelKind::kTransducer, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_EQ(v.error.rfind("KWS ", 0), 0u) << v.error;
    EXPECT_NE(v.error.find(": missing required paths in /m: keywords"), std::string::npos) << v.error;
}

TEST(ModelDetectValidation, MissingRequiredMessageShapeTts) {
    sherpaonnx::TtsModelPaths paths;
    paths.ttsModel = "/m/model.onnx";
    auto v = sherpaonnx::ValidateTtsPaths(sherpaonnx::TtsModelKind::kKokoro, paths, "/m");
    EXPECT_FALSE(v.ok);
    EXPECT_EQ(v.error.rfind("TTS ", 0), 0u) << v.error;
    EXPECT_NE(v.error.find(": missing required paths in /m: tokens"), std::string::npos) << v.error;
    // A key with a field hint names it in brackets; the shared shape joins the keys with ", ".
    EXPECT_NE(v.error.find(", voices"), std::string::npos) << v.error;
}
