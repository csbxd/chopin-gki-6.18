//! Borrowed, definite-length DER reader for the low-tag-number types used here.
//! Nested cursors cannot read past their enclosing value.

pub(super) struct Der<'a>(pub &'a [u8]);

impl<'a> Der<'a> {
    pub fn tag(&self) -> Option<u8> {
        self.0.first().copied()
    }

    pub fn finish(self) -> Option<()> {
        self.0.is_empty().then_some(())
    }

    pub fn take(&mut self, tag: u8) -> Option<&'a [u8]> {
        let [actual, first, rest @ ..] = self.0 else {
            return None;
        };
        if *actual != tag || tag == 0 || tag & 0x1f == 0x1f {
            return None;
        }
        let (len, rest) = if *first < 128 {
            (usize::from(*first), rest)
        } else {
            let count = usize::from(first & 0x7f);
            if count == 0 || count > size_of::<usize>() || rest.first() == Some(&0) {
                return None;
            }
            let (bytes, rest) = rest.split_at_checked(count)?;
            let len = bytes.iter().fold(0usize, |n, &b| n << 8 | usize::from(b));
            if len < 128 {
                return None;
            }
            (len, rest)
        };
        let (value, rest) = rest.split_at_checked(len)?;
        self.0 = rest;
        Some(value)
    }

    pub fn child(&mut self, tag: u8) -> Option<Self> {
        self.take(tag).map(Self)
    }

    pub fn only(mut self, tag: u8) -> Option<&'a [u8]> {
        let value = self.take(tag)?;
        self.finish()?;
        Some(value)
    }

    pub fn oid(&mut self) -> Option<&'a [u8]> {
        let oid = self.take(6)?;
        if *oid.last()? >= 128
            || oid.starts_with(&[0x80])
            || oid.windows(2).any(|b| b[0] < 128 && b[1] == 0x80)
        {
            return None;
        }
        Some(oid)
    }

    pub fn serial(&mut self) -> Option<&'a [u8]> {
        match self.take(2)? {
            bytes @ [0, 128..=255, ..] => Some(&bytes[1..]),
            bytes @ [1..=127, ..] => Some(bytes),
            _ => None,
        }
    }

    pub fn algorithm(&mut self) -> Option<&'a [u8]> {
        let bytes = self.take(0x30)?;
        let mut alg = Self(bytes);
        alg.oid()?;
        if let Some(tag) = alg.tag() {
            alg.take(tag)?;
        }
        alg.finish()?;
        Some(bytes)
    }

    // Keep the entire Name TLV. Comparing a rendered CN loses RDNs and string types.
    pub fn name(&mut self) -> Option<&'a [u8]> {
        let start = self.0;
        let mut name = self.child(0x30)?;
        while name.tag().is_some() {
            let mut rdn = name.child(0x31)?;
            rdn.tag()?;
            while rdn.tag().is_some() {
                let mut attr = rdn.child(0x30)?;
                attr.oid()?;
                attr.take(attr.tag()?)?;
                attr.finish()?;
            }
        }
        Some(&start[..start.len() - self.0.len()])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_indefinite_nonminimal_and_truncated_lengths() {
        for input in [
            &[4, 0x80, 0, 0][..],
            &[4, 0x81, 1, 0],
            &[4, 0x82, 0, 128],
            &[4, 0x82, 1],
            &[4, 0x88, 255, 255, 255, 255, 255, 255, 255, 255],
            &[4, 2, 1],
            &[4, 0, 0],
        ] {
            assert!(Der(input).only(4).is_none());
        }
        let mut bytes = vec![4, 0x81, 128];
        bytes.extend([0; 128]);
        assert_eq!(Der(&bytes).only(4).unwrap().len(), 128);
    }

    #[test]
    fn normalizes_only_required_positive_sign_padding() {
        assert_eq!(Der(&[2, 2, 0, 128]).serial(), Some(&[128][..]));
        assert_eq!(Der(&[2, 1, 1]).serial(), Some(&[1][..]));
        for bad in [&[2, 0][..], &[2, 1, 0], &[2, 1, 128], &[2, 2, 0, 1]] {
            assert!(Der(bad).serial().is_none());
        }
    }
}
