package com.sherpaonnx.assets

import com.sherpaonnx.assets.core.AssetHintInferer
import org.junit.Assert.assertEquals
import org.junit.Test

class AssetHintInfererTest {

  @Test
  fun speakerEmbeddingPacksAreNotStt() {
    listOf(
      "nemo_en_titanet_small",
      "nemo_en_titanet_large",
      "nemo_en_speakerverification_speakernet",
      "wespeaker_en_voxceleb_CAM++",
      "wespeaker_en_voxceleb_resnet293_LM",
      "wespeaker_zh_cnceleb_resnet34",
      "3dspeaker_speech_campplus_sv_en_voxceleb_16k",
      "3dspeaker_speech_eres2netv2_sv_zh-cn_16k-common",
      "3dspeaker_speech_eres2net_base_sv_zh-cn_3dspeaker_16k",
    ).forEach { assertEquals(it, "speakerembedding", AssetHintInferer.inferModelHint(it)) }
  }

  @Test
  fun diarizationPacksAreNotStt() {
    listOf(
      "sherpa-onnx-pyannote-segmentation-3-0",
      "sherpa-onnx-reverb-diarization-v1",
      "sherpa-onnx-reverb-diarization-v2",
      "nemo-sortformer-diarization-4spk",
    ).forEach { assertEquals(it, "diarization", AssetHintInferer.inferModelHint(it)) }
  }

  @Test
  fun nemoSttPacksStayStt() {
    listOf(
      "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8",
      "sherpa-onnx-nemo-ctc-en-conformer-small",
      "sherpa-onnx-nemo-transducer-giga-am-russian-2024-10-24",
      "sherpa-onnx-whisper-tiny.en",
      "sherpa-onnx-streaming-zipformer-en-2023-06-26",
    ).forEach { assertEquals(it, "stt", AssetHintInferer.inferModelHint(it)) }
  }
}
