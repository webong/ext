# Shipped inside the AAR as proguard.txt and applied to every app that depends on it.
# The JNI libraries find these members by name, which R8 cannot see, so shrinking or renaming
# them breaks the app at run time (NoSuchMethodError from NativeEngine.create, for example).
# Keep this list in step with the GetMethodID and FindClass calls in src/main/native/*.c.

# ext_jni.c: the guest engine calls the handler and throws its exception by name.
-keepclassmembers class io.ext.guest.Guest {
    byte[] dispatch(byte[], int, java.lang.Object);
}
-keep class io.ext.guest.GuestException {
    <init>(int);
}

# ext_stream_jni.c: the engine starts, stops and signals event streams by name.
-keepclassmembers class io.ext.guest.EventStreams$Core {
    io.ext.guest.EventStream begin(long, byte[], byte[], java.lang.Object);
    void ready(byte[]);
}
-keepclassmembers class io.ext.guest.EventStream {
    void stop();
}

# ext_wamr_jni.c: the WAMR host calls its policies and diagnostics, and throws by name. These
# rules cost nothing in an app that does not use the WAMR build.
-keepclassmembers class io.ext.wasm.wamr.WamrPluginHost {
    boolean verify(byte[]);
    boolean authorize(byte[]);
    void diagnostic(byte[]);
    boolean reverseAuthorize(byte[]);
    byte[] reverseHandle(byte[]);
}
-keep class io.ext.wasm.wamr.WamrException {
    <init>(int, java.lang.String);
}

# lib/ledger/src/android_resources_jni.c exports this method by its JNI name.
-keep class io.ext.resources.android.SystemResourcesObserver {
    private static native java.lang.String collectNative();
}

# Optional AndroidX WebView bridges use these public APIs reflectively.
-keep class androidx.webkit.WebViewFeature { public static boolean isFeatureSupported(java.lang.String); }
-keep class androidx.webkit.WebViewCompat {
    public static *** addDocumentStartJavaScript(...);
    public static *** getExecutionWorld(...);
    public static *** addWebMessageListener(...);
    public static *** removeWebMessageListener(...);
    public static *** addJavaScriptOnEvent(...);
    public static int INJECTION_EVENT_DOCUMENT_START;
    public static int INJECTION_EVENT_DOCUMENT_END;
}
-keep interface androidx.webkit.WebViewCompat$WebMessageListener { public void onPostMessage(...); }
-keep class androidx.webkit.JavaScriptExecutionWorld { public static java.lang.String PAGE_WORLD_NAME; }
-keep class androidx.webkit.WebMessageCompat { public java.lang.String getData(); }
-keep class androidx.webkit.JavaScriptReplyProxy { public void executeJavaScript(...); }
-keep class androidx.webkit.JavaScriptExecutionException {
    public int getErrorType();
    public static int ERROR_FRAME_DESTROYED;
}
-keep interface androidx.webkit.WebViewOutcomeReceiver {
    public void onResult(...);
    public void onError(...);
}
-keep interface androidx.webkit.ScriptHandler { public void remove(); }
