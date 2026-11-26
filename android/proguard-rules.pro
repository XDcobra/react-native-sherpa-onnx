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
    int write(java.nio.ByteBuffer, int);
    void play();
    void pause();
    void stop();
    void flush();
    boolean timestamp(long[]);
    long headPosition();
    long bufferFrames();
    int underrunCount();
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
