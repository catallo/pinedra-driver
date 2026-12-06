# Contributing

Thank you for helping. Bug reports, fixes, missing GL functions, faster paths and better documentation
are all welcome.

## How changes get in

- Every change, ours included, comes in as a pull request against `main`. A pull request needs the CI to
  pass ("CI result"): the host build and its checks, the ARM build and a secret scan.
- A change that alters what reaches the GPU is tested on a MiSTer before it is merged. Say what you
  tested, on which release of Pinedra GPU, and with which programs.
- Contributions are under the repository's licence (GitHub's terms: what you contribute is under the
  licence of the files you change, the GNU Lesser General Public License, version 3, for Pinedra's own
  files, SDL's zlib licence for the SDL2 patch). There is no contributor agreement to sign.

## Ground rules

- **The packets stay the model's.** The driver is a C port of the driver model in pinedra-gpu
  (`model/pinedra/gl/`), and for the same calls both write the same packets, to the bit.
  `driver/tools/canon_log.py` writes the model's packets as a canonical log to compare with
  `pndreplay --emulate --canon`. A change of behaviour changes the model in pinedra-gpu too.
- **The GPU's limits are the specification's.** What the core can do is in pinedra-gpu's
  `doc/SPEC.md`. Where a GL feature has no hardware behind it, the driver does it on the ARM or says
  so (`sdk/docs/03-opengl.md`), and an extension is announced only when the driver gives what it
  promises.
- **Speed counts.** The driver runs on a Cortex-A9 that also runs the game. Say what a change costs or
  saves, measured with the tools in `driver/tools/` where it touches a hot path.
- **The guide stays true.** A change that a program can see updates `sdk/docs/`.
- **No binaries in Git.** Build outputs stay out.

## Style

C (gnu11), four spaces, lines up to about 120 columns. No floating-point contraction
(`-ffp-contract=off`): the arithmetic is the model's. Comments say what and why in plain English.
