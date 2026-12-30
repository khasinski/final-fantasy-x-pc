//! The window uses the font of the game's Escape menu, which the port keeps as a C array.
use std::{env, fs, path::Path};

fn main() {
    let source = "../port/third_party/ibm_plex_sans.ttf.inc";
    println!("cargo:rerun-if-changed={source}");
    let text = fs::read_to_string(source).expect("the font of the port");
    let body = text.split_once('{').and_then(|(_, rest)| rest.split_once('}')).expect("a C array").0;
    let bytes: Vec<u8> = body
        .split(',')
        .filter_map(|b| b.trim().strip_prefix("0x"))
        .map(|b| u8::from_str_radix(b, 16).expect("a byte"))
        .collect();
    fs::write(Path::new(&env::var("OUT_DIR").unwrap()).join("plex.ttf"), bytes).unwrap();
}
