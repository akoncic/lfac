# EBU loudness conformance signals

This directory is where the EBU Tech 3341 and Tech 3342 test signals go. They are not in
the repository: the set's own readme says the material "may only be used for technical
testing purposes", so `.gitignore` excludes the set's files here.

## Why they are needed

The encoder's loudness test is that `lfacenc`'s measurement path reproduces the published
values for these signals. libebur128 cannot be its own check, so the test uses files whose
answers someone else published.

Without the files, `test_encoder.EbuConformanceSignals` is skipped and says so. With test set
v05 it passes.

## What to do

1. Get the EBU loudness test set. It was published at
   `https://tech.ebu.ch/publications/ebu_loudness_test_set`. Check the address: it has not
   been verified.
2. Unpack the `.wav` files into this directory, keeping their names. Or put them anywhere
   and set `LFAC_EBU_DIR` to that directory.
3. Run the tests.

## The expected values

The table `EBU_EXPECTED` in `tests/gen/test_encoder.py` lists a file-name prefix, a quantity and
a value for each signal. The values are Table 1 of Tech 3341 and the table in section 4 of
Tech 3342.

Signals 9 to 14 of Tech 3341 test momentary and short-term loudness, which LFAC does not
store, so they are not in the table.

To measure one file by hand:

    lfacenc --measure seq-3341-1-16bit.wav
