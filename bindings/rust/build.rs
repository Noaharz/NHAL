//! Baut NHAL mit CMake und linkt die statische Bibliothek samt ihren
//! Plattform-Abhängigkeiten (aus nhal_link.txt). NHAL_MANIFEST wählt die
//! Features; ohne Manifest kommt alles, was die Plattform kann.
use std::env;
use std::fs;
use std::path::PathBuf;
use std::process::Command;

fn run(cmd: &mut Command) {
    let status = cmd.status().expect("cmake nicht gefunden (CMake ≥ 3.21 nötig)");
    assert!(status.success(), "cmake fehlgeschlagen: {:?}", cmd);
}

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap()).join("../..");
    let root = root.canonicalize().expect("NHAL-Wurzel nicht gefunden");
    /* Windows: canonicalize() liefert \\?\-Pfade, die MSVC nicht versteht. */
    let root = match root.to_str().and_then(|p| p.strip_prefix(r"\\?\")) {
        Some(plain) => PathBuf::from(plain),
        None => root,
    };
    let out = PathBuf::from(env::var("OUT_DIR").unwrap()).join("nhal-build");

    let mut configure = Command::new("cmake");
    configure.arg("-S").arg(&root).arg("-B").arg(&out);
    configure.args(["-DNHAL_BUILD_TESTS=OFF", "-DCMAKE_BUILD_TYPE=Release"]);
    if let Ok(manifest) = env::var("NHAL_MANIFEST") {
        configure.arg(format!("-DNHAL_MANIFEST={manifest}"));
    }
    run(&mut configure);
    run(Command::new("cmake").arg("--build").arg(&out).args(["--config", "Release", "--target", "nhal"]));

    println!("cargo:rustc-link-search=native={}", out.display());
    println!("cargo:rustc-link-search=native={}", out.join("Release").display());
    println!("cargo:rustc-link-lib=static=nhal");
    let links = fs::read_to_string(out.join("nhal_link.txt")).unwrap_or_default();
    for line in links.lines().map(str::trim).filter(|l| !l.is_empty()) {
        if let Some(fw) = line.strip_prefix("-Wl,-framework,") {
            println!("cargo:rustc-link-lib=framework={fw}");
        } else if let Some(lib) = line.strip_prefix("-l") {
            println!("cargo:rustc-link-lib={lib}");
        } else if !line.starts_with('-') {
            println!("cargo:rustc-link-lib={line}");
        } else {
            println!("cargo:rustc-link-arg={line}");
        }
    }
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if target_os == "linux" || target_os == "macos" {
        println!("cargo:rustc-link-lib=pthread");
    }
    if target_os == "macos" {
        println!("cargo:rustc-link-lib=objc"); /* Cocoa- und Metal-Backends sind Objective-C */
    }
    for dir in ["catalog", "include", "core", "backends", "tools/nhalgen", "CMakeLists.txt"] {
        println!("cargo:rerun-if-changed={}", root.join(dir).display());
    }
    println!("cargo:rerun-if-env-changed=NHAL_MANIFEST");
    if let Ok(manifest) = env::var("NHAL_MANIFEST") {
        println!("cargo:rerun-if-changed={manifest}"); /* geänderte Feature-Liste neu bauen */
    }
}
