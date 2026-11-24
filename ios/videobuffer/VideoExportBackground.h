#pragma once
// iOS background handling of the GPU export (G5). iOS runs no GPU work in the
// background: the export pauses when the app resigns active and resumes when
// it becomes active (ExportGate). An app can let a running export go on in the
// background through a BGContinuedProcessingTask with GPU resources (iOS 26+,
// where BGTaskScheduler.supportedResources has the GPU).

#import <Foundation/Foundation.h>

/** Observes the app's active state and opens / closes the export gate. Idempotent. */
void SherpaVideoInstallExportGate(void);

/**
 * The export `operationId` starts. `background` (the JS `background` option,
 * may be nil): `identifier` (permitted in the app's Info.plist under
 * BGTaskSchedulerPermittedIdentifiers), `title`, `subtitle`. On iOS 26+ this
 * submits a BGContinuedProcessingTaskRequest asking for the GPU where the
 * device supports it; while that task runs, the export does not pause.
 */
void SherpaVideoExportBegin(NSString *operationId, NSDictionary *background);
/** Progress of the export (0..100), shown by the system for the task. */
void SherpaVideoExportProgress(NSString *operationId, int percent);
/** The export ended; its task (if any) completes. */
void SherpaVideoExportEnd(NSString *operationId, BOOL success);
