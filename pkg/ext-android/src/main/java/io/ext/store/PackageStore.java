package io.ext.store;



import io.ext.guest.NativeEngine;
import io.ext.guest.GuestException;
import java.nio.ByteBuffer;
import java.nio.CharBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.locks.ReadWriteLock;
import java.util.concurrent.locks.ReentrantReadWriteLock;

/**
 * The package store of the shared C engine: install, upgrade, replace, remove and load
 * reviewed {@code ext.io/v1} packages under a root the application supplies (see
 * {@code ext_store_*} in lib/pledge/include/ext_pledge_host.h). A package is its {@code plugin.json}
 * manifest and the artifacts it lists, in a directory named by the package id with '/' encoded
 * as "%2f". The store copies and re-verifies content; it never runs it or grants authority, and
 * it has no default location. A missing root is an empty store, made (owner-only) by the first
 * install. Calls on one store are serialized by the engine and the class is safe to share between
 * threads; use {@link PackageWriter} to coordinate several processes mutating one home.
 *
 * <p>A failure is a {@link GuestException} whose {@link GuestException#status() status} is one of
 * the constants here: {@link #INVALID} for a package, id or directory that is not valid, a
 * directory that is not a package, or an artifact over a limit; {@link #MISMATCH} for an artifact
 * whose digest differs, a directory that does not match its manifest, or an upgrade that changes
 * the id or the contracts; {@link #EXISTS} for an install over an installed id; {@link #NOT_FOUND}
 * for an id that is not installed; {@link #MISSING} for a source directory, archive or a file it
 * lists that is not there; {@link #DENIED} and {@link #UNSUPPORTED} come from {@link #resolveEntrypoint}.
 *
 * <p>The manifest a call returns is the installed {@code plugin.json}, byte for byte. The whole-root
 * reports ({@link #list()}, {@link #verify()}, {@link #listUnverified()}) are the engine's JSON as
 * UTF-8, as {@link #load} returns the manifest, so a caller reads them with its own JSON library;
 * the shapes are those of {@code ext_pledge_store_list} in lib/pledge/include/ext_pledge_host.h.
 */
public final class PackageStore implements AutoCloseable {
    /** A package, id or directory that is not valid, or an artifact over a limit. */
    public static final int INVALID = 1;
    /** A package the caller has not reviewed: an empty digest, or one that is not the package's. */
    public static final int DENIED = 2;
    /** An artifact whose digest differs, a directory that is not what its name says, or an upgrade that changes the id or contracts. */
    public static final int MISMATCH = 3;
    /** A package that does not serve the contract asked for, or has no entrypoint that fits the protocol and the platform. */
    public static final int UNSUPPORTED = 4;
    /** The store was closed. */
    public static final int CLOSED = 5;
    /** The operating system refused a read or a write. */
    public static final int IO = 7;
    /** The engine could not allocate. */
    public static final int NOMEM = 8;
    /** An id that is not installed (or, in a layered view, in no root). */
    public static final int NOT_FOUND = 10;
    /** An install over an installed id. */
    public static final int EXISTS = 18;
    /** A source directory, its manifest or an artifact it lists is not there. */
    public static final int MISSING = 19;

    /** The engine keeps the owner-execute bit of a file artifact that has any execute bit in the source. */
    private static final int PRESERVE_EXECUTABLE = 1;

    private final ReadWriteLock lock = new ReentrantReadWriteLock();
    private final long maxArchiveBytes;
    private long handle;

    /** Opens a store at {@code root}, which need not exist yet, with the engine's default limits. */
    public PackageStore(String root) throws GuestException {
        this(root, StoreLimits.DEFAULT);
    }

    /** Opens a store at {@code root}, which need not exist yet. An empty root is {@link #INVALID}. */
    public PackageStore(String root, StoreLimits limits) throws GuestException {
        this(root, limits, "plugin.json");
    }
    public PackageStore(String root, StoreLimits limits, String manifestPath) throws GuestException {
        Objects.requireNonNull(limits, "limits");
        maxArchiveBytes = limits.maxArchiveBytes();
        handle = NativeEngine.storeOpen(text(Objects.requireNonNull(root, "root")),
                limits.maxArtifactBytes(), limits.maxTreeFiles(), limits.maxTreeBytes(), text(Objects.requireNonNull(manifestPath, "manifestPath")));
    }

    /**
     * Copies the package in the directory {@code source} into the store, never over an installed
     * id, and returns the installed {@code plugin.json}, byte for byte as the source had it. A
     * file artifact keeps no execute bit unless it is an entrypoint; see {@link #install(String,
     * boolean)}.
     */
    public byte[] install(String source) throws GuestException {
        return install(source, false);
    }

    /**
     * As {@link #install(String)}. With {@code preserveExecutable} a file artifact that has any
     * execute bit in the source keeps the owner-execute bit; the files of a tree always do.
     */
    public byte[] install(String source, boolean preserveExecutable) throws GuestException {
        return put(NativeEngine.PUT_INSTALL, source, preserveExecutable);
    }

    /**
     * Replaces an installed package with a new revision of the same id and contracts, and returns
     * the installed {@code plugin.json}. The previous installation survives any failure.
     */
    public byte[] upgrade(String source) throws GuestException {
        return upgrade(source, false);
    }

    /** As {@link #upgrade(String)}; see {@link #install(String, boolean)} for {@code preserveExecutable}. */
    public byte[] upgrade(String source, boolean preserveExecutable) throws GuestException {
        return put(NativeEngine.PUT_UPGRADE, source, preserveExecutable);
    }

    /**
     * Installs or replaces the package of the source's id, whatever its contracts, and returns the
     * installed {@code plugin.json}.
     */
    public byte[] replace(String source) throws GuestException {
        return replace(source, false);
    }

    /** As {@link #replace(String)}; see {@link #install(String, boolean)} for {@code preserveExecutable}. */
    public byte[] replace(String source, boolean preserveExecutable) throws GuestException {
        return put(NativeEngine.PUT_REPLACE, source, preserveExecutable);
    }

    /**
     * As {@link #installArchive(String, String, String, boolean)} for any package id, without
     * {@code preserveExecutable}.
     */
    public byte[] installArchive(String archive, String sha256) throws GuestException {
        return installArchive(archive, sha256, null, false);
    }

    /**
     * Installs the package in the local archive file {@code archive}, or upgrades the installed
     * package of the same id to it, and returns the installed {@code plugin.json}. The archive is a
     * zip, a gzip-compressed tar or a plain tar, told apart by its content; {@code sha256} is the
     * digest the file must have (64 hexadecimal characters, either case), checked before anything is
     * extracted; {@code id}, when not null or empty, is the package the archive must hold. The file is
     * bounded by {@link StoreLimits#maxArchiveBytes()} and its extraction by the other limits. Only
     * directories and regular files are extracted, and {@code plugin.json} is at the top of the
     * archive or in its one top-level directory; what was extracted is installed like a directory,
     * so the package is verified against its manifest.
     *
     * <p>A successful install leaves a {@link #receipt receipt}. When the receipt of the installed
     * package names this digest and the revision installed now, and the package still verifies, the
     * call returns it without opening the archive.
     *
     * <p>Besides the statuses of {@link #install} and {@link #upgrade}: {@link #MISMATCH} for a
     * digest that differs, an archive that holds another package than {@code id}, or other content
     * at the installed revision; {@link #UNSUPPORTED} for a format that is not read (zstd, xz,
     * bzip2); {@link #INVALID} for a missing or malformed digest, an archive over a limit, a link or
     * special entry, an unsafe or repeated path, or a zip64 archive; {@link #MISSING} for an archive
     * that is not there. A URL is {@link #INVALID}: fetch it first with {@link ArchiveDownload}.
     */
    public byte[] installArchive(String archive, String sha256, String id, boolean preserveExecutable)
            throws GuestException {
        Objects.requireNonNull(archive, "archive");
        if (archive.contains("://")) {
            throw new GuestException(INVALID);
        }
        byte[] path = text(archive);
        byte[] digest = text(Objects.requireNonNull(sha256, "sha256"));
        byte[] name = id == null ? null : text(id);
        lock.readLock().lock();
        try {
            return NativeEngine.storeInstallArchive(live(), path, digest, name,
                    preserveExecutable ? PRESERVE_EXECUTABLE : 0, maxArchiveBytes);
        } finally {
            lock.readLock().unlock();
        }
    }

    /**
     * The receipt an archive install left for the package {@code id}, as the JSON {@code {"id",
     * "revision", "artifact_sha256"}}, the digest in lower case. It describes the install that
     * wrote it: compare its revision with the installed package before relying on it. {@link
     * #NOT_FOUND} when no archive install recorded one; {@link #remove} deletes it.
     */
    public byte[] receipt(String id) throws GuestException {
        byte[] name = text(Objects.requireNonNull(id, "id"));
        lock.readLock().lock();
        try {
            return NativeEngine.storeReceipt(live(), name);
        } finally {
            lock.readLock().unlock();
        }
    }

    /** Deletes one installed package. */
    public void remove(String id) throws GuestException {
        byte[] name = text(Objects.requireNonNull(id, "id"));
        lock.readLock().lock();
        try {
            NativeEngine.storeRemove(live(), name);
        } finally {
            lock.readLock().unlock();
        }
    }

    /** Reads and verifies one installed package and returns its {@code plugin.json}. */
    public byte[] load(String id) throws GuestException {
        byte[] name = text(Objects.requireNonNull(id, "id"));
        lock.readLock().lock();
        try {
            return NativeEngine.storeLoad(live(), name);
        } finally {
            lock.readLock().unlock();
        }
    }

    /**
     * The ids of the installed packages in byte order, read without verifying any package.
     * Staging directories (a leading ".") are skipped; any other entry that is not a package
     * directory is {@link #INVALID}.
     */
    public List<String> ids() throws GuestException {
        return parseIds(report(NativeEngine.REPORT_IDS));
    }

    /**
     * Reads and verifies every package and returns a JSON array of {@code {id, directory, layer,
     * manifest}} sorted by id, the manifest being {@code plugin.json} as an embedded value. It
     * fails with the status of the first entry that is not a package directory and of the first
     * package that does not verify. A missing root is empty and is not made.
     */
    public byte[] list() throws GuestException {
        return report(NativeEngine.REPORT_LIST);
    }

    /**
     * Checks every entry without stopping at a bad one and returns a JSON array of {@code {id,
     * directory, layer, status}}, where {@code status} is the engine status that verifying it gave
     * (0 for verified). It runs nothing and changes nothing.
     */
    public byte[] verify() throws GuestException {
        return report(NativeEngine.REPORT_VERIFY);
    }

    /**
     * Reads only the manifests and checks them against their directory names; no artifact is read
     * or hashed, so <b>the result is unverified</b> and must not be launched or trusted as it
     * stands. Returns {@code {"packages": [...], "problems": [...]}} as JSON; a package that cannot
     * be read does not hide the others.
     */
    public byte[] listUnverified() throws GuestException {
        return report(NativeEngine.REPORT_UNVERIFIED);
    }

    /**
     * As {@link #resolveEntrypoint(String, String, String, String, String, String, String)} for the
     * platform the engine was built for.
     */
    public byte[] resolveEntrypoint(String id, String contract, String version, String protocol,
            String reviewedDigest) throws GuestException {
        return resolveEntrypoint(id, contract, version, protocol, reviewedDigest, null, null);
    }

    /**
     * Chooses the entrypoint the installed package {@code id} offers for {@code protocol} on a
     * platform, for a package the caller has reviewed, and returns the JSON {@code {"name",
     * "artifact","path","digest"}}: the entrypoint, its artifact, the artifact's path under the store
     * and the package digest. The package is read and verified whole and must serve the exact
     * {@code contract} and {@code version}; it is chosen only when its directory digest equals
     * {@code reviewedDigest} (lowercase hex, as recorded at review), so an empty or changed digest is
     * {@link #DENIED} and an installed package is never trusted for being installed. {@link
     * #UNSUPPORTED} means the package does not serve the contract or has no entrypoint that fits.
     * Nothing is run. {@code os} and {@code arch} are Go's GOOS and GOARCH names; null is the
     * platform the engine was built for. The rules, including the score that picks between
     * entrypoints, are in {@code ext_pledge_store_resolve_entrypoint} of lib/pledge/include/ext_pledge_host.h.
     */
    public byte[] resolveEntrypoint(String id, String contract, String version, String protocol,
            String reviewedDigest, String os, String arch) throws GuestException {
        byte[] name = text(Objects.requireNonNull(id, "id"));
        byte[] contractName = text(Objects.requireNonNull(contract, "contract"));
        byte[] contractVersion = text(Objects.requireNonNull(version, "version"));
        byte[] wire = text(Objects.requireNonNull(protocol, "protocol"));
        byte[] digest = text(Objects.requireNonNull(reviewedDigest, "reviewedDigest"));
        byte[] system = os == null ? null : text(os);
        byte[] machine = arch == null ? null : text(arch);
        lock.readLock().lock();
        try {
            return NativeEngine.storeResolve(live(), name, contractName, contractVersion, wire, digest, system, machine);
        } finally {
            lock.readLock().unlock();
        }
    }

    /** Waits for the calls in flight, then releases the store. Idempotent; later calls fail with {@link #CLOSED}. */
    @Override
    public void close() {
        lock.writeLock().lock();
        try {
            if (handle != 0) {
                NativeEngine.storeClose(handle);
                handle = 0;
            }
        } finally {
            lock.writeLock().unlock();
        }
    }

    private byte[] put(int how, String source, boolean preserveExecutable) throws GuestException {
        byte[] path = text(Objects.requireNonNull(source, "source"));
        lock.readLock().lock();
        try {
            return NativeEngine.storePut(live(), how, path, preserveExecutable ? PRESERVE_EXECUTABLE : 0);
        } finally {
            lock.readLock().unlock();
        }
    }

    private byte[] report(int kind) throws GuestException {
        lock.readLock().lock();
        try {
            return NativeEngine.storeReport(live(), kind);
        } finally {
            lock.readLock().unlock();
        }
    }

    private long live() throws GuestException {
        if (handle == 0) {
            throw new GuestException(CLOSED);
        }
        return handle;
    }

    /** A JSON array of the ids the engine listed. Ids hold only [a-z0-9._/-], so nothing in them is escaped. */
    private static List<String> parseIds(byte[] json) throws GuestException {
        List<String> ids = new ArrayList<>();
        int i = skipWs(json, 0);
        if (i >= json.length || json[i] != '[') {
            throw new GuestException(INVALID);
        }
        i = skipWs(json, i + 1);
        if (i < json.length && json[i] == ']') {
            if (skipWs(json, i + 1) != json.length) throw new GuestException(INVALID);
            return Collections.unmodifiableList(ids);
        }
        while (true) {
            if (i >= json.length || json[i] != '"') throw new GuestException(INVALID);
            int start = ++i;
            while (i < json.length && json[i] != '"') {
                if (json[i] == '\\') throw new GuestException(INVALID);
                i++;
            }
            if (i >= json.length) throw new GuestException(INVALID);
            ids.add(new String(json, start, i - start, StandardCharsets.UTF_8));
            i = skipWs(json, i + 1);
            if (i < json.length && json[i] == ']') {
                if (skipWs(json, i + 1) != json.length) throw new GuestException(INVALID);
                return Collections.unmodifiableList(ids);
            }
            if (i >= json.length || json[i] != ',') throw new GuestException(INVALID);
            i = skipWs(json, i + 1);
        }
    }

    private static int skipWs(byte[] json, int i) {
        while (i < json.length) {
            byte b = json[i];
            if (b == ' ' || b == '\t' || b == '\r' || b == '\n') i++;
            else break;
        }
        return i;
    }

    /**
     * A path or id as the UTF-8 bytes the engine reads. A string that is not well formed UTF-16 (a
     * lone surrogate) has no such spelling and is invalid, where {@code getBytes} would silently
     * name another path.
     */
    static byte[] text(String value) throws GuestException {
        try {
            ByteBuffer encoded = StandardCharsets.UTF_8.newEncoder()
                    .onMalformedInput(CodingErrorAction.REPORT)
                    .onUnmappableCharacter(CodingErrorAction.REPORT)
                    .encode(CharBuffer.wrap(value));
            byte[] bytes = new byte[encoded.remaining()];
            encoded.get(bytes);
            return bytes;
        } catch (CharacterCodingException e) {
            throw new GuestException(INVALID);
        }
    }
}
