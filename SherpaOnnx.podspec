require "json"

package = JSON.parse(File.read(File.join(__dir__, "package.json")))
pod_root = __dir__

# Run iOS framework setup when podspec is loaded (works for :path pods).
setup_script = File.join(pod_root, "scripts", "setup-ios-framework.sh")
if File.exist?(setup_script)
  prev = ENV["SHERPA_ONNX_PROJECT_ROOT"]
  ENV["SHERPA_ONNX_PROJECT_ROOT"] = pod_root
  unless system("bash", setup_script)
    ENV["SHERPA_ONNX_PROJECT_ROOT"] = prev
    abort("[SherpaOnnx] setup-ios-framework.sh failed. Check IOS_RELEASE_TAG files (sherpa-onnx-prebuilt, ffmpeg_prebuilt, libarchive_prebuilt, lexbor_prebuilt, libwebp_prebuilt) and network. Run manually: bash #{setup_script}")
  end
  ENV["SHERPA_ONNX_PROJECT_ROOT"] = prev
end

Pod::Spec.new do |s|
  s.name         = "SherpaOnnx"
  s.version      = package["version"]
  s.summary      = package["description"]
  s.homepage     = package["homepage"]
  s.license      = package["license"]
  s.authors      = package["author"]

  s.platforms    = { :ios => min_ios_version_supported }
  s.source       = { :git => "https://github.com/XDcobra/react-native-sherpa-onnx.git", :tag => "#{s.version}" }

  s.source_files = [
    "ios/**/*.{h,m,mm,swift,cpp}",
    # Hand-written Fabric shadow node for ReaderView insert hosts (shared with Android codegen).
    "cpp/fabric/**/*.{h,cpp}",
    # Shared with Android NDK: portable model_detect C++ (detection/validation/catalog).
    # Android-only JNI marshalling (*-wrapper.cpp, detect-jni-common.cpp) is excluded below — iOS uses ios/**/\*.mm bridges.
    "android/src/main/cpp/jni/model_detect/**/*.cpp",
    # Shared alignment core (segmenter + proportional/estimated/accurate CTC).
    "android/src/main/cpp/alignment/sherpa_onnx_ctc_alignment.cpp",
    "android/src/main/cpp/alignment/sherpa_onnx_alignment_engine.cpp",
    # Shared audio decode primitive (WAV fast path + FFmpeg). JNI bridge excluded below.
    "android/src/main/cpp/jni/audio/AudioDecodeSession.cpp",
    "android/src/main/cpp/jni/audio/AudioDecodeSession.h",
    "android/src/main/cpp/jni/audio/AudioVisualization.cpp",
    "android/src/main/cpp/jni/audio/AudioVisualization.h",
    "android/src/main/cpp/jni/audio/AudioVisualizationSidecar.cpp",
    "android/src/main/cpp/jni/audio/AudioVisualizationSidecar.h",
    "android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp",
    "android/src/main/cpp/jni/audio/FfmpegFormatGuard.h",
    # Shared audio encode primitive (WAV fast path + FFmpeg). JNI bridge excluded below.
    "android/src/main/cpp/jni/audio/AudioEncodeSession.cpp",
    "android/src/main/cpp/jni/audio/AudioEncodeSession.h",
    "android/src/main/cpp/jni/audio/FfmpegAudioMuxer.h",
    # Native crash diagnostics (shared ring buffer + iOS signal handler).
    "android/src/main/cpp/jni/diagnostic/NativeDiagnostic.cpp",
    "android/src/main/cpp/jni/diagnostic/NativeDiagnostic.h",
    "android/src/main/cpp/jni/diagnostic/NativeDiagnosticIOS.mm",
    # Shared separation inference core. JNI bridge excluded below.
    "android/src/main/cpp/separation/sherpa-onnx-separation-wrapper.cpp",
    "android/src/main/cpp/separation/sherpa-onnx-separation-wrapper.h",
    # Shared diarization core (decomposed pyannote + clustering; embedding via speaker-embedding/).
    "android/src/main/cpp/diarization/*.cpp",
    "android/src/main/cpp/diarization/*.h",
    # Shared speaker-embedding core (C-API runner + manager + SID facade).
    "android/src/main/cpp/speaker-embedding/*.cpp",
    "android/src/main/cpp/speaker-embedding/*.h",
    # Shared enhancement core (C-API offline/online denoiser). JNI excluded below.
    "android/src/main/cpp/enhancement/*.{h,cpp}",
    # Shared SLID core (C-API Whisper spoken language ID). JNI excluded below.
    "android/src/main/cpp/slid/*.{h,cpp}",
    # Shared audio tagging core (C-API). JNI excluded below.
    "android/src/main/cpp/audio_tagging/*.{h,cpp}",
    # Shared punctuation core (C-API offline+online). JNI excluded below.
    "android/src/main/cpp/punctuation/*.{h,cpp}",
    # Shared VAD core (C-API VoiceActivityDetector). JNI excluded below.
    "android/src/main/cpp/vad/*.{h,cpp}",
    # Shared KWS core (C-API KeywordSpotter). JNI excluded below.
    "android/src/main/cpp/kws/*.{h,cpp}",
    # Shared offline + online STT core (CXX Offline/OnlineRecognizer). JNI excluded below.
    "android/src/main/cpp/stt/*.{h,cpp}",
    # Shared TTS core (CXX OfflineTts). JNI excluded below.
    "android/src/main/cpp/tts/*.{h,cpp}",
    # Shared AudioBuffer registry (Pa* offline/live; JNI excluded below).
    "android/src/main/cpp/audiobuffer/*.{h,cpp}",
    # Shared TextBuffer registry (Txt* offline/live; JNI excluded below).
    "android/src/main/cpp/textbuffer/*.{h,cpp}",
    "android/src/main/cpp/segmentbuffer/*.{h,cpp}",
    # Shared ImageBuffer core (decode + registry; JNI excluded below).
    "android/src/main/cpp/image/**/*.{h,cpp}",
    # Shared VideoBuffer core (platform/android excluded below).
    "android/src/main/cpp/video/**/*.{h,cpp}",
    "android/src/main/cpp/codec/**/*.{h,cpp}",
    # libyuv common (ISA-flagged neon64 is a subspec).
    "third_party/libyuv/source/*.cc",
    # Shared OCR core (factory + PpocrBackend + OcrEngine; JNI excluded below).
    "android/src/main/cpp/ocr/**/*.{h,cpp}",
    # Shared ORT provider attach (sherpa-style CPU fallback).
    "android/src/main/cpp/ort/**/*.{h,cpp}",
    # Shared PDF text-layer core (JNI excluded below).
    "android/src/main/cpp/pdf/**/*.{h,cpp}",
    # Portable SHA-256 (reader textHash / documentKey; Android archive checksums).
    "android/src/main/cpp/crypto/*.{h,cpp}",
    # Shared reader core (ReaderDocument registry, textHash, reading tracker).
    "android/src/main/cpp/reader/*.{h,cpp}",
    # Shared e-document extractor (EPUB/FB2/CBZ/CBR). JNI excluded below.
    "android/src/main/cpp/document/*.{h,hpp,cpp}",
    # Shared seekable FileSource (document/ + pdf/).
    "android/src/main/cpp/fileio/**/*.{h,hpp}",
    "third_party/pugixml/src/pugixml.cpp",
    "third_party/pugixml/src/*.hpp",
  ]
  # Exclude vendored framework headers from the compile/copy phases to avoid
  # duplicate PrivateHeaders outputs when CocoaPods builds this pod as framework.
  s.exclude_files = [
    "ios/Frameworks/**/*",
    # Duplicate implementations: use android/src/main/cpp/jni/model_detect sources only.
    "ios/model_detect/**/*",
    # Android JNI only (jni.h / JNIEnv). iOS compiles ObjC++ wrappers under ios/ instead.
    "android/src/main/cpp/jni/model_detect/**/sherpa-onnx-*-wrapper.cpp",
    "android/src/main/cpp/jni/model_detect/common/sherpa-onnx-unified-detect-wrapper.cpp",
    "android/src/main/cpp/jni/model_detect/common/sherpa-onnx-detect-jni-common.cpp",
    "android/src/main/cpp/jni/audio/audio_decode_jni.cpp",
    "android/src/main/cpp/jni/audio/audio_encode_jni.cpp",
    "android/src/main/cpp/jni/diagnostic/NativeDiagnosticAndroid.cpp",
    "android/src/main/cpp/jni/diagnostic/native_diagnostic_jni.cpp",
    "android/src/main/cpp/jni/separation/sherpa-onnx-separation-jni.cpp",
    "android/src/main/cpp/jni/diarization/sherpa-onnx-diarization-jni.cpp",
    "android/src/main/cpp/jni/speaker-embedding/sherpa-onnx-speaker-embedding-jni.cpp",
    "android/src/main/cpp/jni/enhancement/sherpa-onnx-enhancement-jni.cpp",
    "android/src/main/cpp/jni/slid/sherpa-onnx-slid-jni.cpp",
    "android/src/main/cpp/jni/audio_tagging/sherpa-onnx-audio-tagging-jni.cpp",
    "android/src/main/cpp/jni/punctuation/sherpa-onnx-punctuation-jni.cpp",
    "android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp",
    "android/src/main/cpp/jni/kws/sherpa-onnx-kws-jni.cpp",
    "android/src/main/cpp/jni/stt/sherpa-onnx-stt-jni.cpp",
    "android/src/main/cpp/jni/image/**/*",
    "android/src/main/cpp/jni/audiobuffer/**/*",
    "android/src/main/cpp/jni/textbuffer/**/*",
    "android/src/main/cpp/jni/segmentbuffer/**/*",
    "android/src/main/cpp/jni/video/**/*",
    "android/src/main/cpp/video/platform/android/**/*",
    # The SurfaceTexture colour-probe clips (Android only).
    "android/src/main/cpp/video/compose/probe/**/*",
    "android/src/main/cpp/image/platform/android/**/*",
    "third_party/libyuv/source/*jpeg*",
    "third_party/libyuv/source/*mjpeg*",
    "third_party/libyuv/source/*_wasm.cc",
    "third_party/libyuv/source/*_lsx.cc",
    "third_party/libyuv/source/*_lasx.cc",
    "third_party/libyuv/source/*_hvx.cc",
    "third_party/libyuv/source/*_rvv.cc",
    "third_party/libyuv/source/*_sme.cc",
    "third_party/libyuv/source/*_sve.cc",
    "third_party/libyuv/source/*_neon64.cc",
    "android/src/main/cpp/jni/ocr/**/*",
    "android/src/main/cpp/jni/pdf/**/*",
    "android/src/main/cpp/jni/document/**/*",
    "android/src/main/cpp/jni/reader/**/*",
    # stb is included from ImageDecoder.cpp; do not compile as a separate TU.
    "android/src/main/cpp/image/decode/vendor/**/*"
  ]
  private_headers = Dir.glob(File.join(pod_root, "ios", "**", "*.h")).reject do |path|
    path.start_with?(File.join(pod_root, "ios", "Frameworks") + File::SEPARATOR)
  end
  # Mark all shared C++ headers as private so CocoaPods does not put them in
  # the umbrella module map. Swift's Clang dependency scanner builds the module
  # as non-C++ and fails on #include <cstdint> / <exception> otherwise.
  # `*.h` only would still leak `*.hpp` (pugixml, alignment, ios C++ helpers).
  private_headers += Dir.glob(File.join(pod_root, "android", "src", "main", "cpp", "**", "*.{h,hpp}"))
  private_headers += Dir.glob(File.join(pod_root, "ios", "**", "*.hpp"))
  private_headers += Dir.glob(File.join(pod_root, "cpp", "fabric", "**", "*.h"))
  private_headers += Dir.glob(File.join(pod_root, "third_party", "pugixml", "src", "**", "*.{h,hpp}"))
  private_headers += Dir.glob(File.join(pod_root, "third_party", "libyuv", "include", "**", "*.h"))
  s.private_header_files = private_headers.map { |path| path.sub("#{pod_root}/", "") }

  s.frameworks = "Foundation", "Accelerate", "CoreML", "AVFoundation", "AudioToolbox", "ImageIO", "CoreGraphics", "UIKit", "CoreMedia", "CoreVideo", "VideoToolbox", "Metal", "QuartzCore", "BackgroundTasks"

  ffmpeg_xcframework = File.join(pod_root, "ios", "Frameworks", "FFmpeg.xcframework")
  libarchive_xcframework = File.join(pod_root, "ios", "Frameworks", "libarchive.xcframework")
  lexbor_xcframework = File.join(pod_root, "ios", "Frameworks", "lexbor.xcframework")
  libwebp_xcframework = File.join(pod_root, "ios", "Frameworks", "libwebp.xcframework")
  pdfium_xcframework = File.join(pod_root, "ios", "Frameworks", "pdfium.xcframework")

  has_ffmpeg = false
  disable_ffmpeg = ENV['SHERPA_ONNX_DISABLE_FFMPEG']
  if (!disable_ffmpeg || disable_ffmpeg == '0' || disable_ffmpeg == 'false') && File.exist?(ffmpeg_xcframework)
    has_ffmpeg = true
  end
  # Opt-in bundled H.264/HEVC SW decode: SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS=1
  # selects the ffmpeg-vsw iOS asset in setup-ios-framework.sh. Runtime still
  # uses avcodec_find_decoder; a default audio-only FFmpeg registers them disabled.
  enable_video_sw = ENV['SHERPA_ONNX_ENABLE_VIDEO_SW_DECODERS']
  if has_ffmpeg && (enable_video_sw == '1' || enable_video_sw == 'true')
    Pod::UI.puts('[SherpaOnnx] VIDEO_SW_DECODERS requested; using installed FFmpeg.xcframework (avcodec_find_decoder at runtime).')
  end

  has_libarchive = false
  disable_libarchive = ENV['SHERPA_ONNX_DISABLE_LIBARCHIVE']
  if (!disable_libarchive || disable_libarchive == '0' || disable_libarchive == 'false') && File.exist?(libarchive_xcframework)
    has_libarchive = true
  end

  # Opt-in (default off). Require explicit SHERPA_ONNX_ENABLE_LEXBOR=1 and xcframework present.
  has_lexbor = false
  enable_lexbor = ENV['SHERPA_ONNX_ENABLE_LEXBOR']
  if (enable_lexbor == '1' || enable_lexbor == 'true') && File.exist?(lexbor_xcframework)
    has_lexbor = true
  end

  # Opt-in (default off). Require explicit SHERPA_ONNX_ENABLE_LIBWEBP=1 and xcframework present.
  has_libwebp = false
  enable_libwebp = ENV['SHERPA_ONNX_ENABLE_LIBWEBP']
  if (enable_libwebp == '1' || enable_libwebp == 'true') && File.exist?(libwebp_xcframework)
    has_libwebp = true
  end

  # Opt-in (default off). Require explicit SHERPA_ONNX_ENABLE_PDFIUM=1 and pdfium.framework slices.
  has_pdfium = false
  enable_pdfium = ENV['SHERPA_ONNX_ENABLE_PDFIUM']
  pdfium_enabled = (enable_pdfium == '1' || enable_pdfium == 'true')
  pdfium_framework_bin = File.join(pdfium_xcframework, "ios-arm64", "pdfium.framework", "pdfium")
  if pdfium_enabled
    if File.exist?(pdfium_framework_bin)
      has_pdfium = true
    elsif File.exist?(pdfium_xcframework)
      abort("[SherpaOnnx] ios/Frameworks/pdfium.xcframework must contain pdfium.framework. Rebuild with third_party/pdfium_prebuilt/create_pdfium_ios_xcframework.sh or re-run scripts/setup-ios-framework.sh.")
    end
  end

  vendored = ["ios/Frameworks/sherpa_onnx.xcframework"]
  vendored << "ios/Frameworks/FFmpeg.xcframework" if has_ffmpeg
  vendored << "ios/Frameworks/libarchive.xcframework" if has_libarchive
  vendored << "ios/Frameworks/lexbor.xcframework" if has_lexbor
  vendored << "ios/Frameworks/libwebp.xcframework" if has_libwebp
  vendored << "ios/Frameworks/pdfium.xcframework" if has_pdfium
  
  s.vendored_frameworks = vendored
  # Absolute paths so headers are found regardless of PODS_TARGET_SRCROOT (e.g. when building via React Native CLI).
  xcframework_root = File.join(pod_root, "ios", "Frameworks", "sherpa_onnx.xcframework")
  simulator_headers = File.join(xcframework_root, "ios-arm64_x86_64-simulator", "SherpaOnnxC.framework", "Headers")
  device_headers = File.join(xcframework_root, "ios-arm64", "SherpaOnnxC.framework", "Headers")
  simulator_slice = File.join(xcframework_root, "ios-arm64_x86_64-simulator")
  device_slice = File.join(xcframework_root, "ios-arm64")
  device_sherpa_binary = File.join(device_slice, "SherpaOnnxC.framework", "SherpaOnnxC")
  simulator_sherpa_binary = File.join(simulator_slice, "SherpaOnnxC.framework", "SherpaOnnxC")

  libarchive_xcframework_root = File.join(pod_root, "ios", "Frameworks", "libarchive.xcframework")
  libarchive_simulator_headers = File.join(libarchive_xcframework_root, "ios-arm64_x86_64-simulator", "Headers")
  libarchive_device_headers = File.join(libarchive_xcframework_root, "ios-arm64", "Headers")
  libarchive_simulator_slice = File.join(libarchive_xcframework_root, "ios-arm64_x86_64-simulator")
  libarchive_device_slice = File.join(libarchive_xcframework_root, "ios-arm64")

  lexbor_xcframework_root = File.join(pod_root, "ios", "Frameworks", "lexbor.xcframework")
  lexbor_simulator_headers = File.join(lexbor_xcframework_root, "ios-arm64_x86_64-simulator", "Headers")
  lexbor_device_headers = File.join(lexbor_xcframework_root, "ios-arm64", "Headers")
  lexbor_simulator_slice = File.join(lexbor_xcframework_root, "ios-arm64_x86_64-simulator")
  lexbor_device_slice = File.join(lexbor_xcframework_root, "ios-arm64")

  libwebp_xcframework_root = File.join(pod_root, "ios", "Frameworks", "libwebp.xcframework")
  libwebp_simulator_headers = File.join(libwebp_xcframework_root, "ios-arm64_x86_64-simulator", "Headers")
  libwebp_device_headers = File.join(libwebp_xcframework_root, "ios-arm64", "Headers")
  libwebp_simulator_slice = File.join(libwebp_xcframework_root, "ios-arm64_x86_64-simulator")
  libwebp_device_slice = File.join(libwebp_xcframework_root, "ios-arm64")

  pdfium_xcframework_root = File.join(pod_root, "ios", "Frameworks", "pdfium.xcframework")
  pdfium_device_framework = File.join(pdfium_xcframework_root, "ios-arm64", "pdfium.framework")
  pdfium_simulator_framework = File.join(pdfium_xcframework_root, "ios-arm64_x86_64-simulator", "pdfium.framework")
  pdfium_simulator_headers = File.join(pdfium_simulator_framework, "Headers")
  pdfium_device_headers = File.join(pdfium_device_framework, "Headers")
  pdfium_simulator_slice = File.join(pdfium_xcframework_root, "ios-arm64_x86_64-simulator")
  pdfium_device_slice = File.join(pdfium_xcframework_root, "ios-arm64")

  ffmpeg_simulator_headers = File.join(ffmpeg_xcframework, "ios-arm64_x86_64-simulator", "Headers")
  ffmpeg_device_headers = File.join(ffmpeg_xcframework, "ios-arm64", "Headers")
  ffmpeg_simulator_slice = File.join(ffmpeg_xcframework, "ios-arm64_x86_64-simulator")
  ffmpeg_device_slice = File.join(ffmpeg_xcframework, "ios-arm64")

  gcc_defs = '$(inherited) PLATFORM_CONFIG_H=\\"libarchive_darwin_config.h\\"'
  if has_lexbor
    gcc_defs += ' LEXBOR_STATIC=1 SHERPA_ONNX_HAS_LEXBOR=1'
  end
  # What the linked sherpa-onnx prebuilt can do (ort/SherpaBuildFacts.h): its version, and an
  # explicit list for a locally built xcframework (env SHERPA_ONNX_BUILD_FACTS, e.g.
  # "coreml_options" or "none").
  sherpa_tag = ENV["SHERPA_ONNX_VERSION"]
  tag_file = File.join(pod_root, "third_party", "sherpa-onnx-prebuilt", "IOS_RELEASE_TAG")
  sherpa_tag = File.read(tag_file).strip.sub(/^sherpa-onnx-ios-v/, "") if (sherpa_tag.nil? || sherpa_tag.empty?) && File.exist?(tag_file)
  sherpa_version = sherpa_tag.to_s[/\A[0-9A-Za-z.\-]*/]
  gcc_defs += " SHERPA_ONNX_PREBUILT_VERSION=\\\"#{sherpa_version}\\\""
  sherpa_build_facts = ENV["SHERPA_ONNX_BUILD_FACTS"].to_s.strip
  known_build_facts = %w[nnapi_runtime_check coreml_options nnapi_xnnpack_options qnn qnn_engine_config none]
  unknown_build_facts = sherpa_build_facts.split(",").map { |f| f.strip.downcase }.reject { |f| f.empty? || known_build_facts.include?(f) }
  raise "SHERPA_ONNX_BUILD_FACTS: unknown fact(s) #{unknown_build_facts.join(', ')}; known: #{known_build_facts.join(', ')}" unless unknown_build_facts.empty?
  unless sherpa_build_facts.empty?
    gcc_defs += " SHERPA_ONNX_BUILD_FACTS=\\\"#{sherpa_build_facts.delete(' ')}\\\""
    Pod::UI.puts "[react-native-sherpa-onnx] sherpa-onnx build facts (override): #{sherpa_build_facts}"
  end
  gcc_defs += ' HAVE_FFMPEG=1' if has_ffmpeg
  gcc_defs += ' HAVE_LIBARCHIVE=1' if has_libarchive
  gcc_defs += ' HAVE_LIBWEBP=1' if has_libwebp
  gcc_defs += ' HAVE_PDFIUM=1' if has_pdfium
  gcc_defs += ' LIBYUV_DISABLE_JPEG=1 LIBYUV_DISABLE_SME=1 LIBYUV_DISABLE_SVE=1 LIBYUV_DISABLE_LSX=1 LIBYUV_DISABLE_LASX=1 LIBYUV_DISABLE_HVX=1 LIBYUV_DISABLE_RVV=1'

  ld_flags_base = '$(inherited)'
  if has_ffmpeg
    ld_flags_base += ' -lffmpeg -liconv -lbz2'
  end
  if has_libarchive
    ld_flags_base += ' -larchive'
  end
  if has_lexbor
    ld_flags_base += ' -llexbor'
  end
  if has_libwebp
    ld_flags_base += ' -lwebp'
  end
  if has_pdfium
    ld_flags_base += ' -framework pdfium'
  end
  ld_flags_ios = "#{ld_flags_base} -force_load \"#{device_sherpa_binary}\""
  ld_flags_sim = "#{ld_flags_base} -force_load \"#{simulator_sherpa_binary}\""

  header_search_paths = [
    "$(inherited)",
    "\"#{pod_root}/cpp/fabric\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/common\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/stt\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/tts\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/enhancement\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/separation\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/speaker\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/diarization\"",
    "\"#{pod_root}/android/src/main/cpp/separation\"",
    "\"#{pod_root}/android/src/main/cpp/diarization\"",
    "\"#{pod_root}/android/src/main/cpp/speaker-embedding\"",
    "\"#{pod_root}/android/src/main/cpp/enhancement\"",
    "\"#{pod_root}/android/src/main/cpp/slid\"",
    "\"#{pod_root}/android/src/main/cpp/audio_tagging\"",
    "\"#{pod_root}/android/src/main/cpp/punctuation\"",
    "\"#{pod_root}/android/src/main/cpp/vad\"",
    "\"#{pod_root}/android/src/main/cpp/vad\"",
    "\"#{pod_root}/android/src/main/cpp/kws\"",
    "\"#{pod_root}/android/src/main/cpp/stt\"",
    "\"#{pod_root}/android/src/main/cpp/tts\"",
    "\"#{pod_root}/android/src/main/cpp/audiobuffer\"",
    "\"#{pod_root}/android/src/main/cpp/textbuffer\"",
    "\"#{pod_root}/android/src/main/cpp/segmentbuffer\"",
    "\"#{pod_root}/third_party/onnxruntime/include/onnxruntime/core/session\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/punctuation\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/vad\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/alignment\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/ocr\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/kws\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/slid\"",
    "\"#{pod_root}/android/src/main/cpp/jni/model_detect/audio_tagging\"",
    "\"#{pod_root}/android/src/main/cpp/alignment\"",
    "\"#{pod_root}/android/src/main/cpp/jni/audio\"",
    "\"#{pod_root}/android/src/main/cpp/image\"",
    "\"#{pod_root}/android/src/main/cpp/image/decode\"",
    "\"#{pod_root}/android/src/main/cpp/video\"",
    "\"#{pod_root}/third_party/libyuv/include\"",
    "\"#{pod_root}/android/src/main/cpp/ocr\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/markup\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/ppocr\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/doctr\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/doc_vlm\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/nemotron_parse\"",
    "\"#{pod_root}/android/src/main/cpp/ocr/paddleocr_vl\"",
    "\"#{pod_root}/android/src/main/cpp\"",
    "\"#{pod_root}/android/src/main/cpp/pdf\"",
    "\"#{pod_root}/android/src/main/cpp/document\"",
    "\"#{pod_root}/third_party/pugixml/src\"",
    "\"#{pod_root}/third_party/onnxruntime/include\"",
    "\"#{pod_root}/ios/ocr\"",
    "\"#{pod_root}/ios/ocr/bridge\"",
    "\"#{pod_root}/ios/pdf\"",
    "\"#{pod_root}/ios/pdf/bridge\"",
    "\"#{pod_root}/ios\"",
    "\"#{pod_root}/ios/textbuffer\"",
    "\"#{pod_root}/ios/videobuffer\"",
    "\"#{pod_root}/ios/videobuffer/preview\"",
    "\"#{pod_root}/ios/imagebuffer\"",
    "\"#{pod_root}/ios/archive\"",
    "\"#{pod_root}/ios/stt\"",
    "\"#{pod_root}/ios/tts\"",
    "\"#{pod_root}/ios/enhancement\"",
    "\"#{pod_root}/ios/separation\"",
    "\"#{pod_root}/ios/speaker-embedding\"",
    "\"#{pod_root}/ios/diarization\"",
    "\"#{pod_root}/ios/punctuation\"",
    "\"#{pod_root}/ios/slid\"",
    "\"#{pod_root}/ios/slid/core\"",
    "\"#{pod_root}/ios/slid/bridge\"",
    "\"#{pod_root}/ios/slid/pipeline\"",
    "\"#{pod_root}/ios/kws\"",
    "\"#{pod_root}/ios/kws/bridge\"",
    "\"#{pod_root}/ios/kws/pipeline\"",
    "\"#{pod_root}/ios/audio-tagging\"",
    "\"#{pod_root}/ios/audio-tagging/bridge\"",
    "\"#{pod_root}/ios/audio-tagging/core\"",
    "\"#{pod_root}/ios/audio-tagging/pipeline\"",
    "\"#{device_headers}\"",
    "\"#{simulator_headers}\""
  ]
  if has_libarchive
    header_search_paths << "\"#{libarchive_device_headers}\""
    header_search_paths << "\"#{libarchive_simulator_headers}\""
  end
  if has_lexbor
    header_search_paths << "\"#{lexbor_device_headers}\""
    header_search_paths << "\"#{lexbor_simulator_headers}\""
  end
  if has_libwebp
    header_search_paths << "\"#{libwebp_device_headers}\""
    header_search_paths << "\"#{libwebp_simulator_headers}\""
  end
  if has_pdfium
    header_search_paths << "\"#{pdfium_device_headers}\""
    header_search_paths << "\"#{pdfium_simulator_headers}\""
  end
  if has_ffmpeg
    header_search_paths << "\"#{ffmpeg_device_headers}\""
    header_search_paths << "\"#{ffmpeg_simulator_headers}\""
  end

  library_search_paths_ios = ["$(inherited)", "\"#{device_slice}\""]
  library_search_paths_sim = ["$(inherited)", "\"#{simulator_slice}\""]
  if has_ffmpeg
    library_search_paths_ios << "\"#{ffmpeg_device_slice}\""
    library_search_paths_sim << "\"#{ffmpeg_simulator_slice}\""
  end
  if has_libarchive
    library_search_paths_ios << "\"#{libarchive_device_slice}\""
    library_search_paths_sim << "\"#{libarchive_simulator_slice}\""
  end
  if has_lexbor
    library_search_paths_ios << "\"#{lexbor_device_slice}\""
    library_search_paths_sim << "\"#{lexbor_simulator_slice}\""
  end
  if has_libwebp
    library_search_paths_ios << "\"#{libwebp_device_slice}\""
    library_search_paths_sim << "\"#{libwebp_simulator_slice}\""
  end
  framework_search_paths_ios = ["$(inherited)"]
  framework_search_paths_sim = ["$(inherited)"]
  if has_pdfium
    framework_search_paths_ios << "\"#{pdfium_device_slice}\""
    framework_search_paths_sim << "\"#{pdfium_simulator_slice}\""
  end

  s.pod_target_xcconfig = {
    "HEADER_SEARCH_PATHS" => header_search_paths.join(" "),
    "GCC_PREPROCESSOR_DEFINITIONS" => gcc_defs,
    "CLANG_CXX_LANGUAGE_STANDARD" => "c++17",
    "CLANG_CXX_LIBRARY" => "libc++",
    "OTHER_CPLUSPLUSFLAGS" => "$(inherited)",
    "LIBRARY_SEARCH_PATHS[sdk=iphoneos*]" => library_search_paths_ios.join(" "),
    "LIBRARY_SEARCH_PATHS[sdk=iphonesimulator*]" => library_search_paths_sim.join(" "),
    "FRAMEWORK_SEARCH_PATHS[sdk=iphoneos*]" => framework_search_paths_ios.join(" "),
    "FRAMEWORK_SEARCH_PATHS[sdk=iphonesimulator*]" => framework_search_paths_sim.join(" "),
    "OTHER_LDFLAGS[sdk=iphoneos*]" => ld_flags_ios,
    "OTHER_LDFLAGS[sdk=iphonesimulator*]" => ld_flags_sim
  }

  s.user_target_xcconfig = {
    "CLANG_CXX_LANGUAGE_STANDARD" => "c++17",
    "CLANG_CXX_LIBRARY" => "libc++",
    "LIBRARY_SEARCH_PATHS[sdk=iphoneos*]" => library_search_paths_ios.join(" "),
    "LIBRARY_SEARCH_PATHS[sdk=iphonesimulator*]" => library_search_paths_sim.join(" "),
    "FRAMEWORK_SEARCH_PATHS[sdk=iphoneos*]" => framework_search_paths_ios.join(" "),
    "FRAMEWORK_SEARCH_PATHS[sdk=iphonesimulator*]" => framework_search_paths_sim.join(" "),
    "LD_RUNPATH_SEARCH_PATHS" => "$(inherited) @executable_path/Frameworks @loader_path/Frameworks",
    "OTHER_LDFLAGS[sdk=iphoneos*]" => ld_flags_ios,
    "OTHER_LDFLAGS[sdk=iphonesimulator*]" => ld_flags_sim
  }

  s.libraries = "c++", "z", "iconv", "bz2"

  # neon64 files only — ISA flags must not leak onto SDK translation units.
  s.subspec "libyuv_neon64" do |n|
    n.source_files = "third_party/libyuv/source/{compare,rotate,row,scale}_neon64.cc"
    n.compiler_flags = "-march=armv8.2-a+dotprod+i8mm"
    n.pod_target_xcconfig = {
      "OTHER_CPLUSPLUSFLAGS[arch=arm64]" => "$(inherited) -march=armv8.2-a+dotprod+i8mm",
      "GCC_PREPROCESSOR_DEFINITIONS" => gcc_defs
    }
  end

  # Per-release-model license metadata (synced from CI; same CSV as android/src/main/assets/model_licenses/).
  # Use resource_bundles so assets are packaged reliably across CocoaPods integration modes.
  s.resource_bundles = {
    "SherpaOnnxResources" => ["ios/Resources/model_licenses/*.csv"]
  }

  install_modules_dependencies(s)
end
