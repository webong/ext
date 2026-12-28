package io.ext.peer;

import java.util.List;

/** Policy-driven mobile peer resolver backed by the C {@code mobile.peer.select} service. */
public final class MobilePeerResolver {
    private MobilePeerResolver() {}

    public static byte[] resolve(List<byte[]> candidates, byte[] requirement, byte[] policy)
            throws MobilePeerException {
        return MobilePeerServices.selectPeer(candidates, requirement, policy);
    }
}
