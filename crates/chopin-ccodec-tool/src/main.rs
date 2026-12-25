use chopin_ccodec_tool::{apply_patch_bytes, assemble_pool, verify_patched_bytes, write_patch_dir};
use std::fs;
use std::path::Path;

fn main() {
    if let Err(error) = run() {
        eprintln!("{error}");
        std::process::exit(2);
    }
}

fn run() -> Result<(), String> {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    match args.as_slice() {
        [cmd, source, dir] if cmd == "assemble" => {
            write_patch_dir(&assemble_pool(Path::new(source))?, Path::new(dir))
        }
        [cmd, source, input, output] if cmd == "apply" => {
            let sections = assemble_pool(Path::new(source))?;
            let bytes = fs::read(input).map_err(|err| format!("{}: {err}", Path::new(input).display()))?;
            fs::write(output, apply_patch_bytes(&sections, &bytes)?)
                .map_err(|err| format!("{}: {err}", Path::new(output).display()))
        }
        [cmd, source, patched] if cmd == "verify" => {
            let sections = assemble_pool(Path::new(source))?;
            let bytes = fs::read(patched).map_err(|err| format!("{}: {err}", Path::new(patched).display()))?;
            verify_patched_bytes(&sections, &bytes)
        }
        _ => Err("usage: chopin-ccodec-tool assemble <pool.S> <out_dir> | apply <pool.S> <input_so> <output_so> | verify <pool.S> <patched_so>".into()),
    }
}
