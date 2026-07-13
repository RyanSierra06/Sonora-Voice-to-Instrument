# Third-party modules

## Vendored (committed directly, no `.git` metadata)

These libraries are vendored as plain files so a fresh clone builds with no
extra fetches. To upgrade one, replace its directory with a new checkout of
the upstream repo and delete the inner `.git` before committing.

| Directory | Upstream | Pinned commit | License |
|---|---|---|---|
| `signalsmith-dsp/` | https://github.com/Signalsmith-Audio/dsp | `2d20161915e733f117545c6be8cd3275a739a1e3` | MIT |
| `signalsmith-stretch/` | https://github.com/Signalsmith-Audio/signalsmith-stretch | `57b93f4e9206a089a45387eaa39bdc9f310d3308` | MIT |
| `signalsmith-stretch/signalsmith-linear/` | https://github.com/Signalsmith-Audio/linear | `5668673560146a9cfe38c25315071e3fd68c8317` | MIT |
| `signalsmith-stretch/cmd/util/` | https://github.com/geraintluff/util | `aeb4e31077a453566b58fff1c7e7e998ac824157` | MIT |

Note: `signalsmith-linear` is required by `signalsmith-stretch.h` but is not
declared as a submodule upstream — it must be present at that nested path.

## Cloned on demand (gitignored)

| Directory | Upstream | Version |
|---|---|---|
| `juce/` | https://github.com/juce-framework/JUCE | tag `8.0.12` |

`scripts/run.sh`, `scripts/build.sh`, and CI clone JUCE automatically when
`modules/juce/` is missing.
