use chopin_handset::{BootloaderControl, read_control, write_control};
use std::{fs, process::Command};

#[test]
fn try_slot_a_mark_successful_and_set_active() {
    let path = std::env::temp_dir().join(format!("chopin-test-misc-{}", std::process::id()));
    fs::File::create_new(&path).unwrap().set_len(4096).unwrap();
    let mut control = BootloaderControl { bytes: [0; 32] };
    control.bytes[..16].copy_from_slice(b"_b\0\0BCAB\x01\x02\0\0\x9e\0\x9f\x01");
    control.mark_successful('b').unwrap();
    write_control(&path, &control).unwrap();
    let run = |args: &[&str]| {
        let output = Command::new(env!("CARGO_BIN_EXE_chopin-handset"))
            .args(args)
            .arg("--misc")
            .arg(&path)
            .output()
            .unwrap();
        assert!(output.status.success(), "{output:?}");
        String::from_utf8(output.stdout).unwrap()
    };
    run(&["try-slot-a"]);
    assert_eq!(
        &read_control(&path).unwrap().bytes[12..16],
        &[0x1f, 0, 0x9e, 1]
    );
    assert_eq!(
        run(&["status"]),
        concat!(
            "active slot: a\n",
            "slot a: priority=15, tries_remaining=1, successful_boot=false, verity_corrupted=false\n",
            "slot b: priority=14, tries_remaining=1, successful_boot=true, verity_corrupted=true\n"
        )
    );
    run(&["mark-successful"]);
    assert_eq!(
        &read_control(&path).unwrap().bytes[12..16],
        &[0x9f, 0, 0x9e, 1]
    );
    run(&["set-active", "b", "--tries", "6"]);
    assert_eq!(
        &read_control(&path).unwrap().bytes[12..16],
        &[0x9e, 0, 0x6f, 1]
    );
    run(&["mark-successful", "--slot", "b"]);
    let saved = read_control(&path).unwrap();
    fs::remove_file(&path).unwrap();
    assert_eq!(&saved.bytes[12..16], &[0x9e, 0, 0xef, 1]);
    assert_eq!(saved.active_slot().unwrap(), 'b');
}
