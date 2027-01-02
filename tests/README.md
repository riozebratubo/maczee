# Maczee's tests

A CMake project of its own, built with DIL's test framework (`dil/test`; the
guide is DIL's `docs/TESTING.md`). Nothing here is part of the app.

**Written on a PC from Winzee's tests and not yet run on a Mac**: the first
run may need a correction here or there.

## Running them

From Maczee's folder (the DIL checkout is found as the app's is: `-DDIL_ROOT`,
`DIL_ROOT`, or `dil-root.txt`):

```sh
cmake -S tests -B build/tests -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/tests
ctest --test-dir build/tests -L dil --output-on-failure
```

Each test is an executable and a complete runner: `build/tests/fuzzy_test Match/*`
runs one suite, `-functions` lists the tests.

## What is covered

| test | what it checks | code under test |
| --- | --- | --- |
| `saved_order_test` | a saved order of buttons brought up to what is shown after a drag | `src/saved_order.h` |
| `ui_scale_test` | the Size setting's value: kept to a step of 5 within its range, the tens of percent it was once stored in read as percent, a value read back unchanged | `src/ui_scale.h` |
| `split_args_test` | a pin's parameters split into arguments: quotes, backslashes, an empty one | `src/split_args.h` |
| `fuzzy_test` | the apps menu's search: folding without case, accents or width, the kinds of match and their order, a letter the name lacks, a long query | `src/engine/fuzzy.cpp` |

## What to cover next

What Winzee's tests cover and Maczee's code has too, once it is where a test
can reach it (a header that includes nothing of DIL's runtime and reads no
global of the app's, as Winzee's `clock_format.h`, `backup_json.h` and
`backup_summary.h` were cut out of their `.cpp` files):

- **The backup file's reader and writer, and what an import says before it
  is done** (`src/backup.cpp`): Winzee's `backup_json_test` and
  `backup_summary_test`.
- **The clock's patterns** (`src/clock.cpp`): Winzee's `clock_format_test`.
- **maczee.db's lists** (`src/store.cpp`, `src/maczee.qry`): Winzee's
  `store_test`, on a database of the test's own (`:memory:`).
