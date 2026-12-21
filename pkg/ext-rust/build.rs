//! Links the engine's C library for the pledge features, from EXT_ENGINE_LIB_DIR when set. A build
//! without them (the addon SDK alone) links nothing and needs no C toolchain.
fn main() {
    println!("cargo:rerun-if-env-changed=EXT_ENGINE_LIB_DIR");
    let feature = |name: &str| std::env::var_os(format!("CARGO_FEATURE_{name}")).is_some();
    let library = if feature("PLEDGE") {
        "ext_pledge_host"
    } else if feature("PLEDGE_GUEST") {
        "ext_pledge_guest"
    } else {
        return;
    };
    if let Ok(path) = std::env::var("EXT_ENGINE_LIB_DIR") {
        println!("cargo:rustc-link-search=native={path}");
    }
    if feature("PLEDGE_SHARED") {
        println!("cargo:rustc-link-lib=dylib={library}");
    } else {
        println!("cargo:rustc-link-lib=static={library}_static");
        if std::env::var("CARGO_CFG_TARGET_FAMILY").as_deref() == Ok("unix") {
            if library == "ext_pledge_host" {
                println!("cargo:rustc-link-lib=pthread");
                // The shared-library backend loads guests with dlopen, which older glibc keeps in libdl.
                if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("linux") {
                    println!("cargo:rustc-link-lib=dl");
                }
            }
            println!("cargo:rustc-link-lib=m");
        }
    }
}
