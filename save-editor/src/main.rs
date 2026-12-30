use anyhow::Result;
use clap::Parser;
use ffx_save_editor::cli::{run_cli, Cli};
use ffx_save_editor::gui::run_gui;

fn main() -> Result<()> {
    let cli = Cli::parse();
    if let Some(cmd) = cli.command {
        run_cli(cmd)
    } else {
        run_gui(cli.path)
    }
}
