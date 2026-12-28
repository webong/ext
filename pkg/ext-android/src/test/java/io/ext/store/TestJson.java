package io.ext.store;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Minimal dependency-free JSON reader/writer for {@code io.ext.peer}. */
final class TestJson {
    private TestJson() {}

    static final Object NULL = new Object();

    static StringBuilder quote(StringBuilder out, String text) {
        out.append('"');
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            switch (c) {
                case '"' -> out.append("\\\"");
                case '\\' -> out.append("\\\\");
                case '\n' -> out.append("\\n");
                case '\r' -> out.append("\\r");
                case '\t' -> out.append("\\t");
                case '\b' -> out.append("\\b");
                case '\f' -> out.append("\\f");
                default -> {
                    if (c < 0x20) {
                        out.append(String.format("\\u%04x", (int) c));
                    } else {
                        out.append(c);
                    }
                }
            }
        }
        return out.append('"');
    }

    static String encode(Object value) {
        StringBuilder out = new StringBuilder();
        write(out, value);
        return out.toString();
    }

    static byte[] encodeBytes(Object value) {
        return encode(value).getBytes(StandardCharsets.UTF_8);
    }

    private static void write(StringBuilder out, Object value) {
        if (value == null || value == NULL) {
            out.append("null");
        } else if (value instanceof String s) {
            quote(out, s);
        } else if (value instanceof Boolean b) {
            out.append(b ? "true" : "false");
        } else if (value instanceof Number n) {
            out.append(n);
        } else if (value instanceof Raw r) {
            out.append(r.text());
        } else if (value instanceof List<?> list) {
            out.append('[');
            for (int i = 0; i < list.size(); i++) {
                if (i > 0) out.append(',');
                write(out, list.get(i));
            }
            out.append(']');
        } else if (value instanceof Map<?, ?> map) {
            out.append('{');
            boolean first = true;
            for (Map.Entry<?, ?> entry : map.entrySet()) {
                if (!first) out.append(',');
                first = false;
                quote(out, String.valueOf(entry.getKey()));
                out.append(':');
                write(out, entry.getValue());
            }
            out.append('}');
        } else {
            throw new IllegalArgumentException("unsupported JSON value: " + value.getClass().getName());
        }
    }

    record Raw(String text) {}

    static Object parse(byte[] json) {
        Parser p = new Parser(json);
        Object value = p.value();
        p.ws();
        if (p.pos != json.length) {
            throw new IllegalArgumentException("trailing JSON bytes");
        }
        return value;
    }

    @SuppressWarnings("unchecked")
    static Map<String, Object> asObject(Object value) {
        return value instanceof Map<?, ?> ? (Map<String, Object>) value : null;
    }

    @SuppressWarnings("unchecked")
    static List<Object> asArray(Object value) {
        return value instanceof List<?> ? (List<Object>) value : null;
    }

    static String asString(Object value) {
        return value instanceof String s ? s : null;
    }

    static byte[] member(byte[] json, String key) {
        Object parsed = parse(json);
        Map<String, Object> obj = asObject(parsed);
        if (obj == null || !obj.containsKey(key)) return null;
        return encodeBytes(obj.get(key));
    }

    static List<byte[]> items(byte[] json) {
        Object parsed = parse(json);
        List<Object> arr = asArray(parsed);
        if (arr == null) throw new IllegalArgumentException("expected JSON array");
        List<byte[]> out = new ArrayList<>(arr.size());
        for (Object item : arr) out.add(encodeBytes(item));
        return out;
    }

    private static final class Parser {
        private final byte[] bytes;
        private int pos;

        Parser(byte[] bytes) {
            this.bytes = bytes;
        }

        void ws() {
            while (pos < bytes.length) {
                byte b = bytes[pos];
                if (b == ' ' || b == '\t' || b == '\r' || b == '\n') pos++;
                else break;
            }
        }

        Object value() {
            ws();
            if (pos >= bytes.length) throw new IllegalArgumentException("unexpected EOF");
            return switch (bytes[pos]) {
                case '{' -> object();
                case '[' -> array();
                case '"' -> string();
                case 't' -> literal("true", Boolean.TRUE);
                case 'f' -> literal("false", Boolean.FALSE);
                case 'n' -> literal("null", NULL);
                default -> number();
            };
        }

        private Object literal(String expected, Object value) {
            for (int i = 0; i < expected.length(); i++) {
                if (pos + i >= bytes.length || bytes[pos + i] != expected.charAt(i)) {
                    throw new IllegalArgumentException("invalid literal");
                }
            }
            pos += expected.length();
            return value;
        }

        private Map<String, Object> object() {
            pos++;
            ws();
            Map<String, Object> map = new LinkedHashMap<>();
            if (pos < bytes.length && bytes[pos] == '}') {
                pos++;
                return map;
            }
            while (true) {
                ws();
                if (pos >= bytes.length || bytes[pos] != '"') throw new IllegalArgumentException("expected key");
                String key = string();
                ws();
                expect(':');
                Object val = value();
                map.put(key, val);
                ws();
                if (pos >= bytes.length) throw new IllegalArgumentException("unterminated object");
                if (bytes[pos] == '}') {
                    pos++;
                    return map;
                }
                expect(',');
            }
        }

        private List<Object> array() {
            pos++;
            ws();
            List<Object> list = new ArrayList<>();
            if (pos < bytes.length && bytes[pos] == ']') {
                pos++;
                return list;
            }
            while (true) {
                list.add(value());
                ws();
                if (pos >= bytes.length) throw new IllegalArgumentException("unterminated array");
                if (bytes[pos] == ']') {
                    pos++;
                    return list;
                }
                expect(',');
            }
        }

        private String string() {
            expect('"');
            StringBuilder out = new StringBuilder();
            int start = pos;
            while (pos < bytes.length) {
                byte b = bytes[pos];
                if (b == '"') {
                    out.append(new String(bytes, start, pos - start, StandardCharsets.UTF_8));
                    pos++;
                    return out.toString();
                }
                if (b == '\\') {
                    out.append(new String(bytes, start, pos - start, StandardCharsets.UTF_8));
                    pos++;
                    if (pos >= bytes.length) throw new IllegalArgumentException("unterminated escape");
                    byte esc = bytes[pos++];
                    switch (esc) {
                        case '"' -> out.append('"');
                        case '\\' -> out.append('\\');
                        case '/' -> out.append('/');
                        case 'b' -> out.append('\b');
                        case 'f' -> out.append('\f');
                        case 'n' -> out.append('\n');
                        case 'r' -> out.append('\r');
                        case 't' -> out.append('\t');
                        case 'u' -> {
                            if (pos + 4 > bytes.length) throw new IllegalArgumentException("short unicode escape");
                            String hex = new String(bytes, pos, 4, StandardCharsets.US_ASCII);
                            pos += 4;
                            out.append((char) Integer.parseInt(hex, 16));
                        }
                        default -> throw new IllegalArgumentException("invalid escape");
                    }
                    start = pos;
                } else {
                    pos++;
                }
            }
            throw new IllegalArgumentException("unterminated string");
        }

        private Raw number() {
            int start = pos;
            while (pos < bytes.length) {
                byte b = bytes[pos];
                if ((b >= '0' && b <= '9') || b == '-' || b == '+' || b == '.' || b == 'e' || b == 'E') {
                    pos++;
                } else {
                    break;
                }
            }
            if (pos == start) throw new IllegalArgumentException("expected value");
            return new Raw(new String(bytes, start, pos - start, StandardCharsets.US_ASCII));
        }

        private void expect(char c) {
            if (pos >= bytes.length || bytes[pos] != c) {
                throw new IllegalArgumentException("expected " + c);
            }
            pos++;
        }
    }
}
