#pragma once

/**
 * Shared TextBuffer live/offline types — lifted from ios/textbuffer.
 * ObjC-free core; RN meta packing stays in bridges (metaJson string).
 */

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <zlib.h>

#include "../common/LiveCommitQueue.h"
#include "TxtUtf16.h"

// Segmentation / partial-event hooks (weak stubs on Android host tests).
void seg_engine_on_text_write(const std::string &liveBufferId);
void seg_engine_on_buffer_finalized(const std::string &bufferId);
void seg_engine_on_buffer_released(const std::string &bufferId);
void txt_dispatch_pipeline_live_text_partial(
    const std::string &bufferId,
    const char *source,
    int utf16Length,
    int64_t revisionValue,
    int64_t partialEventMinIntervalMs,
    const std::atomic<bool> *unregistered = nullptr);

/** Spatial span linking UTF-16 text range to pixel coords on a source image frame. */
struct TxtSpatialSpan {
	int utf16Start = 0;
	int utf16End = 0;
	std::string level; // "line" | "word" | "block"
	/** Empty when origin is textLayer (no ImageBuffer). */
	std::string sourceImageBufferId;
	int frameIndex = 0;
	float quad[8] = {0, 0, 0, 0, 0, 0, 0, 0};
	bool hasConfidence = false;
	float confidence = 0.f;
	std::string origin; // "ocr" | "textLayer" | "markup"
	bool hasPageNumber = false;
	int pageNumber = 0;
	bool hasPtsUs = false;
	int64_t ptsUs = 0;
	bool hasPageWidth = false;
	float pageWidth = 0.f;
	bool hasPageHeight = false;
	float pageHeight = 0.f;
	bool hasSectionIndex = false;
	int sectionIndex = 0;
	std::string href;
};

// Shared live text buffer types used by the text pipeline workers.
struct TextSegment {
	std::string text;
	std::vector<std::string> tokens;
	/** Token start times in µs. */
	std::vector<int64_t> timestamps;
	/** Stream-timeline position of the segment start in µs; -1 when unknown. */
	int64_t startTimeUs = -1;
	std::string source;
	int segmentIndex;
	std::string metaJson;
};

struct TxtLiveEntry;
void txt_emit_pipeline_live_text_segment(TxtLiveEntry &entry, const TextSegment &segment,
                                         int utf16Length, int totalSegments);

/**
 * Lock order (outermost first). Take locks only in this order and never hold a later one while
 * acquiring an earlier one:
 *   stateMutex -> segmentMutex -> cursorMutex
 * spoolMutex, appendListenerMutex and commitListenerMutex are leaf locks: nothing else is acquired
 * while one of them is held, and they are never taken while holding stateMutex, segmentMutex or
 * cursorMutex (spool I/O and listener notification run after those are released).
 * Readers that need segments and a cursor (drainSegments) therefore take segmentMutex first.
 */
struct TxtLiveEntry {
	enum State { RECORDING, FINISHED };
	enum SpoolingMode { SPOOL_OFF, SPOOL_AUTO, SPOOL_ON };
	static constexpr uint32_t kTextSpoolMagic = 0x32545854; // TXT2
	static constexpr uint16_t kTextSpoolVersion = 2;
	static constexpr uint16_t kTextSpoolRecordPartialSet = 1;
	static constexpr uint16_t kTextSpoolRecordPartialAppend = 2;
	static constexpr uint16_t kTextSpoolRecordSegmentCommit = 3;
	static constexpr uint16_t kTextSpoolRecordCheckpoint = 4;
	static constexpr uint16_t kTextSpoolRecordFinalize = 5;
	static constexpr int kTextSpoolHeaderBytes = 16;
	/** Defer fflush until this many unflushed journal bytes.
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C3). */
	static constexpr int64_t kSpoolFlushBytes = 64 * 1024;
	/** Defer fflush until this many unflushed journal records.
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C3). */
	static constexpr int kSpoolFlushRecords = 32;
	/** Checkpoint + journal rotate after this many journal events.
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C2). */
	static constexpr int kSpoolCheckpointEvents = 128;
	/** Checkpoint + journal rotate after this much journal growth.
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C2). */
	static constexpr int64_t kSpoolCheckpointBytes = 1024 * 1024;

	std::string bufferId;
	// Written under stateMutex (with the checks that go with it); atomic so a state read
	// without that lock (bridges, workers, buffer checks) is not a data race.
	std::atomic<State> state{RECORDING};
	// Set under g_txt_mutex when the id leaves the registry (txt_release_buffer), before any
	// holder could see the id gone (as PaLiveEntry::unregistered_). A holder reads it without a
	// lock: a write into a released entry is refused (TEXT_BUFFER_NOT_FOUND, as a write by id)
	// and a worker's look at its input needs no registry lookup.
	std::atomic<bool> unregistered_{false};
	std::string currentText;
	/** Cached UTF-16 length of currentText (under stateMutex).
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C8). */
	int currentUtf16Len_ = 0;
	int64_t totalCharsWritten = 0;
	std::atomic<int> revision{0};
	// Under stateMutex. Keep the source with the revision, even when another writer
	// is the one that returns from the engine first and dispatches it.
	int64_t lastDispatchedRevision = 0;
	const char *partialSource = "replace";
	// Under g_txt_mutex at delivery on the iOS main queue. Its lifetime follows the entry.
	int64_t lastDeliveredPartialRevision = 0;
	int windowMaxChars = 65536;
	int maxSegments = 1000;
	bool emitPartialEvents = false;
	int64_t partialEventMinIntervalMs = 0;

	std::deque<TextSegment> segments;
	std::mutex segmentMutex;
	struct Commit {
		TextSegment segment;
		int utf16Length;
		int totalSegments;
	};
	sherpaonnx::LiveCommitQueue<Commit> commitQueue;
	int64_t evictedCount = 0;

	SpoolingMode spoolingMode = SPOOL_ON;
	std::string spoolPath;
	bool spoolTemporary = true;
	int64_t spoolThresholdBytes = 0;
	bool spoolReady = false;
	int64_t spoolBytes = 0;
	int64_t spoolEstimatedBytes = 0;
	std::string spoolFailureCode;
	std::string spoolFailureMessage;

	std::mutex stateMutex;
	std::mutex spoolMutex;
	FILE *spoolFile = nullptr;
	/** Last full UTF-8 snapshot written to journal/checkpoint (under spoolMutex).
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C1). */
	std::string lastJournaledFull_;
	/** Bytes/records written since last fflush (under spoolMutex).
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C3). */
	int64_t spoolUnflushedBytes_ = 0;
	int spoolUnflushedRecords_ = 0;
	/** Journal growth since last checkpoint rotate (under spoolMutex).
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C2). */
	int64_t journalEventsSinceCheckpoint_ = 0;
	int64_t journalBytesSinceCheckpoint_ = 0;

	~TxtLiveEntry() {
		try {
			release();
		} catch (...) {
			// best-effort
		}
	}

	int segmentCount() {
		std::lock_guard<std::mutex> lock(segmentMutex);
		return (int)segments.size();
	}

	struct SegmentCursor {
		int cursorId;
		std::atomic<int> readPos{0};
	};
	std::unordered_map<int, std::unique_ptr<SegmentCursor>> segmentCursors;
	std::mutex cursorMutex;
	std::atomic<int> nextCursorId{0};

	int createSegmentCursor() {
		int id = nextCursorId.fetch_add(1);
		auto cursor = std::make_unique<SegmentCursor>();
		cursor->cursorId = id;
		cursor->readPos.store(0);
		std::lock_guard<std::mutex> lock(cursorMutex);
		segmentCursors[id] = std::move(cursor);
		return id;
	}

	std::vector<TextSegment> drainSegments(int cursorId, int maxCount) {
		// Lock order segmentMutex -> cursorMutex, same as the eviction in commitSegment.
		std::lock_guard<std::mutex> sLock(segmentMutex);
		std::lock_guard<std::mutex> cLock(cursorMutex);
		auto it = segmentCursors.find(cursorId);
		if (it == segmentCursors.end()) return {};
		int pos = it->second->readPos.load();
		if (pos >= (int)segments.size()) return {};
		int end = std::min(pos + maxCount, (int)segments.size());
		std::vector<TextSegment> result(segments.begin() + pos, segments.begin() + end);
		it->second->readPos.store(end);
		return result;
	}

	std::vector<TextSegment> getSegments(int startIndex, int maxCount) {
		if (startIndex < 0 || maxCount <= 0) return {};
		std::lock_guard<std::mutex> sLock(segmentMutex);
		if (startIndex >= (int)segments.size()) return {};
		int end = std::min(startIndex + maxCount, (int)segments.size());
		return std::vector<TextSegment>(segments.begin() + startIndex, segments.begin() + end);
	}

	void releaseSegmentCursor(int cursorId) {
		std::lock_guard<std::mutex> lock(cursorMutex);
		segmentCursors.erase(cursorId);
	}

	struct NativeAppendListener {
		int token;
		std::function<void()> callback;
	};

	struct NativeCommitListener {
		int token;
		std::function<void(const TextSegment &, int totalSegments)> callback;
	};
	std::vector<NativeAppendListener> appendListeners;
	std::vector<NativeCommitListener> commitListeners;
	std::mutex appendListenerMutex;
	std::mutex commitListenerMutex;
	std::atomic<int> nextListenerToken{0};
	std::atomic<int> nextCommitListenerToken{0};

	int addAppendListener(std::function<void()> listener) {
		int token = nextListenerToken.fetch_add(1);
		std::lock_guard<std::mutex> lock(appendListenerMutex);
		appendListeners.push_back({token, std::move(listener)});
		return token;
	}

	void removeAppendListener(int token) {
		std::lock_guard<std::mutex> lock(appendListenerMutex);
		appendListeners.erase(
			std::remove_if(appendListeners.begin(), appendListeners.end(),
						   [token](const NativeAppendListener &l) { return l.token == token; }),
			appendListeners.end());
	}

	void notifyAppendListeners() {
		std::vector<std::function<void()>> callbacks;
		{
			std::lock_guard<std::mutex> lock(appendListenerMutex);
			callbacks.reserve(appendListeners.size());
			for (auto &l : appendListeners) callbacks.push_back(l.callback);
		}
		for (auto &cb : callbacks) cb();
	}

	int addCommitListener(std::function<void(const TextSegment &, int totalSegments)> listener) {
		int token = nextCommitListenerToken.fetch_add(1);
		std::lock_guard<std::mutex> lock(commitListenerMutex);
		commitListeners.push_back({token, std::move(listener)});
		return token;
	}

	void removeCommitListener(int token) {
		std::lock_guard<std::mutex> lock(commitListenerMutex);
		commitListeners.erase(
			std::remove_if(commitListeners.begin(), commitListeners.end(),
						   [token](const NativeCommitListener &l) { return l.token == token; }),
			commitListeners.end());
	}

	void notifyCommitListeners(const TextSegment &segment, int totalSegments) {
		std::vector<std::function<void(const TextSegment &, int)>> callbacks;
		{
			std::lock_guard<std::mutex> lock(commitListenerMutex);
			callbacks.reserve(commitListeners.size());
			for (auto &l : commitListeners) callbacks.push_back(l.callback);
		}
		for (auto &cb : callbacks) {
			commitQueue.invokeObserver([&] { cb(segment, totalSegments); });
		}
	}

	static std::string spoolingModeRaw(SpoolingMode mode) {
		switch (mode) {
			case SPOOL_OFF: return "off";
			case SPOOL_AUTO: return "auto";
			case SPOOL_ON: return "on";
		}
		return "off";
	}

	bool spoolEnabled() const {
		return spoolingMode != SPOOL_OFF;
	}

	std::runtime_error makeCodedError(const std::string &code, const std::string &message) {
		return std::runtime_error(code + ": " + message);
	}

	/** A write into an entry whose id was released: refused like a write by id (call under stateMutex). */
	void throwIfUnregisteredLocked() const {
		if (unregistered_) {
			throw std::runtime_error("TEXT_BUFFER_NOT_FOUND: Live text buffer not found: " + bufferId);
		}
	}

	[[noreturn]] void throwSpoolError(const std::string &code, const std::string &message) {
		spoolFailureCode = code;
		spoolFailureMessage = message;
		throw makeCodedError(code, message);
	}

	std::string committedTextFromSegmentsLocked() {
		size_t totalSize = 0;
		for (const auto &seg : segments) {
			totalSize += seg.text.size();
		}
		std::string committed;
		committed.reserve(totalSize);
		for (const auto &seg : segments) {
			committed += seg.text;
		}
		return committed;
	}

	std::string partialRemainderFromCurrentTextLocked() {
		if (currentText.empty()) {
			return "";
		}
		std::string lastCommitted;
		if (!segments.empty()) {
			lastCommitted = segments.back().text;
		}
		if (!lastCommitted.empty() &&
			currentText.size() >= lastCommitted.size() &&
			currentText.compare(0, lastCommitted.size(), lastCommitted) == 0) {
			return currentText.substr(lastCommitted.size());
		}
		return currentText;
	}

	std::string currentFullSnapshotLocked() {
		std::lock_guard<std::mutex> segmentLock(segmentMutex);
		return committedTextFromSegmentsLocked() + partialRemainderFromCurrentTextLocked();
	}

	std::string journalPath() const { return spoolPath + ".txtj"; }
	std::string checkpointPath() const { return spoolPath + ".txtc"; }

	uint32_t computeSpoolChecksum(const std::string &payload) const {
		uLong crc = ::crc32(0L, Z_NULL, 0);
		if (!payload.empty()) {
			crc = ::crc32(
				crc,
				reinterpret_cast<const Bytef *>(payload.data()),
				static_cast<uInt>(payload.size())
			);
		}
		return static_cast<uint32_t>(crc);
	}

	bool isKnownSpoolRecordType(uint16_t type) const {
		return type == kTextSpoolRecordPartialSet ||
			type == kTextSpoolRecordPartialAppend ||
			type == kTextSpoolRecordSegmentCommit ||
			type == kTextSpoolRecordCheckpoint ||
			type == kTextSpoolRecordFinalize;
	}

	void decodeSpoolHeaderOrThrow(
		const unsigned char *header,
		const std::string &path,
		uint16_t *recordType,
		uint32_t *payloadLength,
		uint32_t *checksum
	) {
		uint32_t magic =
			(static_cast<uint32_t>(header[0])) |
			(static_cast<uint32_t>(header[1]) << 8) |
			(static_cast<uint32_t>(header[2]) << 16) |
			(static_cast<uint32_t>(header[3]) << 24);
		uint16_t version =
			(static_cast<uint16_t>(header[4])) |
			(static_cast<uint16_t>(header[5]) << 8);
		uint16_t type =
			(static_cast<uint16_t>(header[6])) |
			(static_cast<uint16_t>(header[7]) << 8);
		uint32_t length =
			(static_cast<uint32_t>(header[8])) |
			(static_cast<uint32_t>(header[9]) << 8) |
			(static_cast<uint32_t>(header[10]) << 16) |
			(static_cast<uint32_t>(header[11]) << 24);
		uint32_t crc =
			(static_cast<uint32_t>(header[12])) |
			(static_cast<uint32_t>(header[13]) << 8) |
			(static_cast<uint32_t>(header[14]) << 16) |
			(static_cast<uint32_t>(header[15]) << 24);

		if (magic != kTextSpoolMagic || version != kTextSpoolVersion || !isKnownSpoolRecordType(type)) {
			throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Unexpected text spool record format in " + path);
		}

		*recordType = type;
		*payloadLength = length;
		*checksum = crc;
	}

	/** Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C3). */
	void flushSpoolJournalLocked() {
		if (spoolFile == nullptr) {
			return;
		}
		if (fflush(spoolFile) != 0) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to flush text journal for " + bufferId);
		}
		spoolUnflushedBytes_ = 0;
		spoolUnflushedRecords_ = 0;
	}

	void closeSpoolFileLocked(bool flushFirst) {
		if (spoolFile == nullptr) {
			return;
		}
		if (flushFirst) {
			flushSpoolJournalLocked();
		}
		fclose(spoolFile);
		spoolFile = nullptr;
		spoolUnflushedBytes_ = 0;
		spoolUnflushedRecords_ = 0;
	}

	/** Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C2). */
	void checkpointAndRotateJournalLocked() {
		flushSpoolJournalLocked();
		writeCheckpointSnapshotLocked(lastJournaledFull_);
		closeSpoolFileLocked(false);
		spoolFile = fopen(journalPath().c_str(), "wb");
		if (spoolFile == nullptr) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to rotate text journal for " + bufferId);
		}
		spoolBytes = 0;
		journalEventsSinceCheckpoint_ = 0;
		journalBytesSinceCheckpoint_ = 0;
		spoolUnflushedBytes_ = 0;
		spoolUnflushedRecords_ = 0;
		spoolReady = true;
	}

	void appendSnapshotRecordLocked(uint16_t recordType, const std::string &snapshot) {
		if (spoolFile == nullptr) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Spool file is not open for " + bufferId);
		}

		const uint32_t len = (uint32_t)snapshot.size();
		const uint32_t checksum = computeSpoolChecksum(snapshot);
		unsigned char header[kTextSpoolHeaderBytes] = {
			(unsigned char)(kTextSpoolMagic & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 8) & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 16) & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 24) & 0xFF),
			(unsigned char)(kTextSpoolVersion & 0xFF),
			(unsigned char)((kTextSpoolVersion >> 8) & 0xFF),
			(unsigned char)(recordType & 0xFF),
			(unsigned char)((recordType >> 8) & 0xFF),
			(unsigned char)(len & 0xFF),
			(unsigned char)((len >> 8) & 0xFF),
			(unsigned char)((len >> 16) & 0xFF),
			(unsigned char)((len >> 24) & 0xFF),
			(unsigned char)(checksum & 0xFF),
			(unsigned char)((checksum >> 8) & 0xFF),
			(unsigned char)((checksum >> 16) & 0xFF),
			(unsigned char)((checksum >> 24) & 0xFF)
		};

		if (fseek(spoolFile, 0, SEEK_END) != 0) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to seek text journal for " + bufferId);
		}
		if (fwrite(header, 1, kTextSpoolHeaderBytes, spoolFile) != kTextSpoolHeaderBytes) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to write text journal header for " + bufferId);
		}
		if (len > 0 && fwrite(snapshot.data(), 1, len, spoolFile) != len) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to write text journal payload for " + bufferId);
		}
		const int64_t wrote = (int64_t)kTextSpoolHeaderBytes + (int64_t)len;
		spoolUnflushedBytes_ += wrote;
		spoolUnflushedRecords_ += 1;
		if (recordType != kTextSpoolRecordCheckpoint && recordType != kTextSpoolRecordFinalize) {
			journalEventsSinceCheckpoint_ += 1;
			journalBytesSinceCheckpoint_ += wrote;
		}
		spoolBytes = ftell(spoolFile);
		spoolReady = true;

		if (recordType == kTextSpoolRecordFinalize ||
			spoolUnflushedBytes_ >= kSpoolFlushBytes ||
			spoolUnflushedRecords_ >= kSpoolFlushRecords) {
			flushSpoolJournalLocked();
		}

		if (recordType != kTextSpoolRecordCheckpoint && recordType != kTextSpoolRecordFinalize &&
			(journalEventsSinceCheckpoint_ >= kSpoolCheckpointEvents ||
			 journalBytesSinceCheckpoint_ >= kSpoolCheckpointBytes)) {
			checkpointAndRotateJournalLocked();
		}
	}

	void writeCheckpointSnapshotLocked(const std::string &snapshot) {
		if (spoolPath.empty()) {
			throwSpoolError("TEXT_SPOOL_UNAVAILABLE", "Text checkpoint path is not configured for " + bufferId);
		}
		std::string path = checkpointPath();
		FILE *cp = fopen(path.c_str(), "wb");
		if (cp == nullptr) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to create text checkpoint for " + bufferId);
		}
		const uint32_t len = (uint32_t)snapshot.size();
		const uint32_t checksum = computeSpoolChecksum(snapshot);
		unsigned char header[kTextSpoolHeaderBytes] = {
			(unsigned char)(kTextSpoolMagic & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 8) & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 16) & 0xFF),
			(unsigned char)((kTextSpoolMagic >> 24) & 0xFF),
			(unsigned char)(kTextSpoolVersion & 0xFF),
			(unsigned char)((kTextSpoolVersion >> 8) & 0xFF),
			(unsigned char)(kTextSpoolRecordCheckpoint & 0xFF),
			(unsigned char)((kTextSpoolRecordCheckpoint >> 8) & 0xFF),
			(unsigned char)(len & 0xFF),
			(unsigned char)((len >> 8) & 0xFF),
			(unsigned char)((len >> 16) & 0xFF),
			(unsigned char)((len >> 24) & 0xFF),
			(unsigned char)(checksum & 0xFF),
			(unsigned char)((checksum >> 8) & 0xFF),
			(unsigned char)((checksum >> 16) & 0xFF),
			(unsigned char)((checksum >> 24) & 0xFF)
		};
		if (fwrite(header, 1, kTextSpoolHeaderBytes, cp) != kTextSpoolHeaderBytes || (len > 0 && fwrite(snapshot.data(), 1, len, cp) != len)) {
			fclose(cp);
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to write text checkpoint for " + bufferId);
		}
		fflush(cp);
		fclose(cp);
	}

	void ensureSpoolWriterActivatedLocked(const std::string &bootstrapSnapshot) {
		if (spoolFile != nullptr) {
			return;
		}
		if (spoolPath.empty()) {
			throwSpoolError("TEXT_SPOOL_UNAVAILABLE", "Text spool path is not configured for " + bufferId);
		}

		{
			std::string parent = spoolPath;
			auto slash = parent.find_last_of('/');
			if (slash != std::string::npos && slash > 0) {
				parent.resize(slash);
				// best-effort mkdir -p style (single parent level is enough for cache paths)
				::mkdir(parent.c_str(), 0755);
			}
		}

		spoolFile = fopen(journalPath().c_str(), "ab+");
		if (spoolFile == nullptr) {
			throwSpoolError("TEXT_SPOOL_WRITE_FAILED", "Failed to create text journal file for " + bufferId);
		}
		spoolBytes = 0;
		spoolUnflushedBytes_ = 0;
		spoolUnflushedRecords_ = 0;
		journalEventsSinceCheckpoint_ = 0;
		journalBytesSinceCheckpoint_ = 0;
		writeCheckpointSnapshotLocked(bootstrapSnapshot);
		appendSnapshotRecordLocked(kTextSpoolRecordCheckpoint, "{}");
		lastJournaledFull_ = bootstrapSnapshot;
		journalEventsSinceCheckpoint_ = 0;
		journalBytesSinceCheckpoint_ = 0;
	}

	/** PARTIAL_APPEND suffix when newFull extends lastJournaledFull_; else PARTIAL_SET. Equal → skip.
	 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C1). */
	void appendDeltaOrSetLocked(const std::string &newFull) {
		if (newFull == lastJournaledFull_) {
			return;
		}
		if (newFull.size() >= lastJournaledFull_.size() &&
			newFull.compare(0, lastJournaledFull_.size(), lastJournaledFull_) == 0) {
			const std::string suffix = newFull.substr(lastJournaledFull_.size());
			lastJournaledFull_ = newFull;
			appendSnapshotRecordLocked(kTextSpoolRecordPartialAppend, suffix);
		} else {
			lastJournaledFull_ = newFull;
			appendSnapshotRecordLocked(kTextSpoolRecordPartialSet, newFull);
		}
	}

	void maybeWriteSnapshotToSpool(const std::string &snapshot, bool mayActivateAuto) {
		if (!spoolEnabled()) return;

		std::lock_guard<std::mutex> lock(spoolMutex);
		if (!spoolFailureCode.empty()) {
			throw makeCodedError(
				spoolFailureCode,
				spoolFailureMessage.empty() ? "Text spool is unavailable for " + bufferId : spoolFailureMessage
			);
		}
		if (spoolFile == nullptr) {
			switch (spoolingMode) {
				case SPOOL_OFF:
					return;
				case SPOOL_ON:
					ensureSpoolWriterActivatedLocked(snapshot);
					return;
				case SPOOL_AUTO: {
					if (!mayActivateAuto) return;
					spoolEstimatedBytes += (int64_t)(kTextSpoolHeaderBytes + snapshot.size());
					if (spoolEstimatedBytes < std::max<int64_t>(0, spoolThresholdBytes)) {
						spoolReady = false;
						return;
					}
					ensureSpoolWriterActivatedLocked(snapshot);
					return;
				}
			}
		}

		appendDeltaOrSetLocked(snapshot);
	}

	void configureSpooling(SpoolingMode mode,
						 const std::string &path,
						 bool temporary,
						 int64_t thresholdBytes) {
		spoolingMode = mode;
		spoolPath = path;
		spoolTemporary = temporary;
		spoolThresholdBytes = thresholdBytes;
		spoolReady = false;
		spoolBytes = 0;
		spoolEstimatedBytes = 0;
		spoolFailureCode.clear();
		spoolFailureMessage.clear();

		{
			std::lock_guard<std::mutex> lock(spoolMutex);
			closeSpoolFileLocked(false);
			lastJournaledFull_.clear();
			spoolUnflushedBytes_ = 0;
			spoolUnflushedRecords_ = 0;
			journalEventsSinceCheckpoint_ = 0;
			journalBytesSinceCheckpoint_ = 0;
		}

		if (spoolingMode == SPOOL_ON) {
			std::string snapshot;
			{
				std::lock_guard<std::mutex> lock(stateMutex);
				snapshot = currentFullSnapshotLocked();
			}
			maybeWriteSnapshotToSpool(snapshot, true);
		}
	}

	// The engine or a listener can commit and/or write a remainder before returning.
	// Claim the latest window once, then cross the bridge without any text-buffer lock.
	void dispatchLatestPartial() {
		if (!emitPartialEvents) return;
		int64_t rev;
		int length;
		const char *source;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			rev = revision.load();
			if (unregistered_ || rev <= lastDispatchedRevision) return;
			lastDispatchedRevision = rev;
			length = currentUtf16Len_;
			source = partialSource;
		}
		txt_dispatch_pipeline_live_text_partial(bufferId, source, length, rev,
											   partialEventMinIntervalMs, &unregistered_);
	}

	void writePartial(const std::string &text) {
		std::string spoolSnap;
		bool doSpool = false;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			throwIfUnregisteredLocked();
			if (state == FINISHED) {
				throw makeCodedError("TEXT_ALREADY_FINALIZED", "Live text buffer is finalized: " + bufferId);
			}
			const int len = txt_utf16_length(text);
			if (len > windowMaxChars) {
				currentText = txt_utf16_suffix(text, windowMaxChars);
				currentUtf16Len_ = windowMaxChars;
			} else {
				currentText = text;
				currentUtf16Len_ = len;
			}
			totalCharsWritten += len;
			partialSource = "replace";
			revision.fetch_add(1);
			// Snapshot under stateMutex; spool I/O after unlock.
			// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C4).
			if (spoolEnabled()) {
				spoolSnap = currentFullSnapshotLocked();
				doSpool = true;
			}
		}
		if (doSpool) {
			maybeWriteSnapshotToSpool(spoolSnap, true);
		}
		// Outside stateMutex: the engine reads and commits the partial.
		seg_engine_on_text_write(bufferId);
		dispatchLatestPartial();
	}

	void appendText(const std::string &text) {
		std::string spoolSnap;
		bool doSpool = false;
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			throwIfUnregisteredLocked();
			if (state == FINISHED) {
				throw makeCodedError("TEXT_ALREADY_FINALIZED", "Live text buffer is finalized: " + bufferId);
			}
			const int appendLen = txt_utf16_length(text);
			const int combinedLen = currentUtf16Len_ + appendLen;
			std::string combined = currentText + text;
			if (combinedLen > windowMaxChars) {
				currentText = txt_utf16_suffix(combined, windowMaxChars);
				currentUtf16Len_ = windowMaxChars;
			} else {
				currentText = std::move(combined);
				currentUtf16Len_ = combinedLen;
			}
			totalCharsWritten += appendLen;
			partialSource = "append";
			revision.fetch_add(1);
			if (spoolEnabled()) {
				spoolSnap = currentFullSnapshotLocked();
				doSpool = true;
			}
		}
		if (doSpool) {
			maybeWriteSnapshotToSpool(spoolSnap, true);
		}
		seg_engine_on_text_write(bufferId);
		dispatchLatestPartial();
	}

	int commitSegment(const std::string &text,
					  const std::vector<std::string> &tokens = {},
					  const std::vector<int64_t> &timestamps = {},
					  const std::string &source = "unknown",
					  const std::string &metaJsonArg = {},
					  int64_t startTimeUs = -1) {
		int committedSegmentIndex = -1;
		decltype(commitQueue)::Ticket notification;
		const auto notify = [this](const Commit &commit) {
			commitQueue.invokeObserver([&] {
				txt_emit_pipeline_live_text_segment(*this, commit.segment, commit.utf16Length,
				                                    commit.totalSegments);
			});
			notifyCommitListeners(commit.segment, commit.totalSegments);
		};
		std::string spoolSnap;
		bool doSpool = false;
		try {
			std::unique_lock<std::mutex> stateLock(stateMutex);
			throwIfUnregisteredLocked();
			if (state == FINISHED) {
				throw makeCodedError("TEXT_ALREADY_FINALIZED", "Live text buffer is finalized: " + bufferId);
			}
			{
				std::lock_guard<std::mutex> segmentLock(segmentMutex);
				TextSegment seg;
				seg.text = text;
				seg.tokens = tokens;
				seg.timestamps = timestamps;
				seg.startTimeUs = startTimeUs;
				seg.source = source;
				seg.segmentIndex = (int)(evictedCount + (int64_t)segments.size());
				seg.metaJson = metaJsonArg;
				committedSegmentIndex = seg.segmentIndex;
				// Prepare one copy for notify before publishing to the window.
				// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C12).
				const int charLen = txt_utf16_length(text);
				const int appendedSize = static_cast<int>(segments.size() + 1);
				const bool evicts = appendedSize > maxSegments;
				commitQueue.reserve(notification, {seg, charLen, appendedSize - evicts});
				segments.push_back(std::move(seg));
				if (evicts) {
					segments.pop_front();
					evictedCount++;
					std::lock_guard<std::mutex> cLock(cursorMutex);
					for (auto &pair : segmentCursors) {
						int p = pair.second->readPos.load();
						if (p > 0) pair.second->readPos.fetch_sub(1);
						else pair.second->readPos.store(0);
					}
				}
				totalCharsWritten += charLen;
				// A commit advances the revision even when it leaves the window unchanged.
				partialSource = "unknown";
				revision.fetch_add(1);
				// Match former Android LiveTextEntry.commitSegment: strip committed
				// prefix from the live window when present.
				if (currentText.size() >= text.size() &&
					currentText.compare(0, text.size(), text) == 0) {
					currentText = currentText.substr(text.size());
					currentUtf16Len_ = std::max(0, currentUtf16Len_ - charLen);
					if (!text.empty()) partialSource = "replace";
				}
				// Never eagerly build full snapshot when spool is off; spool I/O after unlock.
				// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C12).
				// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C4).
				if (spoolEnabled()) {
					spoolSnap =
						committedTextFromSegmentsLocked() + partialRemainderFromCurrentTextLocked();
					doSpool = true;
				}
			}
			stateLock.unlock();
			if (doSpool) {
				maybeWriteSnapshotToSpool(spoolSnap, true);
			}
			notifyAppendListeners();
		} catch (...) {
			commitQueue.complete(segmentMutex, notification, false, notify);
			throw;
		}
		commitQueue.complete(segmentMutex, notification, true, notify);
		// A standalone commit advances revision even without a subsequent write.
		// Publish that final window as well, or JS could retain the pre-commit prefix.
		dispatchLatestPartial();
		return committedSegmentIndex;
	}

	void finalize_() {
		{
			std::lock_guard<std::mutex> lock(stateMutex);
			if (state == FINISHED) {
				throw makeCodedError("TEXT_ALREADY_FINALIZED", "Live text buffer is already finalized: " + bufferId);
			}
			state = FINISHED;
		}

		if (spoolEnabled()) {
			std::lock_guard<std::mutex> lock(spoolMutex);
			if (spoolFile != nullptr) {
				appendSnapshotRecordLocked(kTextSpoolRecordFinalize, "{}");
				flushSpoolJournalLocked();
				closeSpoolFileLocked(false);
			}
		}

		notifyAppendListeners();
		seg_engine_on_buffer_finalized(bufferId);
	}

	std::string snapshotText() {
		std::lock_guard<std::mutex> lock(stateMutex);
		return currentText;
	}

	int partialUtf16Length() {
		std::lock_guard<std::mutex> lock(stateMutex);
		return currentUtf16Len_;
	}

	std::string snapshotFullTextIfSpooled() {
		if (!spoolEnabled()) {
			throw makeCodedError("TEXT_SPOOL_UNAVAILABLE", "Text spooling is disabled for " + bufferId);
		}
		std::string failureCode;
		std::string failureMessage;
		bool ready = false;
		bool neverActivated = false;
		std::string path;
		{
			std::lock_guard<std::mutex> lock(spoolMutex);
			failureCode = spoolFailureCode;
			failureMessage = spoolFailureMessage;
			ready = spoolReady;
			path = spoolPath;
			if (!failureCode.empty()) {
				throw makeCodedError(
					failureCode,
					failureMessage.empty() ? "Text spool is unavailable for " + bufferId : failureMessage
				);
			}
			if (!ready) {
				// No spool file yet: healthy and empty when nothing was ever written (checked
				// below under the state lock), else the spool is not usable.
				if (spoolFile == nullptr) {
					neverActivated = true;
				} else {
					throw makeCodedError("TEXT_SPOOL_UNAVAILABLE", "Text spool is not ready for " + bufferId);
				}
			}
			if (!neverActivated && path.empty()) {
				throw makeCodedError("TEXT_SPOOL_UNAVAILABLE", "Text spool path is missing for " + bufferId);
			}
			if (spoolFile != nullptr) {
				flushSpoolJournalLocked();
			}
		}

		if (neverActivated) {
			// The state lock is taken only after the spool lock is released (no path holds both). Without a write
			// nothing can have been evicted from the window, whatever the spool mode: the full
			// text is the (empty) window. After a write the spool must exist.
			std::lock_guard<std::mutex> lock(stateMutex);
			if (totalCharsWritten == 0) return currentFullSnapshotLocked();
			throw makeCodedError("TEXT_SPOOL_UNAVAILABLE", "Text spool is not ready for " + bufferId);
		}

		std::string cpPath = path + ".txtc";
		std::string jPath = path + ".txtj";
		bool hasSpool = (::access(cpPath.c_str(), F_OK) == 0) || (::access(jPath.c_str(), F_OK) == 0);
		if (hasSpool) {
			std::string latest = "";
			FILE *cp = fopen(cpPath.c_str(), "rb");
			if (cp != nullptr) {
				if (fseek(cp, 0, SEEK_END) != 0) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_READ_FAILED", "Failed to inspect text checkpoint for " + bufferId);
				}
				long cpSize = ftell(cp);
				if (cpSize < kTextSpoolHeaderBytes) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Corrupted text checkpoint header for " + bufferId);
				}
				if (fseek(cp, 0, SEEK_SET) != 0) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_READ_FAILED", "Failed to read text checkpoint for " + bufferId);
				}

				unsigned char h[kTextSpoolHeaderBytes];
				if (fread(h, 1, kTextSpoolHeaderBytes, cp) != kTextSpoolHeaderBytes) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Corrupted text checkpoint header for " + bufferId);
				}
				uint16_t recordType = 0;
				uint32_t len = 0;
				uint32_t checksum = 0;
				decodeSpoolHeaderOrThrow(h, cpPath, &recordType, &len, &checksum);
				if (recordType != kTextSpoolRecordCheckpoint) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Unexpected text checkpoint record type for " + bufferId);
				}
				if (cpSize != static_cast<long>(kTextSpoolHeaderBytes + len)) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Unexpected text checkpoint size for " + bufferId);
				}

				std::string payload;
				payload.resize(len);
				if (len > 0 && fread(payload.data(), 1, len, cp) != len) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Truncated text checkpoint payload for " + bufferId);
				}
				uint32_t actualChecksum = computeSpoolChecksum(payload);
				if (actualChecksum != checksum) {
					fclose(cp);
					throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Text checkpoint checksum mismatch for " + bufferId);
				}
				latest = payload;
				fclose(cp);
			}
			FILE *jr = fopen(jPath.c_str(), "rb");
			if (jr != nullptr) {
				if (fseek(jr, 0, SEEK_END) != 0) {
					fclose(jr);
					throw makeCodedError("TEXT_SPOOL_READ_FAILED", "Failed to inspect text journal for " + bufferId);
				}
				long journalSize = ftell(jr);
				if (journalSize < 0 || fseek(jr, 0, SEEK_SET) != 0) {
					fclose(jr);
					throw makeCodedError("TEXT_SPOOL_READ_FAILED", "Failed to read text journal for " + bufferId);
				}

				while (true) {
					long recordStart = ftell(jr);
					if (recordStart < 0) {
						fclose(jr);
						throw makeCodedError("TEXT_SPOOL_READ_FAILED", "Failed to inspect text journal position for " + bufferId);
					}
					size_t n = 0;
					unsigned char h[kTextSpoolHeaderBytes];
					n = fread(h, 1, kTextSpoolHeaderBytes, jr);
					if (n == 0) break;
					if (n != kTextSpoolHeaderBytes) {
						fclose(jr);
						throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Corrupted text journal header for " + bufferId);
					}
					uint16_t recordType = 0;
					uint32_t len = 0;
					uint32_t checksum = 0;
					decodeSpoolHeaderOrThrow(h, jPath, &recordType, &len, &checksum);

					long payloadStart = ftell(jr);
					if (payloadStart < 0 || payloadStart + static_cast<long>(len) > journalSize) {
						fclose(jr);
						throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Truncated text journal payload for " + bufferId);
					}

					std::string payload;
					payload.resize(len);
					if (len > 0 && fread(payload.data(), 1, len, jr) != len) {
						fclose(jr);
						throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Truncated text journal payload for " + bufferId);
					}

					uint32_t actualChecksum = computeSpoolChecksum(payload);
					if (actualChecksum != checksum) {
						fclose(jr);
						throw makeCodedError("TEXT_SPOOL_CORRUPTED", "Text journal checksum mismatch for " + bufferId);
					}

					if (recordType == kTextSpoolRecordPartialSet) {
						// Full snapshots replace (incl. shrink).
						// Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (C1).
						latest = payload;
					} else if (recordType == kTextSpoolRecordPartialAppend) {
						latest += payload;
					} else if (recordType == kTextSpoolRecordSegmentCommit) {
						// Android-compatible journal rows (segment JSON); iOS normally
						// checkpoints full snapshots instead.
						const std::string marker = "\"text\":";
						const size_t idx = payload.find(marker);
						if (idx != std::string::npos) {
							const size_t start = payload.find('"', idx + marker.size());
							const size_t end =
								start == std::string::npos ? std::string::npos : payload.find('"', start + 1);
							if (start != std::string::npos && end != std::string::npos && end > start) {
								latest += payload.substr(start + 1, end - start - 1);
							}
						}
					}
				}
				fclose(jr);
			}
			return latest;
		}
		throw makeCodedError("TEXT_SPOOL_UNAVAILABLE", "Text spool files are missing for " + bufferId);
	}

	void release() {
		std::string pathToDelete;
		bool shouldDelete = false;
		{
			std::lock_guard<std::mutex> lock(spoolMutex);
			closeSpoolFileLocked(false);
			if (spoolTemporary && !spoolPath.empty()) {
				pathToDelete = spoolPath;
				shouldDelete = true;
			}
		}
		if (shouldDelete) {
			remove((pathToDelete + ".txtj").c_str());
			remove((pathToDelete + ".txtc").c_str());
		}
		{
			std::lock_guard<std::mutex> lock(cursorMutex);
			segmentCursors.clear();
		}
		{
			std::lock_guard<std::mutex> lock(appendListenerMutex);
			appendListeners.clear();
		}
		{
			std::lock_guard<std::mutex> lock(commitListenerMutex);
			commitListeners.clear();
		}
		seg_engine_on_buffer_released(bufferId);
	}
};

