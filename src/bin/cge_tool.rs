//! `cge-tool build <project-dir> [-o data.cgp]`: converts a CGE project's assets and scenes into a
//! `data.cgp` pack (doc/spec_CGE.md §11, §13.1). The same library is used by the editor.

use std::path::PathBuf;
use std::process::ExitCode;

use cpt32::cge::{game, project};

fn usage() -> ExitCode {
    eprintln!(
        "usage: cge-tool build <project-dir> [-o <out.cgp>]   assets only (default: <project-dir>/build/data.cgp)\n       cge-tool build-game <project-dir>              game.wax and the Foundation disk\n       cge-tool run <project-dir>                     build-game, then start cpt32"
    );
    ExitCode::from(2)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("build") => {}
        Some(command @ ("build-game" | "run")) if args.len() == 2 => return game_command(command == "run", &args[1]),
        _ => return usage(),
    }
    let mut dir: Option<PathBuf> = None;
    let mut out: Option<PathBuf> = None;
    let mut it = args[1..].iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "-o" => match it.next() {
                Some(p) => out = Some(PathBuf::from(p)),
                None => return usage(),
            },
            _ if dir.is_none() => dir = Some(PathBuf::from(a)),
            _ => return usage(),
        }
    }
    let Some(dir) = dir else { return usage() };
    let out = out.unwrap_or_else(|| dir.join("build").join("data.cgp"));
    match project::build(&dir) {
        Ok(built) => {
            for line in &built.report {
                println!("{line}");
            }
            if let Some(parent) = out.parent() {
                if let Err(e) = std::fs::create_dir_all(parent) {
                    eprintln!("cge-tool: {}: {e}", parent.display());
                    return ExitCode::from(1);
                }
            }
            if let Err(e) = std::fs::write(&out, &built.pack) {
                eprintln!("cge-tool: {}: {e}", out.display());
                return ExitCode::from(1);
            }
            println!("wrote {} ({} bytes)", out.display(), built.pack.len());
            ExitCode::SUCCESS
        }
        Err(e) => {
            eprintln!("cge-tool: {e}");
            ExitCode::from(1)
        }
    }
}

fn game_command(run: bool, dir: &str) -> ExitCode {
    let dir = PathBuf::from(dir);
    let options = game::Options::from_env();
    let mut log = |line: &str| println!("{line}");
    let result = game::build_game(&dir, &options, &mut log).and_then(|built| {
        if !run {
            return Ok(());
        }
        let mut child = game::launch(&dir, &built, &options, &mut log)?;
        child.wait().map(drop).map_err(|e| format!("cpt32: {e}"))
    });
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("cge-tool: {e}");
            ExitCode::from(1)
        }
    }
}
