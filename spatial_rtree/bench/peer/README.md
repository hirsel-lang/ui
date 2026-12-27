# nanoflann search benchmark

Run from the root of a ui checkout on x86-64 Linux with GNU Make, Git, GCC, coreutils and a CPU with AVX2.

```console
git clone https://github.com/jlblancoc/nanoflann.git ../nanoflann
git -C ../nanoflann checkout --detach ebba9ff1d0f1ee2b6899e4319c65d20a7745c04d
make -j4 -f spatial_rtree/bench/peer/Makefile NANOFLANN=../nanoflann HIRSEL=hirsel
```

Set `CPU=3` to choose an allowed logical CPU, `ROUNDS=5` for how often the engines take turns and `PASSES=9` for the timed passes in each turn. `make ... check` compares the answers without timing anything.

## Work

Both programs make the same input from SplitMix64 with seed `0xa5a5a5a5`: clouds of 1,024, 16,384 and 262,144 points in 2D and in 3D, with repeated points and points on the boundary, and 4,096 places to search from in lexical order. Each cloud is searched for the nearest 1, 4, 16 and 64 points and within two squared radii.

A pass answers all 4,096 places on one thread. Making the points, building the index and one warming pass come before the clock starts, and hits go to a buffer that is reused. `build` rows time the index alone.

## Checks

`check` compares the raw bytes of the inputs, then of every answer: hit counts, point ids in order and the bits of each squared distance. Hits at one distance are ordered by id. The peer program also answers by measuring every point, and all three must agree. Timing runs only after that.

## Columns

| Column | Program |
| --- | --- |
| `hirsel` | `spatial_rtree` with `--release --target-cpu x86-64-v3` |
| `exact` | nanoflann with `-O3 -DNDEBUG -march=x86-64-v3 -std=c++17 -ffp-contract=off` and a result set that breaks ties by id |
| `stock` | The same build with nanoflann's own `knnSearch` |
| `fused` | nanoflann's own search without `-ffp-contract=off` |

`ratio` is `hirsel` over `exact`, the only two that do equal work. A fused multiply-add rounds once where the distance formula rounds twice, so a `fused` build returns other bits. `stock` keeps whichever of two equally far points it meets first.
