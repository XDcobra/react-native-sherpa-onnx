/** Credit data for a model: who made it, where it is from, who converted it. */
export interface ModelCredit {
  creator: string | null;
  source_url: string | null;
  converted_by: string | null;
}

interface CreatorRule {
  /** Matches the asset name. */
  name?: RegExp;
  /** Matches the licence URL (host/owner prefix). */
  url?: RegExp;
  creator: string;
  source_url: string | null;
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
    source_url: 'https://github.com/wenet-e2e/wespeaker',
  },
  {
    name: /^3dspeaker_/i,
    creator: '3D-Speaker (Alibaba)',
    source_url: 'https://github.com/modelscope/3D-Speaker',
  },
  {
    name: /^sherpa-onnx-(qnn-.*-)?nemo-/i,
    creator: 'NVIDIA',
    source_url: 'https://github.com/NVIDIA/NeMo',
  },
  {
    name: /^nemo_/i,
    creator: 'NVIDIA',
    source_url: 'https://huggingface.co/nvidia',
  },
  {
    name: /^silero_vad/i,
    creator: 'Silero',
    source_url: 'https://github.com/snakers4/silero-vad',
  },
  {
    name: /^ten-vad/i,
    creator: 'TEN Framework',
    source_url: 'https://github.com/TEN-framework/ten-vad',
  },
  {
    name: /^UVR/,
    creator: 'Ultimate Vocal Remover (Anjok07)',
    source_url: 'https://github.com/anjok07/ultimatevocalremovergui',
  },
  {
    name: /spleeter/i,
    creator: 'Deezer',
    source_url: 'https://github.com/deezer/spleeter',
  },
  {
    url: /^https?:\/\/(huggingface\.co|www\.nvidia\.com|ngc\.nvidia\.com)\/(nvidia\/|en-us\/agreements|legal)/i,
    creator: 'NVIDIA',
    source_url: null,
  },
  {
    url: /^https?:\/\/github\.com\/openai\//i,
    creator: 'OpenAI',
    source_url: 'https://github.com/openai',
  },
  {
    url: /^https?:\/\/huggingface\.co\/alphacep\//i,
    creator: 'Alpha Cephei',
    source_url: 'https://huggingface.co/alphacep',
  },
  {
    url: /^https?:\/\/huggingface\.co\/ASLP-lab\//i,
    creator: 'ASLP-lab',
    source_url: 'https://huggingface.co/ASLP-lab',
  },
  {
    url: /^https?:\/\/huggingface\.co\/reazon-research\//i,
    creator: 'Reazon Research',
    source_url: 'https://huggingface.co/reazon-research',
  },
  {
    url: /^https?:\/\/huggingface\.co\/facebook\//i,
    creator: 'Meta',
    source_url: 'https://huggingface.co/facebook',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Ceva-IP\//i,
    creator: 'CEVA',
    source_url: 'https://huggingface.co/Ceva-IP',
  },
  {
    url: /^https?:\/\/huggingface\.co\/mispeech\//i,
    creator: 'MiSpeech',
    source_url: 'https://huggingface.co/mispeech',
  },
  {
    url: /^https?:\/\/huggingface\.co\/Banafo\//i,
    creator: 'Banafo',
    source_url: 'https://huggingface.co/Banafo/Kroko-ASR',
  },
  {
    url: /^https?:\/\/github\.com\/MycroftAI\//i,
    creator: 'Mycroft AI',
    source_url: 'https://github.com/MycroftAI/mimic3-voices',
  },
  {
    url: /^https?:\/\/github\.com\/idiap\//i,
    creator: 'Idiap Research Institute',
    source_url: 'https://github.com/idiap',
  },
  {
    url: /^https?:\/\/github\.com\/wenet-e2e\//i,
    creator: 'WeNet',
    source_url: 'https://github.com/wenet-e2e',
  },
  {
    url: /^https?:\/\/github\.com\/FunAudioLLM\//i,
    creator: 'FunAudioLLM',
    source_url: 'https://github.com/FunAudioLLM',
  },
];

/**
 * Assets repackaged for sherpa-onnx (release tarballs and single files of the
 * sherpa-onnx model releases). Anything else is converted elsewhere or is
 * unknown, so it gets no `converted_by`.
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
      (r.name !== undefined && r.name.test(assetName)) ||
      (r.url !== undefined && r.url.test(licenseUrl))
  );
  return {
    creator: rule?.creator ?? null,
    source_url: rule?.source_url ?? null,
    converted_by: SHERPA_RELEASE_ASSET.test(assetName)
      ? SHERPA_ONNX_CONVERTER
      : null,
  };
}
