#include "SherpaOnnx+StreamingPipeline.h"

#include <deque>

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
			if (!status.isRunning) {
				// Already ended: nothing reads the request again, so it would only leak.
				return;
			}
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

namespace {
constexpr size_t kMaxFinishedStreamingPipelines = 256;
std::mutex g_finished_streaming_pipelines_mutex;
std::unordered_map<std::string, StreamingPipelineStatus> g_finished_streaming_pipelines;
std::deque<std::string> g_finished_streaming_pipeline_order;
} // namespace

void so_record_finished_streaming_pipeline(
    const std::string &pipelineId,
    const StreamingPipelineStatus &finalStatus,
    bool onlyIfAbsent) {
	if (pipelineId.empty()) {
		return;
	}
	StreamingPipelineStatus status = finalStatus;
	status.isRunning = false;
	std::lock_guard<std::mutex> lock(g_finished_streaming_pipelines_mutex);
	const bool known =
	    g_finished_streaming_pipelines.find(pipelineId) != g_finished_streaming_pipelines.end();
	if (known && onlyIfAbsent) {
		return;
	}
	if (!known) {
		g_finished_streaming_pipeline_order.push_back(pipelineId);
		while (g_finished_streaming_pipeline_order.size() > kMaxFinishedStreamingPipelines) {
			g_finished_streaming_pipelines.erase(g_finished_streaming_pipeline_order.front());
			g_finished_streaming_pipeline_order.pop_front();
		}
	}
	g_finished_streaming_pipelines[pipelineId] = std::move(status);
}

bool so_find_finished_streaming_pipeline(
    const std::string &pipelineId,
    StreamingPipelineStatus *finalStatus) {
	std::lock_guard<std::mutex> lock(g_finished_streaming_pipelines_mutex);
	auto it = g_finished_streaming_pipelines.find(pipelineId);
	if (it == g_finished_streaming_pipelines.end()) {
		return false;
	}
	if (finalStatus != nullptr) {
		*finalStatus = it->second;
	}
	return true;
}

StreamingPipelineStatus so_streaming_pipeline_final_status(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
	StreamingPipelineStatus status;
	if (worker != nullptr) {
		try {
			status = worker->getStatus();
		} catch (...) {
		}
	}
	status.isRunning = false;
	std::lock_guard<std::mutex> lock(g_streaming_pipeline_stop_requests_mutex);
	auto it = g_streaming_pipeline_stop_requests.find(pipelineId);
	if (it != g_streaming_pipeline_stop_requests.end()) {
		status.error = it->second.errorBeforeStop;
		status.errorCode = status.error.empty() ? std::string() : it->second.errorCodeBeforeStop;
	}
	return status;
}

void so_record_stopped_streaming_pipeline(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
	so_record_finished_streaming_pipeline(
	    pipelineId, so_streaming_pipeline_final_status(pipelineId, worker), true);
}

void so_finished_streaming_pipeline_rejection(
    const std::string &pipelineId,
    const StreamingPipelineStatus &finished,
    std::string *code,
    std::string *message) {
	if (finished.error.empty()) {
		*code = "PIPELINE_NOT_RUNNING";
		*message = "Streaming pipeline '" + pipelineId + "' already finished";
		return;
	}
	*code = finished.errorCode.empty() ? std::string("PIPELINE_FAILED") : finished.errorCode;
	*message = finished.error;
}
