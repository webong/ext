//! Links the engine's C libraries the build names, for the `engine` feature, and generates the
//! table of what it linked. Nothing here knows a library: `EXT_ENGINE_LINK` names each one by its
//! prefix and the file to link, `prefix=path` entries separated by `;` (a static archive, `.a` or
//! `.lib`, or a shared library), and `EXT_ENGINE_LDFLAGS` adds what they need (`-lname`, `-Ldir`,
//! `-framework Name`), as a library's release citation lists them. A build without them links
//! nothing; a library can still be loaded from a path at run time. The addon SDK alone needs no C
//! toolchain at all.
use std::{env, fmt::Write, fs, path::Path};

fn main() {
    println!("cargo:rerun-if-env-changed=EXT_ENGINE_LINK");
    println!("cargo:rerun-if-env-changed=EXT_ENGINE_LDFLAGS");
    let engine = env::var_os("CARGO_FEATURE_ENGINE").is_some();
    let mut linked = Vec::new();
    if engine {
        for entry in env::var("EXT_ENGINE_LINK").unwrap_or_default().split(';') {
            let entry = entry.trim();
            if entry.is_empty() {
                continue;
            }
            let (name, path) = entry
                .split_once('=')
                .unwrap_or_else(|| panic!("EXT_ENGINE_LINK: {entry:?} is not prefix=path"));
            assert!(
                !name.is_empty()
                    && name
                        .bytes()
                        .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_'),
                "EXT_ENGINE_LINK: {name:?} is not a library prefix"
            );
            link(Path::new(path));
            println!("cargo:rerun-if-changed={path}");
            linked.push(name.to_owned());
        }
        let flags = env::var("EXT_ENGINE_LDFLAGS").unwrap_or_default();
        let mut flags = flags.split_whitespace();
        while let Some(flag) = flags.next() {
            if flag == "-framework" {
                let name = flags
                    .next()
                    .expect("EXT_ENGINE_LDFLAGS: -framework needs a name");
                println!("cargo:rustc-link-lib=framework={name}");
            } else if let Some(name) = flag.strip_prefix("-l") {
                println!("cargo:rustc-link-lib={name}");
            } else if let Some(dir) = flag.strip_prefix("-L") {
                println!("cargo:rustc-link-search=native={dir}");
            } else {
                panic!("EXT_ENGINE_LDFLAGS: {flag:?} is not -l, -L or -framework");
            }
        }
        // Loading a library at run time: dlopen, which older glibc keeps in libdl.
        if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("linux") {
            println!("cargo:rustc-link-lib=dl");
        }
    }
    let mut code = String::from("/// The libraries this program links, by prefix.\n");
    for name in &linked {
        writeln!(
            code,
            "mod linked_{name} {{\n    use std::ffi::{{c_char, c_void}};\n    extern \"C\" {{\n        pub fn {name}_abi_version() -> u32;\n        pub fn {name}_open(config: *const c_char, len: usize, handle: *mut u64) -> i32;\n        pub fn {name}_call(handle: u64, op: *const c_char, input: *const c_char, len: usize, out: *mut *mut c_char, out_len: *mut usize) -> i32;\n        pub fn {name}_close(handle: u64) -> i32;\n        pub fn {name}_free(p: *mut c_void);\n        pub fn {name}_code_name(code: i32) -> *const c_char;\n    }}\n}}"
        )
        .unwrap();
    }
    code += "static LINKED: &[(&str, Functions)] = &[\n";
    for name in &linked {
        writeln!(
            code,
            "    (\"{name}\", Functions {{ abi_version: linked_{name}::{name}_abi_version, open: linked_{name}::{name}_open, call: linked_{name}::{name}_call, close: linked_{name}::{name}_close, free: linked_{name}::{name}_free, code_name: linked_{name}::{name}_code_name }}),"
        )
        .unwrap();
    }
    code += "];\n";
    let out = Path::new(&env::var("OUT_DIR").unwrap()).join("linked.rs");
    fs::write(out, code).unwrap();
}

/// Links one library file: a static archive into the program, or a shared library it loads.
fn link(path: &Path) {
    let dir = path.parent().filter(|d| !d.as_os_str().is_empty());
    let file = path
        .file_name()
        .and_then(|f| f.to_str())
        .unwrap_or_else(|| panic!("EXT_ENGINE_LINK: {} names no file", path.display()));
    let (stem, kind) = if let Some(stem) = file.strip_suffix(".a") {
        (stem.strip_prefix("lib").unwrap_or(stem), "static")
    } else if let Some(stem) = file.strip_suffix(".lib") {
        (stem, "static")
    } else if let Some(stem) = file
        .strip_suffix(".so")
        .or_else(|| file.strip_suffix(".dylib"))
    {
        (stem.strip_prefix("lib").unwrap_or(stem), "dylib")
    } else if let Some(stem) = file.strip_suffix(".dll") {
        (stem, "dylib")
    } else {
        panic!("EXT_ENGINE_LINK: {file} is not a static or shared library");
    };
    if let Some(dir) = dir {
        println!("cargo:rustc-link-search=native={}", dir.display());
    }
    println!("cargo:rustc-link-lib={kind}={stem}");
}
