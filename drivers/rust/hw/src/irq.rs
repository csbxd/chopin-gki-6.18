// SPDX-License-Identifier: GPL-2.0-only
//! MT6893 GICv3 media interrupt routing.
#![forbid(unsafe_code)]

const GICD_TYPER: usize = 4;
const GICD_TYPER_NO1N: u32 = 1 << 25;
const GICD_IROUTER_SPI_MODE_ANY: u64 = 1 << 31;

/// Whether this hardware interrupt supports media load balancing.
pub fn media_spi(id: usize) -> bool {
    matches!(id, 235 | 237 | 283 | 285..=287 | 294 | 296..=298 | 307 | 308 |
             327 | 328 | 340 | 394..=396 | 456 | 457)
}

/// Avoid touching the distributor on forced or restricted affinity updates.
pub fn route(
    id: usize,
    force: bool,
    all: impl FnOnce() -> bool,
    read: impl FnOnce(usize) -> u32,
) -> Option<u64> {
    (!force && media_spi(id) && all() && read(GICD_TYPER) & GICD_TYPER_NO1N == 0)
        .then_some(GICD_IROUTER_SPI_MODE_ANY)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn all_interrupt_ids_and_routing_constraints() {
        let media = [
            235, 237, 283, 285, 286, 287, 294, 296, 297, 298, 307, 308, 327, 328, 340, 394, 395,
            396, 456, 457,
        ];
        for id in (0..=65535).chain([usize::MAX]) {
            let selected = media.contains(&id);
            assert_eq!(media_spi(id), selected);
            for bits in 0..8 {
                let mut reads = 0;
                let result = route(
                    id,
                    bits & 1 != 0,
                    || bits & 2 == 0,
                    |off| {
                        assert_eq!(off, 4);
                        reads += 1;
                        if bits & 4 == 0 {
                            0xfdff_ffff
                        } else {
                            0xffff_ffff
                        }
                    },
                );
                assert_eq!(reads, i32::from(selected && bits & 3 == 0));
                assert_eq!(result, (selected && bits == 0).then_some(0x8000_0000));
            }
        }
    }
}
