# The app's own rules only: the check is called from the test APK, which R8 cannot see.
# Nothing here keeps the SDK; the AAR must carry the rules its code needs.
-keep class dev.ext.published.PublishedCheck { *; }
# androidx.test runs in the app's process and uses the Kotlin runtime androidx.webkit brought in;
# keep it so the minified app can host the instrumented test.
-keep class kotlin.** { *; }
