/**
 * NSDictionary -> native converters of the TTS generation options (the twin of Android's
 * TtsGenerationOptionsBridge). Converters only: the shared C++
 * (sherpa-onnx-tts-generation-options.h) owns the keys, defaults, ranges, the `extra` and `lang`
 * merge and the model type policy; nothing is parsed or defaulted here.
 */

#pragma once

#import <Foundation/Foundation.h>

#include "OptionMap.h"

#include <cstdint>
#include <string>
#include <vector>

/**
 * The scalar options (every key but extra / phonemeCodepoints / tokens) and the `extra` map of a
 * synthesize options dictionary as typed OptionMaps. False with `error` when a key is not a string.
 */
bool TtsGenerationMapsFromDictionary(NSDictionary *options, sherpaonnx::OptionMap *scalars,
                                     sherpaonnx::OptionMap *extra, std::string *error);

std::vector<std::vector<int32_t>> PhonemeCodepointsFromId(id value);
std::vector<std::vector<std::string>> TokensFromId(id value);

/** Phonemes or tokens as input (a batch run may then have an empty text). */
BOOL NSDictionaryHasPhonemeInput(NSDictionary *options);
