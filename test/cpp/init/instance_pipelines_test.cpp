#include "SoInstancePipelines.h"

#include <gtest/gtest.h>

// Link the iOS controller without the Objective-C completion watcher. A
// first start must never issue a stop request or touch a worker.
std::mutex g_streaming_pipeline_mutex;
std::unordered_map<std::string, std::shared_ptr<StreamingPipelineWorker>> g_streaming_pipelines;

void so_mark_streaming_pipeline_stop_requested(
    const std::string&, const std::shared_ptr<StreamingPipelineWorker>&) { ADD_FAILURE(); }
void so_record_stopped_streaming_pipeline(
    const std::string&, const std::shared_ptr<StreamingPipelineWorker>&) { ADD_FAILURE(); }
void so_drop_streaming_pipeline(
    const std::string&, const std::shared_ptr<StreamingPipelineWorker>&) { ADD_FAILURE(); }

TEST(InstancePipelines, FirstStartKeepsItsReservationWhenThereIsNothingToReplace) {
  SoInstancePipelines pipelines;
  auto start = pipelines.reserve("instance");
  EXPECT_FALSE(pipelines.isRunning("instance"));
  ASSERT_TRUE(pipelines.replaceActive("instance"));
  EXPECT_TRUE(start.commit("first"));
  EXPECT_EQ(pipelines.activeId("instance"), "first");
}
