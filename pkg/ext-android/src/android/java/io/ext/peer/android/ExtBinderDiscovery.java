package io.ext.peer.android;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;

/**
 * Discovers installed Android services advertising {@link ExtPeerContract#ACTION_PEER_V1}.
 * Discovery is an observation only and grants no invocation trust.
 */
public final class ExtBinderDiscovery {
    public record DiscoveredPeer(
            String packageName,
            String serviceClass,
            Set<String> signingCertSha256s,
            String contractsHint) {}

    private ExtBinderDiscovery() {}

    public static List<DiscoveredPeer> discover(Context context) {
        PackageManager pm = context.getPackageManager();
        Intent query = new Intent(ExtPeerContract.ACTION_PEER_V1);
        List<ResolveInfo> resolved = pm.queryIntentServices(query, PackageManager.GET_META_DATA);
        if (resolved == null || resolved.isEmpty()) {
            return List.of();
        }
        List<DiscoveredPeer> results = new ArrayList<>();
        for (ResolveInfo info : resolved) {
            ServiceInfo si = info.serviceInfo;
            if (si == null || !si.exported) continue;
            Set<String> certs = PeerCaller.signingCertDigests(pm, si.packageName);
            String hint = si.metaData == null ? null : si.metaData.getString(ExtPeerContract.META_CONTRACTS);
            results.add(new DiscoveredPeer(si.packageName, si.name, certs, hint));
        }
        return Collections.unmodifiableList(results);
    }
}
