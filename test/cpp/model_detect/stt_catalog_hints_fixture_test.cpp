/**
 * stt_catalog_hints_fixture_test.cpp
 *
 * Runs name-only unified detection (DetectModel with an asset name only, as the download
 * catalog does through detectModelsBatch) for every asset in asr-models-structure.txt and
 * compares the result with asr-models-expected.csv:
 *   - a supported pack must be an STT hit with the expected model type
 *   - a name that says "streaming" must give isStreaming, "non-streaming" must not
 *   - an "unsupported" pack that is still an STT hit must carry isHardwareSpecificUnsupported
 *     (QNN packs are the exception: the JS layer moves them to the QNN catalog)
 * Unified detection is used on purpose: an earlier detector (e.g. audio tagging) claiming an
 * STT name is exactly the kind of bug this test must catch.
 */
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-model-detect.h"
#include "model_detect_test_utils.h"

#include <gtest/gtest.h>

#include <cctype>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>

namespace {

std::string FixturesDir() {
    const char* env = std::getenv("TEST_FIXTURES_DIR");
    if (env && env[0] != '\0') return std::string(env);
    return "test/fixtures";
}

std::string StripArchiveExtension(const std::string& asset) {
    for (const char* ext : {".tar.bz2", ".tar.gz", ".zip", ".onnx"}) {
        const std::string e(ext);
        if (asset.size() > e.size() && asset.compare(asset.size() - e.size(), e.size(), e) == 0) {
            return asset.substr(0, asset.size() - e.size());
        }
    }
    return asset;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool Has(const std::string& lower, const char* token) {
    return lower.find(token) != std::string::npos;
}

/**
 * Packs whose type the name alone cannot tell. Each entry must still mismatch; when detection
 * learns the case, the test fails so the entry gets removed.
 */
const std::map<std::string, std::string>& KnownNameOnlyMismatches() {
    static const std::map<std::string, std::string> kMismatches = {
        {"sherpa-onnx-moonshine-tiny-en-int8",
         "moonshine v1 and v2 packs share the same name tokens; only the files tell them apart"},
        {"sherpa-onnx-moonshine-base-en-int8",
         "moonshine v1 and v2 packs share the same name tokens; only the files tell them apart"},
    };
    return kMismatches;
}

}  // namespace

TEST(SttCatalogHintsFixture, NameOnlyDetectionMatchesExpectedCsv) {
    std::string err;
    const auto blocks = model_detect_test::ParseAsrStructureFile(
        FixturesDir() + "/asr-models-structure.txt", &err);
    ASSERT_FALSE(blocks.empty()) << "No asset blocks: " << err;
    const auto expected = model_detect_test::ParseAsrExpectedCsv(
        FixturesDir() + "/asr-models-expected.csv", &err);
    ASSERT_FALSE(expected.empty()) << "No expected rows: " << err;

    const auto& known = KnownNameOnlyMismatches();
    size_t checked = 0;
    size_t knownSeen = 0;

    for (const auto& block : blocks) {
        const auto it = expected.find(block.assetName);
        if (it == expected.end()) continue;
        const std::string& expectedType = it->second;
        const std::string id = StripArchiveExtension(block.assetName);
        const std::string lower = Lower(id);
        const auto result = sherpaonnx::DetectModel(std::nullopt, id);
        const bool sttHit = result.matched && result.category == "stt";
        ++checked;

        if (expectedType == "unsupported") {
            // Non-model names (test wavs, runtime libs) and other categories (VAD) may miss.
            if (!sttHit || Has(lower, "qnn")) continue;
            EXPECT_TRUE(result.isHardwareSpecificUnsupported)
                << id << ": unsupported pack detected as " << result.modelType
                << " without the hardware-specific flag";
            continue;
        }

        const std::string expectedKind = model_detect_test::SttKindToString(
            model_detect_test::SttKindFromString(expectedType));
        const bool typeMatches = sttHit && result.modelType == expectedKind;

        const auto knownIt = known.find(id);
        if (knownIt != known.end()) {
            ++knownSeen;
            EXPECT_FALSE(typeMatches)
                << id << " is detected correctly now; remove it from KnownNameOnlyMismatches";
            continue;
        }

        EXPECT_TRUE(sttHit) << id << ": expected STT " << expectedKind << ", got category '"
                            << result.category << "' type '" << result.modelType << "'";
        EXPECT_EQ(expectedKind, result.modelType) << id;
        EXPECT_FALSE(result.isHardwareSpecificUnsupported) << id;

        const bool nonStreaming = Has(lower, "non-streaming") || Has(lower, "non_streaming");
        if (nonStreaming) {
            EXPECT_FALSE(result.isStreaming) << id << ": name says non-streaming";
        } else if (Has(lower, "streaming")) {
            EXPECT_TRUE(result.isStreaming) << id << ": name says streaming";
        }
    }

    EXPECT_GT(checked, 0u);
    EXPECT_EQ(known.size(), knownSeen)
        << "KnownNameOnlyMismatches lists assets that are no longer in the fixtures";
}

TEST(SttCatalogHintsFixture, OfflineNamesAreNotStreaming) {
    for (const char* id : {"sherpa-onnx-zipformer-en-2023-06-26",
                           "sherpa-onnx-conformer-en-2023-03-18",
                           "sherpa-onnx-zipformer-ctc-en-2023-10-02",
                           "sherpa-onnx-paraformer-zh-2023-09-14",
                           "sherpa-onnx-nemo-ctc-en-citrinet-512"}) {
        const auto result = sherpaonnx::DetectModel(std::nullopt, std::string(id));
        ASSERT_TRUE(result.matched) << id;
        EXPECT_EQ("stt", result.category) << id;
        EXPECT_FALSE(result.isStreaming) << id;
    }
}

TEST(SttCatalogHintsFixture, HardwareSpecificNamesKeepKindAndFlag) {
    const auto result = sherpaonnx::DetectModel(
        std::nullopt, std::string("sherpa-onnx-rk3588-streaming-zipformer-en-2023-06-26"));
    ASSERT_TRUE(result.matched);
    EXPECT_EQ("stt", result.category);
    EXPECT_EQ("transducer", result.modelType);
    EXPECT_TRUE(result.isHardwareSpecificUnsupported);
}

TEST(SttCatalogHintsFixture, AudioTaggingNamesStayAudioTagging) {
    for (const char* id : {"sherpa-onnx-zipformer-audio-tagging-2024-04-09",
                           "sherpa-onnx-ced-mini-audio-tagging-2024-04-19"}) {
        const auto result = sherpaonnx::DetectModel(std::nullopt, std::string(id));
        ASSERT_TRUE(result.matched) << id;
        EXPECT_EQ("audiotagging", result.category) << id;
    }
}
