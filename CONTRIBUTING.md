# Contributing

1. Fork the repository and create a branch.
2. Make your change; see the files in [README.md](README.md#in-this-repository).
3. Check that it builds, without changing your system, in the shell of
   [Working on Praxis](README.md#working-on-praxis):
   ```bash
   blue build-os
   blue build-home
   blue test
   ```
4. Open a pull request that describes the change and how you tested it.

## Style

- Follow the Guix coding style: 2-space indentation, `;` comments at the end of
  a line, `;;` comments on their own line.
- Prefer services and records from Guix or nonguix over custom code.
- Comment only what the code cannot say.

## Reporting issues

Include your hardware (CPU, GPU, disk), the output of `guix describe`, and the
full error from `guix system` or `guix home`.

## License

Contributions are licensed under GPL-3.0-or-later.
