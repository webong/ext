package io.ext.peer;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * A JSON object kept in a file and changed under an exclusive lock, which every process that opens
 * the same file takes too: an app's own processes, or two starts of one app. Handoff state lives in
 * one of these when it must outlive the process, as it must when the system ends an app between a
 * request and its answer. Writes replace the file atomically. It uses {@code java.io} only, so it
 * works on every Android version the SDK supports (API 24 and later).
 */
final class HandoffStateFile {
    /** A file lock belongs to the whole JVM, so callers in one process wait on this first. */
    private static final Map<String, Object> MONITORS = new ConcurrentHashMap<>();

    @FunctionalInterface
    interface Body<T> {
        T apply(Map<String, Object> object) throws MobilePeerException;
    }

    private final File file;

    HandoffStateFile(File file) {
        this.file = file.getAbsoluteFile();
    }

    /**
     * Runs {@code body} on the file's object and writes back what it leaves. A missing file is an
     * empty object; one that is not a JSON object is an error, never silently emptied.
     */
    <T> T update(Body<T> body) throws MobilePeerException {
        synchronized (MONITORS.computeIfAbsent(file.getPath(), p -> new Object())) {
            File parent = file.getParentFile();
            if (parent != null && !parent.isDirectory() && !parent.mkdirs() && !parent.isDirectory()) {
                throw new MobilePeerException(MobilePeerException.IO);
            }
            try (RandomAccessFile lockFile = new RandomAccessFile(new File(parent, file.getName() + ".lock"), "rw");
                 FileChannel channel = lockFile.getChannel()) {
                // Released when the channel closes.
                FileLock lock = channel.lock();
                if (!lock.isValid()) {
                    throw new MobilePeerException(MobilePeerException.IO);
                }
                Map<String, Object> object = new LinkedHashMap<>();
                if (file.exists()) {
                    Map<String, Object> parsed;
                    try {
                        parsed = PeerJson.asObject(PeerJson.parse(read(file)));
                    } catch (RuntimeException e) {
                        parsed = null;
                    }
                    if (parsed == null) {
                        throw new MobilePeerException(MobilePeerException.IO);
                    }
                    object.putAll(parsed);
                }
                T result = body.apply(object);
                File temp = new File(parent, file.getName() + ".tmp");
                try (FileOutputStream out = new FileOutputStream(temp)) {
                    out.write(PeerJson.encodeBytes(object));
                    out.getFD().sync();
                }
                // A rename within one directory replaces the file atomically.
                if (!temp.renameTo(file)) {
                    throw new MobilePeerException(MobilePeerException.IO);
                }
                return result;
            } catch (IOException e) {
                throw new MobilePeerException(MobilePeerException.IO);
            }
        }
    }

    private static byte[] read(File file) throws IOException {
        try (InputStream in = new FileInputStream(file)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[8192];
            for (int n; (n = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, n);
            }
            return out.toByteArray();
        }
    }
}
