### Fixed — `tan-docs-drift` reads Typer 0.29's `<bool>` flags as switches (#3176)

**`scripts/check_tan_docs_surface.py` treats a `<bool>` metavar as an on/off switch that takes no value, in both a verb's `--help` and the global `tan --help`.** Typer 0.29 prints `<bool>` after every flag, so the gate took `--offline` as value-taking and false-failed four `tan validate --offline ...` lines in `docs/cli.md`. `PATH`, `<a|b|c>`, `[...]` and uppercase metavars still take a value, and tests pin both the Typer 0.29 render and the older render that prints no metavar.
