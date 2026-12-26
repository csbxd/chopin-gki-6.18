// SPDX-License-Identifier: GPL-2.0-only
//! IOMMU domain geometry for DMA clients.
pub(crate) use b::iommu_get_domain_for_dev;
use kernel::bindings as b;

layout!(b::iommu_domain, 136, type_: 0, geometry: 40);
layout!(b::iommu_domain_geometry, 24, aperture_start: 0, aperture_end: 8, force_aperture: 16);
