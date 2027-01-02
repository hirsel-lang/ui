# Keep HirselRenderer class name, JNI native methods, and C-to-Kotlin callbacks
# invoked by libhirsel_android_surface.so.
-keep class ai.hirsel.ui.HirselRenderer {
    native <methods>;
    private void onRetryNeeded();
    private void onRendererError(int);
}
