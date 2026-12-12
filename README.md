# xcord

## Usage

Build the project:
```bash
cmake --preset release
cmake --build --preset release
```

The resulting executable will be available at `build/release/main`.

## Commands

`login`, `whoami`, `guilds`, `channels`, `purge`, `archive`, `wizard`,
`logout`. Run `xcord <command> --help` for options.

### Resumable jobs

`purge`, `archive` and `wizard` stream results page by page and save their
progress after every message in `~/.config/xcord/jobs/`. If a run stops for any
reason (Ctrl+C, a closed terminal, a crash, a network outage, a revoked token),
run the same command again and it continues from the last processed message.

- Search pagination uses `min_id`/`max_id` cursors rather than `offset`, so
  there is no result cap and deletions do not shift pages.
- Relative filters such as `--older-than 30d` are converted to a fixed message
  id when the job is created, so a resumed job keeps its original window.
- `--state PATH` chooses the state file, `--restart` discards saved progress
  for the job.
- `archive` writes one full Discord message object per line (JSON Lines). Its
  output file is cut back to the last committed byte on resume, so a crash
  mid-write never leaves partial or duplicate lines.
- `wizard` offers to resume an unfinished run when started again.
- `purge` reopens archived threads to delete messages in them. If Discord refuses
  (a locked thread needs Manage Threads to reopen), that thread's messages are
  counted as skipped and do not count toward the consecutive failure limit.
  Other locked threads under the same channel are then skipped without a request.

### Direct messages

Discord only lists DMs that are open in your sidebar, so a conversation you
closed disappears from `users/@me/channels` even though its messages still
exist. `channels --dm`, `--dm NAME` and `wizard` therefore also list your
friends who have no open DM, marked `dm-closed` (or `(closed)` in the wizard).
Nothing is requested for them until you pick one: the DM is then opened with
the same call the official client makes when you message someone from their
profile, which also puts it back in your sidebar. Each open is paced like any
other request, so selecting many closed DMs takes a while. If your friends
cannot be listed, a warning is printed and only the open DMs are shown.

### Output streams

xcord follows the usual Unix split between results and diagnostics:

- **stdout** carries only a command's result (`guilds`, `channels`, `whoami`)
  and `--help` text, so it is always safe to pipe.
- **stderr** carries everything else: status messages, progress, warnings,
  errors, usage errors and interactive prompts (passphrase, selection menus).
  Errors and warnings are prefixed with the program name, as in
  `xcord: error: not logged in, run `xcord login``.

```bash
xcord guilds | grep -i games        # prompts and status stay on the terminal
xcord purge ... --confirm 2> purge.log   # plain timestamped log to a file
```

### Progress display

When stderr is a terminal, `purge`, `archive` and `wizard` show a live view of
the current target: a progress bar with throughput and ETA, running counters,
and the most recent activity. The total is Discord's match estimate, so the bar
and ETA can shift while a run progresses. Text from Discord is stripped of
control characters before it is printed. When stderr is redirected, plain
timestamped lines are written to it instead, with a progress summary every
minute.

### Safety

- `wizard` only ever matches messages you authored. `purge` does too by
  default; deleting other people's messages (which needs Manage Messages in a
  server) requires `--all-authors` or an explicit `--author`. `purge` only
  previews without `--confirm`.
- Deletion is permanent. The wizard asks for explicit confirmation first.
- Pacing is intentionally slow to stay under rate limits. Press Ctrl+C to pause
  at any time; run the same command again to resume.

### Connection handling

The TLS connection is re-established automatically when it goes stale, is
closed by the peer, or a request times out. Idempotent requests are retried
with backoff, rate limits and search indexing delays are waited out, and Ctrl+C
is honoured even while a request is in flight.

Environment variables:

- `XCORD_TIMEOUT_MS`: per-read inactivity timeout, default 60000.
- `XCORD_RATE_DELAY_MS`, `XCORD_RATE_JITTER_MS`: spacing between requests.
- `XCORD_BUILD_NUMBER`: client build number sent in the super properties
  header.
- `XCORD_LOG_LINES`: number of recent messages shown under the progress bar,
  default 8, `0` hides them.
- `NO_COLOR`: disable colored output.
- `TERM=dumb`: disable colors, the live progress view, the spinner and the
  selection menu; plain lines are written instead.

## Development

### Build Instructions
Debug build:

```bash
cmake --preset debug
cmake --build --preset debug
```

Rebuild:
```bash
cmake --build --preset debug
```

### Sanitizers

Enable AddressSanitizer and UndefinedBehaviorSanitizer:
```bash
cmake --build --preset debug -DENABLE_SANITIZERS=ON
cmake --build --preset debug
```

### Code Formatting
This project uses `clang-format` to enforce a consistent coding style.

Format all files:
```bash
cmake --build --preset debug --target format
```

Check formatting without modifying files:
```bash
cmake --build --preset debug --target format-check
```
