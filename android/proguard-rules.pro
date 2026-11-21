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

# Room databases are created by reflection (generated *_Impl class and its
# no-arg constructor), e.g. WorkManager's WorkDatabase_Impl that comes in
# through Play asset delivery. Keep them whole under R8 full mode.
-keep class * extends androidx.room.RoomDatabase { *; }
