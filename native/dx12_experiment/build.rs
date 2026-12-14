use std::{env, fs, path::PathBuf, process::Command};

fn main() {
    println!("cargo:rerun-if-changed=direct_storage.cpp");
    println!("cargo:rerun-if-changed=scratch_checksum.hlsl");
    println!("cargo:rerun-if-env-changed=LEAFLET_DSTORAGE_SDK");
    println!("cargo:rustc-check-cfg=cfg(leaflet_direct_storage)");
    println!("cargo:rerun-if-changed=tiles.hlsl");
    println!("cargo:rerun-if-env-changed=LEAFLET_DXC");
    let compiler = env::var_os("LEAFLET_DXC").map(PathBuf::from).unwrap_or_else(|| {
        let sdk = env::var_os("ProgramFiles(x86)").expect("Windows SDK location");
        let directory = PathBuf::from(sdk).join("Windows Kits/10/bin");
        fs::read_dir(directory)
            .expect("install the Windows SDK or set LEAFLET_DXC")
            .filter_map(Result::ok)
            .map(|entry| entry.path().join("x64/dxc.exe"))
            .filter(|path| path.is_file())
            .max()
            .expect("Windows SDK DXC executable")
    });
    let output = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    if let Some(sdk) = env::var_os("LEAFLET_DSTORAGE_SDK") {
        let include = PathBuf::from(sdk).join("native/include");
        let object = output.join("direct_storage.obj");
        let status = Command::new("cl.exe")
            .args(["/nologo", "/std:c++17", "/EHsc", "/O2", "/MD", "/c"])
            .arg(format!("/I{}", include.display()))
            .arg(format!("/Fo{}", object.display()))
            .arg("direct_storage.cpp")
            .status().expect("run the MSVC compiler for DirectStorage");
        assert!(status.success(), "DirectStorage bridge compilation failed");
        println!("cargo:rustc-cdylib-link-arg={}", object.display());
        println!("cargo:rustc-cfg=leaflet_direct_storage");
    }
    println!("cargo:rerun-if-changed=ink.hlsl");
    for (source, entry, profile) in [
        ("tiles.hlsl", "Signature", "rootsig_1_0"),
        ("tiles.hlsl", "InitDispatch", "cs_6_0"),
        ("tiles.hlsl", "BinCountTiles", "cs_6_0"),
        ("tiles.hlsl", "BinFillTiles", "cs_6_0"),
        ("tiles.hlsl", "DrawTiles", "cs_6_0"),
        ("tiles.hlsl", "DrawScanlines", "cs_6_0"),
        ("tiles.hlsl", "DrawAdvancedTiles", "cs_6_0"),
        ("tiles.hlsl", "DrawInkTiles", "cs_6_0"),
        ("scratch_checksum.hlsl", "ScratchSignature", "rootsig_1_0"),
        ("scratch_checksum.hlsl", "ScratchChecksum", "cs_6_0"),
    ] {
        let status = Command::new(&compiler)
            .args(["-E", entry, "-T", profile, "-O3", "-Fo"])
            .arg(output.join(format!("{entry}.bin")))
            .arg(source)
            .status()
            .expect("run the Windows SDK shader compiler");
        assert!(status.success(), "DXC failed to compile {entry}");
    }
}
