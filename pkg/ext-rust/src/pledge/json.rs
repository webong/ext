//! Just enough JSON for the engine's own answers: the arrays of flat objects that `events` and
//! `results` return, read as raw member values, and the strings a config is built from. Wire values
//! stay bytes; this never parses a payload, only finds where it starts and ends.

/// The raw JSON of each element of the array `s`; None when `s` is not an array.
pub(crate) fn elements(s: &[u8]) -> Option<Vec<&[u8]>> {
    let mut i = skip_ws(s, 0);
    if s.get(i) != Some(&b'[') {
        return None;
    }
    i = skip_ws(s, i + 1);
    let mut out = Vec::new();
    if s.get(i) == Some(&b']') {
        return Some(out);
    }
    loop {
        let end = value_end(s, i)?;
        out.push(&s[i..end]);
        i = skip_ws(s, end);
        match s.get(i) {
            Some(b',') => i = skip_ws(s, i + 1),
            Some(b']') => return Some(out),
            _ => return None,
        }
    }
}

/// The raw JSON of the member `key` of the object `s`, if it has one.
pub(crate) fn member<'a>(s: &'a [u8], key: &str) -> Option<&'a [u8]> {
    let mut i = skip_ws(s, 0);
    if s.get(i) != Some(&b'{') {
        return None;
    }
    i = skip_ws(s, i + 1);
    if s.get(i) == Some(&b'}') {
        return None;
    }
    loop {
        let name_end = value_end(s, i)?;
        let name = s.get(i..name_end)?;
        i = skip_ws(s, name_end);
        if s.get(i) != Some(&b':') {
            return None;
        }
        i = skip_ws(s, i + 1);
        let end = value_end(s, i)?;
        if name.len() >= 2 && &name[1..name.len() - 1] == key.as_bytes() {
            return Some(&s[i..end]);
        }
        i = skip_ws(s, end);
        match s.get(i) {
            Some(b',') => i = skip_ws(s, i + 1),
            _ => return None,
        }
    }
}

/// A member that is an unsigned integer.
pub(crate) fn uint(s: &[u8], key: &str) -> Option<u64> {
    std::str::from_utf8(member(s, key)?).ok()?.parse().ok()
}

/// A member that is a string without escapes (the engine's kinds, codes and call tags).
pub(crate) fn text<'a>(s: &'a [u8], key: &str) -> Option<&'a str> {
    let raw = member(s, key)?;
    if raw.len() < 2 || raw[0] != b'"' || raw[raw.len() - 1] != b'"' || raw.contains(&b'\\') {
        return None;
    }
    std::str::from_utf8(&raw[1..raw.len() - 1]).ok()
}

/// `s` as a JSON string.
pub(crate) fn string(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

/// `items` as a JSON array of strings.
pub(crate) fn strings(items: &[&str]) -> String {
    let all: Vec<String> = items.iter().map(|s| string(s)).collect();
    format!("[{}]", all.join(","))
}

fn skip_ws(s: &[u8], mut i: usize) -> usize {
    while i < s.len() && matches!(s[i], b' ' | b'\t' | b'\n' | b'\r') {
        i += 1;
    }
    i
}

/// Where the value that starts at `i` ends.
fn value_end(s: &[u8], i: usize) -> Option<usize> {
    match *s.get(i)? {
        b'"' => {
            let mut j = i + 1;
            while j < s.len() {
                match s[j] {
                    b'\\' => j += 2,
                    b'"' => return Some(j + 1),
                    _ => j += 1,
                }
            }
            None
        }
        b'{' | b'[' => {
            let (mut depth, mut j) = (0usize, i);
            while j < s.len() {
                match s[j] {
                    b'"' => {
                        j = value_end(s, j)?;
                        continue;
                    }
                    b'{' | b'[' => depth += 1,
                    b'}' | b']' => {
                        depth -= 1;
                        if depth == 0 {
                            return Some(j + 1);
                        }
                    }
                    _ => {}
                }
                j += 1;
            }
            None
        }
        _ => {
            let mut j = i;
            while j < s.len() && !matches!(s[j], b',' | b'}' | b']' | b' ' | b'\t' | b'\n' | b'\r')
            {
                j += 1;
            }
            (j > i).then_some(j)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_the_engines_answers() {
        let events =
            br#"[{"seq":1,"ticket":2,"kind":"verify","tag":"c1","data":{"a":[1,"x]\"}"],"b":{}}},
            {"seq":0,"ticket":0,"kind":"dropped","data":3} ]"#;
        let all = elements(events).unwrap();
        assert_eq!(all.len(), 2);
        assert_eq!(uint(all[0], "ticket"), Some(2));
        assert_eq!(text(all[0], "kind"), Some("verify"));
        assert_eq!(text(all[0], "tag"), Some("c1"));
        assert_eq!(
            member(all[0], "data").unwrap(),
            br#"{"a":[1,"x]\"}"],"b":{}}"#
        );
        assert_eq!(member(all[1], "data").unwrap(), b"3");
        assert_eq!(text(all[1], "tag"), None);
        assert_eq!(elements(b"[]").unwrap().len(), 0);
        assert!(elements(b"{}").is_none());
        assert!(elements(b"[1,").is_none());
        assert_eq!(uint(br#"{"id":12}"#, "id"), Some(12));
    }

    #[test]
    fn writes_strings() {
        assert_eq!(string("a\"b\\c\n\u{1}é"), r#""a\"b\\c\n\u0001é""#);
        assert_eq!(strings(&["x", "y"]), r#"["x","y"]"#);
    }
}
