// Finds the installed runtime with pkg-config; no other crate is needed.
use std::process::Command;
fn main() {
    let out = Command::new("pkg-config").args(["--libs", "--atleast-version=0.7", "aios"]).output().expect("pkg-config is missing");
    assert!(out.status.success(), "libaios 0.7 or later is not installed: {}", String::from_utf8_lossy(&out.stderr));
    for word in String::from_utf8(out.stdout).unwrap().split_whitespace() {
        if let Some(dir) = word.strip_prefix("-L") {
            println!("cargo:rustc-link-search=native={dir}");
        } else if let Some(lib) = word.strip_prefix("-l") {
            println!("cargo:rustc-link-lib=dylib={lib}");
        }
    }
}
