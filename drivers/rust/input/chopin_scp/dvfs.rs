// SPDX-License-Identifier: GPL-2.0-only
//! AP owns ULPOSC2 only while LK still holds SCP in reset.
use super::*;
use hw_traits::{HwError, HwResult, Regmap};
use ipi::Syscon;
use wire::DvfsStep;

#[allow(improper_ctypes)]
unsafe extern "C" {
    fn syscon_regmap_lookup_by_compatible(compatible: *const c_char) -> *mut b::regmap;
}

fn syscon(board: &CStr, generic: &CStr) -> HwResult<Syscon> {
    let lookup =
        |name: &CStr| checked(unsafe { syscon_regmap_lookup_by_compatible(name.as_ptr()) });
    lookup(board)
        .or_else(|_| lookup(generic))
        .map(Syscon)
        .map_err(HwError::Errno)
}

const MISC: u32 = 0x140;
const DBG: u32 = 0x17c;
const CAL: u32 = 0x220;

fn wait_clear(top: &mut Syscon, mask: u32) -> HwResult<bool> {
    for i in 0..=30 {
        if top.read(CAL)? & mask == 0 {
            return Ok(i == 0);
        }
        if i != 30 {
            sleep(10, 20);
        }
    }
    Err(HwError::Timeout)
}

fn measure(top: &mut Syscon) -> HwResult<u32> {
    wait_clear(top, 0x1000)?;
    let dbg = top.read(DBG)?;
    let misc = top.read(MISC)?;
    let result = (|| {
        top.write(DBG, (dbg & 0xffc0_fffc) | (36 << 16))?;
        top.write(MISC, (misc & 0x00ff_ffff) | (3 << 24))?;
        top.write(CAL, 0x1000)?;
        top.write(CAL, 0x1010)?;
        if wait_clear(top, 0x10)? {
            top.write(CAL, 0)?;
            top.write(CAL, 0x1000)?;
            top.write(CAL, 0x1010)?;
            wait_clear(top, 0x10)?;
        }
        let khz = wire::abist_khz(top.read(0x224)?);
        if khz == 0 {
            Err(HwError::Io)
        } else {
            Ok(khz)
        }
    })();
    // Attempt all restores even on a bus fault or timeout.
    top.write(DBG, dbg)
        .and(top.write(MISC, misc))
        .and(top.write(CAL, 0))
        .and(result)
}

impl State {
    fn oscillator(&self, on: bool) {
        let clk = self.clk;
        if on {
            clk.write(4, clk.read(4) | 2);
            clk.write(0x6c, clk.read(0x6c) & !(1 << 5));
            sleep(150, 180);
            clk.write(0x5c, clk.read(0x5c) | 2);
        } else {
            clk.write(0x5c, clk.read(0x5c) & !2);
            sleep(50, 80);
            clk.write(0x6c, clk.read(0x6c) | (1 << 5));
        }
        sleep(50, 80);
    }

    pub(super) fn calibrate_ulposc(&mut self) -> HwResult {
        let mut top = syscon(c"xiaomi,chopin-audio-mux", c"mediatek,topckgen")?;
        let mut pll = syscon(c"xiaomi,chopin-audio-plls", c"mediatek,apmixed")?;
        let mut table = [(0, 0); 3];
        self.oscillator(false);
        for (slot, (mhz, con0, con1)) in table.iter_mut().zip(wire::ULPOSC) {
            pll.write(0x2c0, con0)?;
            pll.write(0x2c4, con1)?;
            pll.write(0x2c8, 0x43)?;
            self.oscillator(true);
            let trim = wire::calibrate(mhz, |code| {
                pll.update_bits(0x2c0, 0x7f, u32::from(code))?;
                sleep(50, 80);
                measure(&mut top)
            });
            self.oscillator(false);
            *slot = (mhz, trim?);
        }
        self.calibration = table;
        Ok(())
    }

    pub(super) fn sync_ulposc(&mut self) -> Res {
        if self.calibration.iter().any(|&(_, trim)| trim == 0) {
            return Ok(());
        }
        for (mhz, trim) in self.calibration {
            self.m1.send(2, &wire::sleep_frame(mhz, trim))?;
            let end = deadline(500);
            while self.m1.rx.read(0) & wire::SLEEP_ACK == 0 {
                if expired(end) {
                    return Err(ETIMEDOUT);
                }
                sleep(100, 200);
            }
            self.m1.rx.write(0, wire::SLEEP_ACK);
            wire::clear_spm(&mut self.cfg).map_err(|e| e.to_errno())?;
        }
        if (self.clk.read(0) >> 8) & 0xc == 0 {
            return Err(EREMOTEIO);
        }
        self.dvfs_ready = true;
        self.request_freq(196)
    }

    fn freq_step(&mut self, target: u32) -> Res<DvfsStep> {
        // Sample TX first. A busy-to-idle edge must be followed by a fresh
        // CURRENT_FREQ read before we can drop the SPM vote.
        let busy = self.m1.tx.read(0) & 2 != 0;
        wire::dvfs_step(
            target,
            self.core0.read(0x50),
            self.core0.read(0x4c),
            self.cfg.read(0x20),
            busy,
        )
        .map_err(|err| {
            if err == HwError::Again {
                self.request_reset();
            }
            err.to_errno()
        })
    }

    fn request_freq(&mut self, target: u32) -> Res {
        if !self.awake {
            return Err(EAGAIN);
        }
        if self.freq_step(target)? == DvfsStep::Settled {
            return Ok(());
        }
        wire::with_resource_clock(7, platform::scp_resource, || {
            let end = deadline(100);
            loop {
                match self.freq_step(target)? {
                    DvfsStep::Settled => return Ok(()),
                    DvfsStep::SetVoltage(level) => {
                        // Also finishes a downshift that crossed the deadline.
                        self.cfg.write(0x20, level);
                        return if self.freq_step(target)? == DvfsStep::Settled {
                            Ok(())
                        } else {
                            Err(EAGAIN)
                        };
                    }
                    _ if expired(end) => return Err(ETIMEDOUT),
                    DvfsStep::InitExpected => {
                        self.core0.write(0x4c, target);
                        continue;
                    }
                    DvfsStep::Switch { before } => {
                        if let Some(level) = before {
                            self.cfg.write(0x20, level);
                        }
                        self.core0.write(0x4c, target);
                        self.m1.send(1, &target.to_le_bytes())?;
                    }
                    DvfsStep::Wait => {}
                }
                sleep(2000, 2100);
            }
        })
    }

    pub(super) fn update_freq(&mut self, target: u32) -> Res {
        if !self.dvfs_ready || self.freq_step(target)? == DvfsStep::Settled {
            return Ok(());
        }
        self.transaction(|s| s.request_freq(target))
    }
}
