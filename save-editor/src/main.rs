// On Windows the window comes without a console of its own; commands write to the one they were typed in.
#![cfg_attr(windows, windows_subsystem = "windows")]

use anyhow::Result;
use clap::Parser;
use ffx_save_editor::cli::{run_cli, Cli};
use ffx_save_editor::gui::run_gui;

#[cfg(windows)]
fn use_callers_console() {
    #[link(name = "kernel32")]
    extern "system" {
        fn AttachConsole(process: u32) -> i32;
    }
    const PARENT: u32 = u32::MAX;
    // SAFETY: takes no pointers. It fails without harm if the parent has no console.
    unsafe { AttachConsole(PARENT) };
}

fn main() -> Result<()> {
    #[cfg(windows)]
    use_callers_console();
    let cli = Cli::parse();
    if let Some(cmd) = cli.command {
        run_cli(cmd)
    } else {
        run_gui(cli.path)
    }
}
