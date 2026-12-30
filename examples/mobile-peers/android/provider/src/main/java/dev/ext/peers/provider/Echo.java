package dev.ext.peers.provider;

import io.ext.guest.Call;
import io.ext.guest.Contract;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import io.ext.guest.Identity;
import io.ext.guest.Operation;
import java.nio.charset.StandardCharsets;
import java.util.List;
import org.json.JSONObject;

/** The echo guest the provider serves, over Binder (EchoPeerService) and through the relay (Wake). */
final class Echo {
    static final Identity IDENTITY = new Identity("dev.ext.peers/echo", "1");

    private Echo() {}

    static Guest guest() throws GuestException {
        return new Guest(
                new Descriptor(IDENTITY, List.of(new Contract("example.echo", "v1", List.of(new Operation("echo"))))),
                Echo::echo);
    }

    /** Returns {@code text}, {@code times} over (once by default), so an answer can outgrow its question. */
    private static byte[] echo(Call call) throws Exception {
        JSONObject in = new JSONObject(new String(call.payload(), StandardCharsets.UTF_8));
        String text = in.getString("text");
        int times = Math.max(1, Math.min(in.optInt("times", 1), 64));
        StringBuilder out = new StringBuilder(text.length() * times);
        for (int i = 0; i < times; i++) out.append(text);
        return new JSONObject().put("text", out.toString()).toString().getBytes(StandardCharsets.UTF_8);
    }
}
