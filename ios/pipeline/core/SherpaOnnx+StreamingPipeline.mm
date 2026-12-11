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
			request.errorBufferBeforeStop = status.errorBuffer;
		} catch (...) {
		}
	}
	{
		std::lock_guard<std::mutex> lock(g_streaming_pipeline_stop_requests_mutex);
		// A repeated stop must not replace an earlier snapshot with a later one.
		g_streaming_pipeline_stop_requests.emplace(pipelineId, std::move(request));
	}
	// The completion watcher may have finished its cleanup between the snapshot and the insert;
	// nothing would take the request again then. Only that case drops it: a worker that left the
	// registry (destroy, replace) but is still running still reads the request when it ends.
	if (worker != nullptr && worker->completionHandled.load()) {
		so_take_streaming_pipeline_stop_requested(pipelineId);
	}
}

bool so_peek_streaming_pipeline_stop_requested(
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
	return true;
}

void so_drop_streaming_pipeline(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
	std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
	auto it = g_streaming_pipelines.find(pipelineId);
	if (it != g_streaming_pipelines.end() && it->second == worker) {
		g_streaming_pipelines.erase(it);
	}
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
		status.errorBuffer = status.error.empty() ? StreamingPipelineErrorBuffer{}
		                                          : it->second.errorBufferBeforeStop;
	}
	return status;
}

void so_record_stopped_streaming_pipeline(
    const std::string &pipelineId,
    const std::shared_ptr<StreamingPipelineWorker> &worker) {
	so_record_finished_streaming_pipeline(
	    pipelineId, so_streaming_pipeline_final_status(pipelineId, worker), true);
}

std::string so_streaming_pipeline_failure_code(const StreamingPipelineStatus &status) {
	// Same order as the JS handle (pipelineFailureError): an out-of-memory code, then the
	// `<MODULE>_PROVIDER_FAILED` prefix of the message, then the stored code, then PIPELINE_FAILED.
	// A whitespace-only code counts as unset.
	std::string code = status.errorCode;
	const size_t first = code.find_first_not_of(" \t\r\n\f\v");
	code = first == std::string::npos ? std::string() : code;
	static const std::string oomSuffix = "_OUT_OF_MEMORY";
	if (!code.empty() && code.size() >= oomSuffix.size() &&
	    code.compare(code.size() - oomSuffix.size(), oomSuffix.size(), oomSuffix) == 0) {
		return status.errorCode;
	}
	static const std::string suffix = "_PROVIDER_FAILED";
	const size_t colon = status.error.find(": ");
	if (colon != std::string::npos && colon > suffix.size() &&
	    status.error.compare(colon - suffix.size(), suffix.size(), suffix) == 0 &&
	    status.error[0] >= 'A' && status.error[0] <= 'Z') {
		bool valid = true;
		for (size_t i = 0; i < colon; i++) {
			const char c = status.error[i];
			if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
				valid = false;
				break;
			}
		}
		if (valid) {
			return status.error.substr(0, colon);
		}
	}
	if (!code.empty()) {
		return status.errorCode;
	}
	return "PIPELINE_FAILED";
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
	*code = so_streaming_pipeline_failure_code(finished);
	*message = finished.error;
}
