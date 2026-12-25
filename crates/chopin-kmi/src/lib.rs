//! Kernel module inspection, KMI auditing, and dependency ordering.

pub mod audit;
pub mod depgraph;
pub mod elf;
pub mod sha256;
pub mod symvers;

pub use elf::{Module, parse_module, parse_module_file};
pub use symvers::{Symvers, parse_kmi_list, parse_symvers};

mod render;

#[cfg(test)]
mod tests;
