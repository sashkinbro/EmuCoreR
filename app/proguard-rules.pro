# EmuCoreR R8 rules.
#
# This app is a Compose/Kotlin frontend around the bundled PS1 core JNI
# library (libemucorer_jni.so). Only runtime name lookups need explicit keeps:
# JNI entry points, classes resolved by the Discord partner SDK, and
# kotlinx.serialization serializers used for persisted JSON and
# typed Navigation Compose routes. Everything else is shrunk normally.

# Keep readable crash reports.
-keepattributes SourceFile,LineNumberTable
-renamesourcefileattribute SourceFile

# Remove routine diagnostics and their unused message construction in release.
-assumenosideeffects class android.util.Log {
    public static int v(...);
    public static int d(...);
    public static int i(...);
}
-assumenosideeffects class com.sbro.emucorer.core.CrashLogger {
    public final void logInfo(...);
    public final void logContext(...);
}

# Signatures/annotations are read at runtime by Room and the Discord SDK.
-keepattributes Signature,*Annotation*,InnerClasses,EnclosingMethod

# --- JNI --------------------------------------------------------------------
# Native entry points are resolved by their mangled names
# (Java_com_sbro_emucorer_core_NativeCoreBridge_*,
#  Java_com_sbro_emucorer_discord_DiscordNative_*), so class and method names
# must stay stable in release builds.
-keepclasseswithmembers,includedescriptorclasses class com.sbro.emucorer.core.NativeCoreBridge {
    native <methods>;
}
-keepclasseswithmembers,includedescriptorclasses class com.sbro.emucorer.discord.DiscordNative {
    native <methods>;
}
-keep class com.sbro.emucorer.ps1ui.Ps1ShellNative { *; }
-keep class com.sbro.emucorer.ps1ui.Ps1ShellHost { *; }
-keep class com.sbro.emucorer.ps1ui.Ps1TextRasterizer { *; }
-keep class com.sbro.emucorer.ps1ui.Ps1ImageDecoder { *; }
-keep class com.sbro.emucorer.ps1ui.Ps1ShellAudio { *; }
-keep class com.sbro.emucorer.ps1ui.Ps1ShellSurfaceRenderer { *; }

# --- RetroAchievements ------------------------------------------------------
# achievements_bridge.cpp resolves the HTTP bridge object, its static request
# method and the response fields by name from the native HTTP worker thread.
-keep class com.sbro.emucorer.core.AchievementsHttp { *; }
-keep class com.sbro.emucorer.core.AchievementsHttpResponse { *; }

# --- Discord Social SDK -----------------------------------------------------
# libdiscord_partner_sdk.so instantiates its Java models and activity classes
# by name.
-keep class com.discord.socialsdk.** { *; }

# --- Persisted enums --------------------------------------------------------
# Enum constant names are written to DataStore/JSON (drawer items, game menu
# tabs/sections, texture download status) and matched by name on the next
# launch. The name itself is a string that R8 leaves alone; the lookup needs these two.
-keepclassmembers enum com.sbro.emucorer.** {
    public static **[] values();
    public static ** valueOf(java.lang.String);
}

# --- kotlinx.serialization --------------------------------------------------
# Persisted JSON models and typed Navigation routes decode through generated
# serializers/companions that R8 cannot see statically.
-keepclassmembers class com.sbro.emucorer.** {
    *** Companion;
}
-keepclasseswithmembers class com.sbro.emucorer.** {
    kotlinx.serialization.KSerializer serializer(...);
}
-keep,includedescriptorclasses class com.sbro.emucorer.**$$serializer { *; }
-keepclassmembers class **$$serializer {
    public static ** INSTANCE;
}

# --- Firebase / Play services -----------------------------------------------
# Firebase, Play Billing and Google Identity ship their own consumer rules.
# These dontwarn entries keep release output focused when optional integrations
# are absent from a variant.
-dontwarn com.google.firebase.**
-dontwarn com.google.android.gms.**
-dontwarn com.google.android.play.core.**
-dontwarn com.android.billingclient.**
