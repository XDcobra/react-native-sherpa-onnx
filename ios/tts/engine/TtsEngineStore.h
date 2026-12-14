/**
 * The one TTS engine registry of the iOS bridges (batch, streaming, live pipeline, update,
 * destroy): instance id -> engine, with leases (common/init/SoEngineRegistry.h). Every use holds
 * a lease while it touches the engine; the shared C++ (sherpa-onnx-tts-init.h) resolves every
 * init, so nothing about an instance is kept here.
 */

#pragma once

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>

#include "../../livePipeline/SoInstancePipelines.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-tts-codes.h"
#include "sherpa-onnx-tts-engine-wrapper.h"

#include <string>

extern sherpaonnx::SoEngineRegistry<sherpaonnx::TtsWrapper> g_tts_engines;
using TtsLease = sherpaonnx::SoEngineLease<sherpaonnx::TtsWrapper>;

/** The live TTS pipeline of each instance (the quiesce of a re-init / destroy stops it). */
SoInstancePipelines &TtsLivePipelines();

/** The std::string of an NSString (a nil or blank one is ""). */
std::string TtsInstanceIdOf(NSString *instanceId);

/** Rejects with the code of `error` (the TTS code row of the shared C++). */
void RejectTtsError(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error);

/** The lease of `iid`, or none after rejecting TTS_INVALID_ARGUMENT / TTS_INSTANCE_NOT_FOUND. */
TtsLease AcquireTtsOrReject(const std::string &iid, RCTPromiseRejectBlock reject);
