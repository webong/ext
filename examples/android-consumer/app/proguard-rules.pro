# The app's own rules only: the test entry point is called from the test APK, which R8 cannot
# see. Nothing here keeps the SDK; the AAR must carry the rules its native code needs.
-keep class dev.ext.consumer.Roundtrips { *; }
-keep class dev.ext.consumer.WebRoundtrips { *; }
-keep class dev.ext.consumer.WebViewPeerRoundtrip { *; }
-keep class dev.ext.consumer.WebViewTimingRoundtrip { *; }
-keep class dev.ext.consumer.ShellRoundtrips { *; }
-keep class dev.ext.consumer.WamrRoundtrip { *; }

# AndroidX WebKit adds shared Kotlin and Lifecycle classes to the app APK.
# The test APK loads them at runtime, outside the app shrinker's call graph.
-keep class kotlin.** { *; }
-keep class androidx.lifecycle.** { *; }
