package io.ext.guest;

import java.util.List;

public record Contract(String name, String version, List<Operation> operations) {}
