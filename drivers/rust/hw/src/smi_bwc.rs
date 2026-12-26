// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 SMI bandwidth votes and resume programming (mtk_iommu/mtk-smi.c).
//! The ioctl tracks votes per file. All scenarios share the same resume
//! registers, and the concurrent profile is supplied independently by userspace.
#![forbid(unsafe_code)]

/// MTK_SMI_BWC_SCEN values from smi_bwc.h, in ABI order.
#[repr(u32)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SmiScenario {
    Normal,
    UiIdle,
    Vpmjc,
    ForceMmdvfs,
    Hdmi,
    Hdmi4k,
    Wfd,
    Venc,
    SwdecVp,
    Vp,
    VpHighFps,
    VpHighResolution,
    Vr,
    VrSlow,
    Vss,
    CamPv,
    CamCp,
    Icfp,
    MmGpu,
}

impl SmiScenario {
    /// Dense ioctl IDs, excluding SMI_BWC_SCEN_CNT.
    pub const ALL: [Self; 19] = [
        Self::Normal,
        Self::UiIdle,
        Self::Vpmjc,
        Self::ForceMmdvfs,
        Self::Hdmi,
        Self::Hdmi4k,
        Self::Wfd,
        Self::Venc,
        Self::SwdecVp,
        Self::Vp,
        Self::VpHighFps,
        Self::VpHighResolution,
        Self::Vr,
        Self::VrSlow,
        Self::Vss,
        Self::CamPv,
        Self::CamCp,
        Self::Icfp,
        Self::MmGpu,
    ];

    /// Reject invalid ioctl arguments before touching either counter.
    pub fn from_id(id: u32) -> Option<Self> {
        Self::ALL.get(id as usize).copied()
    }
}

/// Per-open references. Use with the same tracker until release.
#[derive(Default)]
pub struct Votes {
    refs: [u32; SmiScenario::ALL.len()],
}

/// Shared totals. The caller serializes operations as with bwc_lock.
#[derive(Default)]
pub struct BwcTracker {
    total: [u32; SmiScenario::ALL.len()],
}

/// Reference-count failures leave both sides unchanged.
#[derive(Debug, Eq, PartialEq)]
pub enum VoteError {
    Overflow,
    InconsistentOwner,
}

impl BwcTracker {
    /// A true vote adds one reference. An unmatched off is a no-op for this file.
    pub fn vote(
        &mut self,
        file: &mut Votes,
        scenario: SmiScenario,
        on: bool,
    ) -> Result<(), VoteError> {
        let i = scenario as usize;
        let total = &mut self.total[i];
        let local = &mut file.refs[i];
        if *local > *total {
            return Err(VoteError::InconsistentOwner);
        }
        if on {
            *total = total.checked_add(1).ok_or(VoteError::Overflow)?;
            // local <= previous total, so it cannot overflow either.
            *local += 1;
        } else if *local != 0 {
            *total -= 1;
            *local -= 1;
        }
        Ok(())
    }

    /// Drop all outstanding references for a closing file, exactly once.
    pub fn release(&mut self, file: &mut Votes) -> Result<(), VoteError> {
        // Stage the new totals so a mismatched file cannot partially release.
        let mut remaining = self.total;
        for (total, local) in remaining.iter_mut().zip(file.refs.iter()) {
            *total = total
                .checked_sub(*local)
                .ok_or(VoteError::InconsistentOwner)?;
        }
        self.total = remaining;
        file.refs.fill(0);
        Ok(())
    }

    /// Number of active votes across all open files.
    pub fn count(&self, scenario: SmiScenario) -> u32 {
        self.total[scenario as usize]
    }

    /// Select the first active scenario in caller-supplied priority order.
    /// The kernel ABI assigns no implicit priority to numeric scenario IDs.
    pub fn highest_priority(&self, order: &[SmiScenario]) -> Option<SmiScenario> {
        order.iter().copied().find(|&s| self.count(s) != 0)
    }
}

/// SMI_BUS_SEL routes LARBs 1, 2, 4, 5 and 7 to MMU1. Preserve the
/// boot-display route for the legacy K10A common until native DRM takes over.
pub fn common_write(k10a_display: bool, native_drm: bool) -> Option<(u32, u32)> {
    if k10a_display && !native_drm {
        None
    } else {
        Some((
            0x220,
            (1 << 2) | (1 << 4) | (1 << 8) | (1 << 10) | (1 << 14),
        ))
    }
}

// mtk_smi_larb_mt6893_ostd, truncated at the first zero in each row.
const OSTD: [&[u8]; 21] = [
    &[
        0x2, 0x6, 0x2, 0x2, 0x2, 0x28, 0x18, 0x18, 0x1, 0x1, 0x1, 0x8, 0x8, 0x1, 0x3f,
    ], // 0
    &[
        0x2, 0x6, 0x2, 0x2, 0x2, 0x28, 0x18, 0x18, 0x1, 0x1, 0x1, 0x8, 0x8, 0x1, 0x3f,
    ], // 1
    &[0x5, 0x5, 0x5, 0x5, 0x1, 0x3f],                           // 2
    &[0x5, 0x5, 0x5, 0x5, 0x1, 0x3f],                           // 3
    &[0x28, 0x19, 0xb, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x4, 0x1], // 4
    &[0x1, 0x1, 0x4, 0x1, 0x1, 0x1, 0x1, 0x16],                 // 5
    &[],                                                        // 6
    &[
        0x1, 0x4, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x4, 0x4, 0x1, 0x4, 0x1, 0xa, 0x6, 0x1, 0xa,
        0x6, 0x1, 0x1, 0x1, 0x1, 0x5, 0x3, 0x3, 0x4,
    ], // 7
    &[
        0x1, 0x4, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x4, 0x4, 0x1, 0x4, 0x1, 0xa, 0x6, 0x1, 0xa,
        0x6, 0x1, 0x1, 0x1, 0x1, 0x5, 0x3, 0x3, 0x4,
    ], // 8
    &[
        0x9, 0x7, 0xf, 0x8, 0x1, 0x8, 0x9, 0x3, 0x3, 0x6, 0x7, 0x4, 0x9, 0x3, 0x4, 0xe, 0x1, 0x7,
        0x8, 0x7, 0x7, 0x1, 0x6, 0x2, 0xf, 0x8, 0x1, 0x1, 0x1,
    ], // 9
    &[],                                                        // 10
    &[
        0x9, 0x7, 0xf, 0x8, 0x1, 0x8, 0x9, 0x3, 0x3, 0x6, 0x7, 0x4, 0x9, 0x3, 0x4, 0xe, 0x1, 0x7,
        0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1, 0x1,
    ], // 11
    &[],                                                        // 12
    &[0x2, 0xc, 0xc, 0xe, 0x6, 0x6, 0x6, 0x6, 0x6, 0x12, 0x6, 0x1], // 13
    &[0x2, 0xc, 0xc, 0x28, 0x12, 0x6],                          // 14
    &[0x28, 0x1, 0x2, 0x28, 0x1],                               // 15
    &[
        0x28, 0x14, 0x2, 0xc, 0x18, 0x2, 0x14, 0x14, 0x4, 0x4, 0x4, 0x2, 0x4, 0x2, 0x8, 0x4, 0x4,
    ], // 16
    &[
        0x28, 0x14, 0x2, 0xc, 0x18, 0x2, 0x14, 0x14, 0x4, 0x4, 0x4, 0x2, 0x4, 0x2, 0x8, 0x4, 0x4,
    ], // 17
    &[
        0x28, 0x14, 0x2, 0xc, 0x18, 0x2, 0x14, 0x14, 0x4, 0x4, 0x4, 0x2, 0x4, 0x2, 0x8, 0x4, 0x4,
    ], // 18
    &[0x2, 0x2, 0x4, 0x2],                                      // 19
    &[0x9, 0x9, 0x5, 0x5, 0x1, 0x1],                            // 20
];

/// Register/value pairs for a LARB resume, in hardware order. The first
/// write changes bits 7:4 of CMD_THRT_CON, followed by SW_FLAG and OSTD.
/// Empty OSTD rows still require both initial writes.
pub fn larb_writes(larb: u32, old_throttle: u32) -> Option<impl Iterator<Item = (u32, u32)>> {
    let row = *OSTD.get(larb as usize)?;
    let initial = [(0x24, (old_throttle & !0xf0) | 0x50), (0x40, 1)];
    let ports = row
        .iter()
        .enumerate()
        .map(|(port, &limit)| (0x200 + port as u32 * 4, u32::from(limit)));
    Some(initial.into_iter().chain(ports))
}

/// After OSTD, OR these bits into NONSEC_CON for each enabled MMU port.
pub fn mmu_updates(mmu: u32, banks: &[u8; 32]) -> impl Iterator<Item = (u32, u32)> + '_ {
    banks.iter().enumerate().filter_map(move |(port, &bank)| {
        let select = u32::from(bank & 3) * 0x5500;
        (mmu & (1 << port) != 0).then_some((0x380 + port as u32 * 4, select | 1))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn all_ioctl_ids_and_vote_lifetimes() {
        let mut tracker = BwcTracker::default();
        let mut a = Votes::default();
        let mut b = Votes::default();
        for (id, scenario) in SmiScenario::ALL.into_iter().enumerate() {
            assert_eq!(scenario as usize, id);
            assert_eq!(SmiScenario::from_id(id as u32), Some(scenario));
            tracker.vote(&mut a, scenario, true).unwrap();
            tracker.vote(&mut a, scenario, true).unwrap();
            tracker.vote(&mut b, scenario, false).unwrap();
            assert_eq!(tracker.count(scenario), 2);
            tracker.vote(&mut b, scenario, true).unwrap();
            tracker.vote(&mut a, scenario, false).unwrap();
            assert_eq!(tracker.count(scenario), 2);
        }
        assert_eq!(SmiScenario::from_id(19), None);
        assert_eq!(SmiScenario::from_id(u32::MAX), None);
        tracker.release(&mut a).unwrap();
        tracker.release(&mut a).unwrap();
        for s in SmiScenario::ALL {
            assert_eq!(tracker.count(s), 1);
            tracker.vote(&mut b, s, false).unwrap();
            tracker.vote(&mut b, s, false).unwrap();
            assert_eq!(tracker.count(s), 0);
        }
    }

    #[test]
    fn overflow_and_inconsistent_release_are_atomic() {
        let mut tracker = BwcTracker::default();
        let mut file = Votes::default();
        tracker.total[0] = u32::MAX;
        assert_eq!(
            tracker.vote(&mut file, SmiScenario::Normal, true),
            Err(VoteError::Overflow)
        );
        assert_eq!(file.refs[0], 0);
        assert_eq!(tracker.total[0], u32::MAX);
        file.refs[0] = 1;
        file.refs[18] = 1;
        assert_eq!(
            tracker.release(&mut file),
            Err(VoteError::InconsistentOwner)
        );
        assert_eq!(tracker.total[0], u32::MAX);
        assert_eq!(file.refs[0], 1);
    }

    #[test]
    fn priority_is_explicit_and_does_not_consume_votes() {
        let mut tracker = BwcTracker::default();
        let mut file = Votes::default();
        assert_eq!(tracker.highest_priority(&SmiScenario::ALL), None);
        for s in SmiScenario::ALL {
            tracker.vote(&mut file, s, true).unwrap();
        }
        for s in SmiScenario::ALL {
            assert_eq!(tracker.highest_priority(&SmiScenario::ALL), Some(s));
            assert_eq!(
                tracker.highest_priority(&[SmiScenario::MmGpu, s]),
                Some(SmiScenario::MmGpu)
            );
            tracker.vote(&mut file, s, false).unwrap();
        }
        assert_eq!(tracker.highest_priority(&SmiScenario::ALL), None);
    }

    #[test]
    fn common_preserves_legacy_display_only() {
        for display in [false, true] {
            for native in [false, true] {
                let expected = if display && !native {
                    None
                } else {
                    Some((0x220, 0x4514))
                };
                assert_eq!(common_write(display, native), expected);
            }
        }
    }

    #[test]
    fn all_larb_rows_and_port_offsets() {
        let display: &[u32] = &[2, 6, 2, 2, 2, 40, 24, 24, 1, 1, 1, 8, 8, 1, 63];
        let video: &[u32] = &[
            1, 4, 1, 1, 1, 1, 1, 1, 1, 4, 4, 1, 4, 1, 10, 6, 1, 10, 6, 1, 1, 1, 1, 5, 3, 3, 4,
        ];
        let camera: &[u32] = &[40, 20, 2, 12, 24, 2, 20, 20, 4, 4, 4, 2, 4, 2, 8, 4, 4];
        let expected: [&[u32]; 21] = [
            display,
            display,
            &[5, 5, 5, 5, 1, 63],
            &[5, 5, 5, 5, 1, 63],
            &[40, 25, 11, 1, 1, 1, 1, 1, 1, 4, 1],
            &[1, 1, 4, 1, 1, 1, 1, 22],
            &[],
            video,
            video,
            &[
                9, 7, 15, 8, 1, 8, 9, 3, 3, 6, 7, 4, 9, 3, 4, 14, 1, 7, 8, 7, 7, 1, 6, 2, 15, 8, 1,
                1, 1,
            ],
            &[],
            &[
                9, 7, 15, 8, 1, 8, 9, 3, 3, 6, 7, 4, 9, 3, 4, 14, 1, 7, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                1, 1,
            ],
            &[],
            &[2, 12, 12, 14, 6, 6, 6, 6, 6, 18, 6, 1],
            &[2, 12, 12, 40, 18, 6],
            &[40, 1, 2, 40, 1],
            camera,
            camera,
            camera,
            &[2, 2, 4, 2],
            &[9, 9, 5, 5, 1, 1],
        ];
        for (id, row) in expected.iter().enumerate() {
            let mut writes = larb_writes(id as u32, 0xabcdefff).unwrap();
            assert_eq!(writes.next(), Some((0x24, 0xabcdef5f)));
            assert_eq!(writes.next(), Some((0x40, 1)));
            for (i, &limit) in row.iter().enumerate() {
                assert_eq!(writes.next(), Some((0x200 + 4 * i as u32, limit)));
            }
            assert_eq!(writes.next(), None);
        }
        assert!(larb_writes(21, 0).is_none());
        assert!(larb_writes(u32::MAX, 0).is_none());
    }

    #[test]
    fn mmu_bank_is_replicated_only_on_selected_ports() {
        let mut banks = [0; 32];
        banks[1] = 1;
        banks[17] = 2;
        banks[31] = 7;
        assert!(mmu_updates(0x8002_0003, &banks).eq([
            (0x380, 1),
            (0x384, 0x5501),
            (0x3c4, 0xaa01),
            (0x3fc, 0xff01)
        ]));
        assert_eq!(mmu_updates(0, &banks).count(), 0);
    }
}
