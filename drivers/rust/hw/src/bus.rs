// SPDX-License-Identifier: GPL-2.0-only
//! Provider publication, synchronous dispatch and asynchronous acquisition.
#![forbid(unsafe_code)]

use crate::hw_traits::{HwError, HwResult};

/// Last panel notification. None means DRM has not published a state.
#[derive(Default)]
pub struct PanelState {
    /// Monotonic serial, including repeated ON events.
    pub generation: u64,
    /// Last requested power state.
    pub on: Option<bool>,
}
impl PanelState {
    /// Called under the registration mutex.
    pub fn record(&mut self, on: bool) {
        self.generation = self.generation.wrapping_add(1);
        self.on = Some(on);
    }
}

/// The shell holds the write lock for updates and a shared lock through
/// dispatch or acquisition. Identity is the provider's immutable table.
pub struct Slot<T>(Option<T>);

impl<T: Copy + Eq> Slot<T> {
    /// An unpublished service.
    pub const EMPTY: Self = Self(None);

    /// Publish exactly one provider, or remove that same provider.
    pub fn update(&mut self, provider: T, register: bool) -> HwResult {
        if register {
            if self.0.is_some() {
                return Err(HwError::Busy);
            }
            self.0 = Some(provider);
        } else {
            if self.0 != Some(provider) {
                return Err(HwError::Errno(-2)); // ENOENT
            }
            self.0 = None;
        }
        Ok(())
    }

    /// Run a callback while the caller holds the read lock.
    pub fn dispatch<R>(&self, absent: R, call: impl FnOnce(T) -> R) -> R {
        self.0.map_or(absent, call)
    }

    /// An asynchronous user needs a real owner reference before unlocking.
    /// Unpublishing must not invalidate references already handed out.
    pub fn acquire(&self, try_get: impl FnOnce(T) -> bool) -> Option<T> {
        self.0.filter(|&owner| try_get(owner))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::cell::Cell;

    #[test]
    fn exclusive_publication_and_identity_checked_removal() {
        let mut slot = Slot::EMPTY;
        assert_eq!(slot.dispatch(-19, |_| 1), -19);
        slot.update(4, true).unwrap();
        for id in [4, 5] {
            assert_eq!(slot.update(id, true), Err(HwError::Busy));
        }
        assert_eq!(slot.update(5, false), Err(HwError::Errno(-2)));
        assert_eq!(slot.dispatch(0, |id| id * 2), 8);
        slot.update(4, false).unwrap();
        assert!(!slot.dispatch(false, |_| true));
        assert_eq!(slot.update(4, false), Err(HwError::Errno(-2)));
    }

    #[test]
    fn references_follow_the_original_provider() {
        let mut slot = Slot::EMPTY;
        let refs = [Cell::new(0), Cell::new(0)];
        let pin = |i: usize| {
            refs[i].set(refs[i].get() + 1);
            true
        };
        assert_eq!(slot.acquire(pin), None);
        slot.update(0, true).unwrap();
        assert_eq!(slot.acquire(|_| false), None);
        let old = slot.acquire(pin).unwrap();
        slot.update(0, false).unwrap();
        slot.update(1, true).unwrap();
        let new = slot.acquire(pin).unwrap();
        refs[old].set(refs[old].get() - 1);
        assert_eq!(refs[0].get(), 0);
        assert_eq!(refs[new].get(), 1);
    }
}
