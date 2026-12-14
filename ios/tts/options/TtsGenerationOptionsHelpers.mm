#import "TtsGenerationOptionsHelpers.h"

#include "SoOptionMap.h"

#include <string>
#include <vector>

bool TtsGenerationMapsFromDictionary(NSDictionary *options, sherpaonnx::OptionMap *scalars,
                                     sherpaonnx::OptionMap *extra, std::string *error) {
    if (options == nil) return true;
    NSMutableDictionary *flat = [options mutableCopy];
    [flat removeObjectsForKeys:@[ @"extra", @"phonemeCodepoints", @"tokens" ]];
    if (!SoOptionMapFromDictionary(flat, scalars, error)) return false;
    id extraDict = options[@"extra"];
    if ([extraDict isKindOfClass:[NSDictionary class]]) {
        return SoOptionMapFromDictionary((NSDictionary *)extraDict, extra, error);
    }
    return true;
}

std::vector<std::vector<int32_t>> PhonemeCodepointsFromId(id value) {
    std::vector<std::vector<int32_t>> out;
    if (![value isKindOfClass:[NSArray class]]) return out;
    NSArray *outer = (NSArray *)value;
    out.reserve([outer count]);
    for (id sentence in outer) {
        std::vector<int32_t> inner;
        if ([sentence isKindOfClass:[NSArray class]]) {
            NSArray *codes = (NSArray *)sentence;
            inner.reserve([codes count]);
            for (id n in codes) {
                if ([n isKindOfClass:[NSNumber class]]) {
                    inner.push_back(static_cast<int32_t>([(NSNumber *)n longValue]));
                }
            }
        }
        out.push_back(std::move(inner));
    }
    return out;
}

std::vector<std::vector<std::string>> TokensFromId(id value) {
    std::vector<std::vector<std::string>> out;
    if (![value isKindOfClass:[NSArray class]]) return out;
    NSArray *outer = (NSArray *)value;
    out.reserve([outer count]);
    for (id sentence in outer) {
        std::vector<std::string> inner;
        if ([sentence isKindOfClass:[NSArray class]]) {
            NSArray *toks = (NSArray *)sentence;
            inner.reserve([toks count]);
            for (id t in toks) {
                if ([t isKindOfClass:[NSString class]]) {
                    inner.emplace_back([(NSString *)t UTF8String] ?: "");
                }
            }
        }
        out.push_back(std::move(inner));
    }
    return out;
}

BOOL NSDictionaryHasPhonemeInput(NSDictionary *options) {
    if (options == nil) return NO;
    id phonemes = options[@"phonemeCodepoints"];
    if ([phonemes isKindOfClass:[NSArray class]] && [(NSArray *)phonemes count] > 0) return YES;
    id tokens = options[@"tokens"];
    return [tokens isKindOfClass:[NSArray class]] && [(NSArray *)tokens count] > 0;
}
