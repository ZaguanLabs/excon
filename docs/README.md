# Excon

Excon is the working name for a Linux console written in C. The first
target is a Mageia 10 laptop booted into text mode. This directory describes
the proposed implementation. A [headless prototype](../README.md) runs
over SSH. A separate [local display test](display-test.md) exercises
VT switching and recovery. See [progress](progress.md) for the evidence.

## What version 1.0 should feel like

Log in on tty2, start Excon and SSH to the workstation. Open Codex.
Read a long answer, go back several pages, search for a word and return
to the draft. Answer a pending question without changing Codex shortcuts.
Switch to tty1 for a normal Linux console, then return to the same draft.
Close the shell and get a working text console back.

| Key | Expected behaviour |
|---|---|
| Shift+PgUp / PgDn | Browse local history on the primary screen |
| / then Enter | Search while browsing history |
| Esc | Leave search, then leave history and return to live output |
| Shift+Left / Right | Move through Codex questions and back to the draft |
| Alt+Up / Down | Reach the same Codex actions without switching consoles |
| Shift+Enter | Insert a newline in the Codex draft |
| Ctrl+Alt+F1 | Switch to the stock rescue console |

Full-screen applications can keep their own history. In that case use
Ctrl+T in Codex and page through its transcript. Use `codex --no-alt-screen`
when the goal is to keep the conversation in terminal scrollback.

## Reading the plan from a text console

Start with `less docs/implementation-plan.md`. Space advances a page,
`b` goes back and `q` exits.

1. [Implementation plan](implementation-plan.md) defines scope, sequence
   and what ships.
2. [Architecture](architecture.md) assigns responsibility for the keyboard,
   screen, session and recovery to specific C components.
3. [Acceptance tests](acceptance.md) define the evidence needed to release.
