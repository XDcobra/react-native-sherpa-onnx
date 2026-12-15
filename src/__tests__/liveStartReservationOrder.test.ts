/**
 * The start-versus-quiesce rule (android/src/main/cpp/common/SoStartReservations.h): a live
 * pipeline start reserves its instance BEFORE it leases anything (engine or buffers), replaces an
 * old pipeline through replaceActive (stopActive is the quiesce step and would revoke its own
 * reservation), and records its pipeline only through reservation.commit once the worker is
 * registered, never through a bare track(). A start written in the old order (lease, then track
 * after the worker) is invisible to a concurrent destroy or re-init and fails here.
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

type IosSite = { file: string; selector: string };
type KotlinSite = { file: string; fn: string; commitFn?: string };

const IOS: IosSite[] = [
  {
    file: 'ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm',
    selector: 'startEnhancementPipeline',
  },
  {
    file: 'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    selector: 'startEnhancementOfflineLivePipeline',
  },
  {
    file: 'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
    selector: 'startPunctuationOfflineLivePipeline',
  },
  {
    file: 'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
    selector: 'startStreamingPunctuationPipeline',
  },
  {
    file: 'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
    selector: 'startSeparationOfflineLivePipeline',
  },
  {
    file: 'ios/audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
    selector: 'startAudioTaggingOfflineLivePipeline',
  },
  {
    file: 'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
    selector: 'startStreamingDiarizationPipeline',
  },
  {
    file: 'ios/slid/bridge/SherpaOnnx+LanguageIdLive.mm',
    selector: 'startLanguageIdOfflineLivePipeline',
  },
  {
    file: 'ios/speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
    selector: 'startSpeakerIdentificationOfflineLivePipeline',
  },
  {
    file: 'ios/tts/bridge/SherpaOnnx+TTSOnline.mm',
    selector: 'startTtsOfflineLivePipeline',
  },
  {
    file: 'ios/stt/bridge/SherpaOnnx+STT.mm',
    selector: 'startSttOfflineLivePipeline',
  },
  {
    file: 'ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm',
    selector: 'startKwsPipeline',
  },
  {
    file: 'ios/vad/bridge/SherpaOnnx+VAD.mm',
    selector: 'startVadPipeline',
  },
  {
    file: 'ios/stt/bridge/SherpaOnnx+OnlineSTT.mm',
    selector: 'startSttPipeline',
  },
];

const J = 'android/src/main/java/com/sherpaonnx';
const KOTLIN: KotlinSite[] = [
  {
    file: `${J}/enhancement/facade/SherpaOnnxEnhancementHelper.kt`,
    fn: 'startEnhancementPipeline',
  },
  {
    file: `${J}/enhancement/facade/SherpaOnnxEnhancementHelper.kt`,
    fn: 'startEnhancementOfflineLivePipeline',
  },
  {
    file: `${J}/punctuation/facade/SherpaOnnxOfflinePunctuationLivePipelineHelper.kt`,
    fn: 'startPunctuationOfflineLivePipeline',
  },
  {
    file: `${J}/punctuation/facade/SherpaOnnxOnlinePunctuationHelper.kt`,
    fn: 'startStreamingPunctuationPipeline',
  },
  {
    file: `${J}/separation/facade/SherpaOnnxSeparationHelper.kt`,
    fn: 'startSeparationOfflineLivePipeline',
  },
  {
    file: `${J}/audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt`,
    fn: 'startAudioTaggingOfflineLivePipeline',
  },
  {
    file: `${J}/diarization/facade/SherpaOnnxDiarizationHelper.kt`,
    fn: 'startStreamingDiarizationPipeline',
  },
  {
    file: `${J}/slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt`,
    fn: 'startLanguageIdOfflineLivePipeline',
  },
  {
    file: `${J}/speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt`,
    fn: 'startSpeakerIdentificationOfflineLivePipeline',
  },
  {
    file: `${J}/stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt`,
    fn: 'startSttOfflineLivePipeline',
  },
  {
    file: `${J}/kws/facade/SherpaOnnxKwsHelper.kt`,
    fn: 'startKwsPipeline',
  },
  {
    file: `${J}/vad/facade/SherpaOnnxVadHelper.kt`,
    fn: 'startVadPipeline',
  },
  {
    file: `${J}/stt/facade/SherpaOnnxOnlineSttHelper.kt`,
    fn: 'startSttPipeline',
  },
  {
    file: `${J}/tts/core/SherpaOnnxTtsCoordinator.kt`,
    fn: 'startTtsOfflineLivePipeline',
    commitFn: 'startTtsOfflineLiveWorker',
  },
];

const strip = (src: string) => src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');

/**
 * Every live start of the SDK is discovered, not listed by hand: each iOS `- (void)start...Pipeline:`
 * and each Kotlin module `override fun start...Pipeline(` must be covered by IOS / KOTLIN above, or be
 * excluded here with its reason. A new live start that nobody added to the guard fails the discovery
 * test below. (Today every discovered start is covered; the exclusions are the kinds that never run on
 * an engine instance: a microphone capture, a file ingest, a video tap, a download.)
 */
const EXCLUDED_STARTS: Record<string, string> = {};

function walk(dir: string, ext: string, out: string[] = []): string[] {
  for (const entry of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const rel = `${dir}/${entry.name}`;
    if (entry.isDirectory()) {
      if (entry.name === 'node_modules' || entry.name === 'build') continue;
      walk(rel, ext, out);
    } else if (entry.name.endsWith(ext)) {
      out.push(rel);
    }
  }
  return out;
}

/** A lease of an engine or of the start buffers (the things a closing slot refuses). */
const LEASE =
  /\.acquire\(|\bAcquire\w*OrReject\(|buf_acquire_start\(|withLiveStart\(|\bnativeCheck\w*\(|requireInstance\(|hasExtractor\(|hasManager\(/;

function iosBody(src: string, selector: string): string {
  const at = src.indexOf(`- (void)${selector}:`);
  expect(at).toBeGreaterThanOrEqual(0);
  const next = src.indexOf('\n- (void)', at + 1);
  return strip(src.slice(at, next < 0 ? undefined : next));
}

describe('every live start is covered by the reservation guard', () => {
  it('discovers each iOS and Kotlin start\\w*Pipeline entry point', () => {
    const iosFound = new Set<string>();
    for (const file of walk('ios', '.mm')) {
      for (const m of read(file).matchAll(/^- \(void\)(start\w*Pipeline):/gm)) {
        iosFound.add(m[1]!);
      }
    }
    const kotlinFound = new Set<string>();
    for (const m of read(`${J}/SherpaOnnxModule.kt`).matchAll(
      /override fun (start\w*Pipeline)\(/g
    )) {
      kotlinFound.add(m[1]!);
    }
    const iosCovered = new Set(IOS.map((s) => s.selector));
    const kotlinCovered = new Set(KOTLIN.map((s) => s.fn));
    const excluded = new Set(Object.keys(EXCLUDED_STARTS));
    const missingIos = [...iosFound].filter(
      (n) => !iosCovered.has(n) && !excluded.has(n)
    );
    const missingKotlin = [...kotlinFound].filter(
      (n) => !kotlinCovered.has(n) && !excluded.has(n)
    );
    expect(missingIos).toEqual([]);
    expect(missingKotlin).toEqual([]);
    // The lists only name starts that exist.
    expect([...iosCovered].filter((n) => !iosFound.has(n))).toEqual([]);
    expect([...kotlinCovered].filter((n) => !kotlinFound.has(n))).toEqual([]);
    for (const reason of Object.values(EXCLUDED_STARTS)) {
      expect(reason.length).toBeGreaterThan(0);
    }
  });
});

describe('live pipeline starts reserve before they lease and commit instead of tracking', () => {
  it.each(IOS)('iOS $file $selector', ({ file, selector }) => {
    const body = iosBody(read(file), selector);
    const reserve = body.search(/\.reserve\(/);
    expect(reserve).toBeGreaterThanOrEqual(0);
    const lease = body.search(LEASE);
    expect(lease).toBeGreaterThan(reserve);
    expect(body).toMatch(/reservation\.commit\(/);
    expect(body).not.toMatch(/Pipelines\(\)\.track\(/);
    expect(body).not.toMatch(/Pipelines\(\)\.stopActive\(/);
    // A commit that fails stops the start's own worker.
    expect(body).toMatch(
      /if \(!reservation\.commit\([^)]*\)\) \{[^}]*so_stop_pipeline_for_replace\(/
    );
  });

  it.each(KOTLIN)('Kotlin $file $fn', ({ file, fn, commitFn }) => {
    const src = strip(read(file));
    // The public function reserves and hands the reservation to the private one.
    // `reserve` is the FIRST statement of the public function: nothing (no lease, no check) runs before it.
    const wrapper = new RegExp(
      `fun ${fn}\\([^)]*\\) \\{\\s*\\w+\\.reserve\\(instanceId\\)\\.use \\{ reservation ->\\s*${fn}\\(\\s*reservation,`
    );
    expect(src).toMatch(wrapper);
    const implAt = src.search(
      new RegExp(
        `private fun ${
          commitFn ?? fn
        }\\(\\s*reservation: InstancePipelines\\.Reservation,`
      )
    );
    expect(implAt).toBeGreaterThanOrEqual(0);
    const rest = src.slice(implAt);
    const end = rest.search(
      /\n {2}(?:private |internal )?fun |\n {2}companion object/
    );
    // the private function runs to the next member (the first one after its own header)
    const body = rest.slice(0, end > 0 ? end : undefined);
    expect(body).toMatch(/reservation\.commit\(/);
    expect(body).toMatch(/(?:live|online)Pipelines\.registerAndStart\(/);
    expect(body).not.toMatch(/livePipelines\.track\(|onlinePipelines\.track\(/);
    expect(body).not.toMatch(/\.stopActive\(/);
    // A commit that fails (a quiesce ran since the reservation) stops the start's own worker and
    // rejects the module's INSTANCE_NOT_FOUND code (the instance code rule).
    const falseCommit =
      /(?:if \(!reservation\.commit\([^)]*\)\) \{|if \(revoked\) \{)[^}]*?StreamingPipelineRegistry\.stop\([^}]*?promise\.reject\(\s*[\w.]*NOT_FOUND\b/;
    expect(body).toMatch(falseCommit);
  });

  it('the quiesce step revokes the reservations, the replace step does not', () => {
    const kt = read(`${J}/livePipeline/InstancePipelines.kt`);
    expect(kt).toMatch(
      /fun stopActive\([^)]*\): Boolean \{\s*revoke\(instanceId\)\s*return replaceActive\(/
    );
    const ios = read('ios/livePipeline/SoInstancePipelines.h');
    expect(ios).toMatch(/stopTracked\(tracker_\.quiesceTarget\(/);
    expect(ios).toMatch(
      /replaceActive[\s\S]*?stopTracked\(tracker_\.activeId\(/
    );
    const cpp = read('android/src/main/cpp/common/SoStartReservations.h');
    expect(cpp).toMatch(
      /quiesceTarget[\s\S]*?reservations_\.revoke\([\s\S]*?return activeId\(/
    );
    // The commit tracks first and releases second (the order the rule depends on).
    expect(cpp).toMatch(/owner->track\([\s\S]*?reservations_\.release\(/);
  });
});
