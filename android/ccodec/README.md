# Chopin Android Codec2 Compatibility Module

- `frameworks_av.patch`: Android 17 `frameworks/av` CCodec fix (prevents empty work crash and bounds surface-detached output buffer accumulation).
- `pool.S`: 172-byte MTK `libcodec2_mtk_vdec.so` lock-ordering adaptation eliminating `BM not Ready` races during pool reconfiguration.
- Build patch slices with Rust tooling: `cargo run -p chopin-ccodec-tool -- assemble android/ccodec/pool.S <out_dir>`.
- `post-fs-data.sh` gates bind-mounting strictly on exact cryptographic SHA-256 verification of the target binaries (no artificial slot or SDK locks).
