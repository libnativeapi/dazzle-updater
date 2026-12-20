use std::env;
use std::path::PathBuf;

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    // bindings/rust -> core/
    let core_dir = manifest_dir.join("../../core").canonicalize().unwrap();

    println!("cargo:rerun-if-changed={}", core_dir.join("src").display());
    println!(
        "cargo:rerun-if-changed={}",
        core_dir.join("include").display()
    );
    println!(
        "cargo:rerun-if-changed={}",
        core_dir.join("CMakeLists.txt").display()
    );

    let mut config = cmake::Config::new(&core_dir);
    config.define("BUILD_TESTING", "OFF");
    let profile = config.get_profile().to_owned();
    let dst = config.build_target("dazzle_updater").build();

    let lib_dir = dst.join("build").join("src");
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    // Multi-config generators (Visual Studio, Xcode) add a per-profile directory.
    println!(
        "cargo:rustc-link-search=native={}",
        lib_dir.join(profile).display()
    );
    println!("cargo:rustc-link-lib=static=dazzle_updater");

    // Cargo links the static archive directly, so it needs the platform libraries
    // selected by core/src/CMakeLists.txt, including the optional window backend.
    let cache = std::fs::read_to_string(dst.join("build/CMakeCache.txt")).unwrap();
    let ui = cache.contains("DAZZLE_WITH_UPDATER_UI:BOOL=ON");
    match env::var("CARGO_CFG_TARGET_OS").unwrap().as_str() {
        os @ ("macos" | "ios") => {
            if os == "macos" {
                println!("cargo:rustc-link-lib=framework=CoreServices");
                println!("cargo:rustc-link-lib=framework=Security");
                if ui {
                    println!("cargo:rustc-link-lib=framework=AppKit");
                }
            }
            println!("cargo:rustc-link-lib=framework=Foundation");
            println!("cargo:rustc-link-lib=c++");
        }
        "linux" => {
            println!("cargo:rustc-link-lib=stdc++");
            println!("cargo:rustc-link-lib=pthread");
            for prefix in ["LIBCURL", "GTK4"] {
                if prefix == "GTK4" && !ui {
                    continue;
                }
                // pkg_check_modules records the discovered libraries and their paths.
                for (key, flag) in [
                    ("LIBRARY_DIRS", "link-search=native"),
                    ("LIBRARIES", "link-lib"),
                ] {
                    let entry = format!("{prefix}_{key}:INTERNAL=");
                    if let Some(values) = cache.lines().find_map(|line| line.strip_prefix(&entry)) {
                        for value in values.split(';').filter(|v| !v.is_empty()) {
                            println!("cargo:rustc-{flag}={value}");
                        }
                    }
                }
            }
        }
        "android" => {
            println!("cargo:rustc-link-lib=c++_shared");
            println!("cargo:rustc-link-lib=log");
            println!("cargo:rustc-link-lib=android");
        }
        "windows" => {
            for lib in ["kernel32", "winhttp", "version", "shell32"] {
                println!("cargo:rustc-link-lib={lib}");
            }
            if ui && cache.contains("DAZZLE_WINDOWS_WINUI3_AVAILABLE:INTERNAL=ON") {
                for lib in ["windowsapp", "user32", "gdi32"] {
                    println!("cargo:rustc-link-lib={lib}");
                }
            }
        }
        other => println!("cargo:warning=Unsupported target OS: {other}"),
    }
}
