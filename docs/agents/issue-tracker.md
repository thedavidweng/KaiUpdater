# Issue tracker: GitHub

Issues and workstreams for this repo live in GitHub Issues (`thedavidweng/KaiUpdater`, managed via `gh`).

## Conventions

- Create issues with `gh issue create --title "..." --body "..."`.
- Express dependencies using GitHub native blocking edges (`gh issue edit <child> --add-blocked-by <blocker>` or `Blocked by: #N` fallback) and milestone assignment (`v0.1.0`, `v0.2.0`, `v1.0.0`).
- Every issue must include independently verifiable acceptance criteria separating host-test verification, container cross-build audit, and physical Switch 2 hardware checks.
