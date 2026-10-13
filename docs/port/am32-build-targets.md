# AM32 构建目标矩阵

`app/AM32_AI8051U.uvproj` contains six Keil C251 production targets. Each
target keeps the same source membership, memory layout, and production profile;
only the first include path selects the compile-time node header.

| Target | Node address | Header | Output |
| --- | ---: | --- | --- |
| `AM32` | 1 | `app/target/A/esc_node.h` | `app/Objects/AM32_AI8051U.hex` |
| `AM32_B` | 2 | `app/target/B/esc_node.h` | `app/Objects/AM32_AI8051U_b.hex` |
| `AM32_C` | 3 | `app/target/C/esc_node.h` | `app/Objects/AM32_AI8051U_c.hex` |
| `AM32_D` | 4 | `app/target/D/esc_node.h` | `app/Objects/AM32_AI8051U_d.hex` |
| `AM32_E` | 5 | `app/target/E/esc_node.h` | `app/Objects/AM32_AI8051U_e.hex` |
| `AM32_F` | 6 | `app/target/F/esc_node.h` | `app/Objects/AM32_AI8051U_f.hex` |

Build one image with `tools/build-app.sh AM32_C`, or build all six with
`tools/build-app.sh all`. The helper validates target names before invoking
Wine and prints the node address and expected HEX path for every image.

For static validation, run:

```sh
python3 tools/verify-app-project.py
python3 tools/verify-esc-build-contract.py --source-only
```
