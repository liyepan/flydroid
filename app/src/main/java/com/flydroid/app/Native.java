package com.flydroid.app;

public final class Native {
    static {
        System.loadLibrary("flydroid");
    }

    public interface Progress {
        void onProgress(String stage, int percent, String detail);
    }

    private Native() {}

    public static native void unpack(String zip, String out, Progress cb);
    public static native void prepare(String root);
    public static native void setDisplay(String root, int w, int h, int density);
    public static native void boot(String root, String runtime, String allow);
    public static native String status(String root);
    public static native void stop(String root);
    public static native int[] fbInfo(String root);
    public static native byte[] fbCopy(String root);
    public static native void blit(String root, int w, int h, byte[] rgba);
    public static native void touch(String root, int action, int x, int y, int id);
}
