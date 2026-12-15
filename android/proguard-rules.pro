# Consumer ProGuard rules for react-native-sherpa-onnx.
# These are merged into the app's ProGuard config when the library is used in release builds.

# JNI: native code looks up progress callback by class and method "invoke(JJDI)V".
# R8/ProGuard must not rename or remove the callback class or method.
-keep class com.sherpaonnx.archive.facade.SherpaOnnxArchiveHelper { *; }
-keep class com.sherpaonnx.archive.facade.SherpaOnnxArchiveHelper$* { *; }

# JSI/JNI audio buffer bridge: C++ resolves class + method names via JNI lookup.
-keep class com.sherpaonnx.SherpaOnnxModule { *; }
-keep class com.sherpaonnx.audio.pipeline.PipelineAudioRegistry { *; }

# JNI: so_throw_coded (cpp/jni/jni_coded.h) creates NativeCodedException by name (two constructors).
-keep class com.sherpaonnx.errors.NativeCodedException { *; }

# Android system TTS engine (subclassed by host apps).
-keep class com.sherpaonnx.tts.system.SherpaOnnxTextToSpeechService { *; }
-keep class com.sherpaonnx.tts.system.** { *; }

# JNI: exportVideo calls VideoExportProgress.onProgress(int, long, String) by name.
-keep class com.sherpaonnx.video.VideoExportProgress { *; }

# JNI looks these classes up by name (FindClass) and calls their static
# methods (live video / preview events, image events, OCR progress, segment
# events). Renamed or removed classes make those calls fail at runtime.
-keep class com.sherpaonnx.video.VideoBufferService { *; }
# JNI: the compositor's text stage calls TextRaster.run and reads TextRaster$Out's fields (E26).
-keep class com.sherpaonnx.video.text.TextRaster { *; }
-keep class com.sherpaonnx.video.text.TextRaster$Out { *; }
# JNI: E24 layer images and the decoder budget call LayerMedia's static methods by name.
-keep class com.sherpaonnx.video.image.LayerMedia { *; }
-keep class com.sherpaonnx.image.ImageBufferService { *; }
-keep class com.sherpaonnx.ocr.OcrNative { *; }
-keep class com.sherpaonnx.segment.pipeline.SegmentBufferEventBridge { *; }
-keep class com.sherpaonnx.textbuffer.LiveTextPartialDelivery { *; }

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

# ---------------------------------------------------------------------------
# JNI: members that native code resolves by name (GetMethodID /
# GetStaticMethodID) and calls back into. R8 renames or removes members that
# only native code references, which aborts the process with
# NoSuchMethodError at the first call. Native (`external`) methods are kept by
# name here as well, because the Java_<class>_<method> symbol is bound by name.
# ---------------------------------------------------------------------------
-keepclasseswithmembernames class com.sherpaonnx.** {
    native <methods>;
}

# Video preview audio output: JniAudioTrackRenderer binds the object passed to
# nativeBindAudioTrack and calls these members through GetMethodID.
-keepclassmembers class com.sherpaonnx.video.preview.VideoPreviewAudioTrack {
    boolean open();
    void configure(int, int);
    long underrunCount();
    int write(java.nio.ByteBuffer, int);
    void play();
    void pause();
    void stop();
    void flush();
    boolean timestamp(long[]);
    long headPosition();
    long bufferFrames();
    void setVolume(float);
    void release();
}

# Static callbacks: the class is found with FindClass (so its name must stay)
# and the method with GetStaticMethodID.
-keep class com.sherpaonnx.video.VideoBufferService {
    public static void emitNative(java.lang.String, java.lang.String, java.lang.String, java.lang.String);
}
# Preview seek commands settle from the native player (requestId, status, requestedUs, actualUs, code, message).
-keep class com.sherpaonnx.video.preview.VideoPreviewService {
    public static void onSeekSettled(java.lang.String, java.lang.String, long, long, java.lang.String, java.lang.String);
}
-keep class com.sherpaonnx.image.ImageBufferService {
    public static java.util.HashMap decodeHeicToRgbNative(byte[], int);
}
# Live audio framesAppended events of the appends that bypass Kotlin (JS append, offline
# append, live video tap): AudioRegistry's sink calls this with CallStaticVoidMethod.
-keep class com.sherpaonnx.audio.pipeline.AudioBufferNative {
    public static void onNativeFramesAppended(java.lang.String, int, int, int, int, int, long);
}
-keep class com.sherpaonnx.segment.pipeline.SegmentBufferEventBridge {
    public static void emitFromNative(...);
}
# pipelineLiveTextPartial: the shared C++ calls this with CallStaticVoidMethod.
-keep class com.sherpaonnx.textbuffer.LiveTextPartialDelivery {
    public static void emitFromNative(...);
}
# The offline punctuation buffer uses the same Unicode casing as string input.
-keep class com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization {
    public static java.lang.String lowercase(java.lang.String);
}
-keep class com.sherpaonnx.ocr.OcrNative {
    public static void onNativeProgress(java.lang.String, int, int, java.lang.String, int, int);
}

# Progress callback interfaces: native code calls the single method on whatever
# object the Kotlin side passes in (lambda or object), by name.
-keep interface com.sherpaonnx.VisualizationProgressCallback { *; }
-keep interface com.sherpaonnx.document.NativeDocProgress { *; }
-keep interface com.sherpaonnx.tts.nativeapi.TtsGenerateProgressCallback { *; }
-keep interface com.sherpaonnx.diarization.core.DiarizationProgressCallback { *; }

# Anonymous progress/chunk callback objects inside the module (plain
# `object { fun onProgress(..) }`, no interface): native code resolves
# onProgress / onChunk on the object's own class.
-keepclassmembers class com.sherpaonnx.SherpaOnnxModule$* {
    void onProgress(...);
    void onChunk(...);
}

# JNI: JniGuardNativeRun looks the exception up with FindClass and throws it with
# ThrowNew(String); a renamed class makes the lookup fail and every out-of-memory
# mapping that relies on the typed exception falls back to a plain RuntimeException.
-keep class com.sherpaonnx.errors.NativeOutOfMemoryException {
    <init>(java.lang.String);
}

# JNI: the audio buffer bridge looks the exception up with FindClass and constructs it
# with (code, message) through GetMethodID; a renamed class or constructor makes every
# source-modified rejection fall back to a plain RuntimeException.
-keep class com.sherpaonnx.audio.pipeline.PipelineAudioException {
    <init>(java.lang.String, java.lang.String);
}
