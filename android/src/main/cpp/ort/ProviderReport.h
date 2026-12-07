/**
 * The attempt report of the last engine init on this thread: the JSON of
 * ProviderLadderResult::ReportJson() that the init attempt list (ort/ProviderLadder.h)
 * leaves behind.
 *
 * Engine init runs synchronously on the thread of the bridge that called it (a JNI call,
 * an Objective-C bridge block). The bridge calls ClearProviderReport() before the init
 * and TakeProviderReport() right after it (success or failure) and hands the string to
 * its result map as `providerReport`. "" means no attempt list ran.
 */
#pragma once

#include <string>

namespace sherpa_onnx {

void SetProviderReport(std::string json);
/** Returns this thread's report and clears it. */
std::string TakeProviderReport();
void ClearProviderReport();

}  // namespace sherpa_onnx
