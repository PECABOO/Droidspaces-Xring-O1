// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Copyright (c) 2024 shadow3aaa@gitbub.com
 *
 * This file is part of frame-analyzer-ebpf.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * Modified for u2604-frametime (2026):
 * - Never auto-install bpf-linker; verify PATH / U2604_BPF_LINKER instead.
 * - Build the vendored sibling frame-analyzer-ebpf crate directly and check
 *   its exit status.
 * - Keep host paths out of the embedded eBPF object when remap flags are set.
 */
use std::{
    env, fs,
    path::{Path, PathBuf},
    process::Command,
};

use anyhow::{Context, Result, bail};

fn main() -> Result<()> {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=../frame-analyzer-ebpf");
    println!("cargo:rerun-if-changed=../frame-analyzer-ebpf-common");
    println!("cargo:rerun-if-env-changed=U2604_BPF_LINKER");

    let bpf_linker = find_bpf_linker()?;
    verify_bpf_linker(&bpf_linker)?;
    build_ebpf(&bpf_linker)?;
    Ok(())
}

/// Locate `bpf-linker` without ever attempting to download or install it.
fn find_bpf_linker() -> Result<PathBuf> {
    if let Some(explicit) = env::var_os("U2604_BPF_LINKER") {
        let explicit = PathBuf::from(explicit);
        if explicit.is_file() {
            return Ok(explicit);
        }
        bail!(
            "U2604_BPF_LINKER is set to `{}`, but that file does not exist. \
             Point U2604_BPF_LINKER at the bpf-linker binary (e.g. `$HOME/.local/bin/bpf-linker`) \
             or leave it unset and put bpf-linker on PATH. This build never auto-installs bpf-linker.",
            explicit.display()
        );
    }

    let path = env::var_os("PATH").unwrap_or_default();
    for dir in env::split_paths(&path) {
        let candidate = dir.join("bpf-linker");
        if candidate.is_file() {
            return Ok(candidate);
        }
    }

    bail!(
        "bpf-linker was not found on PATH. Install it ahead of time \
         (e.g. `cargo install bpf-linker`) or set U2604_BPF_LINKER=/path/to/bpf-linker. \
         This build script intentionally does not run `cargo install bpf-linker`."
    );
}

/// Make sure the located linker actually runs and report its version in the build log.
fn verify_bpf_linker(linker: &Path) -> Result<()> {
    let output = Command::new(linker)
        .arg("--version")
        .output()
        .with_context(|| format!("failed to execute bpf-linker at `{}`", linker.display()))?;
    if !output.status.success() {
        bail!(
            "bpf-linker at `{}` failed with status {} while running `--version`: {}",
            linker.display(),
            output.status,
            String::from_utf8_lossy(&output.stderr).trim()
        );
    }
    let version = String::from_utf8_lossy(&output.stdout);
    println!(
        "cargo:warning=using bpf-linker at {} ({})",
        linker.display(),
        version.trim()
    );
    Ok(())
}

fn build_ebpf(bpf_linker: &Path) -> Result<()> {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR")?);
    let project_path = manifest_dir
        .parent()
        .context("frame-analyzer manifest directory has no parent")?
        .join("frame-analyzer-ebpf");
    if !project_path.join("Cargo.toml").is_file() {
        bail!(
            "vendored frame-analyzer-ebpf crate not found at `{}`",
            project_path.display()
        );
    }

    let out_dir = PathBuf::from(env::var("OUT_DIR")?);
    let target_dir = out_dir.join("ebpf_target");
    fs::create_dir_all(&target_dir)
        .with_context(|| format!("failed to create `{}`", target_dir.display()))?;

    let mut ebpf_args: Vec<String> = vec![
        "build".to_owned(),
        "--target".to_owned(),
        "bpfel-unknown-none".to_owned(),
        "-Z".to_owned(),
        "build-std=core".to_owned(),
        "--target-dir".to_owned(),
        target_dir.to_string_lossy().into_owned(),
    ];
    if !cfg!(debug_assertions) {
        ebpf_args.push("--release".to_owned());
    }

    // Make sure the verified bpf-linker is discoverable by the eBPF rustc/linker even
    // when U2604_BPF_LINKER points outside PATH.
    let mut path_entries = vec![
        bpf_linker
            .parent()
            .context("bpf-linker path has no parent directory")?
            .to_path_buf(),
    ];
    if let Some(existing) = env::var_os("PATH") {
        path_entries.extend(env::split_paths(&existing));
    }
    let linker_path = env::join_paths(path_entries)
        .context("failed to build PATH containing bpf-linker directory")?;

    let cargo = env::var_os("CARGO").unwrap_or_else(|| "cargo".into());
    let status = Command::new(cargo)
        .args(&ebpf_args)
        .env_remove("RUSTUP_TOOLCHAIN")
        .env("PATH", &linker_path)
        .current_dir(&project_path)
        .status()
        .with_context(|| {
            format!(
                "failed to start cargo to build `{}` for bpfel-unknown-none",
                project_path.display()
            )
        })?;
    if !status.success() {
        bail!(
            "building frame-analyzer-ebpf failed with status {status}. \
             Ensure the active toolchain has `rust-src` and that bpf-linker at `{}` is usable.",
            bpf_linker.display()
        );
    }

    let profile_dir = if cfg!(debug_assertions) {
        "debug"
    } else {
        "release"
    };
    let object = target_dir
        .join("bpfel-unknown-none")
        .join(profile_dir)
        .join("frame-analyzer-ebpf");
    if !object.is_file() {
        bail!(
            "eBPF build finished but the expected object `{}` is missing",
            object.display()
        );
    }

    Ok(())
}
