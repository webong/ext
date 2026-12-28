package io.ext.peer.android;

import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.os.Build;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/** OS-verified Android calling identity derived from {@code Binder.getCallingUid()}. */
public final class PeerCaller {
    private final int uid;
    private final List<String> packageNames;
    private final Set<String> signingCertSha256s;

    public PeerCaller(int uid, List<String> packageNames, Set<String> signingCertSha256s) {
        this.uid = uid;
        this.packageNames = Collections.unmodifiableList(new ArrayList<>(packageNames));
        this.signingCertSha256s = Collections.unmodifiableSet(new LinkedHashSet<>(signingCertSha256s));
    }

    public int uid() {
        return uid;
    }

    public List<String> packageNames() {
        return packageNames;
    }

    public Set<String> signingCertSha256s() {
        return signingCertSha256s;
    }

    public static PeerCaller resolve(PackageManager pm, int callingUid) {
        String[] packages = pm.getPackagesForUid(callingUid);
        if (packages == null || packages.length == 0) {
            return new PeerCaller(callingUid, List.of(), Set.of());
        }
        List<String> names = new ArrayList<>();
        Set<String> certs = new LinkedHashSet<>();
        for (String pkg : packages) {
            names.add(pkg);
            certs.addAll(signingCertDigests(pm, pkg));
        }
        return new PeerCaller(callingUid, names, certs);
    }

    public static Set<String> signingCertDigests(PackageManager pm, String packageName) {
        Set<String> result = new LinkedHashSet<>();
        try {
            Signature[] signatures;
            if (Build.VERSION.SDK_INT >= 28) {
                PackageInfo info = pm.getPackageInfo(packageName, PackageManager.GET_SIGNING_CERTIFICATES);
                SigningInfo signingInfo = info.signingInfo;
                if (signingInfo == null) return result;
                signatures = signingInfo.hasMultipleSigners()
                        ? signingInfo.getApkContentsSigners()
                        : signingInfo.getSigningCertificateHistory();
            } else {
                signatures = legacySignatures(pm, packageName);
            }
            if (signatures != null) {
                MessageDigest md = MessageDigest.getInstance("SHA-256");
                for (Signature sig : signatures) {
                    if (sig == null) continue;
                    byte[] digest = md.digest(sig.toByteArray());
                    result.add(toHex(digest));
                }
            }
        } catch (PackageManager.NameNotFoundException | NoSuchAlgorithmException ignored) {
            return Set.of();
        }
        return result;
    }

    @SuppressWarnings("deprecation")
    private static Signature[] legacySignatures(PackageManager pm, String packageName)
            throws PackageManager.NameNotFoundException {
        PackageInfo info = pm.getPackageInfo(packageName, PackageManager.GET_SIGNATURES);
        return info.signatures;
    }

    private static String toHex(byte[] bytes) {
        StringBuilder sb = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) {
            sb.append(String.format("%02x", b & 0xff));
        }
        return sb.toString();
    }
}
