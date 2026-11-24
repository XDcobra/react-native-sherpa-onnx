# Consumer ProGuard rules for react-native-sherpa-onnx.
# These are merged into the app's ProGuard config when the library is used in release builds.

# JNI: native code looks up progress callback by class and method "invoke(JJDI)V".
# R8/ProGuard must not rename or remove the callback class or method.
-keep class com.sherpaonnx.archive.facade.SherpaOnnxArchiveHelper { *; }
-keep class com.sherpaonnx.archive.facade.SherpaOnnxArchiveHelper$* { *; }

# ORT Java bridge: loaded via JNI from libonnxruntime4j_jni.so.
-keep class ai.onnxruntime.** { *; }

# JSI/JNI audio buffer bridge: C++ resolves class + method names via JNI lookup.
-keep class com.sherpaonnx.SherpaOnnxModule { *; }
-keep class com.sherpaonnx.audio.pipeline.PipelineAudioRegistry { *; }

# Android system TTS engine (subclassed by host apps).
-keep class com.sherpaonnx.tts.system.SherpaOnnxTextToSpeechService { *; }
-keep class com.sherpaonnx.tts.system.** { *; }

# JNI: exportVideo calls VideoExportProgress.onProgress(int, long, String) by name.
-keep class com.sherpaonnx.video.VideoExportProgress { *; }

# JNI looks these classes up by name (FindClass) and calls their static
# methods (live video / preview events, image events, OCR progress, segment
# events). Renamed or removed classes make those calls fail at runtime.
-keep class com.sherpaonnx.video.VideoBufferService { *; }
-keep class com.sherpaonnx.image.ImageBufferService { *; }
-keep class com.sherpaonnx.ocr.OcrNative { *; }
-keep class com.sherpaonnx.segment.pipeline.SegmentBufferEventBridge { *; }

# JNI calls back into Kotlin callback objects by method name (GetObjectClass +
# GetMethodID): decoded chunks and progress (also visualization progress). Nothing in Kotlin calls these
# methods, so without this R8 removes them and the callbacks never run.
-keepclassmembers class com.sherpaonnx.** {
  *** onChunk(...);
  *** onProgress(...);
  *** onVisualizationProgress(...);
}

# Room databases are created by reflection (generated *_Impl class and its
# no-arg constructor), e.g. WorkManager's WorkDatabase_Impl that comes in
# through Play asset delivery. Keep them whole under R8 full mode.
-keep class * extends androidx.room.RoomDatabase { *; }

# GPU compositor input (G3): native code creates DecoderSurfaceTexture and
# calls its methods by name through JNI.
-keep class com.sherpaonnx.video.gpu.DecoderSurfaceTexture { *; }
