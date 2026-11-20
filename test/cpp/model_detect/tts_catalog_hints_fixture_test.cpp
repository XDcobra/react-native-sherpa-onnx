/**
 * tts_catalog_hints_fixture_test.cpp
 *
 * Writes or checks test/fixtures/tts-models-catalog-hints.csv: for every asset in
 * tts-models-structure.txt, the model type and languages that name-only detection
 * gives the download catalog (DetectTtsModel with an asset name, as detectModelsBatch
 * does). The JS supplement rules test reads this file, so the decision which packs get
 * an extra file runs against every recorded upstream pack.
 *
 * After the structure fixture changes, regenerate from the repo root:
 *   UPDATE_TTS_CATALOG_HINTS=1 test/cpp/build/model_detect_test \
 *     --gtest_filter='TtsCatalogHintsFixture.*'
 */
#include "sherpa-onnx-model-detect.h"
#include "model_detect_test_utils.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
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

std::string BuildHintsCsv() {
    std::string err;
    const auto blocks =
        model_detect_test::ParseAsrStructureFile(FixturesDir() + "/tts-models-structure.txt", &err);
    std::ostringstream out;
    out << "asset_name,model_type,languages\n";
    for (const auto& block : blocks) {
        const std::string id = StripArchiveExtension(block.assetName);
        auto result = sherpaonnx::DetectTtsModel(std::nullopt, id, "auto", "");
        if (!result.ok && result.selectedKind == sherpaonnx::TtsModelKind::kUnknown) {
            continue;
        }
        std::string languages;
        for (const auto& row : result.derivedLanguages) {
            if (row.iso6391Hint.empty()) continue;
            if (!languages.empty()) languages += '|';
            languages += row.iso6391Hint;
        }
        out << block.assetName << ','
            << model_detect_test::TtsKindToString(result.selectedKind) << ',' << languages << '\n';
    }
    return out.str();
}

}  // namespace

TEST(TtsCatalogHintsFixture, MatchesNameOnlyDetection) {
    const std::string path = FixturesDir() + "/tts-models-catalog-hints.csv";
    const std::string actual = BuildHintsCsv();

    const char* update = std::getenv("UPDATE_TTS_CATALOG_HINTS");
    if (update && update[0] == '1') {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(file.is_open()) << "Cannot write " << path;
        file << actual;
        return;
    }

    std::ifstream file(path, std::ios::binary);
    ASSERT_TRUE(file.is_open())
        << "Missing " << path << "; regenerate with UPDATE_TTS_CATALOG_HINTS=1";
    std::stringstream expected;
    expected << file.rdbuf();
    EXPECT_EQ(expected.str(), actual)
        << path << " is out of date (structure fixture or detection changed); regenerate with "
        << "UPDATE_TTS_CATALOG_HINTS=1 and review the supplement rules snapshot.";
}
