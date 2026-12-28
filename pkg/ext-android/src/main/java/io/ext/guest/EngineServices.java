package io.ext.guest;

import java.util.Objects;

/**
 * Pure JSON services exposed by the shared C engine ({@code ext_pledge_services_call},
 * see {@code lib/pledge/services.md}). Never performs I/O, discovery, or authorization.
 */
public final class EngineServices {
    private EngineServices() {}

    public static byte[] call(String operation, byte[] input) throws GuestException {
        Objects.requireNonNull(operation, "operation");
        Objects.requireNonNull(input, "input");
        return NativeEngine.service(operation, input);
    }
}
