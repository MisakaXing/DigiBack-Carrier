fn main() {
    let h25_fixture = "profiles/calibration/CC001454.bin";
    println!("cargo:rustc-check-cfg=cfg(phaseone_local_h25_fixture)");
    if std::path::Path::new(h25_fixture).is_file() {
        println!("cargo:rerun-if-changed={h25_fixture}");
        println!("cargo:rustc-cfg=phaseone_local_h25_fixture");
    } else {
        println!("cargo:rerun-if-changed=profiles/calibration");
    }
    println!("cargo:rerun-if-changed=native/firewire.c");
    println!("cargo:rerun-if-changed=native/firewire.h");
    println!("cargo:rerun-if-changed=native/leaf_scsi.c");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("linux") {
        cc::Build::new()
            .file("native/firewire.c")
            .file("native/leaf_scsi.c")
            .flag("-std=c11")
            .warnings(true)
            .compile("p1firewire");
    }
}
