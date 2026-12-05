# androidx.test references an annotation library that an app does not ship.
-dontwarn com.google.errorprone.annotations.**
# androidx.webkit brings Kotlin into the app; the test APK references it without shipping it.
-dontwarn kotlin.**
-dontwarn kotlinx.**
-dontwarn _COROUTINE.**
