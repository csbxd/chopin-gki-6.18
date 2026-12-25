use std::path::PathBuf;
fn main() {
    if let Err(e) = run() {
        eprintln!("{e}");
        std::process::exit(2);
    }
}
fn run() -> Result<(), String> {
    let mut a = std::env::args().skip(1);
    let cmd = a
        .next()
        .ok_or("expected status, try-slot-a, set-active, or mark-successful")?;
    let mut path = PathBuf::from("/dev/block/by-name/misc");
    let mut slot = 'a';
    let mut tries = if cmd == "try-slot-a" { 1 } else { 7 };
    let mut slot_set = false;
    while let Some(x) = a.next() {
        match x.as_str() {
            "--misc" => path = PathBuf::from(a.next().ok_or("missing --misc path")?),
            "--tries" => {
                tries = a
                    .next()
                    .ok_or("missing tries")?
                    .parse()
                    .map_err(|_| "invalid tries")?;
            }
            "--slot" => {
                slot = a
                    .next()
                    .ok_or("missing slot")?
                    .parse()
                    .map_err(|_| "invalid slot")?;
                slot_set = true;
            }
            "a" | "b" => {
                slot = x.chars().next().unwrap();
                slot_set = true;
            }
            _ => return Err(format!("unknown argument {x}")),
        }
    }
    let mut c = chopin_handset::read_control(&path)?;
    match cmd.as_str() {
        "status" => {
            println!("active slot: {}", c.active_slot()?);
            for name in ['a', 'b'] {
                let slot = c.slot_metadata(name)?;
                println!(
                    "slot {name}: priority={}, tries_remaining={}, successful_boot={}, verity_corrupted={}",
                    slot.priority,
                    slot.tries_remaining,
                    slot.successful_boot,
                    slot.verity_corrupted
                );
            }
        }
        "try-slot-a" => {
            c.set_active('a', tries)?;
            chopin_handset::write_control(&path, &c)?;
        }
        "set-active" => {
            if !slot_set {
                return Err("missing slot".into());
            }
            c.set_active(slot, tries)?;
            chopin_handset::write_control(&path, &c)?;
        }
        "mark-successful" => {
            if !slot_set {
                slot = c.active_slot()?;
            }
            c.mark_successful(slot)?;
            chopin_handset::write_control(&path, &c)?;
        }
        _ => return Err("unknown subcommand".into()),
    }
    Ok(())
}
