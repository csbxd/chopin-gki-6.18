//! Recovery service entry point. Keep init's socket, environment and `SELinux` domain.
use std::fs::{File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::{fs::FileExt, process::CommandExt};
use std::process::Command;
use std::thread::sleep;
use std::time::Duration;

const MISC: &str = "/dev/block/by-name/misc";
const RECOVERY: &str = "/system/bin/recovery";
const EMPTY: [u8; 2048] = [0; 2048];
const _: () = assert!(EMPTY.len() as u64 == chopin_handset::MISC_OFFSET);

fn menu_only(msg: &[u8; 2048]) -> bool {
    // Accept only canonical, zero-padded messages. Reject even hidden suffixes,
    // stale stage/status data and unknown fields, without parsing options.
    [b"".as_slice(), b"recovery\n", b"recovery\n--show_text\n"]
        .iter()
        .any(|payload| {
            let mut expected = EMPTY;
            expected[..13].copy_from_slice(b"boot-recovery");
            expected[64..64 + payload.len()].copy_from_slice(payload);
            *msg == expected
        })
}

fn consume(file: &File) -> io::Result<bool> {
    let mut msg = EMPTY;
    file.read_exact_at(&mut msg, 0)?;
    if !menu_only(&msg) {
        return Ok(false);
    }
    file.write_all_at(&EMPTY, 0)?;
    file.sync_all()?;
    file.read_exact_at(&mut msg, 0)?;
    if msg != EMPTY {
        return Err(io::Error::other("BCB readback failed"));
    }
    Ok(true)
}

fn run() -> io::Result<()> {
    let mut retries = 100;
    let cleared = loop {
        match OpenOptions::new().read(true).write(true).open(MISC) {
            Ok(file) => break consume(&file)?,
            Err(e) if e.kind() == io::ErrorKind::NotFound && retries > 0 => {
                retries -= 1;
                sleep(Duration::from_millis(50));
            }
            Err(e) => return Err(e),
        }
    };
    let mut recovery = Command::new(RECOVERY);
    if cleared {
        // PixelOS only re-arms boot-recovery if it still sees that command.
        recovery.arg("--show_text");
    }
    if let Ok(mut log) = OpenOptions::new().write(true).open("/dev/kmsg") {
        let _ =
            log.write_all(format!("<6>chopin-recovery: menu BCB consumed={cleared}\n").as_bytes());
    }
    Err(recovery.exec())
}

fn main() -> io::Result<()> {
    // Let init retry on I/O failure. Never hand an unverified clear to the UI.
    run().inspect_err(|e| {
        if let Ok(mut log) = OpenOptions::new().write(true).open("/dev/kmsg") {
            let _ = writeln!(log, "<3>chopin-recovery: {e}");
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn message(payload: &[u8]) -> [u8; 2048] {
        let mut msg = EMPTY;
        msg[..13].copy_from_slice(b"boot-recovery");
        msg[64..64 + payload.len()].copy_from_slice(payload);
        msg
    }

    #[test]
    fn clears_once_without_touching_slots_or_virtual_ab() {
        let path = std::env::temp_dir().join(format!("chopin-bcb-{}", std::process::id()));
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create_new(true)
            .open(&path)
            .unwrap();
        std::fs::remove_file(path).unwrap();
        let mut buffer = [0xa5; 4096];
        file.write_all_at(&buffer, 0).unwrap();
        for payload in ["", "recovery\n", "recovery\n--show_text\n"] {
            file.write_all_at(&message(payload.as_bytes()), 0).unwrap();
            assert!(consume(&file).unwrap());
            assert!(!consume(&file).unwrap());
            file.read_exact_at(&mut buffer, 0).unwrap();
            assert_eq!(buffer[..2048], EMPTY);
            assert_eq!(buffer[2048..], [0xa5; 2048]);
        }
        for arg in [
            "--wipe_data",
            "--wipe_cache",
            "--prompt_and_wipe_data",
            "--update_package=/ota",
            "--sideload",
            "--sideload_auto_reboot",
            "--wipe_ab",
            "--rescue",
            "--unknown",
        ] {
            for prefix in ["recovery\n", "recovery\n--show_text\n", "recovery\n\0"] {
                let msg = message(format!("{prefix}{arg}\n").as_bytes());
                file.write_all_at(&msg, 0).unwrap();
                assert!(!consume(&file).unwrap());
                file.read_exact_at(&mut buffer, 0).unwrap();
                assert_eq!(buffer[..2048], msg);
            }
        }
        file.set_len(100).unwrap();
        assert!(consume(&file).is_err());
        assert_eq!(file.metadata().unwrap().len(), 100);
    }

    #[test]
    fn rejects_foreign_commands_and_noncanonical_padding() {
        assert!(!menu_only(&EMPTY));
        for i in 0..2048 {
            let mut msg = message(b"recovery\n--show_text\n");
            msg[i] ^= 0xff;
            assert!(!menu_only(&msg));
        }
    }
}
