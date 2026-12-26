# Scene State - an `update()` function

## Status - NOT STARTED (2026-12-24)

Let a scene remember things between frames, by design instead of by accident:

```c
static float y = 2, vel;

update() {                    // once per tick, before drawing; no GL
  vel = vel - 9.8 / 60;
  y = y + vel / 60;
  if(y < -1.5) {
    y = -1.5;
    vel = -0.8 * vel;
  }
}

display() {                   // draws; what it writes is gone next frame
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  glTranslatef(0, y, 0);
  glutSolidSphere(0.2, 16, 12);
}
```

This is how a GLUT program is usually written, so a sketch carries over to
exported C unchanged. It also makes springs, collisions, trails and small games
possible without solving them in closed form.

## The problem

State already carries over, but what steps it is "something re-evaluated the
program", not "time passed". Measured with `n = n + 1;` in `display()`:

| Event | `t` | `n` |
|---|---|---|
| One tick, playing (blur off or 16x) | +1 tick | +1 |
| One tick, scene never reads `t` | +1 tick | unchanged |
| Any edit, or dragging another slider, while paused | unchanged | +1 |
| Frame stepper **back** | -1 tick | **+1** |
| Reset time | 0 | **+1** |
| `--time 5` | 5 | one evaluation |
| Exported C | | +1 per `display()`, so also per window redraw |

The cause: `repl_refresh_flat_program()` (`src/app/glr_ctrl.c`) runs before the
frame's `repl_copy_predef_values(live_predef_vals)`, so the restore at the end
of the frame puts back values the evaluation has already changed.

**Almost nothing relies on it.** Each of the 157 tracked scenes in
`examples/scenes` and `tests/scenes` was evaluated fresh at one `t`, then again
at that `t` after 90 ticks. All 157 gave the same flat program. The probe set
`t` itself, so it could not see the one exception, found by search:
`whale-particle-system-lit-model.glr` writes `t = 0` to loop its clock.

## Design

### Two sets of values

```
 declared values --reset--> STATE --copy--> working copy --> display()
                              ^                  |              |
            update(), once ---+                  +--> panel,    +--> flat program
            per tick                                  plots
```

- **State** is every program-wide variable plus `A`/`B`/`C`. Only `update()`,
  the variable panel and a declaration's initializer write it.
- **`display()` runs on a copy**, in every scene. Its writes last until the end
  of the frame, which makes "same state and `t`, same picture" true.
- **`t` is the exception.** Assigning it in `display()` acts like dragging the
  `t` slider, so the whale keeps working. `update()` may not assign it.

### `update()`

- An ordinary function definition with a reserved name and no parameters. It
  parses, saves and loads today, so neither the `.glr` format nor
  `doc_order.c` changes. No tracked scene defines one.
- Runs in `glr_ctrl_tick()` straight after `repl_advance_time()`, only while
  time plays. The first frame therefore shows the declared values.
- May use assignments, `if`, `for`, locals and calls. A GL command reached from
  it, directly or through a call, is an error naming the line.
- Calling `update()` by hand is an error: it would step the copy, not the state.
- Reuses `flatten_range()` with a sink that accepts assignments and rejects the
  rest, so loops, scopes, recursion caps and the visit budget match
  `display()`. It adds nothing to the 8192-command budget.
- Notifies through `repl_state_notify_predef_value_changed()` for each variable
  it changed, so a value-only change still takes the rebake path.

### Time travel

State is 80 floats, 320 bytes. Recording it every tick costs about 1.2 MB a
minute, so rewinding is a lookup.

| Action | State |
|---|---|
| Reset time | Declared values, arrays zeroed |
| Step or drag `t` back | Recorded tick |
| Step or drag `t` forward, `--time` | Run `update()` once per tick up to it |
| `t` below 0 | Declared values |
| Edit while running | Kept; a new variable starts at its declared value |
| `--watch` reload | Kept by name, as `t` already is |
| Undo | As now: `t` and the values are restored together |

Index the history by tick number, not by `t`: `t` is a running float sum. Cap it
at 10 minutes (about 12 MB), oldest dropped first. An edit clears it. Going back
past what is recorded re-runs from tick 0 with the current program, so after an
edit, going back and then forward can end up somewhere new.

### Motion blur and replay

Neither runs `update()`. Blur samples keep the frame's state, so blur only
smears motion driven by `t`. Replay already pauses time.

### Usage markers

`src/repl/variable_usage.c` works out which rows a variable reaches, for the
code panel's markers. It models today's carry-over: `frame_start` takes in
whatever `display()` leaves behind, repeated until nothing changes. That has to
change with the rest:

- **Phase 1:** `display()` no longer feeds itself. Only a write to `t` does.
- **Phase 2:** what `update()` leaves behind feeds `display()` and the next
  `update()`. Nothing calls `update()`, and the pass skips uncalled functions,
  so it has to start a walk there itself or those rows get no markers.

### Exported C

```c
void tick(int value) {
  t += 0.01667f;
  update();
  ...
}
```

- With an `update()`, export the *declared* values and `t = 0`, not the live
  snapshot. The program then starts at the beginning and re-imports as the same
  scene.
- If `display()` writes a program-wide variable, wrap it in the
  `save_repl_vars()` / `restore_repl_vars()` pair that multipass export already
  emits. That pair skips `A`/`B`/`C`, so it has to grow to cover them.

## Decisions to confirm

1. **`display()` stops carrying values over in every scene**, not only those
   with an `update()`. *Recommended.* Two rules would be harder to explain than
   one, and only personal scenes that count in `display()` would change.
2. **Dragging a variable that `update()` writes changes the state only.** Today
   releasing the slider also rewrites the initializer, which mid-run would
   overwrite the starting value. *Recommended:* rewrite it only at `t = 0`.
3. **No `init()`.** Declarations cover variables. Arrays need a guard:
   `if(!ready) { ...; ready = 1; }`. *Recommended:* leave it out until that
   proves annoying.
4. **`update()` takes one of the 10 function slots.** Any named function does,
   which is why it already parses, saves and loads. A slot of its own would be
   the first without a `funcN` name, and the parser reads that number as one
   digit. The cost is nine helpers instead of ten: two shipped scenes
   (`lantern-festival.glr`, `jellyfish-gldepthmask-translucency.glr`) already
   use nine, so an `update()` would fill them. *Recommended:* use an ordinary
   slot, and raise the limit for every scene if it gets tight.

## Phases

1. **State and working copy.** Take the copy before the refresh, in
   `glr_ctrl.c`. Point blur, replay, undo, scene snapshots and export at state,
   and the panel and plots at the copy. Stop the usage markers feeding
   `display()` back into itself. *Gate:* flat programs identical for all
   tracked scenes, and the whale still loops.
2. **`update()`.** Recognise it, run it per tick, reject GL, reset with time,
   and include it in the usage markers.
   Land with phase 1: on its own, phase 1 only takes away.
3. **Export and import.** *Gate:* the REPL and the compiled C agree on every
   state value after N ticks.
4. **History.** Rewind, step back, `--time`.
5. **Teaching.** One example, one lesson, and new text for "Working without
   state" in `USER_GUIDE.md` and `TUTORIAL.md`.

## Tests

- `n = n + 1` in `update()` gives N after N ticks: with 16x blur, without `t`,
  and unchanged by edits, drags or redraws.
- The same line in `display()` always reads one step.
- Step back 10, forward 10: same state. `--time 5` equals playing for 5 s.
- GL in `update()`, directly or through a call, is refused and names the line.
- `t = 0` in `display()` restarts state with the clock.
- A variable written in `update()` marks the `display()` rows that read it, and
  one written only in `display()` does not mark the rows above that write.

## Risks

- **Phase 1 touches every reader of live values.** Finding them all is the main
  work. Start from the callers of `repl_copy_predef_values()`.
- **Cost.** `update()` runs every tick even if nothing is drawn. Measure it on
  the web build before allowing long loops.
- **Structural use.** State that drives a loop bound or `if` forces a full
  flatten every tick, as `t` does now.
- **Plots.** Right-click plotting reads flat commands, and rows in `update()`
  have none. Either capture them separately or say so in the UI.

## Out of scope

- **Mouse and keyboard input.** It has to be recorded per tick or rewinding
  breaks. Next step after this one.
- **Larger arrays and `return`.** See
  [`repl-capability-gaps.md`](repl-capability-gaps.md) items 4 and 1. Three
  arrays of 16 rule out most particle systems, so item 4 becomes more useful
  after this, and history would then need keyframes.
  [`float-returning-repl-functions.md`](float-returning-repl-functions.md)
  plans its own evaluator that skips GL; build one and share it.
- **A general C interpreter.** Past this point, use the exported C.
