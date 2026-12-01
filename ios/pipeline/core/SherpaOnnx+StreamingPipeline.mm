#include "SherpaOnnx+StreamingPipeline.h"

// Global streaming pipeline registry definition
std::unordered_map<std::string, std::shared_ptr<StreamingPipelineWorker>> g_streaming_pipelines;
std::mutex g_streaming_pipeline_mutex;
std::unordered_map<std::string, StreamingPipelineStopRequest> g_streaming_pipeline_stop_requests;
std::mutex g_streaming_pipeline_stop_requests_mutex;

void so_mark_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
	if (pipelineId.empty()) {
		return;
	}
	StreamingPipelineStopRequest request;
	if (worker != nullptr) {
		try {
			const StreamingPipelineStatus status = worker->getStatus();
			request.errorBeforeStop = status.error;
			request.errorCodeBeforeStop = status.errorCode;
		} catch (...) {
		}
	}
	std::lock_guard<std::mutex> lock(g_streaming_pipeline_stop_requests_mutex);
	// A repeated stop must not replace an earlier snapshot with a later one.
	g_streaming_pipeline_stop_requests.emplace(pipelineId, std::move(request));
}

bool so_take_streaming_pipeline_stop_requested(
    const std::string &pipelineId,
    StreamingPipelineStopRequest *request) {
	if (pipelineId.empty()) {
		return false;
	}

	std::lock_guard<std::mutex> lock(g_streaming_pipeline_stop_requests_mutex);
	auto it = g_streaming_pipeline_stop_requests.find(pipelineId);
	if (it == g_streaming_pipeline_stop_requests.end()) {
		return false;
	}
	if (request != nullptr) {
		*request = it->second;
	}
	g_streaming_pipeline_stop_requests.erase(it);
	return true;
}
