package io.github.webong.ext.system.android;

import android.graphics.Bitmap;
import android.graphics.PixelFormat;
import android.media.AudioRecord;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.Surface;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.util.EnumMap;
import java.util.EnumSet;

/** Display and audio samples from one user-consented projection. Lifecycle and polling run on main. */
final class ProjectionSamples implements AutoCloseable {
    enum Kind { VIDEO, APP_AUDIO, MICROPHONE }

    record Sample(Kind kind, byte[] bytes, long timestampUs, int width, int height) {}

    private static final int MAX_DISPLAY_EDGE = 480;
    private static final int AUDIO_BYTES = 1_920; // 20 ms of 48 kHz mono PCM16.
    private static final long VIDEO_INTERVAL_NS = 100_000_000L;
    private final long startedNanos = System.nanoTime();
    private final EnumMap<Kind, AudioRecord> recorders = new EnumMap<>(Kind.class);
    private final EnumMap<Kind, Sample> pending = new EnumMap<>(Kind.class);
    private final ByteBuffer audioBuffer = ByteBuffer.allocateDirect(AUDIO_BYTES);
    private final int maxSampleBytes;
    private final int width;
    private final int height;
    private final HandlerThread videoThread;
    private final Handler videoHandler;
    private final ImageReader reader;
    private Sample video;
    private boolean closed;
    private long lastEncoded;

    ProjectionSamples(EnumSet<Kind> kinds, int displayWidth, int displayHeight, int maxSampleBytes) {
        this.maxSampleBytes = maxSampleBytes;
        double scale = Math.min(1.0, (double) MAX_DISPLAY_EDGE / Math.max(displayWidth, displayHeight));
        width = Math.max(1, (int) (scale * displayWidth));
        height = Math.max(1, (int) (scale * displayHeight));
        if (kinds.contains(Kind.VIDEO)) {
            reader = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 2);
            videoThread = new HandlerThread("Ext projection frames");
            videoThread.start();
            videoHandler = new Handler(videoThread.getLooper());
            reader.setOnImageAvailableListener(this::receiveImage, videoHandler);
        } else {
            reader = null;
            videoThread = null;
            videoHandler = null;
        }
    }

    void start(SystemMediaProjection projection, EnumSet<Kind> kinds, int densityDpi, int durationMs) {
        if (reader == null) {
            projection.startAudioOnly(durationMs);
        } else {
            Surface surface = reader.getSurface();
            projection.start(surface, width, height, densityDpi, durationMs);
        }
        for (Kind kind : kinds) {
            if (kind != Kind.VIDEO) {
                recorders.put(kind, projection.openAudio(kind == Kind.MICROPHONE));
            }
        }
    }

    Sample poll() {
        for (var entry : recorders.entrySet()) {
            if (pending.containsKey(entry.getKey())) continue;
            int count = entry.getValue().read(audioBuffer, AUDIO_BYTES, AudioRecord.READ_NON_BLOCKING);
            if (count < 0) throw new IllegalStateException("native recording ended");
            if (count == 0) continue;
            if (count > AUDIO_BYTES || count % 2 != 0) throw new IllegalStateException("invalid native PCM");
            byte[] pcm = new byte[count];
            audioBuffer.position(0);
            audioBuffer.get(pcm);
            pending.put(entry.getKey(), new Sample(entry.getKey(), pcm, timestampUs(), 0, 0));
        }
        Sample oldest = null;
        for (Sample sample : pending.values()) {
            if (oldest == null || sample.timestampUs() < oldest.timestampUs()) oldest = sample;
        }
        synchronized (this) {
            if (video != null && (oldest == null || video.timestampUs() < oldest.timestampUs())) {
                Sample ready = video;
                video = null;
                return ready;
            }
        }
        if (oldest != null) pending.remove(oldest.kind());
        return oldest;
    }

    private void receiveImage(ImageReader source) {
        try (Image image = source.acquireLatestImage()) {
            long now = System.nanoTime();
            if (image == null || (lastEncoded != 0 && now - lastEncoded < VIDEO_INTERVAL_NS)) return;
            lastEncoded = now;
            Image.Plane plane = image.getPlanes()[0];
            if (plane.getPixelStride() != 4 || plane.getRowStride() < width * 4) return;
            ByteBuffer pixels = plane.getBuffer();
            if ((long) plane.getRowStride() * (height - 1) + width * 4 > pixels.remaining()) return;
            byte[] packed = new byte[width * height * 4];
            int offset = pixels.position();
            for (int row = 0; row < height; ++row) {
                pixels.position(offset + row * plane.getRowStride());
                pixels.get(packed, row * width * 4, width * 4);
            }
            Bitmap bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
            try {
                bitmap.copyPixelsFromBuffer(ByteBuffer.wrap(packed));
                BoundedJpeg jpeg = new BoundedJpeg(maxSampleBytes);
                if (bitmap.compress(Bitmap.CompressFormat.JPEG, 75, jpeg) && !jpeg.overflow) {
                    Sample sample = new Sample(Kind.VIDEO, jpeg.toByteArray(), (now - startedNanos) / 1_000, width, height);
                    synchronized (this) {
                        if (!closed) video = sample;
                    }
                }
            } finally {
                bitmap.recycle();
            }
        } catch (IllegalStateException ignored) {
            // The display and reader may have been stopped while a callback was queued.
        }
    }

    private long timestampUs() {
        return (System.nanoTime() - startedNanos) / 1_000;
    }

    @Override public void close() {
        synchronized (this) {
            if (closed) return;
            closed = true;
            video = null;
        }
        pending.clear();
        recorders.clear(); // The projection owns and releases the recorders.
        if (videoHandler != null) {
            reader.setOnImageAvailableListener(null, null);
            videoHandler.post(reader::close);
            videoThread.quitSafely();
        }
    }

    private static final class BoundedJpeg extends ByteArrayOutputStream {
        private final int limit;
        boolean overflow;

        BoundedJpeg(int limit) {
            super(32_768);
            this.limit = limit;
        }

        @Override public synchronized void write(byte[] bytes, int off, int len) {
            if (len > limit - size()) {
                overflow = true;
                return;
            }
            if (!overflow) super.write(bytes, off, len);
        }

        @Override public synchronized void write(int value) {
            if (size() == limit) {
                overflow = true;
                return;
            }
            if (!overflow) super.write(value);
        }

    }
}
