/** Credit data for a model: who made it, where it is from, who converted it. */
export interface ModelCredit {
  creator: string | null;
  sourceUrl: string | null;
  convertedBy: string | null;
}

interface CreatorRule {
  /** Must match the asset name (when set). */
  name?: RegExp;
  /** Must match the licence URL (when set). With `name`, both must match. */
  url?: RegExp;
  creator: string;
  sourceUrl: string | null;
  /** Overrides the default `convertedBy` of the asset. */
  convertedBy?: string;
}

/**
 * Creator rules, first match wins. Name rules come first because they are the
 * most specific; URL rules map the owner of the licence URL to the creator.
 * Owners that only republish models (e.g. converters) have no rule.
 */
const CREATOR_RULES: CreatorRule[] = [
  {
    name: /^wespeaker_/i,
    creator: 'WeSpeaker',
    sourceUrl: 'https://github.com/wenet-e2e/wespeaker',
  },
  {
    name: /^3dspeaker_/i,
    creator: '3D-Speaker (Alibaba)',
    sourceUrl: 'https://github.com/modelscope/3D-Speaker',
  },
  {
    name: /^sherpa-onnx-(qnn-.*-)?nemo-/i,
    creator: 'NVIDIA',
    sourceUrl: 'https://github.com/NVIDIA/NeMo',
  },
  {
    name: /^nemo_/i,
    creator: 'NVIDIA',
    sourceUrl: 'https://huggingface.co/nvidia',
  },
  {
    name: /^silero_vad/i,
    creator: 'Silero',
    sourceUrl: 'https://github.com/snakers4/silero-vad',
  },
  {
    name: /^ten-vad/i,
    creator: 'TEN Framework',
    sourceUrl: 'https://github.com/TEN-framework/ten-vad',
  },
  {
    name: /^UVR/,
    creator: 'Ultimate Vocal Remover (Anjok07, aufr33)',
    sourceUrl: 'https://github.com/Anjok07/ultimatevocalremovergui',
    convertedBy: 'k2-fsa/sherpa-onnx',
  },
  {
    name: /spleeter/i,
    creator: 'Deezer',
    sourceUrl: 'https://github.com/deezer/spleeter',
  },
  // Families verified at the upstream model card or repository.
  {
    name: /(parakeet|nemotron)/i,
    creator: 'NVIDIA',
    sourceUrl: 'https://huggingface.co/nvidia',
  },
  {
    name: /reazonspeech/i,
    creator: 'Reazon Research',
    sourceUrl: 'https://huggingface.co/reazon-research',
  },
  {
    name: /whisper-distil-/i,
    creator: 'Hugging Face (Distil-Whisper)',
    sourceUrl: 'https://github.com/huggingface/distil-whisper',
  },
  {
    name: /^(?!.*aishell).*whisper/i,
    creator: 'OpenAI',
    sourceUrl: 'https://github.com/openai/whisper',
  },
  {
    name: /moonshine/i,
    creator: 'Moonshine AI',
    sourceUrl: 'https://github.com/moonshine-ai/moonshine',
  },
  {
    name: /omnilingual/i,
    creator: 'Meta (Omnilingual ASR team)',
    sourceUrl: 'https://github.com/facebookresearch/omnilingual-asr',
  },
  {
    name: /fire-red-asr/i,
    creator: 'FireRedTeam',
    sourceUrl: 'https://github.com/FireRedTeam',
  },
  {
    name: /sense-voice/i,
    creator: 'FunAudioLLM',
    sourceUrl: 'https://github.com/FunAudioLLM/SenseVoice',
  },
  {
    // Sichuan dialect Paraformer from ASLP-lab, not the FunASR release.
    name: /paraformer.*2025-10-07/i,
    creator: 'ASLP-lab',
    sourceUrl: 'https://huggingface.co/ASLP-lab/WSChuan-ASR',
  },
  {
    // The trilingual cantonese packs are community fine-tunes: no rule.
    name: /^(?!.*cantonese).*paraformer/i,
    creator: 'FunASR (ModelScope)',
    sourceUrl: 'https://github.com/modelscope/FunASR',
  },
  {
    url: /^https?:\/\/(www\.)?modelscope\.cn\/models\/iic\//i,
    creator: 'FunASR (ModelScope)',
    sourceUrl: 'https://github.com/modelscope/FunASR',
  },
  {
    name: /^wav2vec2-base-960h/i,
    creator: 'Meta',
    sourceUrl: 'https://huggingface.co/facebook/wav2vec2-base-960h',
  },
  {
    name: /pyannote/i,
    creator: 'pyannote',
    sourceUrl: 'https://huggingface.co/pyannote/segmentation-3.0',
  },
  {
    name: /^docvlm-granite/i,
    creator: 'IBM Research (Granite)',
    sourceUrl: 'https://huggingface.co/ibm-granite/granite-docling-258M',
  },
  {
    name: /^(doctr|docTR)/,
    creator: 'Mindee (docTR)',
    sourceUrl: 'https://github.com/mindee/doctr',
  },
  {
    name: /^(ppocrv|paddleocr-vl)/i,
    creator: 'PaddlePaddle',
    sourceUrl: 'https://github.com/PaddlePaddle/PaddleOCR',
  },
  {
    name: /^kokoro-/i,
    creator: 'hexgrad (Kokoro)',
    sourceUrl: 'https://huggingface.co/hexgrad/Kokoro-82M',
  },
  {
    name: /^kitten-/i,
    creator: 'KittenML',
    sourceUrl: 'https://huggingface.co/KittenML',
  },
  {
    name: /x-asr/i,
    creator: 'X-ASR project (GilgameshWind)',
    sourceUrl: 'https://huggingface.co/GilgameshWind/X-ASR-zh-en',
  },
  {
    name: /pocket-tts/i,
    creator: 'Kyutai',
    sourceUrl: 'https://huggingface.co/kyutai/pocket-tts',
    // ONNX export; sherpa-onnx only packages it.
    convertedBy: 'KevinAHM/pocket-tts-onnx',
  },
  {
    name: /zipvoice/i,
    creator: 'k2-fsa',
    sourceUrl: 'https://github.com/k2-fsa/ZipVoice',
  },
  {
    name: /^icefall-asr-/i,
    creator: 'k2-fsa (icefall)',
    sourceUrl: 'https://github.com/k2-fsa/icefall',
  },
  {
    // Zipformer / conformer / LSTM packs trained with icefall and hosted by
    // the icefall authors. Packs hosted by other users are not matched.
    name: /(zipformer|conformer|lstm|tdnn)/i,
    url: /^https?:\/\/huggingface\.co\/(csukuangfj|pkufool|k2-fsa|Zengwei)\//i,
    creator: 'k2-fsa (icefall)',
    sourceUrl: 'https://github.com/k2-fsa/icefall',
  },
  {
    url: /^https?:\/\/huggingface\.co\/k2-fsa\//i,
    creator: 'k2-fsa',
    sourceUrl: 'https://github.com/k2-fsa',
  },
  {
    url: /^https?:\/\/huggingface\.co\/rhasspy\/piper-voices/i,
    creator: 'Piper voices (rhasspy)',
    sourceUrl: 'https://huggingface.co/rhasspy/piper-voices',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Qwen\//i,
    creator: 'Qwen',
    sourceUrl: 'https://huggingface.co/Qwen',
  },
  {
    url: /^https?:\/\/huggingface\.co\/CohereLabs\//i,
    creator: 'Cohere Labs',
    sourceUrl: 'https://huggingface.co/CohereLabs',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Supertone\//i,
    creator: 'Supertone',
    sourceUrl: 'https://huggingface.co/Supertone',
  },
  {
    url: /^https?:\/\/github\.com\/myshell-ai\//i,
    creator: 'MyShell',
    sourceUrl: 'https://github.com/myshell-ai',
  },
  {
    url: /^https?:\/\/github\.com\/Xiaobin-Rong\/gtcrn/i,
    creator: 'Xiaobin Rong (GTCRN)',
    sourceUrl: 'https://github.com/Xiaobin-Rong/gtcrn',
  },
  {
    url: /^https?:\/\/(huggingface\.co|www\.nvidia\.com|ngc\.nvidia\.com)\/(nvidia\/|en-us\/agreements|legal)/i,
    creator: 'NVIDIA',
    sourceUrl: null,
  },
  {
    url: /^https?:\/\/github\.com\/openai\//i,
    creator: 'OpenAI',
    sourceUrl: 'https://github.com/openai',
  },
  {
    url: /^https?:\/\/huggingface\.co\/alphacep\//i,
    creator: 'Alpha Cephei',
    sourceUrl: 'https://huggingface.co/alphacep',
  },
  {
    url: /^https?:\/\/huggingface\.co\/ASLP-lab\//i,
    creator: 'ASLP-lab',
    sourceUrl: 'https://huggingface.co/ASLP-lab',
  },
  {
    url: /^https?:\/\/huggingface\.co\/reazon-research\//i,
    creator: 'Reazon Research',
    sourceUrl: 'https://huggingface.co/reazon-research',
  },
  {
    url: /^https?:\/\/huggingface\.co\/facebook\//i,
    creator: 'Meta',
    sourceUrl: 'https://huggingface.co/facebook',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Ceva-IP\//i,
    creator: 'CEVA',
    sourceUrl: 'https://huggingface.co/Ceva-IP',
  },
  {
    url: /^https?:\/\/huggingface\.co\/mispeech\//i,
    creator: 'MiSpeech',
    sourceUrl: 'https://huggingface.co/mispeech',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Banafo\//i,
    creator: 'Banafo',
    sourceUrl: 'https://huggingface.co/Banafo/Kroko-ASR',
  },
  {
    url: /^https?:\/\/github\.com\/MycroftAI\//i,
    creator: 'Mycroft AI',
    sourceUrl: 'https://github.com/MycroftAI/mimic3-voices',
  },
  {
    url: /^https?:\/\/github\.com\/idiap\//i,
    creator: 'Idiap Research Institute',
    sourceUrl: 'https://github.com/idiap',
  },
  {
    url: /^https?:\/\/github\.com\/wenet-e2e\//i,
    creator: 'WeNet',
    sourceUrl: 'https://github.com/wenet-e2e',
  },
  {
    url: /^https?:\/\/github\.com\/FunAudioLLM\//i,
    creator: 'FunAudioLLM',
    sourceUrl: 'https://github.com/FunAudioLLM',
  },
];

/**
 * Assets repackaged for sherpa-onnx (release tarballs and single files of the
 * sherpa-onnx model releases). Anything else is converted elsewhere or is
 * unknown, so it gets no `convertedBy`.
 */
const SHERPA_RELEASE_ASSET =
  /^(sherpa-onnx-|vits-|matcha-|kokoro-|kitten-|icefall-asr-|wespeaker_|3dspeaker_|nemo_|silero_vad|ten-vad|espeak-ng-data)/i;

export const SHERPA_ONNX_CONVERTER = 'k2-fsa/sherpa-onnx';

/**
 * Derive credit from the asset name and licence URL. Unknown families give
 * `null` fields; nothing is guessed.
 */
export function deriveModelCredit(
  assetName: string,
  licenseUrl: string
): ModelCredit {
  const rule = CREATOR_RULES.find(
    (r) =>
      (r.name !== undefined || r.url !== undefined) &&
      (r.name === undefined || r.name.test(assetName)) &&
      (r.url === undefined || r.url.test(licenseUrl))
  );
  return {
    creator: rule?.creator ?? null,
    sourceUrl: rule?.sourceUrl ?? null,
    convertedBy:
      rule?.convertedBy ??
      (SHERPA_RELEASE_ASSET.test(assetName) ? SHERPA_ONNX_CONVERTER : null),
  };
}
