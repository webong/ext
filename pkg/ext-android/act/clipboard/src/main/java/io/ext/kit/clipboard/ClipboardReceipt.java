package io.ext.kit.clipboard;

public final class ClipboardReceipt {
    public final String generation, dispatch;
    public ClipboardReceipt(String generation, String dispatch) {
        this.generation = generation;
        this.dispatch = dispatch;
    }
}
